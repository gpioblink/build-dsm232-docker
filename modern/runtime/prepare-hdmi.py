#!/usr/bin/env python3
"""Correct the pinned SDK mode map, worker conversion and bounded Ri wait."""
from pathlib import Path
import hashlib
import json
import struct
import sys

SDK_SHA256 = 'bb5ee4d393ddd79c9b933eec34ff39693241a1a750b3c8c3bdebd158ce1cc47d'
MAP_VADDR = 0x137fc
ORIGINAL_MODES = ((6,0),(4,0),(8,0),(2,0),(10,1),(11,1),(12,1),(13,1),
                  (6,0),(4,0),(6,0),(6,0),(16,1),(14,1),(28,1),(14,1),(15,1),
                  (1,0),(17,0),(18,0),(19,1),(20,-1),(21,-1),(22,0),
                  (23,1),(24,1),(25,1),(26,1),(27,1))
CORRECTIONS = {13: (29,1), 21: (20,2), 22: (21,2), 23: (22,2)}
# hdmi_main: load the requested public timing (BSS zero means DF's default
# 720p60), call the existing ChangeInitVideoMode PLT, then load HDCP state.
# The SDK instead copies the public ID directly into a table-index byte,
# leaving the unrelated 480i input format/replication defaults in place.
WORKER_VADDR = 0xcb18
CHANGE_PLT = 0x52b4
WORKER_ORIGINAL = (0xe5d5000f, 0xe59f6248, 0xe3500001,
                   0x05960008, 0xe5963004, 0x05c50000)
WORKER_REPLACEMENT = (0xe59f624c, 0xe5960008, 0xe3500000,
                      0x03a0000b,
                      0xeb000000 | (((CHANGE_PLT - (0xcb28 + 8)) >> 2) & 0xffffff),
                      0xe5963004)
# The inlined authentication routine owns r6: its AN buffer is dead here,
# and the following 20 HPD checks must leave r6 == 0 for the repeater path.
# Keep the same stack frame, Ri comparator, post-Ri wait and error exits.
RI_VADDR = 0x10eb4
RI_ORIGINAL = (0xe3a0100f,0xe3a00039,0xebffd201,0xe3100002,0xe3a00ffa,0x1a000001,0xebffd0b6,0xeafffff7,
    0xe28d000f,0xebffd12b,0xe5dd100f,0xe3510000,0x03a08003,0x0affff60,0xe3a06013,0xebffd164,
    0xe1a08000,0xe358000e,0xe3a00ffa,0x1a000004,0xebffd0a8,0xe3560000,0x0a000004,0xe2466001,
    0xeafffff5,0xe59f00cc,0xebffd18c,0xeaffff52)
RI_REPLACEMENT = (0xe3a06ffa,0xe3a00039,0xe3a0100f,0xebffd200,0xe3100002,0x1a000005,0xe2566001,0x03a08003,
    0x0affff65,0xe3a00ffa,0xebffd0b2,0xeafffff4,0xe28d000f,0xebffd127,0xe5dd100f,0xe3510000,
    0x03a08003,0x0affff5c,0xe3a06014,0xebffd160,0xe1a08000,0xe350000e,0x1affff74,0xe3a00ffa,
    0xebffd0a4,0xe2566001,0x1afffff7,0xe1a00000)
AUTH_CALLS = ((0x10c54,0x5668),(0x10d30,0x5668),(0x10dc4,0x568c),
              (0x10e08,0x568c),(0x10e58,0x5668),(0x10fa4,0x5668))
ERROR_LITERAL = 0xfbec  # Existing R_ARM_ABS32 relocation for EDID_ERROR.


def branch(address, target, opcode=0xea000000):
    delta = target - address - 8
    assert delta % 4 == 0 and -(1 << 25) <= delta < (1 << 25)
    return opcode | ((delta >> 2) & 0xffffff)


def append_auth_guards(original, result, sections):
    phoff = struct.unpack_from('<I', original, 28)[0]
    phentsize, phnum = struct.unpack_from('<HH', original, 42)
    assert (phoff, phentsize, phnum) == (52,32,5)
    headers = [struct.unpack_from('<8I', original, phoff+i*32) for i in range(phnum)]
    assert not any(h[0] == 6 for h in headers)
    assert all(h[0] != 1 or h[6] != 7 for h in headers)
    relocations = [struct.unpack_from('<II', original, offset)
        for section in sections if section[1] == 9
        for offset in range(section[4],section[4]+section[5],8)]
    assert sum(address == ERROR_LITERAL and info & 255 == 2 for address,info in relocations) == 1
    assert struct.unpack_from('<I', original, ERROR_LITERAL)[0] == 0
    new_offset = (len(original)+0x7fff) & ~0x7fff
    end = max(h[2]+h[5] for h in headers if h[0] == 1)
    new_vaddr = (end+0x7fff) & ~0x7fff
    table_size = (phnum+2)*32
    first = new_vaddr+table_size
    failure = first+len(AUTH_CALLS)*44
    words=[];calls=[]
    for index,(call,target) in enumerate(AUTH_CALLS):
        assert struct.unpack_from('<I',original,call)[0] == branch(call,target,0xeb000000)
        assert not any(address == call for address,info in relocations)
        stub=first+index*44
        # Preserve the original argument registers and stack alignment. On
        # success return to the same continuation; all guarded calls are void.
        words += [0xe92d500f,branch(stub+4,target,0xeb000000),0xe59fc018,0xe08fc00c,
                  0xe59cc000,0xe5dcc000,0xe35c0000,0xe8bd500f,0x012fff1e,
                  branch(stub+36,failure),(ERROR_LITERAL-(stub+20)) & 0xffffffff]
        struct.pack_into('<I',result,call,branch(call,stub,0xeb000000))
        calls.append({'call_vaddr':call,'original_target':target,'stub_vaddr':stub})
    words += [0xe3a00001,branch(failure+4,0x5098,0xeb000000),  # CP mute
              0xe3a00000,branch(failure+12,0x5044,0xeb000000), # encryption off
              0xe3a00000,branch(failure+20,0x529c,0xeb000000), # Ri IRQ off
              0xe3a08007,branch(failure+28,0x10ca4)]           # existing failure exit
    size=table_size+len(words)*4
    added_phdr=(6,new_offset,new_vaddr,new_vaddr,table_size,table_size,4,4)
    added_load=(1,new_offset,new_vaddr,new_vaddr,size,size,5,0x8000)
    struct.pack_into('<I',result,28,new_offset)
    struct.pack_into('<H',result,44,phnum+2)
    result.extend(b'\0'*(new_offset-len(result)))
    for header in [added_phdr]+headers+[added_load]:result.extend(struct.pack('<8I',*header))
    result.extend(struct.pack('<'+'I'*len(words),*words))
    return {'calls':calls,'first_stub_vaddr':first,'failure_vaddr':failure,'stub_words':words,
            'error_literal_vaddr':ERROR_LITERAL,'program_headers_file_offset':new_offset,
            'program_headers_count':phnum+2,'original_program_headers':[list(h) for h in headers],
            'added_phdr':list(added_phdr),'added_load':list(added_load)}


def patch_bytes(original):
    assert hashlib.sha256(original).hexdigest() == SDK_SHA256, 'Unreviewed SDK HDMI library'
    assert original[:7] == b'\x7fELF\x01\x01\x01'
    policy_path = Path(__file__).resolve().parents[1] / 'overlay/drivers/celestial/hdmi/cnc-hdmi-auth.h'
    policy = policy_path.read_bytes()
    assert b'#define CNC_HDCP_RI_POLLS 1000\n' in policy and b'#define CNC_HDCP_RI_DELAY_US 1000\n' in policy, 'Review ARM loop when changing the native Ri policy'
    # Require the entire private map to reside in one allocated, read-only,
    # non-executable PROGBITS section.
    shoff = struct.unpack_from('<I', original, 32)[0]
    shentsize, shnum = struct.unpack_from('<HH', original, 46)
    sections = [struct.unpack_from('<10I', original, shoff + i * shentsize) for i in range(shnum)]
    # The saved watchdog's private now/start timevals immediately follow its
    # relocated auth-state anchor. Do not apply those offsets to another SDK.
    assert struct.unpack_from('<5I',original,0xf530)==(0xe59f404c,0xe3a01000,0xe2840004,0xebffd72f,0xe5943010)
    assert struct.unpack_from('<I',original,0xf554)[0]==0xe594c00c
    assert struct.unpack_from('<I',original,0xf584)[0]==0x1f8cc
    rel=[struct.unpack_from('<II',original,o) for s in sections if s[1]==9 for o in range(s[4],s[4]+s[5],8)]
    assert [(a,i&255) for a,i in rel if a==0xf584]==[(0xf584,23)]
    for name,value in [('NOW',4),('START',12)]:
        assert ('#define CNC_HDCP_SDK_PART2_'+name+'_OFFSET '+str(value)+'\n').encode() in policy
    candidates = [s for s in sections if s[1] == 1 and s[2] == 2 and
                  s[3] <= MAP_VADDR and MAP_VADDR + 29 * 8 <= s[3] + s[5]]
    assert len(candidates) == 1, 'HDMI map is not immutable data'
    section = candidates[0]
    offset = section[4] + MAP_VADDR - section[3]
    expected = b''.join(struct.pack('<ii', *row) for row in ORIGINAL_MODES)
    assert original[offset:offset + len(expected)] == expected, 'Unexpected SDK mode map'
    result = bytearray(original)
    for mode, values in CORRECTIONS.items():
        struct.pack_into('<ii', result, offset + mode * 8, *values)
    code = [s for s in sections if s[1] == 1 and s[2] == 6 and
            s[3] <= WORKER_VADDR and WORKER_VADDR + 24 <= s[3] + s[5]]
    assert len(code) == 1, 'Worker patch is not read-only executable code'
    code_offset = code[0][4] + WORKER_VADDR - code[0][3]
    assert struct.unpack_from('<6I', original, code_offset) == WORKER_ORIGINAL
    ri_sections = [s for s in sections if s[1] == 1 and s[2] == 6 and
        s[3] <= RI_VADDR and RI_VADDR + 112 <= s[3] + s[5]]
    assert len(ri_sections) == 1, 'Ri patch is not read-only executable code'
    ri_offset = ri_sections[0][4] + RI_VADDR - ri_sections[0][3]
    assert struct.unpack_from('<28I', original, ri_offset) == RI_ORIGINAL, 'Unexpected Ri wait instructions'
    # A loader relocation must never overwrite or reinterpret these words.
    for section in sections:
        if section[1] == 9:  # SHT_REL (the pinned ELF32 ARM uses REL)
            assert section[9] == 8
            for relocation in range(section[4], section[4] + section[5], 8):
                address = struct.unpack_from('<I', original, relocation)[0]
                assert not WORKER_VADDR <= address < WORKER_VADDR + 24
                assert not RI_VADDR <= address < RI_VADDR + 112
    struct.pack_into('<6I', result, code_offset, *WORKER_REPLACEMENT)
    struct.pack_into('<28I', result, ri_offset, *RI_REPLACEMENT)
    auth_guard = append_auth_guards(original,result,sections)
    changed = [i for i, (a,b) in enumerate(zip(original, result)) if a != b]
    data_changed = [i for i in changed if offset <= i < offset + len(expected)]
    worker_changed = [i for i in changed if code_offset <= i < code_offset + 24]
    ri_changed = [i for i in changed if ri_offset <= i < ri_offset + 112]
    auth_changed = [i for i in changed if any(call <= i < call+4 for call,target in AUTH_CALLS)]
    elf_changed = [i for i in changed if 28 <= i < 32 or 44 <= i < 46]
    code_changed = sorted(worker_changed + ri_changed + auth_changed)
    assert len(data_changed) == 10 and len(worker_changed) == 18 and len(ri_changed) == 93
    assert sorted(data_changed + code_changed + elf_changed) == changed
    record = {'original_sha256': SDK_SHA256,
              'patched_sha256': hashlib.sha256(result).hexdigest(),
              'patcher_sha256': hashlib.sha256(Path(__file__).read_bytes()).hexdigest(),
              'map_vaddr': MAP_VADDR, 'map_file_offset': offset,
              'corrections': {str(k): list(v) for k,v in CORRECTIONS.items()},
              'worker_vaddr': WORKER_VADDR, 'worker_file_offset': code_offset,
              'worker_original_words': list(WORKER_ORIGINAL),
              'worker_replacement_words': list(WORKER_REPLACEMENT),
              'ri_vaddr': RI_VADDR, 'ri_file_offset': ri_offset,
              'ri_original_words': list(RI_ORIGINAL), 'ri_replacement_words': list(RI_REPLACEMENT),
              'ri_poll_limit': 1000, 'ri_poll_delay_us': 1000,
              'ri_policy_sha256': hashlib.sha256(policy).hexdigest(),
              'auth_transfer_guard': auth_guard,
              'part2_timer_layout': {'anchor':'DownStreamAuthState','original_anchor_vaddr':0x1f8cc,
                  'now_offset':4,'start_offset':12,'watchdog_vaddr':0xf52c,'anchor_literal_vaddr':0xf584},
              'original_bytes':len(original),'patched_bytes':len(result),
              'data_changed_file_offsets': data_changed,
              'worker_code_changed_file_offsets': worker_changed,
              'ri_code_changed_file_offsets': ri_changed,
              'auth_call_changed_file_offsets':auth_changed,
              'elf_metadata_changed_file_offsets':elf_changed,
              'code_changed_file_offsets': code_changed,
              'changed_file_offsets': changed,
              'scope': 'pinned mode/worker/Ri corrections plus six DDC-call guards in an appended RX segment with a mapped PHDR table. Failed Part-1 transfers mute, disable encryption/Ri interrupts and use the existing error exit before consuming receive data. Original exports, sections, relocations, LOAD segments and other original bytes retained except listed call redirects and e_phoff/e_phnum'}
    return bytes(result), record


def prepare(source, destination):
    result, record = patch_bytes(Path(source).read_bytes())
    destination = Path(destination)
    assert destination.resolve() != Path(source).resolve(), 'Keep the saved SDK unchanged'
    destination.parent.mkdir(parents=True, exist_ok=True)
    destination.write_bytes(result)
    return record


if __name__ == '__main__':
    record = prepare(sys.argv[1], sys.argv[2])
    Path(sys.argv[2] + '.json').write_text(json.dumps(record, indent=2) + '\n')

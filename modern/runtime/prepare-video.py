#!/usr/bin/env python3
"""Propagate VIB ioctl failures in the exact saved ARM SDK video library.

The SDK has no source for this library. Preserve its sections, relocations,
exports, existing LOAD segments and all other instructions. An appended RX
segment holds a relocated PHDR table and a six-instruction failure path.
"""
from pathlib import Path
import hashlib
import json
import struct
import sys

SDK_SHA256 = '3d29addf901068e38bce41f780efff785e47ca1e1c107ba8320e702e85a638b1'
BRANCH_VADDR = 0x5d98
SUCCESS_VADDR = 0x5bb4
UNLOCK_PLT = 0x2ff0
EPILOGUE_VADDR = 0x5bc0


def branch(address, target, opcode=0xea000000):
    delta = target - (address + 8)
    assert delta % 4 == 0 and -(1 << 25) <= delta < (1 << 25)
    return opcode | ((delta >> 2) & 0xffffff)


def patch_bytes(original):
    assert hashlib.sha256(original).hexdigest() == SDK_SHA256, 'Unreviewed SDK video library'
    assert original[:7] == b'\x7fELF\x01\x01\x01'
    assert struct.unpack_from('<HH', original, 16) == (3, 40)  # ET_DYN, ARM
    phoff = struct.unpack_from('<I', original, 28)[0]
    phentsize, phnum = struct.unpack_from('<HH', original, 42)
    assert (phoff, phentsize, phnum) == (52, 32, 5)
    headers = [struct.unpack_from('<8I', original, phoff + i * phentsize) for i in range(phnum)]
    assert headers == [
        (0x70000001, 0xc880, 0xc880, 0xc880, 0x290, 0x290, 4, 4),
        (1, 0, 0, 0, 0xcb10, 0xcb10, 5, 0x8000),
        (1, 0xcb10, 0x14b10, 0x14b10, 0x2608, 0x9b110, 6, 0x8000),
        (2, 0xcb1c, 0x14b1c, 0x14b1c, 0xf0, 0xf0, 6, 4),
        (0x6474e551, 0, 0, 0, 0, 0, 6, 4),
    ]
    # Check the actual ioctl call, its old success-only branch and shared
    # unlock/epilogue. The whole-file digest also pins relocations and ABI.
    for address, words in (
        (0x5d8c, (0xe59709d4, 0xe59f117c, 0xebfff498, 0xeaffff85)),
        (0x5bb4, (0xe1a00005, 0xebfff50c, 0xe3a00000, 0xe28dd014, 0xe8bd8ff0)),
        (0x5f14, (0x40047a0c,)),
    ):
        assert struct.unpack_from('<' + 'I' * len(words), original, address) == words
    alignment = 0x8000
    new_offset = (len(original) + alignment - 1) & -alignment
    end = max(h[2] + h[5] for h in headers if h[0] == 1)
    new_vaddr = (end + alignment - 1) & -alignment
    table_size = (phnum + 2) * phentsize
    stub_vaddr = new_vaddr + table_size
    words = (
        0xe3500000,  # cmp r0, #0: libc ioctl returns -1 on error
        branch(stub_vaddr + 4, SUCCESS_VADDR, 0xaa000000),  # bge original success
        0xe1a00005,  # mov r0, r5: existing SDK mutex, still locked
        branch(stub_vaddr + 12, UNLOCK_PLT, 0xeb000000),
        0xe3e00000,  # mvn r0, #0: SDK failure result -1
        branch(stub_vaddr + 20, EPILOGUE_VADDR),
    )
    size = table_size + 4 * len(words)
    # PT_PHDR precedes every LOAD and points into a mapped segment. Keep all
    # original headers unchanged, including EXIDX and the non-executable stack.
    added_phdr = (6, new_offset, new_vaddr, new_vaddr, table_size, table_size, 4, 4)
    added_load = (1, new_offset, new_vaddr, new_vaddr, size, size, 5, alignment)
    result = bytearray(original)
    struct.pack_into('<I', result, 28, new_offset)
    struct.pack_into('<H', result, 44, phnum + 2)
    struct.pack_into('<I', result, BRANCH_VADDR, branch(BRANCH_VADDR, stub_vaddr))
    result.extend(b'\0' * (new_offset - len(result)))
    for header in [added_phdr] + headers + [added_load]:
        result.extend(struct.pack('<8I', *header))
    result.extend(struct.pack('<6I', *words))
    changed = [i for i, (a, b) in enumerate(zip(original, result)) if a != b]
    assert set(changed) <= set(range(28, 32)) | set(range(44, 46)) | set(range(BRANCH_VADDR, BRANCH_VADDR + 4))
    record = {
        'original_sha256': SDK_SHA256,
        'patched_sha256': hashlib.sha256(result).hexdigest(),
        'patcher_sha256': hashlib.sha256(Path(__file__).read_bytes()).hexdigest(),
        'original_bytes': len(original), 'patched_bytes': len(result),
        'changed_original_file_offsets': changed,
        'program_headers_file_offset': new_offset, 'program_headers_count': phnum + 2,
        'added_load': list(added_load), 'stub_vaddr': stub_vaddr,
        'stub_words': list(words), 'redirected_branch_vaddr': BRANCH_VADDR,
        'scope': 'CSVID_SetStreamType VIB ioctl negative result returns -1 after unlocking the real SDK mutex; original host-interface writes before ioctl remain unchanged; no hardware or application startup evidence',
    }
    return bytes(result), record


def prepare(source, destination):
    assert Path(source).resolve() != Path(destination).resolve(), 'Keep the saved SDK unchanged'
    result, record = patch_bytes(Path(source).read_bytes())
    destination = Path(destination)
    destination.parent.mkdir(parents=True, exist_ok=True)
    destination.write_bytes(result)
    return record


if __name__ == '__main__':
    record = prepare(sys.argv[1], sys.argv[2])
    Path(sys.argv[2] + '.json').write_text(json.dumps(record, indent=2) + '\n')

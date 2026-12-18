#!/usr/bin/env python3
"""Route the exact saved SDK DMA mmap through its owning blitter file.

Preserve the library ABI and every other instruction. Kernel coherent DMA
must be mapped with dma_mmap_coherent, rather than the SDK's /dev/mem alias.
"""
from pathlib import Path
import hashlib
import json
import struct
import sys

SDK_SHA256 = '6f09f6e04740d0397c1190972993e053b913a1344344e5484ecb2418ce972aa8'
FD_LOAD_VADDR = 0x1558


def patch_bytes(original):
    assert hashlib.sha256(original).hexdigest() == SDK_SHA256, 'Unreviewed SDK blitter library'
    assert original[:7] == b'\x7fELF\x01\x01\x01'
    assert struct.unpack_from('<HH', original, 16) == (3, 40)
    phoff = struct.unpack_from('<I', original, 28)[0]
    phsize, phnum = struct.unpack_from('<HH', original, 42)
    assert phsize == 32
    loads = [struct.unpack_from('<8I', original, phoff + i * phsize) for i in range(phnum)]

    def offset(address):
        matches = [h[1] + address - h[2] for h in loads if h[0] == 1 and h[2] <= address < h[2] + h[4]]
        assert len(matches) == 1
        return matches[0]

    for address, expected in ((0x14e4, 0xe3a00014),  # malloc(20)
                              (0x151c, 0xe5847010),  # size at byte 16
                              (0x1524, 0xebfffdbb),  # allocation ioctl
                              (0x1558, 0xe597e000),  # original /dev/mem fd
                              (0x157c, 0xe58de000),  # mmap's fd argument
                              (0x1588, 0xebfffdba),  # mmap64 PLT
                              (0x16bc, 0x40044207),
                              (0x16dc, 0x40044208),
                              (0x1740, 0xebfffd34),  # free ioctl
                              (0x17a8, 0x40044208)):
        assert struct.unpack_from('<I', original, offset(address))[0] == expected, hex(address)
    result = bytearray(original)
    position = offset(FD_LOAD_VADDR)
    # r5 still points to the verified SDK handle; word +4 is its cs_blit fd.
    struct.pack_into('<I', result, position, 0xe595e004)
    changed = [i for i, (a, b) in enumerate(zip(original, result)) if a != b]
    assert changed == [position, position + 2]
    record = {
        'original_sha256': SDK_SHA256,
        'patched_sha256': hashlib.sha256(result).hexdigest(),
        'patcher_sha256': hashlib.sha256(Path(__file__).read_bytes()).hexdigest(),
        'original_bytes': len(original), 'patched_bytes': len(result),
        'fd_load_vaddr': FD_LOAD_VADDR, 'fd_load_file_offset': position,
        'old_instruction': 0xe597e000, 'new_instruction': 0xe595e004,
        'changed_original_file_offsets': changed,
        'scope': 'only CSBLIT_Malloc_DMA_Buffer mmap64 fd changes from mem_fd to the owning cs_blit handle; sizes, DMA address/offset, ABI, ioctl/error paths and framebuffer mappings are retained; no hardware/startup proof',
    }
    return bytes(result), record


def prepare(source, destination):
    assert Path(source).resolve() != Path(destination).resolve(), 'Keep saved SDK unchanged'
    data, record = patch_bytes(Path(source).read_bytes())
    destination = Path(destination)
    destination.parent.mkdir(parents=True, exist_ok=True)
    destination.write_bytes(data)
    return record


if __name__ == '__main__':
    record = prepare(sys.argv[1], sys.argv[2])
    Path(sys.argv[2] + '.json').write_text(json.dumps(record, indent=2) + '\n')

#!/usr/bin/env python3
"""Exercise the actual source ioctl/usercopy frontend with explicit host shims.

Compare supported SDK calls against its GPL ARM kernel module independently.
This does not execute an application or establish hardware/firmware behavior.
"""
import ctypes as C
import json
import os
from pathlib import Path
import random
import re
import struct
import subprocess
import tempfile

from oracle import OriginalModule, SyntheticMMIO, DATA, ROOT, source_evidence
from importlib.util import spec_from_file_location, module_from_spec

spec = spec_from_file_location('compare_core', Path(__file__).with_name('compare-core.py'))
comparison = module_from_spec(spec)
spec.loader.exec_module(comparison)
IO, interface = comparison.IO, comparison.interface
SET, GET = 0x40042a00, 0x80042a00
ARENA_SIZE = 0x10000
ARG, VECTOR, KEY, SESSION, OUTPUT = [DATA + n for n in (0x100, 0x200, 0x300, 0x400, 0x500)]


def old_file(machine, minor):
    file, dentry, inode = DATA + 0x180000, DATA + 0x180100, DATA + 0x180200
    machine.put32(file + 12, dentry)
    machine.put32(dentry + 12, inode)
    machine.put32(inode + 52, minor)
    if minor:
        ident = minor - 1
        address = machine.original.symbols['channel_info'] + ident * 120
        base = 0x0ec00000 + ident * 0x100000
        for offset, value in {4: base, 8: DATA + 0x10000, 12: 0x100000,
                              16: base, 24: 0x80000, 28: base + 0x80000, 36: 0x80000,
                              40: int(bool(ident)), 44: base, 48: base,
                              52: base + 0x80000, 56: base + 0x80000, 96: 0xff000000}.items():
            machine.put32(address + offset, value)
    assert machine.call('cnc_sec_open', inode, file) == 0
    return inode, file


def build(temporary):
    source_directory = ROOT / 'modern/overlay/drivers/celestial/security'
    test_directory = Path(__file__).parent
    frontend = (source_directory / 'cnc1800l-sec.c').read_text().split('static int sec_probe(')[0]
    # Execute the actual frontend, without substituting another dispatcher.
    frontend = re.sub(r'^#include .*\n', '', frontend, flags=re.M)
    unit = temporary / 'frontend.c'
    unit.write_text('#include "frontend-shim.h"\n' + frontend +
                    (test_directory / 'frontend-wrapper.c').read_text())
    library = temporary / 'frontend.so'
    subprocess.run(['cc', '-shared', '-fPIC', '-O2', '-Wall', '-Wextra', '-Werror',
                    '-Wno-unused-parameter', '-Wno-unused-function', '-DCNC_SEC_STANDALONE',
                    '-I' + str(source_directory), '-I' + str(test_directory), str(unit),
                    str(source_directory / 'cnc1800l-sec-core.c'),
                    str(source_directory / 'cnc1800l-sec-channel.c'), '-o', str(library)], check=True)
    core = C.CDLL(str(library))
    core.sec_test_init.argtypes = [C.POINTER(IO), C.c_void_p, C.c_size_t]
    core.sec_test_ioctl.argtypes = [C.c_uint, C.c_uint, C.c_void_p]
    core.sec_test_ioctl.restype = C.c_long
    core.sec_test_transfer.argtypes = [C.c_uint, C.c_void_p, C.c_size_t, C.c_bool, C.c_uint]
    core.sec_test_transfer.restype = C.c_long
    core.sec_test_dma.argtypes = [C.c_uint]
    core.sec_test_dma.restype = C.c_void_p
    core.sec_test_copied.restype = C.c_ulong
    core.sec_test_rings.argtypes = [C.c_uint] * 6
    return core


def run():
    original = OriginalModule()
    rng = random.Random(0xc1800ab1)
    libc = C.CDLL(None, use_errno=True)
    libc.mmap.argtypes = [C.c_void_p, C.c_size_t, C.c_int, C.c_int, C.c_int, C.c_long]
    libc.mmap.restype = C.c_void_p
    # Same user pointers as the oracle; never overwrite an existing mapping.
    assert libc.mmap(DATA, ARENA_SIZE, 3, 0x100022, -1, 0) == DATA, C.get_errno()
    counts = dict(ioctl=0, malformed_usercopy=0, stream_io=0, lifecycle=0, output_bounds=0, wrapped_copy=0)
    with tempfile.TemporaryDirectory() as temporary:
        core = build(Path(temporary))

        def models(minor):
            a, b = SyntheticMMIO(), SyntheticMMIO()
            for offset in (8, 12, 16, 20):
                a.values['mailbox', offset] = b.values['mailbox', offset] = rng.getrandbits(32)
            machine, io = original.machine(a), interface(b)
            core.sec_test_init(C.byref(io), DATA, ARENA_SIZE)
            assert core.sec_test_open(minor) == 0
            old = old_file(machine, minor)
            a.writes.clear(); b.writes.clear()
            C.memset(DATA, 0, ARENA_SIZE)
            return a, b, machine, io, old

        for minor in range(4):
            commands = ([SET + n for n in (0, 1, 2, 3, 4, 5, 6, 7, 13)] if not minor else
                        [SET + n for n in (8, 11, 12, 15, 16, 17, 18, 19, 20, 21, 22, 24, 25, 26, 28, 29)] +
                        [GET + n for n in (28, 30, 31)])
            for cmd in commands:
                for iteration in range(8):
                    a, b, machine, io, old = models(minor)
                    words = [5, rng.getrandbits(32), 0, 0, 0, 0]
                    output_length = 0
                    mode = rng.choice((0, 0x10000, 0x100, 0x10100))
                    iv_bytes = 16 if mode & 0x10000 else 8
                    for address, payload in ((VECTOR, rng.randbytes(16)), (KEY, rng.randbytes(16)),
                                              (SESSION, rng.randbytes(32))):
                        C.memmove(address, payload, len(payload))
                        machine.uc.mem_write(address, payload)
                    if not minor:
                        if cmd in (SET + 2, SET + 3):
                            words = [5, VECTOR, rng.choice((8, 32, 64, 128))]
                            output_length = (words[2] + 7) // 8 if cmd == SET + 2 else 0
                        elif cmd in (SET + 6, SET + 7):
                            words, output_length = [VECTOR, 20], 20
                        elif cmd in (SET, SET + 4):
                            output_length = 4
                    else:
                        if cmd == SET + 8:
                            words = [mode, VECTOR, iv_bytes]
                        elif cmd in (SET + 11, SET + 12):
                            words = [mode, SESSION, KEY, 0, 16]
                        elif cmd in (SET + 28, SET + 29):
                            words = [rng.randrange(0x80001)]
                        elif cmd in (SET + 24, SET + 25, SET + 26):
                            output_length = 4
                        elif cmd == GET + 28:
                            output_length = 24
                        elif cmd in (GET + 30, GET + 31):
                            output_length = 8
                        if cmd == SET + 26 and minor > 1:
                            value = 0x0ec00000 + (minor - 1) * 0x100000
                            a.values['crypto', (minor - 1) * 0x100 + 0x70] = b.values['crypto', (minor - 1) * 0x100 + 0x70] = value
                    payload = struct.pack('<%dI' % len(words), *words)
                    C.memmove(ARG, payload, len(payload)); machine.uc.mem_write(ARG, payload)
                    expected = machine.call('cnc_sec_ioctl', *old, cmd, ARG)
                    actual = core.sec_test_ioctl(minor, cmd, ARG)
                    assert actual == expected, (minor, hex(cmd), actual, expected)
                    assert a.writes == b.writes, (minor, hex(cmd), a.writes, b.writes)
                    if not actual and output_length:
                        pointer = VECTOR if not minor and cmd in (SET + 2, SET + 6, SET + 7) else ARG
                        if not minor and cmd in (SET, SET + 4):
                            pointer = ARG + 4
                        left = bytes(machine.uc.mem_read(pointer, output_length))
                        right = C.string_at(pointer, output_length)
                        if not minor and cmd in (SET + 6, SET + 7):
                            # The new frontend zeroes output padding, rather
                            # than leaking the old driver's stack contents.
                            left, right = left.split(b'\0')[0], right.split(b'\0')[0]
                        assert left == right, (minor, hex(cmd), left, right)
                    counts['ioctl'] += 1

        for minor in range(4):
            a, b, machine, io, old = models(minor)
            if minor:
                assert core.sec_test_open(minor) == -16
                core.sec_test_close(minor)
                assert core.sec_test_open(minor) == 0
                counts['lifecycle'] += 2
            for cmd in ([SET, SET + 2, SET + 6] if not minor else [SET + 8, SET + 11, GET + 28, SET + 0x20]):
                before = len(b.writes)
                assert core.sec_test_ioctl(minor, cmd, 0) == -14
                assert len(b.writes) == before
                counts['malformed_usercopy'] += 1
            if minor:
                payload = struct.pack('<3I', 0x10100, 0xfffffffc, 16)
                C.memmove(ARG, payload, len(payload))
                assert core.sec_test_ioctl(minor, SET + 8, ARG) == -14
                counts['malformed_usercopy'] += 1
            assert core.sec_test_ioctl(minor, 0x12345678, ARG) == -22
            counts['malformed_usercopy'] += 1

        for minor in (1, 2, 3):
            for mode, length in ((0x100, 8), (0x10100, 16)):
                a, b, machine, io, old = models(minor)
                vector = rng.randbytes(length)
                C.memmove(VECTOR, vector, length); machine.uc.mem_write(VECTOR, vector)
                for command, words in ((SET + 8, [mode, VECTOR, length]),
                                       (GET + 27, [0, OUTPUT, 16])):
                    payload = struct.pack('<3I', *words)
                    C.memmove(ARG, payload, 12); machine.uc.mem_write(ARG, payload)
                    assert core.sec_test_ioctl(minor, command, ARG) == machine.call('cnc_sec_ioctl', *old, command, ARG) == 0
                    assert a.writes == b.writes
                    counts['ioctl'] += 1
                assert C.string_at(OUTPUT, length) == bytes(machine.uc.mem_read(OUTPUT, length)) == vector
                short = struct.pack('<3I', 0, OUTPUT, length - 1)
                C.memmove(ARG, short, 12)
                assert core.sec_test_ioctl(minor, GET + 27, ARG) == -3
                counts['malformed_usercopy'] += 1

        for minor in (2, 3):
            a, b, machine, io, old = models(minor)
            for command in (SET + 30, SET + 32):
                for invalid in (0, 0xffffffff, 0x0ebfffff, 0x0ef00000):
                    C.memmove(ARG, struct.pack('<I', invalid), 4)
                    before = len(b.writes)
                    assert core.sec_test_ioctl(minor, command, ARG) == -3
                    assert len(b.writes) == before
                    counts['malformed_usercopy'] += 1

        for length in (1, 16, 1024, 4096):
            a, b, machine, io, old = models(1)
            payload = rng.randbytes(length)
            C.memmove(VECTOR, payload, length); machine.uc.mem_write(VECTOR, payload)
            assert core.sec_test_transfer(1, VECTOR, length, True, os.O_NONBLOCK) == machine.call('Block_CHL_Write_Data', 0, VECTOR, length) == length
            assert a.writes == b.writes
            assert C.string_at(core.sec_test_dma(0), length) == bytes(machine.uc.mem_read(DATA + 0x10000, length)) == payload
            C.memmove(core.sec_test_dma(0) + 0x80000, payload, length)
            machine.uc.mem_write(DATA + 0x90000, payload)
            assert core.sec_test_transfer(1, OUTPUT, length, False, os.O_NONBLOCK) == machine.call('Block_CHL_Read_Data', 0, OUTPUT, length) == length
            assert C.string_at(OUTPUT, length) == bytes(machine.uc.mem_read(OUTPUT, length)) == payload
            counts['stream_io'] += 2  # Both block and stream transfer paths.

        # Actual native write/read routines with original copy code as oracle.
        # Fill the synthetic output with the same bytes; no cipher emulation.
        for minor in (2, 3):
            for length in (1, 63, 64, 65, 1024, 4096):
                a, b, machine, io, old = models(minor)
                ident = minor - 1
                base = 0x0ec00000 + ident * 0x100000
                a.values['crypto', ident * 0x100 + 0x70] = b.values['crypto', ident * 0x100 + 0x70] = base
                payload = rng.randbytes(length)
                C.memmove(VECTOR, payload, length); machine.uc.mem_write(VECTOR, payload)
                assert core.sec_test_transfer(minor, VECTOR, length, True, os.O_NONBLOCK) == length
                assert machine.call('Stream_CHL_Write_Data', ident, VECTOR, length) == length
                assert C.string_at(core.sec_test_dma(ident), length) == bytes(machine.uc.mem_read(DATA + 0x10000, length)) == payload
                assert a.writes == b.writes
                counts['stream_io'] += 1
                # Written byte accounting bounds native output before usercopy.
                out_base = base + 0x80000
                b.values['crypto', ident * 0x100 + 0x7c] = out_base + length + 64
                C.memmove(core.sec_test_dma(ident) + 0x80000, payload + bytes(64), length + 64)
                copied = core.sec_test_copied()
                assert core.sec_test_transfer(minor, OUTPUT, length + 64, False, os.O_NONBLOCK) == length
                assert core.sec_test_copied() - copied == length
                assert C.string_at(OUTPUT, length) == payload
                assert core.sec_test_transfer(minor, OUTPUT, 1, False, os.O_NONBLOCK) == 0
                assert core.sec_test_transfer(minor, VECTOR, 1, True, 0) == -11
                counts['output_bounds'] += 3

        for minor in (2, 3):
            for writing in (False, True):
                for read_offset in (0, 1, 0x7ffc0, 0x7ffff):
                    for used in (0, 64, 0x7ffff, 0x80000):
                        a, b, machine, io, old = models(minor)
                        ident, size = minor - 1, 0x80000
                        base = 0x0ec00000 + ident * 0x100000
                        read = base + read_offset
                        write = base + (read_offset + used) % size
                        if read_offset + used >= size:
                            write |= 0x80000000
                        out_read, out_write = read + size, write + size
                        core.sec_test_rings(ident, write, read, out_write, out_read, used)
                        address = original.symbols['channel_info'] + ident * 120
                        for off, value in ((44, write), (48, read), (52, out_write), (56, out_read)):
                            machine.put32(address + off, value)
                        for offset, value in ((0x70, read), (0x7c, out_write)):
                            a.values['crypto', ident * 0x100 + offset] = b.values['crypto', ident * 0x100 + offset] = value
                        pattern = bytes(range(256)) * (size // 256)
                        dma_offset = 0 if writing else size
                        C.memmove(core.sec_test_dma(ident) + dma_offset, pattern, size)
                        machine.uc.mem_write(DATA + 0x10000 + dma_offset, pattern)
                        payload = rng.randbytes(128)
                        C.memmove(VECTOR, payload, len(payload)); machine.uc.mem_write(VECTOR, payload)
                        expected = machine.call('Stream_CHL_Write_Data' if writing else 'Stream_CHL_Read_Data', ident, VECTOR, 128)
                        assert core.sec_test_transfer(minor, VECTOR, 128, writing, os.O_NONBLOCK) == expected
                        if expected:
                            assert a.writes == b.writes, (minor, writing, read_offset, used, a.writes, b.writes)
                        else:
                            # The old copy helper republishes an unchanged
                            # pointer after zero progress; no DMA doorbell is
                            # necessary in the native zero-length return.
                            assert not b.writes
                        if writing:
                            assert C.string_at(core.sec_test_dma(ident), size) == bytes(machine.uc.mem_read(DATA + 0x10000, size))
                        else:
                            assert C.string_at(VECTOR, expected) == bytes(machine.uc.mem_read(VECTOR, expected))
                        counts['wrapped_copy'] += 1

    report = {'original_module_sha256': original.sha256, 'checks': counts,
              'sources_sha256': source_evidence(),
              'hardware_tested': False, 'main_application_started': False,
              'limitations': ['Kernel probe/remove, concurrency and physical DMA/IRQ require a kernel/device test.']}
    destination = ROOT / 'runtime/reports/security-frontend-comparison.json'
    destination.write_text(json.dumps(report, indent=2) + '\n')
    print('PASS: actual source frontend / original ARM1176 ioctl ABI:', counts)


if __name__ == '__main__':
    run()

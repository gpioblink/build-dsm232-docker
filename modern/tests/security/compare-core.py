#!/usr/bin/env python3
"""Compare the source port with the original ARM code on synthetic registers."""
import ctypes as C
import json
from pathlib import Path
import random
import struct
import subprocess
import tempfile
import os
import traceback

from oracle import OriginalModule, SyntheticMMIO, DATA, ROOT, source_evidence

REGIONS = ('crypto', 'mailbox', 'clock', 'xport')
READ = C.CFUNCTYPE(C.c_uint32, C.c_void_p, C.c_int, C.c_uint32)
WRITE = C.CFUNCTYPE(None, C.c_void_p, C.c_int, C.c_uint32, C.c_uint32)
WAIT = C.CFUNCTYPE(C.c_int, C.c_void_p, C.c_uint)


class IO(C.Structure):
    _fields_ = [('read', READ), ('write', WRITE), ('wait', WAIT), ('context', C.c_void_p)]


def interface(mmio):
    # ctypes normally prints and swallows callback exceptions. A failed
    # responder must fail the test, never leave an apparent matching trace.
    def read_callback(_, region, offset):
        try:
            return mmio.read(REGIONS[region], offset)
        except BaseException:
            traceback.print_exc()
            os._exit(1)
    def write_callback(_, region, offset, value):
        try:
            mmio.write(REGIONS[region], offset, value)
        except BaseException:
            traceback.print_exc()
            os._exit(1)
    read = READ(read_callback)
    write = WRITE(write_callback)
    wait = WAIT(lambda _, attempt: 0)
    return IO(read, write, wait, None)


def run():
    original = OriginalModule()
    rng = random.Random(0x1800)
    counts = {'mailbox': 0, 'mode': 0, 'reset': 0, 'timeouts': 0, 'keys': 0, 'iv': 0, 'versions': 0}
    with tempfile.TemporaryDirectory() as temporary:
        library = Path(temporary) / 'core.so'
        source = ROOT / 'modern/overlay/drivers/celestial/security/cnc1800l-sec-core.c'
        subprocess.run(['cc', '-shared', '-fPIC', '-O2', '-Wall', '-Wextra', '-Werror',
                        '-DCNC_SEC_STANDALONE', str(source), '-o', str(library)], check=True)
        core = C.CDLL(str(library))
        signatures = {
            'pv_read': [C.c_uint32, C.POINTER(C.c_uint32)],
            'otp_read': [C.c_uint32, C.POINTER(C.c_uint32)],
            'pv_write': [C.c_uint32, C.c_uint32],
            'otp_write': [C.c_uint32, C.c_uint32],
            'pv_generic_read': [C.c_uint32, C.POINTER(C.c_uint32), C.c_uint],
            'pv_generic_write': [C.c_uint32, C.POINTER(C.c_uint32), C.c_uint],
            'key_write': [C.c_uint32, C.c_uint32, C.POINTER(C.c_uint32), C.c_uint],
            'content_key_store': [C.c_uint32],
            'set_crypto_mode': [C.c_uint, C.c_uint32, C.c_void_p, C.c_uint, C.c_bool],
            'get_crypto_iv': [C.c_uint, C.c_uint32, C.c_void_p, C.POINTER(C.c_uint)],
            'set_host_key': [C.c_uint, C.c_uint32, C.c_void_p, C.c_uint],
            'set_content_key': [C.c_uint, C.c_uint32, C.c_void_p, C.c_void_p, C.c_uint],
            'chip_revision': [C.c_void_p, C.c_uint],
        }
        for name, signature in signatures.items():
            function = getattr(core, 'cnc_sec_' + name)
            function.argtypes = [C.POINTER(IO)] + signature
            function.restype = C.c_int
        for name in ('reset', 'term'):
            getattr(core, 'cnc_sec_' + name).argtypes = [C.POINTER(IO)]
            getattr(core, 'cnc_sec_' + name).restype = None
        core.cnc_sec_software_version.argtypes = [C.c_void_p, C.c_uint]
        core.cnc_sec_software_version.restype = C.c_int

        def models(status=0, busy=0, reply=0):
            a, b = (SyntheticMMIO(firmware_status=status, busy_reads=busy, reply_reads=reply)
                    for _ in range(2))
            values = {('mailbox', offset): rng.getrandbits(32) for offset in (8, 12, 16, 20)}
            a.values.update(values)
            b.values.update(values)
            return a, b

        for name, symbol in (('pv_read', 'PV_read'), ('otp_read', 'OTP_read'),
                              ('pv_write', 'PV_write'), ('otp_write', 'OTP_write'),
                              ('pv_generic_read', 'PV_generic_read'),
                              ('pv_generic_write', 'PV_generic_write'),
                              ('key_write', 'Key_write'), ('content_key_store', 'ContentKey_store')):
            for status in (0, 1, 0xffff):
                for bits in (1, 8, 17, 32, 57, 64, 121, 128):
                    a, b = models(status, rng.randrange(4), rng.randrange(4))
                    machine, io = original.machine(a), interface(b)
                    index, value = rng.randrange(64), rng.getrandbits(32)
                    words = [rng.getrandbits(32) for _ in range(4)]
                    buffer = (C.c_uint32 * 4)(*words)
                    machine.uc.mem_write(DATA, struct.pack('<4I', *words))
                    compare_bytes = 0
                    if name in ('pv_read', 'otp_read'):
                        old_args, new_args = (index, DATA), (index, buffer)
                        compare_bytes = 4
                    elif name in ('pv_write', 'otp_write'):
                        old_args = new_args = (index, value)
                    elif name.startswith('pv_generic'):
                        old_args, new_args = (index, DATA, bits), (index, buffer, bits)
                        if name.endswith('read'):
                            compare_bytes = 4 if bits <= 32 else (8 if bits <= 64 else 16)
                    elif name == 'key_write':
                        length = (index % 5) * 4
                        old_args, new_args = (0x80000001, index, DATA, length), (0x80000001, index, buffer, length)
                    else:
                        old_args = new_args = (index,)
                    expected = machine.call(symbol, *old_args)
                    actual = getattr(core, 'cnc_sec_' + name)(C.byref(io), *new_args)
                    assert actual == expected, (name, status, bits, actual, expected)
                    assert a.writes == b.writes, (name, status, bits, a.writes, b.writes)
                    if compare_bytes and actual == 0:
                        assert bytes(machine.uc.mem_read(DATA, compare_bytes)) == bytes(buffer)[:compare_bytes]
                    counts['mailbox'] += 1

        for name, symbol in (('reset', 'SEC_Reset'), ('term', 'SEC_term')):
            for _ in range(16):
                a, b = models()
                reset = rng.getrandbits(32)
                a.values['clock', 0x200] = b.values['clock', 0x200] = reset
                machine, io = original.machine(a), interface(b)
                machine.call(symbol)
                getattr(core, 'cnc_sec_' + name)(C.byref(io))
                assert a.writes == b.writes
                counts['reset'] += 1

        for _ in range(1000):
            channel = rng.choice((0, 1, 2, 3, 0xffffffff))
            mode = rng.getrandbits(32)
            length = rng.choice((8, 16))
            set_iv = rng.choice((False, True))
            vector = rng.randbytes(16)
            data = C.create_string_buffer(vector)
            a, b = models()
            machine, io = original.machine(a), interface(b)
            machine.uc.mem_write(DATA, vector)
            expected = machine.call('SetCryptoMode', channel, mode, DATA, length, int(set_iv))
            actual = core.cnc_sec_set_crypto_mode(C.byref(io), channel, mode, data, length, set_iv)
            assert actual == expected, (channel, hex(mode), length, set_iv, actual, expected)
            assert a.writes == b.writes, (channel, hex(mode), length, set_iv, a.writes, b.writes)
            counts['mode'] += 1

        for name, symbol in (('set_host_key', 'SetHostKey'), ('set_content_key', 'SetContentKey')):
            for protection in (0, 1, 0xffffffff):
                for channel in (0, 1, 2):
                    for mode in (0, 0x10000, 0x80000100, 0x80010100):
                        for failure in range(6):
                            a, b = models()
                            a.values['mailbox', 8] = b.values['mailbox', 8] = protection
                            for model in (a, b):
                                model.firmware_statuses = [0] * failure + ([1] if failure < 5 else [])
                            machine, io = original.machine(a), interface(b)
                            key = rng.randbytes(16)
                            session = rng.randbytes(32)
                            keybuf, sessionbuf = C.create_string_buffer(key), C.create_string_buffer(session)
                            machine.uc.mem_write(DATA, key)
                            machine.uc.mem_write(DATA + 32, session)
                            if name == 'set_host_key':
                                old_args, new_args = (channel, mode, DATA, 16), (channel, mode, keybuf, 16)
                            else:
                                old_args = (channel, mode, DATA + 32, DATA, 16, 0)
                                new_args = (channel, mode, sessionbuf, keybuf, 16)
                            expected = machine.call(symbol, *old_args)
                            actual = getattr(core, 'cnc_sec_' + name)(C.byref(io), *new_args)
                            assert actual == expected, (name, protection, channel, hex(mode), failure, actual, expected)
                            assert a.writes == b.writes, (name, protection, channel, hex(mode), failure, a.writes, b.writes)
                            counts['keys'] += 1

        for channel in range(3):
            for mode in (0, 0x10000, 0x80000100, 0x80010100):
                for _ in range(16):
                    a, b = models()
                    for offset in (0x10, 0x14, 0x18, 0x1c):
                        word = rng.getrandbits(32)
                        a.values['crypto', channel * 256 + offset] = b.values['crypto', channel * 256 + offset] = word
                    machine, io = original.machine(a), interface(b)
                    buffer = C.create_string_buffer(16)
                    length = C.c_uint(16)
                    machine.put32(DATA + 32, 16)
                    expected = machine.call('GetCryptoIV', channel, mode, DATA, DATA + 32)
                    actual = core.cnc_sec_get_crypto_iv(C.byref(io), channel, mode, buffer, C.byref(length))
                    assert actual == expected
                    assert length.value == machine.get32(DATA + 32)
                    assert buffer.raw[:length.value] == bytes(machine.uc.mem_read(DATA, length.value))
                    assert a.writes == b.writes
                    counts['iv'] += 1

        for _ in range(16):
            a, b = models()
            machine, io = original.machine(a), interface(b)
            buffer = C.create_string_buffer(20)
            expected = machine.call('GetChipRevision', DATA, 20)
            actual = core.cnc_sec_chip_revision(C.byref(io), buffer, 20)
            assert actual == expected
            assert buffer.value == bytes(machine.uc.mem_read(DATA, 20)).split(b'\0')[0]
            assert a.writes == b.writes
            machine = original.machine()
            assert machine.call('GetSoftwareVersion', DATA, 20) == core.cnc_sec_software_version(buffer, 20) == 0
            assert buffer.value == bytes(machine.uc.mem_read(DATA, 20)).split(b'\0')[0]
            counts['versions'] += 2

        for busy, reply in ((0x7fffffff, 0), (0, 0x7fffffff)):
            a, b = models(busy=busy, reply=reply)
            machine, io = original.machine(a), interface(b)
            output = C.c_uint32()
            assert machine.call('PV_read', 1, DATA) == -1
            assert core.cnc_sec_pv_read(C.byref(io), 1, C.byref(output)) == -1
            assert a.writes == b.writes
            counts['timeouts'] += 1
    report = {'scope': 'original ARM machine code versus portable source; synthetic MMIO only',
              'original_sha256': original.sha256, 'cases': counts,
              'sources_sha256': source_evidence(),
              'hardware_tested': False, 'application_startup_confirmed': False}
    reports = ROOT / 'runtime/reports'
    reports.mkdir(parents=True, exist_ok=True)
    (reports / 'security-core-comparison.json').write_text(json.dumps(report, indent=2) + '\n')
    print('PASS:', json.dumps(report))


if __name__ == '__main__':
    run()

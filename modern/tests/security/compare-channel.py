#!/usr/bin/env python3
"""Check channel register transactions and wrap arithmetic against GPL ARM code.

All memory/register values are synthetic. No chip, firmware, cipher or GUI is
emulated, and passing this test does not establish hardware functionality.
"""
import ctypes as C
import json
from pathlib import Path
import random
import struct
import subprocess
import tempfile

from oracle import OriginalModule, SyntheticMMIO, DATA, ROOT, source_evidence
from importlib.util import spec_from_file_location, module_from_spec

spec = spec_from_file_location('compare_core', Path(__file__).with_name('compare-core.py'))
comparison = module_from_spec(spec)
spec.loader.exec_module(comparison)
IO, interface = comparison.IO, comparison.interface


class Ring(C.Structure):
    _fields_ = [(name, C.c_uint32) for name in ('base', 'size', 'write', 'read')]


class Channel(C.Structure):
    _fields_ = [('input', Ring), ('output', Ring), ('stream', C.c_uint32)]


def setup(machine, channel, ident):
    address = machine.original.symbols['channel_info'] + ident * 120
    # Original structure: only the known plain metadata, no kernel structures.
    values = {4: 0x0ec00000, 8: DATA + 0x10000, 12: 0x100000,
              16: channel.input.base, 24: channel.input.size,
              28: channel.output.base, 36: channel.output.size,
              40: channel.stream, 44: channel.input.write,
              48: channel.input.read, 52: channel.output.write,
              56: channel.output.read}
    for offset, value in values.items():
        machine.put32(address + offset, value)
    return address


def run():
    original = OriginalModule()
    rng = random.Random(0xc1800)
    counts = dict(registers=0, rings=0, dma_wrap=0, validation=0, intentional_irq_fixes=0)
    with tempfile.TemporaryDirectory() as temporary:
        library = Path(temporary) / 'channel.so'
        directory = ROOT / 'modern/overlay/drivers/celestial/security'
        subprocess.run(['cc', '-shared', '-fPIC', '-O2', '-Wall', '-Wextra', '-Werror',
                        '-DCNC_SEC_STANDALONE', str(directory / 'cnc1800l-sec-channel.c'),
                        '-o', str(library)], check=True)
        core = C.CDLL(str(library))
        for name, extra in {
            'init': [C.POINTER(Channel)], 'start': [], 'stop': [],
            'done': [C.POINTER(C.c_uint32)],
            'input_free': [C.POINTER(Channel), C.POINTER(C.c_uint32)],
            'output_size': [C.POINTER(Channel), C.POINTER(C.c_uint32)],
            'input_write': [C.POINTER(Channel), C.c_uint32],
            'output_read': [C.POINTER(Channel), C.c_uint32],
            'notify': [C.c_bool, C.c_uint, C.c_bool],
            'threshold': [C.c_bool, C.c_uint32],
        }.items():
            function = getattr(core, 'cnc_sec_channel_' + name)
            function.argtypes = [C.POINTER(IO), C.c_uint] + extra
            function.restype = C.c_int
        core.cnc_sec_ring_advance.argtypes = [C.POINTER(Ring), C.c_uint32, C.c_uint32, C.POINTER(C.c_uint32)]
        core.cnc_sec_ring_used.argtypes = [C.POINTER(Ring), C.POINTER(C.c_uint32)]
        core.cnc_sec_channel_irq.argtypes = [C.POINTER(IO), C.POINTER(C.c_uint32)]
        core.cnc_sec_channel_irq.restype = C.c_uint32

        for ident in range(3):
            for stream in (0, 1):
                for _ in range(32):
                    a, b = SyntheticMMIO(), SyntheticMMIO()
                    for offset in (0, 4, 8, 12, ident * 0x100 + 0x28):
                        a.values['crypto', offset] = b.values['crypto', offset] = rng.getrandbits(32)
                    channel = Channel(Ring(0x0ec00000, 0x80000, 0x0ec00000, 0x0ec00000),
                                      Ring(0x0ec80000, 0x80000, 0x0ec80000, 0x0ec80000), stream)
                    machine, io = original.machine(a), interface(b)
                    setup(machine, channel, ident)
                    for name, symbol, old_extra, new_extra in (
                        ('init', 'CHL_Init', (), (C.byref(channel),)),
                        ('start', 'CHL_Start', (), ()), ('stop', 'CHL_Stop', (), ()),
                    ):
                        a.writes.clear(); b.writes.clear()
                        assert machine.call(symbol, ident, *old_extra) == getattr(core, 'cnc_sec_channel_' + name)(C.byref(io), ident, *new_extra)
                        assert a.writes == b.writes, (name, ident, stream, a.writes, b.writes)
                        counts['registers'] += 1
                    a.writes.clear(); b.writes.clear()
                    done = C.c_uint32()
                    assert machine.call('GetCryptoDone', ident, DATA) == core.cnc_sec_channel_done(C.byref(io), ident, C.byref(done))
                    assert machine.uc.mem_read(DATA, 1)[0] == done.value
                    assert a.writes == b.writes
                    counts['registers'] += 1
                    for event, word in enumerate(('In', 'Out', 'End')):
                        for enabled, operation in ((True, 'Enable'), (False, 'Disable')):
                            # Original disable-END confuses IDs 0/1. Check the
                            # deliberate correction separately, not as parity.
                            if event == 2 and not enabled and ident < 2:
                                continue
                            a.writes.clear(); b.writes.clear()
                            expected = machine.call('CHL_%s_%s_Interrupt' % (operation, word), ident)
                            assert expected == core.cnc_sec_channel_notify(C.byref(io), ident, stream, event, enabled)
                            assert a.writes == b.writes, (ident, stream, event, enabled)
                            counts['registers'] += 1
                    for word in ('In', 'Out'):
                        threshold = rng.randrange(0x80001)
                        a.writes.clear(); b.writes.clear()
                        assert machine.call('CHL_Set_%s_Threshold' % word, ident, threshold) == core.cnc_sec_channel_threshold(C.byref(io), ident, stream, threshold)
                        assert a.writes == b.writes
                        counts['registers'] += 1

        for _ in range(512):
            ident = rng.randrange(3)
            # Construct valid occupancy including exact empty/full and wrap.
            size, base = 0x80000, 0x0ec00000
            read_offset = rng.randrange(size)
            used = rng.choice((0, size, rng.randrange(size + 1)))
            read = (base + read_offset) | (rng.randrange(2) << 31)
            unwrapped = read_offset + used
            write = (base + unwrapped % size) | ((read & 0x80000000) ^ (0x80000000 if unwrapped >= size else 0))
            ring = Ring(base, size, write, read)
            channel = Channel(ring, ring, 1)
            a, b = SyntheticMMIO(), SyntheticMMIO()
            a.values['crypto', ident * 0x100 + 0x70] = b.values['crypto', ident * 0x100 + 0x70] = read
            a.values['crypto', ident * 0x100 + 0x7c] = b.values['crypto', ident * 0x100 + 0x7c] = write
            machine, io = original.machine(a), interface(b)
            setup(machine, channel, ident)
            count = C.c_uint32()
            assert core.cnc_sec_channel_input_free(C.byref(io), ident, C.byref(channel), C.byref(count)) == 0
            assert count.value == machine.call('CHL_Check_InBuffer_FreeSize', ident) == size - used
            assert core.cnc_sec_channel_output_size(C.byref(io), ident, C.byref(channel), C.byref(count)) == 0
            assert count.value == machine.call('CHL_Check_OutBuffer_DataSize', ident) == used
            counts['rings'] += 2

            # Real original usercopy functions with synthetic DMA RAM: compare
            # resulting hardware pointers with the new ring arithmetic.
            for writing, symbol, pointer_offset in ((True, 'Stream_CHL_Write_Data', 44),
                                                   (False, 'Stream_CHL_Read_Data', 56)):
                a = SyntheticMMIO()
                a.values['crypto', ident * 0x100 + 0x70] = read
                a.values['crypto', ident * 0x100 + 0x7c] = write
                machine = original.machine(a)
                metadata = setup(machine, channel, ident)
                request = rng.randrange(0x1000)
                machine.uc.mem_write(DATA, rng.randbytes(request))
                expected = machine.call(symbol, ident, DATA, request)
                amount = min(request, size - used if writing else used)
                assert expected == amount, (writing, expected, amount)
                next_pointer = C.c_uint32()
                assert core.cnc_sec_ring_advance(C.byref(ring), write if writing else read,
                                                amount, C.byref(next_pointer)) == 0
                assert next_pointer.value == machine.get32(metadata + pointer_offset)
                counts['dma_wrap'] += 1

        for ident in range(3):
            mmio = SyntheticMMIO()
            io = interface(mmio)
            for event in range(3):
                assert core.cnc_sec_channel_notify(C.byref(io), ident, True, event, True) == 0
                mask = mmio.values['crypto', 4]
                assert core.cnc_sec_channel_notify(C.byref(io), ident, True, event, False) == 0
                assert mmio.values['crypto', 4] == 0 and mask
                counts['intentional_irq_fixes'] += 1
        for status in (0, 1, 0x777, 0xffffffff):
            a, b = SyntheticMMIO(), SyntheticMMIO()
            for offset, value in ((0, status), (4, 0xabcdef12), (8, 0xffffffff)):
                a.values['crypto', offset] = b.values['crypto', offset] = value
            machine, io = original.machine(a), interface(b)
            events = (C.c_uint32 * 3)()
            machine.call('CheckInterrupt')
            assert core.cnc_sec_channel_irq(C.byref(io), events) == status
            assert a.writes == b.writes
            assert list(events) == ([5 if status & 1 else 0] + [(status >> (i * 4)) & 7 for i in (1, 2)])
            counts['intentional_irq_fixes'] += 1
        for bad in (0, base - 1, base + size, 0xffffffff):
            ring = Ring(base, size, bad, base)
            amount = C.c_uint32()
            assert core.cnc_sec_ring_used(C.byref(ring), C.byref(amount)) == -3
            assert core.cnc_sec_ring_advance(C.byref(ring), bad, 4, C.byref(amount)) == -3
            counts['validation'] += 2

    report = {'original_module_sha256': original.sha256, 'checks': counts,
              'sources_sha256': source_evidence(),
              'hardware_tested': False, 'main_application_started': False}
    destination = ROOT / 'runtime/reports/security-channel-comparison.json'
    destination.write_text(json.dumps(report, indent=2) + '\n')
    print('PASS: source channel protocol / original ARM1176 code:', counts)


if __name__ == '__main__':
    run()

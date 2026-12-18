#!/usr/bin/env python3
"""Compare the actual GPL banked-access helpers with the source port.

Both are compiled independently and run on synthetic byte/register callbacks.
This is not an electrical PCMCIA/CI, generic Card Services or application test.
"""
import ctypes as C
import hashlib
import json
import os
from pathlib import Path
import random
import subprocess
import tempfile
import traceback

ROOT = Path('/work')
READ = C.CFUNCTYPE(C.c_uint8, C.c_void_p, C.c_uint32)
WRITE8 = C.CFUNCTYPE(None, C.c_void_p, C.c_uint32, C.c_uint8)
WRITE32 = C.CFUNCTYPE(None, C.c_void_p, C.c_uint32, C.c_uint32)


class IO(C.Structure):
    _fields_ = [('context', C.c_void_p), ('read8', READ), ('write8', WRITE8), ('write32', WRITE32)]


class Registers:
    def __init__(self):
        self.values, self.trace = {}, []

    def read8(self, context, offset):
        mode = self.values.get(0x104, 0) // 2
        bank = self.values.get(0x118 + mode * 4, 0)
        value = ((bank * 157 + offset) ^ mode) & 255
        self.trace.append(('read8', offset, value))
        return value

    def write8(self, context, offset, value):
        self.trace.append(('write8', offset, value))

    def write32(self, context, offset, value):
        self.values[offset] = value
        self.trace.append(('write32', offset, value))

    def interface(self):
        def guard(function):
            def callback(*args):
                try:
                    return function(*args)
                except BaseException:
                    traceback.print_exc()
                    os._exit(1)
            return callback
        return IO(None, READ(guard(self.read8)), WRITE8(guard(self.write8)), WRITE32(guard(self.write32)))


def run():
    relative = 'drivers/pcmcia/cnc18xx_socket.c'
    original = ROOT / 'modern/vendor-original' / relative
    expected = next(e['sha256'] for e in json.loads(
        (ROOT / 'modern/vendor-source-manifest.json').read_text())['files'] if e['path'] == relative)
    assert hashlib.sha256(original.read_bytes()).hexdigest() == expected
    text = original.read_text()
    # Verbatim actual vendor helper bodies, not another protocol reimplementation.
    helpers = text[text.index('static unsigned int timing_mrd'):text.index('static int cnc18xx_pcmcia_hw_init')]
    header = (ROOT / 'modern/vendor-original/drivers/pcmcia/cnc18xx_socket.h').read_text()
    definitions = '\n'.join(line for line in header.splitlines() if line.startswith('#define ') and '(VA_PCMCIA_BASE' in line)
    shim = '''#include <stdint.h>
#include "cnc1800l-pcmcia-core.h"
static struct cnc_pcmcia_io *active;
#define VA_PCMCIA_BASE ((uintptr_t)0x10000000)
#define iowrite32(value,address) active->write32(active->context,(uintptr_t)(address)-VA_PCMCIA_BASE,value)
#define iowrite8(value,address) active->write8(active->context,(uintptr_t)(address)-VA_PCMCIA_BASE,value)
#define ioread8(address) active->read8(active->context,(uintptr_t)(address)-VA_PCMCIA_BASE)
'''
    wrapper = '''
int original_transfer(struct cnc_pcmcia_io *io, unsigned int space, int writing,
 unsigned int address, unsigned int stride, unsigned char *buffer,
 unsigned int bytes, unsigned int timing)
{
 active=io; timing_mrd=timing_mwr=timing_io=timing;
 if(space==0) { if(writing) cnc18xx_pcmcia_hw_set_cis_wmode(); else cnc18xx_pcmcia_hw_set_cis_rmode(); }
 else if(space==1) { if(writing) cnc18xx_pcmcia_hw_set_comm_wmode(); else cnc18xx_pcmcia_hw_set_comm_rmode(); }
 else cnc18xx_pcmcia_hw_set_io_mode();
 for(unsigned int i=0;i<bytes;i++,address+=stride) {
  if(writing) {
   if(space==0) cnc18xx_pcmcia_hw_write_cis(buffer[i],address);
   else if(space==1) cnc18xx_pcmcia_hw_write_comm(buffer[i],address);
   else cnc18xx_pcmcia_hw_write_io(buffer[i],address);
  } else {
   if(space==0) buffer[i]=cnc18xx_pcmcia_hw_read_cis(address);
   else if(space==1) buffer[i]=cnc18xx_pcmcia_hw_read_comm(address);
   else buffer[i]=cnc18xx_pcmcia_hw_read_io(address);
  }
 }
 return 0;
}
int port_transfer(struct cnc_pcmcia_io *io, unsigned int space, int writing,
 unsigned int address, unsigned int stride, unsigned char *buffer,
 unsigned int bytes, unsigned int timing)
{
 return cnc_pcmcia_transfer(io,space,writing,address,stride,buffer,bytes,timing);
}
'''
    rng = random.Random(0xc1800c1)
    counts = dict(byte_addresses=0, bank_crossing=0, invalid_ranges=0)
    with tempfile.TemporaryDirectory() as temporary:
        temporary = Path(temporary)
        source, library = temporary / 'comparison.c', temporary / 'comparison.so'
        source.write_text(shim + definitions + '\n' + helpers + wrapper)
        subprocess.run(['cc', '-shared', '-fPIC', '-O2', '-Wall', '-Wextra', '-Werror',
                        '-DCNC_PCMCIA_STANDALONE', '-I' + str(ROOT / 'modern/overlay/drivers/celestial/peripheral'),
                        str(source), '-o', str(library)], check=True)
        compiled = C.CDLL(str(library))
        for name in ('original_transfer', 'port_transfer'):
            function = getattr(compiled, name)
            function.argtypes = [C.POINTER(IO), C.c_uint, C.c_int, C.c_uint, C.c_uint,
                                 C.c_void_p, C.c_uint, C.c_uint]
            function.restype = C.c_int

        def compare(space, writing, address, stride, length):
            a, b = Registers(), Registers()
            io_a, io_b = a.interface(), b.interface()
            payload = bytes(rng.randrange(256) for _ in range(length))
            left, right = C.create_string_buffer(payload, max(length, 1)), C.create_string_buffer(payload, max(length, 1))
            timing = rng.getrandbits(16)
            assert compiled.original_transfer(C.byref(io_a), space, writing, address, stride, left, length, timing) == 0
            assert compiled.port_transfer(C.byref(io_b), space, writing, address, stride, right, length, timing) == 0
            assert a.trace == b.trace, (space, writing, address, stride, length)
            assert left.raw == right.raw

        for space in range(3):
            for writing in (False, True):
                for address in range(0x4000):
                    compare(space, writing, address, 0, 1)
                    counts['byte_addresses'] += 1
                for address in (0, 0xff, 0x100, 0x1fff, 0x3ffe, 0x3fff):
                    for stride in (0, 1, 2):
                        for length in (0, 1, 2, 255, 256, 257, 1024):
                            if length > 1 and stride and (length - 1) * stride > 0x3fff - address:
                                continue
                            compare(space, writing, address, stride, length)
                            counts['bank_crossing'] += 1
        for address, stride, length in ((0x4000, 1, 1), (0xffffffff, 0, 1),
                                       (0x3fff, 1, 2), (0x3ffe, 2, 2), (0, 1, 0xffffffff), (0, 3, 2)):
            registers = Registers()
            io = registers.interface()
            assert compiled.port_transfer(C.byref(io), 0, False, address, stride, None, length, 0xe1) == -22
            assert not registers.trace
            counts['invalid_ranges'] += 1
    paths = [ROOT / 'modern/overlay/drivers/celestial/peripheral/cnc1800l-pcmcia-core.h',
             ROOT / 'modern/overlay/drivers/celestial/peripheral/cnc1800l-pcmcia.c', Path(__file__)]
    report = {'checks': counts, 'vendor_source_sha256': expected,
              'sources_sha256': {str(p.relative_to(ROOT)): hashlib.sha256(p.read_bytes()).hexdigest() for p in paths},
              'scope': 'actual GPL helper/source protocol comparison; synthetic registers only',
              'hardware_tested': False, 'generic_card_services_tested': False}
    reports = ROOT / 'runtime/reports'
    reports.mkdir(parents=True, exist_ok=True)
    (reports / 'pcmcia-protocol-comparison.json').write_text(json.dumps(report, indent=2) + '\n')
    print('PASS: PCMCIA source protocol versus actual vendor helpers:', counts)


if __name__ == '__main__':
    run()

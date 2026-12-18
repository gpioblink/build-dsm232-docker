#!/usr/bin/env python3
"""Execute the SDK's actual GPL ARM module against synthetic MMIO responses.

This is a differential-test oracle for a source replacement, not a board
emulator or an application startup test. It never executes a host kernel
module and never reads/writes real keys, flash, OTP or board registers.
"""
from pathlib import Path
import hashlib
import io
import struct
import subprocess
import tempfile

from elftools.elf.elffile import ELFFile
from unicorn import Uc, UC_ARCH_ARM, UC_MODE_ARM, UC_HOOK_CODE, UC_HOOK_MEM_READ, UC_HOOK_MEM_WRITE
from unicorn.arm_const import (UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2,
    UC_ARM_REG_R3, UC_ARM_REG_SP, UC_ARM_REG_LR, UC_ARM_REG_PC, UC_ARM_REG_CPSR)

ROOT = Path('/work')
MODULE = ROOT / 'runtime/vendor-rootfs/cavium/cncsec.ko'
EXPECTED_MODULE_SHA256 = '9ca34f0f17c71f95a060bcfb4acf9da6ef226646e373c314628912be10e8270c'
MMIO = {'crypto': (0xf8240000, 0x1000), 'clock': (0xfd300000, 0x1000),
        'xport': (0xfc500000, 0x1000), 'mailbox': (0xfffff800, 0x20)}
STACK = 0x10000000
DATA = 0x20000000
RETURN = 0x0040f000
REGISTERS = (UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3)


def source_evidence():
    """Bind test reports to the actual port and harness, not just a date."""
    paths = list((ROOT / 'modern/overlay/drivers/celestial/security').glob('*'))
    paths.append(ROOT / 'modern/overlay/include/linux/cnc1800l-security.h')
    paths += list((ROOT / 'modern/tests/security').glob('*'))
    return {str(p.relative_to(ROOT)): hashlib.sha256(p.read_bytes()).hexdigest()
            for p in sorted(paths) if p.is_file()}


class SyntheticMMIO:
    """Small register responder; it intentionally does not emulate AES/OTP."""
    def __init__(self, *, firmware_status=0, busy_reads=0, reply_reads=0, firmware_statuses=None):
        self.values = {}
        self.writes = []
        self.firmware_status = firmware_status
        self.firmware_statuses = list(firmware_statuses or [])
        self.busy_reads = busy_reads
        self.reply_reads = reply_reads
        self.pending = False
        self.commands = []

    def read(self, region, offset):
        if region == 'mailbox':
            if offset == 0 and self.busy_reads:
                self.busy_reads -= 1
                return 0x80000000
            if offset == 28 and self.pending:
                if self.reply_reads:
                    self.reply_reads -= 1
                    return 0
                self.values[('mailbox', 0)] = 0
                return 0x80000000 | self.firmware_status
        return self.values.get((region, offset), 0)

    def write(self, region, offset, value):
        value &= 0xffffffff
        self.values[region, offset] = value
        self.writes.append((region, offset, value))
        if region == 'mailbox':
            if offset == 28 and value == 0:
                self.pending = False
            if offset == 0 and value & 0x80000000:
                self.pending = True
                self.commands.append(value)
                if self.firmware_statuses:
                    self.firmware_status = self.firmware_statuses.pop(0)


class OriginalModule:
    def __init__(self):
        data = MODULE.read_bytes()
        self.sha256 = hashlib.sha256(data).hexdigest()
        assert self.sha256 == EXPECTED_MODULE_SHA256, 'Different SDK module; review its ABI before using this oracle'
        original = ELFFile(io.BytesIO(data))
        symbols = original.get_section_by_name('.symtab')
        undefined = [s.name for s in symbols.iter_symbols()
                     if s.name and s['st_shndx'] == 'SHN_UNDEF']
        self.externals = {name: 0x00400000 + 16 * i for i, name in enumerate(undefined)}
        with tempfile.TemporaryDirectory() as temporary:
            temporary = Path(temporary)
            script = temporary / 'module.ld'
            script.write_text('''SECTIONS {
 . = 0x00100000;
 .text : { *(.text) *(.init.text) *(.exit.text) *(.fixup) }
 . = ALIGN(0x1000);
 .rodata : { *(.rodata*) *(.modinfo) *(__ex_table) }
 . = ALIGN(0x1000);
 .data : { *(.data*) *(.gnu.linkonce.this_module) }
 . = ALIGN(0x1000);
 .bss : { *(.bss) *(COMMON) }
 /DISCARD/ : { *(.note*) *(.comment) *(.ARM.attributes) }
}
''')
            linked = temporary / 'module.elf'
            command = ['arm-linux-gnueabi-ld', '-T', str(script), '-o', str(linked)]
            for name, address in self.externals.items():
                command += ['--defsym', '%s=%#x' % (name, address)]
            command.append(str(MODULE))
            subprocess.run(command, check=True, capture_output=True)
            self.linked = linked.read_bytes()
        image = ELFFile(io.BytesIO(self.linked))
        self.symbols = {s.name: int(s['st_value']) for s in
                        image.get_section_by_name('.symtab').iter_symbols() if s.name}
        self.segments = [(int(s['p_vaddr']), int(s['p_memsz']), s.data()) for s in
                         image.iter_segments() if s['p_type'] == 'PT_LOAD']

    def machine(self, mmio=None):
        return Machine(self, mmio or SyntheticMMIO())


class Machine:
    def __init__(self, original, mmio):
        self.original = original
        self.mmio = mmio
        self.uc = Uc(UC_ARCH_ARM, UC_MODE_ARM)
        from unicorn import arm_const
        self.uc.ctl_set_cpu_model(arm_const.UC_CPU_ARM_1176)
        self.uc.mem_map(0x00100000, 0x20000)
        for address, size, data in original.segments:
            assert 0x00100000 <= address and address + size <= 0x00120000
            self.uc.mem_write(address, data)
        self.uc.mem_map(0x00400000, 0x10000)
        self.uc.mem_map(STACK, 0x10000)
        self.uc.mem_map(DATA, 0x200000)
        self.uc.mem_write(RETURN, struct.pack('<I', 0xe12fff1e))  # bx lr
        for region, (base, size) in MMIO.items():
            self.uc.mem_map(base & ~0xfff, 0x1000)
            self.uc.hook_add(UC_HOOK_MEM_READ, self._read, region, begin=base, end=base + size - 1)
            self.uc.hook_add(UC_HOOK_MEM_WRITE, self._write, region, begin=base, end=base + size - 1)
        self.stubs = {address: name for name, address in original.externals.items()}
        self.uc.hook_add(UC_HOOK_CODE, self._external, begin=0x00400000, end=0x0040efff)
        for name, region in (('crypto_base', 'crypto'), ('sec_mb_base', 'mailbox'),
                              ('xport_base', 'xport')):
            self.put32(original.symbols[name], MMIO[region][0])
        # Legacy thread_info address_limit, used by old inline usercopy checks.
        self.put32(STACK + 0xe008, 0xffffffff)
        self.delays = 0

    def put32(self, address, value):
        self.uc.mem_write(address, struct.pack('<I', value & 0xffffffff))

    def get32(self, address):
        return struct.unpack('<I', self.uc.mem_read(address, 4))[0]

    def _read(self, uc, access, address, size, value, region):
        assert size == 4, (region, size)
        self.put32(address, self.mmio.read(region, address - MMIO[region][0]))

    def _write(self, uc, access, address, size, value, region):
        assert size == 4, (region, size)
        self.mmio.write(region, address - MMIO[region][0], value)

    def _external(self, uc, address, size, data):
        name = self.stubs[address]
        a, b, c = (uc.reg_read(r) for r in REGISTERS[:3])
        result = 0
        if name in ('memcpy', '__copy_from_user', '__copy_to_user'):
            uc.mem_write(a, bytes(uc.mem_read(b, c)))
            result = a if name == 'memcpy' else 0
        elif name == '__memzero':
            uc.mem_write(a, bytes(b))
        elif name in ('__const_udelay', 'msleep'):
            self.delays += 1
        elif name == '__aeabi_idiv':
            result = int(struct.unpack('<i', struct.pack('<I', a))[0] /
                         struct.unpack('<i', struct.pack('<I', b))[0])
        elif name in ('printk', 'preempt_schedule', 'down', 'up'):
            pass
        elif name == 'sprintf':
            fmt = bytearray()
            while uc.mem_read(b + len(fmt), 1)[0]:
                fmt += uc.mem_read(b + len(fmt), 1)
            values = [c, uc.reg_read(UC_ARM_REG_R3)]
            sp = uc.reg_read(UC_ARM_REG_SP)
            values += [self.get32(sp), self.get32(sp + 4)]
            if fmt == b'CNC%04X%X':
                output = ('CNC%04X%X' % tuple(values[:2])).encode()
            elif fmt == b'%x.%x.%x.%x':
                output = ('%x.%x.%x.%x' % tuple(values)).encode()
            else:
                raise AssertionError('Unexpected sprintf format: ' + repr(fmt))
            uc.mem_write(a, output + b'\0')
            result = len(output)
        else:
            raise AssertionError('Unimplemented external in oracle: ' + name)
        uc.reg_write(UC_ARM_REG_R0, result & 0xffffffff)
        uc.reg_write(UC_ARM_REG_PC, uc.reg_read(UC_ARM_REG_LR))

    def call(self, name, *args, limit=10000000):
        sp = STACK + 0xf000
        self.uc.reg_write(UC_ARM_REG_CPSR, 0x13)
        self.uc.reg_write(UC_ARM_REG_SP, sp)
        self.uc.reg_write(UC_ARM_REG_LR, RETURN)
        for reg, value in zip(REGISTERS, args):
            self.uc.reg_write(reg, value & 0xffffffff)
        for i, value in enumerate(args[4:]):
            self.put32(sp + 4 * i, value)
        self.uc.emu_start(self.original.symbols[name], RETURN, count=limit)
        assert self.uc.reg_read(UC_ARM_REG_PC) == RETURN, 'Oracle instruction budget exceeded: ' + name
        result = self.uc.reg_read(UC_ARM_REG_R0)
        return result if result < 0x80000000 else result - 0x100000000


if __name__ == '__main__':
    original = OriginalModule()
    machine = original.machine()
    assert machine.call('SEC_term') == 0
    assert machine.mmio.writes == [('crypto', 8, 0xffffffff), ('crypto', 4, 0), ('crypto', 32, 0)]
    for function, command in (('PV_read', 0x80000012), ('OTP_read', 0x80000014)):
        mmio = SyntheticMMIO(busy_reads=2, reply_reads=2)
        mmio.values['mailbox', 8] = 0x12345678
        machine = original.machine(mmio)
        assert machine.call(function, 5, DATA) == 0
        assert machine.get32(DATA) == 0x12345678
        assert command in mmio.commands
    print('PASS: original ARM1176 module ELF relocations, mailbox commands and return values')
    print('Oracle SHA-256:', original.sha256)

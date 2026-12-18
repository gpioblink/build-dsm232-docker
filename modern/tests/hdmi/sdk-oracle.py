"""Actual ARM1176 SDK ELF execution; no firmware, devices or startup pass."""
from pathlib import Path
import hashlib
import io
import struct

from elftools.elf.elffile import ELFFile
from unicorn import Uc, UC_ARCH_ARM, UC_MODE_ARM, UC_HOOK_CODE, UC_HOOK_MEM_READ
from unicorn import arm_const as A

EXPECTED = 'bb5ee4d393ddd79c9b933eec34ff39693241a1a750b3c8c3bdebd158ce1cc47d'
BASE, STACK, DATA, STUB, RETURN, VIC = 0x100000, 0x10000000, 0x20000000, 0x40000000, 0x4000f000, 0x30000000
REGS = (A.UC_ARM_REG_R0, A.UC_ARM_REG_R1, A.UC_ARM_REG_R2, A.UC_ARM_REG_R3)


class SDK:
    def __init__(self, path):
        self.data = Path(path).read_bytes()
        assert hashlib.sha256(self.data).hexdigest() == EXPECTED, 'Review a changed SDK library before using its oracle'
        self.elf = ELFFile(io.BytesIO(self.data))
        self.symtab = self.elf.get_section_by_name('.dynsym')
        self.symbols = {s.name: s for s in self.symtab.iter_symbols() if s.name}

    def machine(self, replacement=None):
        return Machine(self, replacement)


class Machine:
    def __init__(self, sdk, replacement):
        self.sdk = sdk
        self.uc = Uc(UC_ARCH_ARM, UC_MODE_ARM)
        self.uc.ctl_set_cpu_model(A.UC_CPU_ARM_1176)
        segments = [s for s in sdk.elf.iter_segments() if s['p_type'] == 'PT_LOAD']
        end = max(s['p_vaddr'] + s['p_memsz'] for s in segments)
        self.uc.mem_map(BASE, (end + 4095) & ~4095)
        for segment in segments:
            self.uc.mem_write(BASE + segment['p_vaddr'], segment.data())
        for address in (STACK, DATA, STUB, VIC): self.uc.mem_map(address, 0x10000)
        self.calls, self.frames, self.vic_reads = [], [], []
        overrides = {'HDMISetVideo', 'HDMI_PowerDown', 'ioctl', 'siiTXSendInfoFrame'}
        names = sorted(name for name, s in sdk.symbols.items() if s['st_shndx'] == 'SHN_UNDEF' or name in overrides)
        self.stubs = {STUB + 16 * i: name for i, name in enumerate(names)}
        addresses = {name: address for address, name in self.stubs.items()}
        self.vic_base = VIC if replacement is not None else BASE + sdk.symbols['VICTables']['st_value']
        if replacement is not None: self.uc.mem_write(VIC, replacement)
        def resolve(symbol):
            name = symbol.name
            if name == 'VICTables' and replacement is not None: return VIC
            if name in addresses: return addresses[name]
            if not name and not symbol['st_value']: return 0
            return BASE + symbol['st_value']
        for section in sdk.elf.iter_sections():
            if section['sh_type'] != 'SHT_REL': continue
            for reloc in section.iter_relocations():
                location = BASE + reloc['r_offset']
                kind = reloc['r_info_type']
                symbol = sdk.symtab.get_symbol(reloc['r_info_sym'])
                addend = self.get32(location)
                if kind == 23: value = BASE + addend
                elif kind == 2: value = resolve(symbol) + addend
                elif kind in (21, 22): value = resolve(symbol)
                else: raise AssertionError(('unhandled ARM relocation', kind))
                self.put32(location, value)
        self.uc.hook_add(UC_HOOK_CODE, self.external, begin=STUB, end=RETURN - 1)
        self.uc.hook_add(UC_HOOK_MEM_READ, self.read_vic,
                         begin=self.vic_base, end=self.vic_base + 99)

    def put32(self, address, value): self.uc.mem_write(address, struct.pack('<I', value & 0xffffffff))
    def get32(self, address): return struct.unpack('<I', self.uc.mem_read(address, 4))[0]
    def read_vic(self, uc, access, address, size, value, _):
        self.vic_reads.append((address - self.vic_base, size))
    def external(self, uc, address, size, _):
        name = self.stubs[address]
        args = [uc.reg_read(r) for r in REGS]
        self.calls.append((name, args))
        if name == 'ioctl':
            assert args[1] in (0x40046501, 0x40046520), ('unexpected ioctl', args)
            if args[1] == 0x40046520: self.uc.mem_write(args[2], bytes(8))
        elif name == 'siiTXSendInfoFrame':
            assert args[0] == 0x82
            self.frames.append(bytes(uc.mem_read(args[1], 13)))
        elif name not in ('HDMISetVideo', 'HDMI_PowerDown'):
            raise AssertionError('Unexpected external in SDK mode oracle: ' + name)
        uc.reg_write(A.UC_ARM_REG_R0, 0)
        uc.reg_write(A.UC_ARM_REG_PC, uc.reg_read(A.UC_ARM_REG_LR))
    def call(self, name, *args):
        self.uc.reg_write(A.UC_ARM_REG_CPSR, 0x13)
        self.uc.reg_write(A.UC_ARM_REG_SP, STACK + 0xf000)
        self.uc.reg_write(A.UC_ARM_REG_LR, RETURN)
        for reg, value in zip(REGS, args): self.uc.reg_write(reg, value & 0xffffffff)
        self.uc.emu_start(BASE + self.sdk.symbols[name]['st_value'], RETURN, count=500000)
        assert self.uc.reg_read(A.UC_ARM_REG_PC) == RETURN, name + ' instruction limit'
        return self.uc.reg_read(A.UC_ARM_REG_R0)
    def mode(self, mode, output=0):
        self.uc.mem_write(DATA, struct.pack('<8I', 0x65, 3, 0xffffffff, 0xffffffff, 0, 29, output, 0))
        assert self.call('CSTVOUT_SetMode', DATA, mode) == 0
        return [args[:2] for name, args in self.calls if name == 'HDMISetVideo']
    def avi(self, index):
        state = bytearray(16)
        state[0], state[1], state[3], state[5] = index, 2, 0, 0
        self.uc.mem_write(BASE + self.sdk.symbols['siiTX']['st_value'], bytes(state))
        self.put32(BASE + self.sdk.symbols['PictureAspectRatio']['st_value'], 1)
        self.call('siiTXSetAVIInfoFramePacket')
        assert len(self.frames) == 1 and self.vic_reads == [(index, 1)], self.vic_reads
        return self.frames[0]


def collect(path, replacement):
    sdk = SDK(path)
    modes = []
    for mode in range(29):
        calls = sdk.machine().mode(mode)
        assert len(calls) <= 1
        assert not sdk.machine().mode(mode, 1), 'Secondary TV output must not own HDMI'
        modes.append(calls[0] if calls else None)
    change = []
    for mode in range(29):
        machine = sdk.machine()
        machine.call('ChangeInitVideoMode', mode)
        change.append(list(machine.uc.mem_read(BASE + sdk.symbols['siiTX']['st_value'], 4)))
    symbol = sdk.symbols['VICTables']
    assert symbol['st_size'] == 31
    table_symbol = sdk.symbols['VModeTables']
    assert table_symbol['st_size'] == 98 * 40
    section = sdk.elf.get_section(table_symbol['st_shndx'])
    start = table_symbol['st_value'] - section['sh_addr']
    table = section.data()[start:start + table_symbol['st_size']]
    assert replacement == bytes(table[i * 40] for i in range(43)) + bytes(57), 'VIC data must match actual SDK CEA rows and zero PC codes'
    old, current = [], []
    for index in range(100):
        a = sdk.machine().avi(index)
        b = sdk.machine(replacement).avi(index)
        assert a[:3] + a[4:] == b[:3] + b[4:], index
        if index < 31: assert a == b, index
        assert b[3] == replacement[index]
        old.append(a.hex()); current.append(b.hex())
    return {'library_sha256': EXPECTED, 'mode_calls': modes, 'change_modes': change,
            'mode_cases': 58, 'change_mode_cases': 29, 'avi_cases': 200,
            'original_vic_bytes': symbol['st_size'], 'replacement_vic_bytes': len(replacement),
            'original_out_of_object_vic_reads': 69,
            'scope': 'actual relocated ARM1176 SDK ELF CSTVOUT_SetMode and AVI function; modeled ioctl/replies and captured send-infoframe; data-symbol replacement, no hardware/thread/startup execution',
            'original_avi': old, 'replacement_avi': current}

"""Saved ARM libcsgpio/glibc/pthread; device and event-lifetime fixtures."""
from pathlib import Path
import hashlib
import json
import shutil
import struct
import subprocess
import tempfile


def prepare(root, tests, output):
    sdk = root / 'runtime/vendor-rootfs'
    assert hashlib.sha256((sdk / 'usr/lib/libcsgpio.so').read_bytes()).hexdigest() == '1dd1dad7635d0e5bd368cb3f556dd43830b52827e8af1e70838670d4669fdb2c'
    probe = output / 'sdk-probe'
    subprocess.run(['arm-linux-gnueabi-gcc', '-march=armv6', '-mfloat-abi=soft', '-marm', '-Os',
                    '-ffreestanding', '-fno-builtin', '-fno-stack-protector', '-fno-pie', '-no-pie',
                    '-nostdlib', '-Wl,-e,_start', '-Wl,-E', '-Wl,--build-id=none',
                    '-Wl,--dynamic-linker=/lib/ld-linux.so.3',
                    '-Wl,--unresolved-symbols=ignore-in-shared-libs', str(tests / 'sdk-probe.c'),
                    '-L' + str(sdk / 'usr/lib'), '-L' + str(sdk / 'lib'),
                    '-Wl,-rpath-link=' + str(sdk / 'usr/lib') + ':' + str(sdk / 'lib'),
                    '-Wl,--no-as-needed', '-lcsgpio', '-lcsevt', '-l:libpthread.so.0',
                    '-l:libc.so.6', '-l:libgcc_s.so.1', '-o', str(probe)], check=True)
    with tempfile.TemporaryDirectory() as temporary:
        jail = Path(temporary) / 'root'
        shutil.copytree(sdk, jail, symlinks=True)
        shutil.copy2(shutil.which('qemu-arm-static'), jail / 'qemu-arm-static')
        shutil.copy2(probe, jail / 'sdk-probe')
        result = subprocess.run(['chroot', str(jail), '/qemu-arm-static', '-cpu', 'arm1176',
                                 '-E', 'LD_LIBRARY_PATH=/usr/lib:/lib', '-E', 'LD_BIND_NOW=1',
                                 '/sdk-probe'], capture_output=True, timeout=15)
    (output / 'sdk-probe.bin').write_bytes(result.stdout)
    (output / 'sdk-probe.log').write_bytes(result.stderr)
    assert result.returncode == 0 and not result.stderr and len(result.stdout) == 64 * 100, (
        result.returncode, len(result.stdout), result.stderr)
    irq_rows = []
    for pin in range(64):
        row = struct.unpack_from('<7I7i7I4i', result.stdout, pin * 100)
        words = (pin << 17 | 1, pin << 17 | 0xa55a << 1,
                 pin << 17 | 3, pin << 17 | 0xa55a << 1)
        assert row == (pin, 0x40044703, 0x100, 0x3130, 0x30+(pin&1), 2, 0,
                       0, 0, 0, 0, 0, -1, 0, 0x40044704, *words, 2, 2, 0, 0, 0, 0), row
        irq_rows.append(words)
    evidence = {'cases': 64, 'direction_ioctl': 0x40044703,
                'irq_cases': 128, 'irq_ioctl': 0x40044704, 'disable_unspecified_type': 0xa55a,
                'scope': 'actual pinned ARM libcsgpio Open/SetDirection/Read/Write/EnableInterrupt/DisableInterrupt/Close on all 64 pins under SDK glibc/pthread and ARM1176 QEMU; device syscalls, CSEVT lifetime and logging are fixtures; unspecified disable stack bits are seeded for reproducibility; no GPIO hardware, event callback delivery or main-app startup proof'}
    header = '#define SDK_GPIO_DIRECTION_IOCTL 0x40044703U\n'
    header += '#define SDK_GPIO_IRQ_IOCTL 0x40044704U\nstatic const u32 sdk_gpio_irq_words[64][4] = {\n'
    header += ''.join('    {' + ', '.join(hex(word) + 'U' for word in words) + '},\n' for words in irq_rows) + '};\n'
    paths = [tests / 'sdk-probe.c', tests / 'sdk-reference.py', probe,
             output / 'sdk-probe.bin', output / 'sdk-probe.log',
             sdk / 'usr/lib/libcsgpio.so', sdk / 'usr/lib/libcsevt.so',
             sdk / 'lib/libc.so.6', sdk / 'lib/libpthread.so.0', sdk / 'lib/ld-2.11.1.so']
    evidence['sources_sha256'] = {str(p.relative_to(root)): hashlib.sha256(p.read_bytes()).hexdigest() for p in paths}
    (output / 'sdk-reference.json').write_text(json.dumps(evidence, indent=2) + '\n')
    return evidence, header, paths + [output / 'sdk-reference.json']

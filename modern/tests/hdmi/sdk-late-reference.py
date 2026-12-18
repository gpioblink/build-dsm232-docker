"""Actual old-loader late SDK client execution; no device callbacks needed."""
from pathlib import Path
import io
import json
import shutil
import struct
import subprocess
import tempfile
from elftools.elf.elffile import ELFFile


def run(root, tests, output, compat, reference):
    sdk = root / 'runtime/vendor-rootfs'
    libraries = ['-L' + str(sdk / 'usr/lib'), '-L' + str(sdk / 'lib'),
                 '-Wl,-rpath-link=' + str(sdk / 'usr/lib') + ':' + str(sdk / 'lib'),
                 '-Wl,--no-as-needed']
    cc = ['arm-linux-gnueabi-gcc', '-march=armv6', '-mfloat-abi=soft', '-marm', '-Os',
          '-ffreestanding', '-fno-builtin', '-fno-stack-protector', '-nostdlib', '-Wl,--build-id=none']
    caller, probe = output / 'sdk-late-caller.so', output / 'sdk-late-probe'
    subprocess.run(cc + ['-fPIC', '-shared', str(tests / 'sdk-late-caller.c')] + libraries +
                   ['-lcstvout', '-o', str(caller)], check=True)
    subprocess.run(cc + ['-fno-pie', '-no-pie', '-Wl,-e,_start', '-Wl,-E',
                        '-Wl,--dynamic-linker=/lib/ld-linux.so.3', str(tests / 'sdk-late-probe.c')] + libraries +
                   ['-l:libpthread.so.0', '-l:libm.so.6', '-l:libdl.so.2',
                    '-l:libc.so.6', '-l:libgcc_s.so.1', '-o', str(probe)], check=True)
    elf = ELFFile(io.BytesIO(probe.read_bytes()))
    assert not any(t.entry.d_tag == 'DT_NEEDED' and t.needed == 'libcstvout.so'
                   for t in elf.get_section_by_name('.dynamic').iter_tags())
    with tempfile.TemporaryDirectory() as temporary:
        jail = Path(temporary) / 'root'
        shutil.copytree(sdk, jail, symlinks=True)
        shutil.copy2(shutil.which('qemu-arm-static'), jail / 'qemu-arm-static')
        shutil.copy2(caller, jail / caller.name)
        shutil.copy2(probe, jail / probe.name)
        shutil.copy2(compat, jail / 'usr/lib/libcnc-hdmi-compat.so')
        command = ['chroot', str(jail), '/qemu-arm-static', '-cpu', 'arm1176',
                   '-E', 'LD_LIBRARY_PATH=/usr/lib:/lib', '-E', 'LD_BIND_NOW=1',
                   '-E', 'LD_PRELOAD=/usr/lib/libcnc-hdmi-compat.so', '/' + probe.name]
        result = subprocess.run(command, capture_output=True, timeout=20)
    (output / 'late-modes.bin').write_bytes(result.stdout)
    (output / 'late-modes.log').write_bytes(result.stderr)
    evidence = {'returncode': result.returncode, 'stdout_bytes': len(result.stdout),
                'stderr': result.stderr.decode(errors='replace')}
    (output / 'late-modes.json').write_text(json.dumps(evidence, indent=2) + '\n')
    assert result.returncode == 0 and not result.stderr, evidence
    cursor = 0
    for global_scope in range(2):
      for cycle in range(2):
        assert struct.unpack_from('<3I', result.stdout, cursor) == (global_scope, cycle, 1), 'Client failed to unload/reinitialize'
        cursor += 12
        assert result.stdout[cursor:cursor+16] == bytes(16), 'SDK failed to unload/reinitialize'
        cursor += 16
        for mode in range(31):
            assert struct.unpack_from('<3I', result.stdout, cursor) == (global_scope, cycle, mode)
            cursor += 12
            expected = bytearray([0xa5] * 16)
            initial = reference['change_modes'][mode if mode < 29 else 0]
            expected[0], expected[1], expected[3] = initial[0], initial[1], initial[3]
            expected[0] = {20:98,21:99,22:74,29:26}.get(mode, expected[0])
            if mode == 29: expected[3] = 0
            assert result.stdout[cursor:cursor+16] == expected, (global_scope, cycle, mode)
            cursor += 16
        for mode in range(31):
          for first_time in range(2):
            assert struct.unpack_from('<4I', result.stdout, cursor) == (global_scope, cycle, mode, first_time)
            cursor += 16
            expected = bytearray([0xa5] * 16)
            initial = reference['change_modes'][mode if mode < 29 else 0]
            expected[0], expected[1], expected[3] = initial[0], initial[1], initial[3]
            expected[0] = {20:98,21:99,22:74,29:26}.get(mode, expected[0])
            if mode == 29: expected[3] = 0
            expected[15] = first_time
            assert result.stdout[cursor:cursor+16] == expected, (global_scope, cycle, mode, first_time)
            cursor += 16
            aspect = 0xa5a5a5a5
            if first_time and 1 <= mode <= 29:
                aspect = 2 if mode in (20,21,22) else 0 if mode in (1,2,4,6,8,17,18) else 1
            assert struct.unpack_from('<I', result.stdout, cursor)[0] == aspect
            cursor += 4
    assert cursor == len(result.stdout)
    return {'cases': 124, 'boot_aspect_cases': 248, 'load_unload_cycles': 4,
            'scope': 'actual SDK glibc loader, RTLD_LOCAL/GLOBAL late client and dependency; observed client static state and SDK BSS reset across unload/reopen, LOCAL SDK state absent from default lookup; shared mode code and complete SDK state comparison; no hardware or main-app startup'}, [caller, probe, output / 'late-modes.bin', output / 'late-modes.log', output / 'late-modes.json']

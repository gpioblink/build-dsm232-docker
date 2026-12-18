"""Actual SDK init/worker prefix under its glibc loader; modeled hardware only."""
from pathlib import Path
import json
import shutil
import struct
import subprocess
import tempfile


def run(root, tests, output, compat, original, patched, reference):
    sdk = root / 'runtime/vendor-rootfs'
    probe = output / 'sdk-boot-probe'
    subprocess.run(['arm-linux-gnueabi-gcc', '-march=armv6', '-mfloat-abi=soft', '-marm', '-Os',
                    '-ffreestanding', '-fno-builtin', '-fno-stack-protector', '-fno-pie', '-no-pie',
                    '-nostdlib', '-Wl,-e,_start', '-Wl,-E', '-Wl,--build-id=none',
                    '-Wl,--dynamic-linker=/lib/ld-linux.so.3',
                    '-Wl,--unresolved-symbols=ignore-in-shared-libs', str(tests / 'sdk-boot-probe.c'),
                    '-L' + str(sdk / 'usr/lib'), '-L' + str(sdk / 'lib'),
                    '-Wl,-rpath-link=' + str(sdk / 'usr/lib') + ':' + str(sdk / 'lib'),
                    '-Wl,--no-as-needed', '-lcstvout', '-l:libpthread.so.0', '-l:libm.so.6',
                    '-l:libdl.so.2', '-l:libc.so.6', '-l:libgcc_s.so.1', '-o', str(probe)], check=True)
    # All valid public timings, absent boot mode, both invalid/fallback IDs;
    # plus explicit HDMISetVideo before the worker begins, with all aspects.
    cases = [(mode, secure, -1, 0) for mode in [-1] + list(range(31)) for secure in range(2)]
    cases += [(-1, secure, mode, aspect) for mode in (2, 11, 20, 29)
              for aspect in range(3) for secure in range(2)]
    artifacts = [probe]
    captures = {}
    with tempfile.TemporaryDirectory() as temporary:
        jail = Path(temporary) / 'root'
        shutil.copytree(sdk, jail, symlinks=True)
        shutil.copy2(shutil.which('qemu-arm-static'), jail / 'qemu-arm-static')
        shutil.copy2(probe, jail / probe.name)
        shutil.copy2(compat, jail / 'usr/lib/libcnc-hdmi-compat.so')
        for modified, library in ((False, original), (True, patched)):
            key = 'patched' if modified else 'original'
            shutil.copy2(library, jail / 'usr/lib/libcstvout.so')
            command = ['chroot', str(jail), '/qemu-arm-static', '-cpu', 'arm1176',
                       '-E', 'LD_LIBRARY_PATH=/usr/lib:/lib', '-E', 'LD_BIND_NOW=1']
            if modified: command += ['-E', 'LD_PRELOAD=/usr/lib/libcnc-hdmi-compat.so']
            captures[key] = []
            for mode, secure, selected, aspect in cases:
                result = subprocess.run(command + ['/' + probe.name] +
                                        [str(v) for v in (mode, secure, selected, aspect)],
                                        capture_output=True, timeout=10)
                assert result.returncode == 0 and not result.stderr and len(result.stdout) == 64, (
                    key, mode, secure, selected, aspect, result.returncode, result.stdout, result.stderr)
                record = struct.unpack('<iIiIiI16s6I', result.stdout)
                assert record[:6] == (mode, secure, selected, aspect, 0, 1), record
                first = int(mode != -1 and selected == -1)
                expected = bytearray([4,5,0,1,1,0,0,0,0,1,2,11,1,1,secure,first])
                expected_aspect = aspect if selected >= 0 else 1
                if modified:
                    timing = selected if selected >= 0 else mode if mode != -1 else 11
                    if timing == 0: timing = 11  # No requested mode: BSS default.
                    converted = reference['change_modes'][timing if timing < 29 else 0]
                    expected[0], expected[1], expected[3] = converted[0], converted[1], converted[3]
                    expected[0] = {20:98,21:99,22:74,29:26}.get(timing, expected[0])
                    if timing == 29: expected[3] = 0
                    if first and 1 <= timing <= 29:
                        expected_aspect = 2 if timing in (20,21,22) else 0 if timing in (1,2,4,6,8,17,18) else 1
                elif first:
                    expected[0] = mode
                assert record[6] == expected, (key, mode, selected, record[6].hex(), expected.hex())
                assert record[7:] == (expected_aspect, 0, int(mode != -1), int(mode != -1), 1, 0), record
                captures[key].append({'mode': mode, 'secure': secure, 'selected': selected,
                                      'requested_aspect': aspect, 'state_hex': record[6].hex(),
                                      'aspect': record[7]})
    evidence = {'cases': len(cases) * 2, 'early_video_cases': 48,
                'hardware_tested': False, 'main_application_started': False,
                'scope': 'actual SDK HDMIInit, optional HDMISetVideo and hdmi_main prefix to first transmitter-task entry; actual SDK loader and mutex initialization/lock, captured worker creation; fixtures for MMIO, secure-page mapping, CEC support, CP packet/encryption/clock and TX register read; transmitter task itself and subsequent worker branches not executed',
                'captures': captures}
    report = output / 'boot-modes.json'
    report.write_text(json.dumps(evidence, indent=2) + '\n')
    artifacts.append(report)
    return {k:v for k,v in evidence.items() if k != 'captures'}, artifacts

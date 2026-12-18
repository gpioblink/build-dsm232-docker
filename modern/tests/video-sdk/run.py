#!/usr/bin/env python3
"""Execute original/patched video SDK under the real saved glibc loader."""
from pathlib import Path
import hashlib
import json
import runpy
import shutil
import struct
import subprocess
import tempfile

root = Path('/work')
sdk = root / 'runtime/vendor-rootfs'
tests = root / 'modern/tests/video-sdk'
output = root / 'runtime/video-sdk'
output.mkdir(parents=True, exist_ok=True)
report_path = root / 'runtime/reports/video-sdk.json'
report_path.unlink(missing_ok=True)
patcher_path = root / 'modern/runtime/prepare-video.py'
patcher = runpy.run_path(str(patcher_path))
original = sdk / 'usr/lib/libcsvid.so'
original_bytes = original.read_bytes()
patched_bytes, patch_record = patcher['patch_bytes'](original_bytes)
patched = output / 'libcsvid-patched.so'
patched.write_bytes(patched_bytes)
for option in ('--dyn-syms', '--dynamic'):
    before = subprocess.check_output(['arm-linux-gnueabi-readelf', '-W', option, str(original)])
    after = subprocess.check_output(['arm-linux-gnueabi-readelf', '-W', option, str(patched)])
    assert before == after, 'SDK symbol or dynamic ABI changed'
rejected = 0
for offset in (0, 28, 44, 0x5d98, 0x5f14, len(original_bytes) - 1):
    modified = bytearray(original_bytes)
    modified[offset] ^= 1
    try:
        patcher['patch_bytes'](bytes(modified))
    except AssertionError:
        rejected += 1
    else:
        raise AssertionError('Accepted altered SDK at ' + hex(offset))
try:
    patcher['prepare'](original, original)
except AssertionError:
    rejected += 1
else:
    raise AssertionError('Allowed overwriting saved SDK')
probe = output / 'sdk-vib-probe'
subprocess.run([
    'arm-linux-gnueabi-gcc', '-march=armv6', '-mfloat-abi=soft', '-marm', '-Os',
    '-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter',
    '-ffreestanding', '-fno-builtin', '-fno-stack-protector', '-fno-pie', '-no-pie',
    '-nostdlib', '-Wl,-e,_start', '-Wl,-E', '-Wl,--build-id=none',
    '-Wl,--dynamic-linker=/lib/ld-linux.so.3',
    '-Wl,--unresolved-symbols=ignore-in-shared-libs', str(tests / 'probe.c'),
    '-L' + str(sdk / 'usr/lib'), '-L' + str(sdk / 'lib'),
    '-Wl,-rpath-link=' + str(sdk / 'usr/lib') + ':' + str(sdk / 'lib'),
    '-Wl,--no-as-needed', '-l:libpthread.so.0', '-l:libdl.so.2', '-l:libc.so.6',
    '-l:libgcc_s.so.1', '-o', str(probe),
], check=True)
record_format = '<4I4i7I'
record_size = struct.calcsize(record_format)
captures = {}
with tempfile.TemporaryDirectory(prefix='cnc-video-sdk-') as temporary:
    jail = Path(temporary) / 'rootfs'
    shutil.copytree(sdk, jail, symlinks=True)
    shutil.copy2(shutil.which('qemu-arm-static'), jail / 'qemu-arm-static')
    shutil.copy2(probe, jail / probe.name)
    for label, data in (('original', original_bytes), ('patched', patched_bytes)):
        (jail / 'usr/lib/libcsvid.so').write_bytes(data)
        result = subprocess.run([
            'chroot', str(jail), '/qemu-arm-static', '-cpu', 'arm1176',
            '-E', 'LD_LIBRARY_PATH=/usr/lib:/lib', '-E', 'LD_BIND_NOW=1',
            '/' + probe.name,
        ], capture_output=True, timeout=20)
        (output / (label + '.stdout')).write_bytes(result.stdout)
        (output / (label + '.stderr')).write_bytes(result.stderr)
        assert result.returncode == 0 and not result.stderr, (label, result.returncode, result.stderr)
        assert len(result.stdout) == 288 * record_size, (label, len(result.stdout))
        records = [struct.unpack_from(record_format, result.stdout, i)
                   for i in range(0, len(result.stdout), record_size)]
        for index, record in enumerate(records):
            global_scope, cycle, channel, stream, requested, error, returned, saved_errno, calls, checks, unlocked, host_stream, flags, bits, invalid = record
            scenario = index % 9
            assert (global_scope, cycle, channel) == (index // 144, index // 72 % 2, index // 9 % 8)
            assert stream == (7 if scenario == 8 else 10)
            expected_return = -1 if label == 'patched' and requested < 0 else 0
            assert returned == expected_return, (label, index, record)
            assert saved_errno == error and calls == int(stream == 10) and checks == 1
            assert unlocked == 1 and invalid == 0, (label, index, record)
            # This patch deliberately preserves the SDK's earlier host writes;
            # it does not claim hardware-state rollback after a failed ioctl.
            assert (host_stream, flags, bits) == (stream, 0x51, 0xa5a5a500 | (1 << channel))
        captures[label] = records
assert hashlib.sha256(original.read_bytes()).hexdigest() == patcher['SDK_SHA256']
sources = [patcher_path] + sorted(p for p in tests.iterdir() if p.is_file())
sources += [sdk / 'usr/lib/libcsvid.so']
sources += [sdk / 'lib' / name for name in ('ld-linux.so.3', 'libpthread.so.0', 'libdl.so.2', 'libc.so.6', 'libgcc_s.so.1')]
(output / 'captures.json').write_text(json.dumps(captures, indent=2) + '\n')
record = {
    'cases': 576, 'original_cases': 288, 'patched_cases': 288,
    'corrected_error_cases': 192, 'unchanged_success_and_control_cases': 96,
    'load_unload_cycles_per_library': 4, 'rejected_unreviewed_inputs': rejected,
    'hardware_tested': False, 'main_application_started': False,
    'scope': 'actual CSVID_SetStreamType ARM instructions and original glibc 2.11.1 ELF loader/libpthread mutex operations on ARM1176 QEMU user mode; LOCAL/GLOBAL dlopen and repeated dlclose, all eight channels, zero/positive ioctl success, EBUSY/EIO/ENODEV/ENOMEM/EINVAL/ETIMEDOUT and non-VIB controls; explicit synthetic ioctl, flag-check, host-interface and MMIO fixtures; no video firmware or application execution; no host-state rollback',
    'sdk_patch': patch_record,
    'sources_sha256': {str(p.relative_to(root)): hashlib.sha256(p.read_bytes()).hexdigest() for p in sources},
    'artifacts_sha256': {str(p.relative_to(root)): hashlib.sha256(p.read_bytes()).hexdigest()
                         for p in sorted(output.iterdir()) if p.is_file()},
}
report_path.parent.mkdir(parents=True, exist_ok=True)
report_path.write_text(json.dumps(record, indent=2) + '\n')
print('PASS: original/patched SDK VIB:', {key: record[key] for key in
      ('cases', 'corrected_error_cases', 'unchanged_success_and_control_cases', 'rejected_unreviewed_inputs')})

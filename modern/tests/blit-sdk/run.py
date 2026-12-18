#!/usr/bin/env python3
"""Run original and fd-routed blitter SDK with the original ARM glibc loader."""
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
tests = root / 'modern/tests/blit-sdk'
output = root / 'runtime/blit-sdk'
output.mkdir(parents=True, exist_ok=True)
report = root / 'runtime/reports/blit-sdk.json'
report.unlink(missing_ok=True)
patcher_path = root / 'modern/runtime/prepare-blit.py'
patcher = runpy.run_path(str(patcher_path))
original = sdk / 'usr/lib/libcsblit.so'
before = original.read_bytes()
after, patch = patcher['patch_bytes'](before)
patched = output / 'libcsblit-patched.so'
patched.write_bytes(after)
for option in ('--dyn-syms', '--dynamic'):
    assert subprocess.check_output(['arm-linux-gnueabi-readelf', '-W', option, str(original)]) == \
        subprocess.check_output(['arm-linux-gnueabi-readelf', '-W', option, str(patched)])
rejected = 0
for offset in (0, 28, 44, 0x1558, 0x157c, len(before) - 1):
    changed = bytearray(before); changed[offset] ^= 1
    try:
        patcher['patch_bytes'](bytes(changed))
    except AssertionError:
        rejected += 1
    else:
        raise AssertionError('Accepted altered SDK')
try:
    patcher['prepare'](original, original)
except AssertionError:
    rejected += 1
else:
    raise AssertionError('Allowed overwriting saved SDK')
probe = output / 'sdk-dma-probe'
subprocess.run([
    'arm-linux-gnueabi-gcc', '-march=armv6', '-mfloat-abi=soft', '-marm', '-Os',
    '-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter',
    '-ffreestanding', '-fno-builtin', '-fno-stack-protector', '-fno-pie', '-no-pie',
    '-nostdlib', '-Wl,-e,_start', '-Wl,-E', '-Wl,--build-id=none',
    '-Wl,--dynamic-linker=/lib/ld-linux.so.3', '-Wl,--unresolved-symbols=ignore-in-shared-libs',
    str(tests / 'probe.c'), '-L' + str(sdk / 'usr/lib'), '-L' + str(sdk / 'lib'),
    '-Wl,-rpath-link=' + str(sdk / 'usr/lib') + ':' + str(sdk / 'lib'),
    '-Wl,--no-as-needed', '-l:libpthread.so.0', '-l:libdl.so.2', '-l:libc.so.6',
    '-l:libgcc_s.so.1', '-o', str(probe),
], check=True)
captures = {}
record_format = '<15I'
record_size = struct.calcsize(record_format)
with tempfile.TemporaryDirectory(prefix='cnc-blit-sdk-') as temporary:
    jail = Path(temporary) / 'rootfs'
    shutil.copytree(sdk, jail, symlinks=True)
    shutil.copy2(shutil.which('qemu-arm-static'), jail / 'qemu-arm-static')
    shutil.copy2(probe, jail / probe.name)
    for label, data in (('original', before), ('patched', after)):
        (jail / 'usr/lib/libcsblit.so').write_bytes(data)
        result = subprocess.run(['chroot', str(jail), '/qemu-arm-static', '-cpu', 'arm1176',
            '-E', 'LD_LIBRARY_PATH=/usr/lib:/lib', '-E', 'LD_BIND_NOW=1', '/' + probe.name],
            capture_output=True, timeout=20)
        (output / (label + '.stdout')).write_bytes(result.stdout)
        (output / (label + '.stderr')).write_bytes(result.stderr)
        assert result.returncode == 0 and not result.stderr, (label, result.returncode, result.stderr)
        assert len(result.stdout) == 144 * record_size, (label, len(result.stdout))
        records = [struct.unpack_from(record_format, result.stdout, i) for i in range(0, len(result.stdout), record_size)]
        for i, record in enumerate(records):
            global_scope, cycle, size, cookie, scenario, returned, descriptor, freed, error, allocations, frees, maps, unmaps, fd, invalid = record
            assert (global_scope, cycle, cookie, scenario) == (i // 72, i // 36 % 2, 0xdeadbeef if i // 3 % 2 else 0, i % 3)
            assert size == (0, 1, 4095, 4096, 4097, 131072)[i // 6 % 6]
            success = bool(size and scenario == 0)
            mapped = bool(size and scenario != 1)
            assert returned == (0x01234000 if success else 0)
            assert descriptor == int(success) and freed == 0 and invalid == 0, (label, i, record)
            assert (allocations, frees, maps, unmaps) == (int(bool(size)), int(mapped), int(mapped), int(success)), (label, i, record)
            assert error == (12 if size and scenario == 1 else 22 if size and scenario == 2 else 0)
            assert fd == ((67 if label == 'patched' else 9) if mapped else 0), (label, i, record)
        captures[label] = records
assert hashlib.sha256(original.read_bytes()).hexdigest() == patcher['SDK_SHA256']
for a, b in zip(captures['original'], captures['patched']):
    assert a[:13] == b[:13] and a[14:] == b[14:]
(output / 'captures.json').write_text(json.dumps(captures, indent=2) + '\n')
paths = [patcher_path, original] + [p for p in tests.iterdir() if p.is_file()]
paths += [sdk / 'lib' / n for n in ('ld-linux.so.3', 'libpthread.so.0', 'libdl.so.2', 'libc.so.6', 'libgcc_s.so.1')]
record = {'cases': 288, 'original_cases': 144, 'patched_cases': 144,
          'fd_route_corrections': 80, 'unchanged_control_error_cases': 64,
          'load_unload_cycles_per_library': 4, 'rejected_unreviewed_inputs': rejected,
          'hardware_tested': False, 'main_application_started': False,
          'scope': 'actual saved CSBLIT_Malloc_DMA_Buffer and Free_DMA_Buffer ARM instructions under the original glibc loader on ARM1176 QEMU; LOCAL/GLOBAL dlopen, real heap allocation/free, 20-byte descriptors and both opaque kernel-word values; ioctl/mmap/munmap are fixtures; zero size, page boundaries, allocation and mmap failures; only DMA mmap fd changes, no physical DMA/cache or application startup proof',
          'sdk_patch': patch,
          'sources_sha256': {str(p.relative_to(root)): hashlib.sha256(p.read_bytes()).hexdigest() for p in sorted(set(paths))},
          'artifacts_sha256': {str(p.relative_to(root)): hashlib.sha256(p.read_bytes()).hexdigest() for p in sorted(output.iterdir()) if p.is_file()}}
report.write_text(json.dumps(record, indent=2) + '\n')
print('PASS: original/patched SDK DMA:', {k: record[k] for k in ('cases', 'fd_route_corrections', 'unchanged_control_error_cases', 'rejected_unreviewed_inputs')})

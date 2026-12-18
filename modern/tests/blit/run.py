#!/usr/bin/env python3
"""Whole production blitter with Linux DMA/VFS/VMA; only register I/O is synthetic."""
from pathlib import Path
import hashlib
import json
import os
import re
import runpy
import shutil
import subprocess

root = Path('/work')
version = json.loads((root / 'modern/versions.json').read_text())['kernel']
kernel = root / 'kernel' / ('linux-' + version)
tests = root / 'modern/tests/blit'
output = root / 'runtime/blit-kunit'
output.mkdir(parents=True, exist_ok=True)
report = root / 'runtime/reports/blit-kunit.json'
report.unlink(missing_ok=True)
paths = [root / 'modern/versions.json']
directory = 'drivers/celestial/graphics/'
for name in ('cnc18xx_blit.c', 'cnc-blit-dma.h', 'blit_ioctl.c', 'blit_hw.c',
             'blit_ioctl.h', 'blit_hw.h', 'blit_cmd_reg_def.h', 'cnc18xx_gfxobj.h'):
    production = root / 'modern/overlay' / directory / name
    saved = kernel / directory / name
    assert production.read_bytes() == saved.read_bytes(), name
    source = saved.read_text()
    if name.endswith('.c'):
        source = re.sub(r'^#include <[^\n]*\n', '', source, flags=re.M)
        source = re.sub(r'^module_(init|exit)\([^\n]*\n|^MODULE_[^\n]*\n', '', source, flags=re.M)
        source = re.sub(r'\b(__init|__exit)\b', '', source)
    (kernel / 'lib/kunit' / name).write_text(source)
    paths += [production, saved]
compat = kernel / 'drivers/celestial/cnc-compat.c'
value = compat.read_text()
a = value.index('struct cnc_proc {')
b = value.index('/* Original pinmux/GPIO')
c = value.index('static ssize_t cnc_proc_read(')
(kernel / 'lib/kunit/cnc-blit-proc.h').write_text(value[a:b] + value[c:])
paths += [compat, root / 'modern/overlay/drivers/celestial/cnc-compat.c']
ioctl_compat = kernel / 'drivers/celestial/cnc-compat.h'
value = ioctl_compat.read_text()
(kernel / 'lib/kunit/cnc-blit-ioctl-compat.h').write_text(
    value[value.index('#define CNC_IOCTL_WRAPPER'):value.index('typedef int (*cnc_proc_read_fn)')])
paths += [ioctl_compat, root / 'modern/overlay/drivers/celestial/cnc-compat.h']
memory = kernel / 'arch/arm/mach-celestial/include/mach/mem_define.h'
config = root / 'modern/vendor-kernel.config'
names = set(re.findall(r'CONFIG_\w+', memory.read_text()))
defines = ''.join('#define ' + n + ' ' + ('1' if v == 'y' else v) + '\n'
                  for n, v in re.findall(r'^(CONFIG_\w+)=(.*)$', config.read_text(), re.M)
                  if n in names and v != 'n')
(kernel / 'lib/kunit/cnc-blit-board.h').write_text(defines + memory.read_text())
paths += [memory, config]
reference, reference_paths = runpy.run_path(str(tests / 'reference.py'))['prepare'](root, tests, kernel)
paths += reference_paths
shutil.copy2(tests / 'scenarios.h', kernel / 'lib/kunit/scenarios.h')
shutil.copy2(tests / 'test.c', kernel / 'lib/kunit/cnc-blit-test.c')
shutil.copy2(tests / 'Kconfig', kernel / 'lib/kunit/Kconfig.cnc-blit')
for name, rule in (
        ('lib/kunit/Kconfig', '\nsource "lib/kunit/Kconfig.cnc-blit"\n'),
        ('lib/kunit/Makefile', '\nobj-$(CONFIG_CNC_BLIT_KUNIT_TEST) += cnc-blit-test.o\n')):
    p = kernel / name
    if rule not in p.read_text():
        p.write_text(p.read_text() + rule)
subprocess.run(['python3', 'tools/testing/kunit/kunit.py', 'run', '--arch=um',
                '--kunitconfig=' + str(tests / 'kunitconfig'), '--build_dir=' + str(output),
                '--jobs=' + os.environ.get('KERNEL_JOBS', '2'), '--timeout=90',
                '--json=' + str(output / 'results.json'), 'cnc1800l-blit*'], cwd=kernel, check=True)
results = json.loads((output / 'results.json').read_text())
summary = results['misc']
assert summary['passed'] == summary['tests'] and summary['passed'] >= 18
assert not any(summary[n] for n in ('failed', 'crashed', 'skipped', 'errors'))
log = (output / 'test.log').read_text()
assert all(marker not in log for marker in ('BUG:', 'WARNING:', 'Oops:', 'Kernel panic'))
configuration = (output / '.config').read_text()
assert all('CONFIG_' + n + '=y\n' in configuration for n in
           ('PROVE_LOCKING', 'DEBUG_ATOMIC_SLEEP', 'UML_DMA_EMULATION'))
paths += [p for p in tests.iterdir() if p.is_file()]
original_match = re.search(r'Blitter original ARM vectors: (\d+), successful: (\d+)', log)
prefix_match = re.search(r'Blitter command prefix failures/retries: (\d+)', log)
assert original_match and tuple(map(int, original_match.groups())) == (384, 312)
assert prefix_match and int(prefix_match[1]) == 81
paths += [kernel / p for p in ('kernel/dma/direct.c', 'kernel/dma/mapping.c',
          'mm/mmap.c', 'fs/char_dev.c', 'drivers/char/misc.c', 'include/linux/iopoll.h')]
record = {'kernel': version, 'hardware_tested': False, 'main_application_started': False,
          'sdk_arm_reference': reference,
          'sdk_command_vectors': 384, 'sdk_successful_command_vectors': 312,
          'command_prefix_fault_retry_vectors': 81, 'initialization_failure_stages': 8,
          'kernel_lock_checks': {'PROVE_LOCKING': True, 'DEBUG_ATOMIC_SLEEP': True},
          'scope': 'complete production blitter frontend, DMA ownership and rendering/hardware bodies; real Linux misc VFS, usercopy/faulting mappings, coherent DMA allocation/mapping, VMA split/open/close references and delayed work on a private test queue; failed allocations and init stages are injected, successful calls use actual Linux APIs; register I/O is a fixture; original manifest-checked ARM SDK command oracle; no physical rendering, cache-coherence, DMA completion, actual fork process, device boot or application-startup proof',
          'sources_sha256': {str(p.relative_to(root)): hashlib.sha256(p.read_bytes()).hexdigest() for p in sorted(set(paths))},
          'test_kernel_sha256': hashlib.sha256((output / 'linux').read_bytes()).hexdigest(),
          'test_config_sha256': hashlib.sha256((output / '.config').read_bytes()).hexdigest(),
          'raw_kernel_log_sha256': hashlib.sha256((output / 'test.log').read_bytes()).hexdigest(),
          'kunit_results': results}
report.write_text(json.dumps(record, indent=2) + '\n')
print('PASS: blitter:', summary)

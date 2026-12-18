#!/usr/bin/env python3
"""CNC SCI with real misc/VFS/usercopy/proc/IRQ/tasklet and modeled registers."""
from pathlib import Path
import hashlib
import json
import os
import re
import shutil
import subprocess

root = Path('/work')
version = json.loads((root / 'modern/versions.json').read_text())['kernel']
kernel = root / 'kernel' / ('linux-' + version)
tests = root / 'modern/tests/sci'
output = root / 'runtime/sci-kunit'
output.mkdir(parents=True, exist_ok=True)
report = root / 'runtime/reports/sci-kunit.json'
report.unlink(missing_ok=True)
relative = 'drivers/celestial/peripheral/cnc18xx_sci.c'
compat = 'drivers/celestial/cnc-compat.c'
for name in (relative, compat, 'drivers/celestial/cnc-compat.h'):
    assert (root / 'modern/overlay' / name).read_bytes() == (kernel / name).read_bytes(), name
source = (kernel / relative).read_text()
body = re.sub(r'(?m)^#include[^\n]*\n', '', source)
body = re.sub(r'(?m)^(?:module_init|module_exit|MODULE_\w+)\([^\n]*\);\s*$', '', body)
body = body.replace('__init ', '').replace('__exit ', '')
(kernel / 'lib/kunit/cnc-sci-body.h').write_text(body)
source = (kernel / compat).read_text()
a = source.index('/* Original pinmux/GPIO')
b = source.index('static ssize_t cnc_proc_read(')
(kernel / 'lib/kunit/cnc-sci-proc.h').write_text(source[source.index('struct cnc_proc {'):a] + source[b:])
header = (kernel / 'drivers/celestial/cnc-compat.h').read_text()
(kernel / 'lib/kunit/cnc-sci-compat.h').write_text(header[header.index('typedef int (*cnc_proc_read_fn)'):header.index('unsigned int cnc_irq_map')])
vendor = root / 'modern/vendor-original' / relative
clock = root / 'modern/vendor-original/arch/arm/mach-celestial/include/mach/cnc1800l.h'
manifest = {e['path']:e['sha256'] for e in json.loads((root / 'modern/vendor-source-manifest.json').read_text())['files']}
for path in (vendor, clock):
    assert hashlib.sha256(path.read_bytes()).hexdigest() == manifest[str(path.relative_to(root / 'modern/vendor-original'))]
source = vendor.read_text()
def function(signature):
    a = source.index(signature)
    return source[a:source.index('\n}', a) + 3]
# Shared ABI/register constants are retained verbatim, checked against the SDK.
for line in source.splitlines():
    if re.match(r'#define (SCI_|CR[012]_|[A-Z]+_INIT_|INT_|BLKTIMELS_VAL)', line):
        assert line in (kernel / relative).read_text(), line
names = ('_sci_flush_rxfifo', '_sci_flush_txfifo', '_sci_set_etu', '_sci_set_sc_clock', '_sci_set_init_value')
sdk = 'static unsigned char sdk_clkicc_value;\nstatic u16 sdk_baud_value;\n'
for name in names:
    signature = 'static void ' + name + '('
    sdk += function(signature)
for name in names + ('clkicc_value', 'baud_value'):
    sdk = re.sub(r'\b' + name + r'\b', 'sdk_' + name, sdk)
(kernel / 'lib/kunit/cnc-sci-sdk.h').write_text(sdk)
shutil.copy2(tests / 'test.c', kernel / 'lib/kunit/cnc-sci-test.c')
shutil.copy2(tests / 'Kconfig', kernel / 'lib/kunit/Kconfig.cnc-sci')
for name, rule in (('lib/kunit/Kconfig', '\nsource "lib/kunit/Kconfig.cnc-sci"\n'),
                   ('lib/kunit/Makefile', '\nobj-$(CONFIG_CNC_SCI_KUNIT_TEST) += cnc-sci-test.o\n')):
    p = kernel / name
    if rule not in p.read_text(): p.write_text(p.read_text() + rule)
subprocess.run(['python3', 'tools/testing/kunit/kunit.py', 'run', '--arch=um',
    '--kunitconfig=' + str(tests / 'kunitconfig'), '--build_dir=' + str(output),
    '--jobs=' + os.environ.get('KERNEL_JOBS', '2'), '--timeout=60',
    '--json=' + str(output / 'results.json'), 'cnc1800l-sci*'], cwd=kernel, check=True)
results = json.loads((output / 'results.json').read_text())
summary = results['misc']
assert summary['passed'] == summary['tests'] and summary['passed'] >= 14
assert not any(summary[n] for n in ('failed', 'crashed', 'skipped', 'errors'))
log = (output / 'test.log').read_text()
assert not any(n in log for n in ('WARNING:', 'BUG:', 'Oops:', 'Kernel panic'))
for prefix, count in (('SCI SDK configuration vectors', 128), ('SCI SDK initialization traces', 64),
                      ('SCI registration failure stages', 6), ('SCI queued transmit bytes', 1400)):
    assert re.findall(prefix + r': (\d+)', log) == [str(count)]
config = (output / '.config').read_text()
assert all('CONFIG_' + n + '=y\n' in config for n in ('PROC_FS', 'PROVE_LOCKING', 'DEBUG_ATOMIC_SLEEP'))
sources = [root / 'modern/versions.json', vendor, clock]
for name in (relative, compat, 'drivers/celestial/cnc-compat.h'):
    sources += [root / 'modern/overlay' / name, kernel / name]
sources += [p for p in tests.iterdir() if p.is_file()]
for directory in ('kernel/irq', 'fs/proc'):
    sources += [p for p in (kernel / directory).iterdir() if p.suffix in ('.c', '.h')]
sources += [kernel / name for name in ('drivers/char/misc.c', 'fs/char_dev.c', 'fs/file_table.c',
    'kernel/softirq.c', 'include/linux/iopoll.h', 'include/linux/interrupt.h', 'include/linux/miscdevice.h')]
record = {'kernel':version, 'hardware_tested':False, 'main_application_started':False,
    'sdk_configuration_vectors':128, 'sdk_initialization_traces':64,
    'registration_failure_stages':6, 'queued_transmit_bytes':1400,
    'kernel_lock_checks':{'PROVE_LOCKING':True, 'DEBUG_ATOMIC_SLEEP':True},
    'scope':'complete CNC SCI and proc adapter with real Linux misc/VFS/usercopy, procfs, IRQ-domain/request/dispatch/free and tasklet execution, resource claims, rwsem/mutex waits and worker concurrency. MMIO/FIFO/card events (including a real IRQ injected after a successful Linux usercopy), configured source clock and registration failures are modeled. Kernel atomic-poll delays are real. Manifest-checked SDK C math and initialization comparisons use valid bounded inputs; zero/overflow/invalid-divisor rejection and explicit zero-clock-divisor persistence are corrections. IRQ and device-model API execution is not physical card/ATR/protocol/electrical proof. The SDK reversed CLKSTART/CLKSTOP ioctl routing is retained; no native board or application startup proof',
    'test_kernel_sha256':hashlib.sha256((output / 'linux').read_bytes()).hexdigest(),
    'test_config_sha256':hashlib.sha256((output / '.config').read_bytes()).hexdigest(),
    'raw_kernel_log_sha256':hashlib.sha256((output / 'test.log').read_bytes()).hexdigest(),
    'sources_sha256':{str(p.relative_to(root)):hashlib.sha256(p.read_bytes()).hexdigest() for p in sorted(set(sources))},
    'kunit_results':results}
report.parent.mkdir(parents=True, exist_ok=True)
report.write_text(json.dumps(record, indent=2) + '\n')
print('PASS: SCI resource/ABI/IRQ/VFS:', summary)

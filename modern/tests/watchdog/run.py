#!/usr/bin/env python3
"""Complete CNC watchdog and real Linux watchdog core/VFS/procfs APIs."""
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
tests = root / 'modern/tests/watchdog'
output = root / 'runtime/watchdog-kunit'
output.mkdir(parents=True, exist_ok=True)
report = root / 'runtime/reports/watchdog-kunit.json'
report.unlink(missing_ok=True)
relative = 'drivers/celestial/peripheral/cnc18xx_wdt.c'
compat = 'drivers/celestial/cnc-compat.c'
for name in (relative, compat, 'drivers/celestial/cnc-compat.h', 'drivers/celestial/peripheral/Kconfig'):
    assert (root / 'modern/overlay' / name).read_bytes() == (kernel / name).read_bytes(), name
source = (kernel / relative).read_text()
body = re.sub(r'(?m)^#include[^\n]*\n', '', source)
body = re.sub(r'(?m)^(?:module_init|module_exit|module_param|MODULE_\w+)\([^\n]*\);\s*$', '', body)
body = body.replace('__init ', '').replace('__exit ', '')
(kernel / 'lib/kunit/cnc-watchdog-body.h').write_text(body)
source = (kernel / compat).read_text()
a = source.index('/* Original pinmux/GPIO')
b = source.index('static ssize_t cnc_proc_read(')
(kernel / 'lib/kunit/cnc-watchdog-proc.h').write_text(source[source.index('struct cnc_proc {'):a] + source[b:])
header = (kernel / 'drivers/celestial/cnc-compat.h').read_text()
(kernel / 'lib/kunit/cnc-watchdog-compat.h').write_text(header[header.index('typedef int (*cnc_proc_read_fn)'):header.index('unsigned int cnc_irq_map')])
vendor = root / 'modern/vendor-original' / relative
clock = root / 'modern/vendor-original/arch/arm/mach-celestial/include/mach/cnc1800l.h'
manifest = {e['path']:e['sha256'] for e in json.loads((root / 'modern/vendor-source-manifest.json').read_text())['files']}
for path in (vendor, clock):
    assert hashlib.sha256(path.read_bytes()).hexdigest() == manifest[str(path.relative_to(root / 'modern/vendor-original'))]
source = vendor.read_text()
def function(signature):
    a = source.index(signature)
    return source[a:source.index('\n}', a) + 3]
sdk = '\n'.join(line for line in source.splitlines() if line.startswith('#define WDT_')) + '\n'
sdk += 'static volatile u32 *wdt_base;\nstatic int margin = WDT_40SEC;\n'
a = source.index('static struct watchdog_info ident =')
sdk += source[a:source.index('\n};', a) + 3] + '\n'
sdk += function('static int cnc18xx_wdt_open(') + function('static int cnc18xx_wdt_ioctl(')
sdk = re.sub(r'\b(CLOCK_TICK_RATE|WDT_\w+|wdt_base|margin|ident|cnc18xx_wdt_open|cnc18xx_wdt_ioctl)\b', r'sdk_\1', sdk)
sdk = '#define sdk_CLOCK_TICK_RATE ' + re.search(r'#define TIMER_CLK\s+(\d+)', clock.read_text()).group(1) + '\n' + sdk
(kernel / 'lib/kunit/cnc-watchdog-sdk.h').write_text(sdk)
shutil.copy2(tests / 'test.c', kernel / 'lib/kunit/cnc-watchdog-test.c')
shutil.copy2(tests / 'Kconfig', kernel / 'lib/kunit/Kconfig.cnc-watchdog')
for name, rule in (('lib/kunit/Kconfig', '\nsource "lib/kunit/Kconfig.cnc-watchdog"\n'),
                   ('lib/kunit/Makefile', '\nobj-$(CONFIG_CNC_WATCHDOG_KUNIT_TEST) += cnc-watchdog-test.o\n')):
    p = kernel / name
    if rule not in p.read_text(): p.write_text(p.read_text() + rule)
subprocess.run(['python3', 'tools/testing/kunit/kunit.py', 'run', '--arch=um',
    '--kunitconfig=' + str(tests / 'kunitconfig'), '--build_dir=' + str(output),
    '--jobs=' + os.environ.get('KERNEL_JOBS', '2'), '--timeout=60',
    '--json=' + str(output / 'results.json'), 'cnc1800l-watchdog*'], cwd=kernel, check=True)
results = json.loads((output / 'results.json').read_text())
summary = results['misc']
assert summary['passed'] == summary['tests'] and summary['passed'] >= 9
assert not any(summary[n] for n in ('failed', 'crashed', 'skipped', 'errors'))
log = (output / 'test.log').read_text()
assert not any(n in log for n in ('WARNING:', 'BUG:', 'Oops:', 'Kernel panic'))
assert re.findall(r'SDK watchdog timeout comparisons: (\d+)', log) == ['6']
config = (output / '.config').read_text()
assert all('CONFIG_' + n + '=y\n' in config for n in ('WATCHDOG_CORE', 'PROVE_LOCKING', 'DEBUG_ATOMIC_SLEEP'))
sources = [root / 'modern/versions.json', vendor, clock]
for name in (relative, compat, 'drivers/celestial/cnc-compat.h', 'drivers/celestial/peripheral/Kconfig'):
    sources += [root / 'modern/overlay' / name, kernel / name]
sources += [p for p in tests.iterdir() if p.is_file()]
sources += [p for p in (kernel / 'drivers/watchdog').iterdir() if p.suffix in ('.c', '.h')]
sources += [kernel / name for name in ('include/linux/watchdog.h', 'include/uapi/linux/watchdog.h',
    'fs/char_dev.c', 'drivers/char/misc.c', 'drivers/base/core.c', 'drivers/base/class.c', 'kernel/reboot.c')]
sources += [p for p in (kernel / 'fs/proc').iterdir() if p.suffix in ('.c', '.h')]
record = {'kernel':version, 'hardware_tested':False, 'main_application_started':False,
    'sdk_timeout_comparisons':6, 'registration_failure_stages':5,
    'kernel_lock_checks':{'PROVE_LOCKING':True, 'DEBUG_ATOMIC_SLEEP':True},
    'scope':'complete CNC watchdog and actual proc adapter with real Linux watchdog core, misc/cdev registration, VFS/usercopy/ioctl/magic close/nowayout and resource/restart registration; register window, MMIO counter/status, delay and injected registration failures are fixtures; six manifest-checked SDK C timeout-code comparisons. Nominal BSP intervals retained; no physical countdown, reset, clock-frequency or board/app startup proof',
    'test_kernel_sha256':hashlib.sha256((output / 'linux').read_bytes()).hexdigest(),
    'test_config_sha256':hashlib.sha256((output / '.config').read_bytes()).hexdigest(),
    'raw_kernel_log_sha256':hashlib.sha256((output / 'test.log').read_bytes()).hexdigest(),
    'sources_sha256':{str(p.relative_to(root)):hashlib.sha256(p.read_bytes()).hexdigest() for p in sorted(set(sources))},
    'kunit_results':results}
report.parent.mkdir(parents=True, exist_ok=True)
report.write_text(json.dumps(record, indent=2) + '\n')
print('PASS: watchdog core/resource/VFS:', summary)

#!/usr/bin/env python3
"""Complete GPIO frontend registration/VFS and native backend with Linux APIs."""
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
if not kernel.exists():
    subprocess.run(['python3', str(root / 'modern/prepare.py')], check=True)
tests = root / 'modern/tests/gpio'
output = root / 'runtime/gpio-kunit'
output.mkdir(parents=True, exist_ok=True)
reports = root / 'runtime/reports'
reports.mkdir(parents=True, exist_ok=True)
report_path = reports / 'gpio-kunit.json'
report_path.unlink(missing_ok=True)
relative = 'drivers/celestial/peripheral/cnc18xx_gpio.c'
native = 'drivers/gpio/gpio-cnc1800l.c'
compat = 'drivers/celestial/cnc-compat.c'
for name in (relative, native, compat, 'drivers/celestial/peripheral/cnc-gpio-events.h', 'include/linux/cnc1800l-gpio.h'):
    assert (root / 'modern/overlay' / name).read_bytes() == (kernel / name).read_bytes(), 'Sync GPIO source: ' + name
source = (kernel / relative).read_text()
body = source[source.index('#define CMD_READ_GPIO'):source.index('// module_init(cnc_gpio_init);')]
(kernel / 'lib/kunit/cnc-gpio-complete.h').write_text(source[:source.index('#include')] + body.replace('__init', '').replace('__exit', ''))
source = (kernel / native).read_text()
(kernel / 'lib/kunit/cnc-gpio-native.h').write_text(source[source.index('struct cnc_gpio {'):source.index('static void cnc_irq_mask(')])
source = (kernel / compat).read_text()
start = source.index('/* Original pinmux/GPIO')
end = source.index('static ssize_t cnc_proc_read(')
(kernel / 'lib/kunit/cnc-gpio-status.h').write_text(source[start:end])
(kernel / 'lib/kunit/cnc-gpio-proc.h').write_text(source[source.index('struct cnc_proc {'):start] + source[end:])
header = (kernel / 'drivers/celestial/cnc-compat.h').read_text()
(kernel / 'lib/kunit/cnc-gpio-compat-types.h').write_text(header[header.index('#define CNC_IOCTL_WRAPPER('):header.rindex('#endif')])
evidence, sdk_header, sdk_paths = runpy.run_path(str(tests / 'sdk-reference.py'))['prepare'](root, tests, output)
(kernel / 'lib/kunit/cnc-gpio-sdk.h').write_text(sdk_header)
shutil.copy2(tests / 'cnc-gpio-test.c', kernel / 'lib/kunit/cnc-gpio-test.c')
shutil.copy2(tests / 'Kconfig', kernel / 'lib/kunit/Kconfig.cnc-gpio')
for relative_rule, rule in (
    ('lib/kunit/Kconfig', '\nsource "lib/kunit/Kconfig.cnc-gpio"\n'),
    ('lib/kunit/Makefile', '\nobj-$(CONFIG_CNC_GPIO_KUNIT_TEST) += cnc-gpio-test.o\n')):
    path = kernel / relative_rule
    text = path.read_text()
    if rule not in text:
        path.write_text(text + rule)
os.environ.setdefault('TMPDIR', '/tmp')
subprocess.run(['python3', 'tools/testing/kunit/kunit.py', 'run', '--arch=um',
                '--kunitconfig=' + str(tests / 'kunitconfig'), '--build_dir=' + str(output),
                '--jobs=' + os.environ.get('KERNEL_JOBS', '2'), '--timeout=60',
                '--json=' + str(output / 'results.json'), 'cnc1800l-gpio-integration*'], cwd=kernel, check=True)
results = json.loads((output / 'results.json').read_text())
summary = results['misc']
assert summary['passed'] == summary['tests'] and summary['passed'] >= 10
assert not any(summary[n] for n in ('failed', 'crashed', 'skipped', 'errors'))
log = (output / 'test.log').read_text()
for marker in ('WARNING:', 'BUG:', 'Oops:', 'Kernel panic'):
    assert marker not in log, marker
vectors = re.findall(r'GPIO registration failure vectors: (\d+)', log)
assert vectors == ['197'], vectors
sources = [root / 'modern/versions.json'] + sdk_paths
for name in (relative, native, compat, 'drivers/celestial/cnc-compat.h', 'drivers/celestial/peripheral/cnc-gpio-events.h', 'include/linux/cnc1800l-gpio.h'):
    sources += [root / 'modern/overlay' / name, kernel / name]
sources += [p for p in tests.glob('*') if p.is_file()]
for directory in ('drivers/gpio', 'fs/proc'):
    sources += [p for p in (kernel / directory).glob('*') if p.suffix in ('.c', '.h')]
sources += [kernel / p for p in ('fs/char_dev.c', 'fs/open.c', 'fs/namei.c', 'drivers/base/class.c', 'drivers/base/core.c')]
sources += [kernel / 'include/linux/gpio' / p for p in ('consumer.h', 'driver.h', 'machine.h')]
record = {'kernel': version, 'hardware_tested': False, 'main_application_started': False,
          'sdk_arm_reference': evidence,
          'registration_failure_vectors': 197,
          'scope': 'complete production legacy GPIO frontend and actual status/proc adapters, native pin accessors and descriptor ownership with real gpiolib; real Linux class/cdev/device/procfs, VFS open/usercopy/ioctl, native/legacy claim exclusion, direction and IRQ ownership, plus injected resource errors; fixture MMIO and missing IRQ mapper, manually created initramfs VFS nodes; no native GPIO platform probe/chained IRQ/electrical pins/devtmpfs or main-app startup proof',
          'test_kernel_sha256': hashlib.sha256((output / 'linux').read_bytes()).hexdigest(),
          'test_config_sha256': hashlib.sha256((output / '.config').read_bytes()).hexdigest(),
          'raw_kernel_log_sha256': hashlib.sha256((output / 'test.log').read_bytes()).hexdigest(),
          'sources_sha256': {str(p.relative_to(root)): hashlib.sha256(p.read_bytes()).hexdigest() for p in sorted(set(sources))},
          'kunit_results': results}
report_path.write_text(json.dumps(record, indent=2) + '\n')
print('PASS: complete GPIO registration/VFS/native backend:', summary)

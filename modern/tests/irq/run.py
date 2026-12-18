#!/usr/bin/env python3
"""Build/run actual Linux IRQ mapping regression tests under UML."""
from pathlib import Path
import hashlib
import json
import os
import shutil
import subprocess

root = Path('/work')
version = json.loads((root / 'modern/versions.json').read_text())['kernel']
kernel = root / 'kernel' / ('linux-' + version)
if not kernel.exists():
    subprocess.run(['python3', str(root / 'modern/prepare.py')], check=True)
tests = root / 'modern/tests/irq'
os.environ.setdefault('TMPDIR', '/tmp')  # Docker /dev/shm is normally noexec.
output = root / 'runtime/irq-kunit'
output.mkdir(parents=True, exist_ok=True)
reports = root / 'runtime/reports'
reports.mkdir(parents=True, exist_ok=True)
report_path = reports / 'irq-mapping-kunit.json'
report_path.unlink(missing_ok=True)
for name in ('cnc-irq.c',):
    shutil.copy2(root / 'modern/overlay/drivers/celestial' / name, kernel / 'drivers/celestial' / name)
shutil.copy2(root / 'modern/overlay/drivers/celestial/peripheral/cnc-gpio-events.h',
             kernel / 'drivers/celestial/peripheral/cnc-gpio-events.h')
shutil.copy2(tests / 'cnc-irq-test.c', kernel / 'lib/kunit/cnc-irq-test.c')
shutil.copy2(tests / 'cnc-gpio-frontend-test.c', kernel / 'lib/kunit/cnc-gpio-frontend-test.c')
gpio_source = (root / 'modern/overlay/drivers/celestial/peripheral/cnc18xx_gpio.c').read_text()
def section(start, end):
    return gpio_source[gpio_source.index(start):gpio_source.index(end)]
def function(signature):
    start = gpio_source.index(signature)
    return gpio_source[start:gpio_source.index('\n}', start) + 3]
gpio_slice = '#define CONFIG_MACH_CELESTIAL_CNC1800L 1\n#define CONFIG_GPIO_INTERRUPT_SUPPORT 1\n'
gpio_slice += section('#define CMD_READ_GPIO', '#define GPIO_PINMUXA')
gpio_slice += section('typedef struct gpio_devs', 'static struct class *cnc18xx_gpio_class;')
gpio_slice += '\nstatic int gpio_nr_devs=GPIO_NR_DEVS;\nstruct gpio_devs *gpio_devices;\nstatic DEFINE_MUTEX(gpio_open_lock);\nstatic bool gpio_ready;\n'
for signature in ('static int\ncnc_gpio_open(', 'static int\ncnc_gpio_close ',
                  'static ssize_t\ncnc_gpio_write(', 'static int gpio_proc_write(',
                  'static ssize_t\ncnc_gpio_read(', 'static int cnc_gpio_command(', 'static int\ncnc_gpio_ioctl('):
    gpio_slice += function(signature) + '\n'
(kernel / 'lib/kunit/cnc-gpio-frontend-slice.h').write_text(gpio_slice)
shutil.copy2(tests / 'Kconfig', kernel / 'lib/kunit/Kconfig.cnc-irq')
for relative, rule in (
    ('lib/kunit/Kconfig', '\nsource "lib/kunit/Kconfig.cnc-irq"\n'),
    ('lib/kunit/Makefile', '\nobj-$(CONFIG_CNC_IRQ_KUNIT_TEST) += cnc-irq-test.o\n'),
    ('lib/kunit/Makefile', '\nobj-$(CONFIG_CNC_IRQ_KUNIT_TEST) += cnc-gpio-frontend-test.o\n')):
    path = kernel / relative
    text = path.read_text()
    if rule not in text:
        path.write_text(text + rule)
command = ['python3', 'tools/testing/kunit/kunit.py', 'run', '--arch=um',
           '--kunitconfig=' + str(tests / 'kunitconfig'), '--build_dir=' + str(output),
           '--jobs=' + os.environ.get('KERNEL_JOBS', '2'), '--timeout=60',
           '--json=' + str(output / 'results.json'), 'cnc1800l-*']
result = subprocess.run(command, cwd=kernel)
if result.returncode:
    raise SystemExit(result.returncode)
kunit_results = json.loads((output / 'results.json').read_text())
summary = kunit_results['misc']
assert summary['passed'] > 0 and summary['passed'] == summary['tests'], summary
assert not any(summary[name] for name in ('failed', 'crashed', 'skipped', 'errors')), summary
test_archive = (output / 'usr/initramfs_inc_data').read_bytes()
assert test_archive.startswith(b'\xfd7zXZ\0') and test_archive[7] == 1
assert test_archive in (output / 'linux').read_bytes(), 'Test initramfs is not embedded in the booted UML image'
report = {
    'kernel': version,
    'scope': 'real Linux IRQ core and actual GPIO frontend usercopy/locks under UML; synthetic hardware accessors',
    'hardware_tested': False, 'main_application_started': False,
    'test_initramfs_format': 'xz/crc32, Kbuild 1 MiB dictionary',
    'test_initramfs_sha256': hashlib.sha256(test_archive).hexdigest(),
    'sources_sha256': {str(p.relative_to(root)): hashlib.sha256(p.read_bytes()).hexdigest()
                       for p in [root / 'modern/overlay/drivers/celestial/cnc-irq.c',
                                 root / 'modern/overlay/drivers/celestial/peripheral/cnc-gpio-events.h'] +
                       [root / 'modern/overlay/drivers/celestial/peripheral/cnc18xx_gpio.c'] +
                       [p for p in sorted(tests.glob('*')) if p.is_file()]},
    'kunit_results': kunit_results,
}
report_path.write_text(json.dumps(report, indent=2) + '\n')

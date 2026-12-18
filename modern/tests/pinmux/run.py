#!/usr/bin/env python3
"""Complete retained pinmux driver with real Linux regmap, procfs and VFS."""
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
tests = root / 'modern/tests/pinmux'
output = root / 'runtime/pinmux-kunit'
output.mkdir(parents=True, exist_ok=True)
reports = root / 'runtime/reports'
reports.mkdir(parents=True, exist_ok=True)
report = reports / 'pinmux-kunit.json'
report.unlink(missing_ok=True)
relative = 'arch/arm/mach-celestial/cnc1800l_mux.c'
header = 'arch/arm/mach-celestial/include/mach/mux.h'
compat = 'drivers/celestial/cnc-compat.c'
native = 'drivers/gpio/gpio-cnc1800l.c'
gpio_header = 'include/linux/cnc1800l-gpio.h'
batch_header = 'include/linux/cnc1800l-pinmux.h'
video = 'drivers/celestial/video/cnc1800l_video.c'
dts = 'arch/arm/boot/dts/celestial/cnc1800l-dsm232.dts'
for name in (relative, header, compat, dts, native, gpio_header, batch_header, video):
    assert (root / 'modern/overlay' / name).read_bytes() == (kernel / name).read_bytes(), name
node = re.search(r'pinmux_syscon: [^{]+\{([^}]+)\}', (kernel / dts).read_text()).group(1)
assert re.search(r'reg-io-width\s*=\s*<2>;', node)
text = (kernel / native).read_text()
(kernel / 'lib/kunit/cnc-pinmux-native.h').write_text(text[text.index('struct cnc_gpio {'):text.index('static void cnc_irq_mask(')])
text = (kernel / video).read_text()
case = text[text.index('case CSVID_IOC_SET_VIB_PINMUX:'):text.index('case CSVID_IOC_RELOAD_FIRMWARE:')]
command = next(line for line in (kernel / 'drivers/celestial/video/cnc1800l_video.h').read_text().splitlines()
               if line.startswith('#define CSVID_IOC_SET_VIB_PINMUX '))
(kernel / 'lib/kunit/cnc-pinmux-video.h').write_text(command + '\nstatic int video_vib_ioctl(unsigned long arg) {\n switch (CSVID_IOC_SET_VIB_PINMUX) {\n' + case + '\n }\n return 0;\n}\n')
source = (kernel / relative).read_text()
body = source[source.index('#define PINMUX_READ'):source.index('module_init(cnc18xx_pinmux_init);')]
(kernel / 'lib/kunit/cnc-pinmux-body.h').write_text(source[:source.index('#include')] + body.replace('__init', '').replace('__exit', ''))
binding = 'pinmux_major = 0; pinmux_nr_devs = PINMUX_NR_DEVS;\n'
binding += 'rc_base = (u16 *)model->fpc; fpc_base = (u16 *)model->fpc;\n'
raw_gpio = bool(re.search(r'volatile\s+unsigned\s+int\s*\*\s*gpio_base\b', body))
if raw_gpio:
    binding += 'gpio_base = model->gpio;\n'
binding += 'pinmux_regs = model->map;\n' if 'pinmux_regs' in body else 'pinmux_base = (u16 *)model->registers;\n'
(kernel / 'lib/kunit/cnc-pinmux-bind.h').write_text(binding)
(kernel / 'lib/kunit/cnc-pinmux-unbind.h').write_text(
    'rc_base = fpc_base = NULL;\n' + ('gpio_base = NULL;\n' if raw_gpio else '') +
    ('pinmux_regs = NULL;\n' if 'pinmux_regs' in body else 'pinmux_base = NULL;\n'))
shutil.copy2(kernel / header, kernel / 'lib/kunit/cnc-pinmux-types.h')
text = (kernel / compat).read_text()
start = text.index('/* Original pinmux/GPIO')
end = text.index('static ssize_t cnc_proc_read(')
(kernel / 'lib/kunit/cnc-pinmux-status.h').write_text(text[start:end])
(kernel / 'lib/kunit/cnc-pinmux-proc.h').write_text(text[text.index('struct cnc_proc {'):start] + text[end:])
text = (kernel / 'drivers/celestial/cnc-compat.h').read_text()
(kernel / 'lib/kunit/cnc-pinmux-compat.h').write_text(text[text.index('#define CNC_IOCTL_WRAPPER('):text.rindex('#endif')])
vendor = root / 'modern/vendor-original' / relative
vendor_header = root / 'modern/vendor-original' / header
vendor_gpio = root / 'modern/vendor-original/drivers/celestial/peripheral/cnc18xx_gpio.c'
manifest = {entry['path']: entry['sha256'] for entry in json.loads((root / 'modern/vendor-source-manifest.json').read_text())['files']}
for p in (vendor, vendor_header, vendor_gpio):
    assert hashlib.sha256(p.read_bytes()).hexdigest() == manifest[str(p.relative_to(root / 'modern/vendor-original'))]
assert (kernel / header).read_text().split('/* function declaration')[0] == vendor_header.read_text().split('/* function declaration')[0], 'SDK enum/type definitions changed'
text = vendor.read_text()
definitions = lambda value: dict(re.findall(r'^#define\s+(\w+)\s+(\S+)', value, re.M))
saved, current = definitions(text), definitions(source)
for name in saved:
    if name.startswith('REG_PINMUX_') or name in ('REG_GPIO_SWPORTA_DDR', 'FPC_LED_CNTL_H', 'FPC_KEYSCAN_CNTL_L'):
        assert saved[name] == current[name], 'SDK register definition changed: ' + name
sdk = text[text.index('int cnc_gpio_register_module_set('):text.index('EXPORT_SYMBOL(pinmux_update_fpc_status);')]
sdk = re.sub(r'\b(pinmux_\w+|cnc_gpio_register_module_set|gpio_configure_status_bit|gpio_base|rc_base|fpc_base)\b', r'sdk_\1', sdk)
sdk = ''.join('int ' + name + '(' + args + ');\n' for name, args in
              re.findall(r'(?m)^ ?int\s+(\w+)\s*\(([^)]*)\)', sdk)) + sdk
(kernel / 'lib/kunit/cnc-pinmux-sdk.h').write_text(sdk)
gpio_source = vendor_gpio.read_text()
start = gpio_source.index('int\ngpio_hw_set_direct(')
direction = gpio_source[start:gpio_source.index('\n}', start) + 3]
gpio_definitions = {}
for name in ('GPIO_READ', 'GPIO_WRITE', 'GPIO_NR_DEVS', 'REG_GPIO_SWPORTA_DDR', 'REG_GPIO_SWPORTB_DDR'):
    value = re.search(r'^#define\s+' + name + r'\s+(\S+)', gpio_source, re.M).group(1)
    gpio_definitions[name] = value
assert gpio_definitions['GPIO_NR_DEVS'] == '64'
assert gpio_definitions['REG_GPIO_SWPORTA_DDR'] == '0x24' and gpio_definitions['REG_GPIO_SWPORTB_DDR'] == '0x38'
gpio_sdk = 'static DEFINE_SPINLOCK(sdk_gpio_direction_lock);\n'
for name, value in gpio_definitions.items():
    gpio_sdk += '#define SDK_' + name + ' ' + value + '\n'
    direction = re.sub(r'\b' + name + r'\b', 'SDK_' + name, direction)
direction = direction.replace('gpio_lock', 'sdk_gpio_direction_lock').replace('gpio_base', 'sdk_gpio_base').replace('gpio_hw_set_direct', 'sdk_gpio_hw_set_direct')
(kernel / 'lib/kunit/cnc-pinmux-sdk-gpio.h').write_text(gpio_sdk + 'static ' + direction)
shutil.copy2(tests / 'cnc-pinmux-test.c', kernel / 'lib/kunit/cnc-pinmux-test.c')
shutil.copy2(tests / 'Kconfig', kernel / 'lib/kunit/Kconfig.cnc-pinmux')
for name, rule in (
    ('lib/kunit/Kconfig', '\nsource "lib/kunit/Kconfig.cnc-pinmux"\n'),
    ('lib/kunit/Makefile', '\nobj-$(CONFIG_CNC_PINMUX_KUNIT_TEST) += cnc-pinmux-test.o\n')):
    p = kernel / name
    text = p.read_text()
    if rule not in text:
        p.write_text(text + rule)
os.environ.setdefault('TMPDIR', '/tmp')
subprocess.run(['python3', 'tools/testing/kunit/kunit.py', 'run', '--arch=um',
                '--kunitconfig=' + str(tests / 'kunitconfig'), '--build_dir=' + str(output),
                '--jobs=' + os.environ.get('KERNEL_JOBS', '2'), '--timeout=60',
                '--json=' + str(output / 'results.json'), 'cnc1800l-pinmux*'], cwd=kernel, check=True)
result = json.loads((output / 'results.json').read_text())
configuration = (output / '.config').read_text()
locking = {name: 'CONFIG_' + name + '=y\n' in configuration
           for name in ('PROVE_LOCKING', 'DEBUG_ATOMIC_SLEEP')}
assert all(locking.values()), locking
summary = result['misc']
assert summary['passed'] == summary['tests'] and summary['passed'] >= 17
assert not any(summary[n] for n in ('failed', 'crashed', 'skipped', 'errors'))
log = (output / 'test.log').read_text()
for marker in ('WARNING:', 'BUG:', 'Oops:', 'Kernel panic'):
    assert marker not in log, marker
sdk_cases = re.findall(r'Pinmux SDK reference cases: (\d+)', log)
assert sdk_cases == ['1372'], sdk_cases
assert re.findall(r'Pinmux SDK corrected cases: (\d+)', log) == ['28']
assert re.findall(r'Pinmux registration failure stages: (\d+)', log) == ['7']
paths = [root / 'modern/versions.json', vendor, vendor_header, vendor_gpio]
for name in (relative, header, compat, dts, native, gpio_header, batch_header, video, 'drivers/celestial/video/cnc1800l_video.h', 'drivers/celestial/cnc-compat.h'):
    paths += [root / 'modern/overlay' / name, kernel / name]
paths += [p for p in tests.glob('*') if p.is_file()]
paths += [p for p in (kernel / 'drivers/base/regmap').glob('*') if p.suffix in ('.c', '.h')]
paths += [p for p in (kernel / 'drivers/gpio').glob('*') if p.suffix in ('.c', '.h')]
paths += [kernel / 'include/linux/gpio' / p for p in ('consumer.h', 'driver.h', 'machine.h')]
paths += [kernel / p for p in ('fs/char_dev.c', 'fs/proc/generic.c', 'fs/proc/inode.c', 'include/linux/regmap.h')]
record = {'kernel': version, 'hardware_tested': False, 'main_application_started': False,
          'kernel_lock_checks': locking,
          'sdk_reference_cases': int(sdk_cases[0]),
          'sdk_compatible_cases': 1344, 'sdk_corrected_cases': 28,
          'vib_pin_reference': 'SDK mux.h and enable_gpio identify GPIO40..63; manifest-checked original GPIO direction C body independently builds their Port-B input image',
          'registration_failure_stages': 7,
          'syscon_reg_io_width': 2,
          'scope': 'complete retained pinmux driver and native GPIO accessor/descriptor-claim bodies with real Linux gpiolib, regmap, class/cdev/device/procfs and VFS; production VIB ioctl case with clock/delay fixtures; manifest-checked original SDK mux and GPIO direction C references, 24 SDIO and four VIB corrected snapshots; DVIO lifetime/exclusion and competing kernel threads with RAM register/FPC/GPIO storage and resource/bus errors; syscon lookup and mapping fixtures, no native DT probe, general pinctrl arbitration, electrical VIB/HDMI/Wi-Fi operation or main-app startup proof',
          'test_kernel_sha256': hashlib.sha256((output / 'linux').read_bytes()).hexdigest(),
          'test_config_sha256': hashlib.sha256((output / '.config').read_bytes()).hexdigest(),
          'raw_kernel_log_sha256': hashlib.sha256((output / 'test.log').read_bytes()).hexdigest(),
          'sources_sha256': {str(p.relative_to(root)): hashlib.sha256(p.read_bytes()).hexdigest() for p in sorted(set(paths))},
          'kunit_results': result}
report.write_text(json.dumps(record, indent=2) + '\n')
print('PASS: complete pinmux integration:', summary)

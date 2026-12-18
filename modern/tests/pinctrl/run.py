#!/usr/bin/env python3
"""Native pinctrl, production GPIO/IRQ and legacy mux gate on real Linux."""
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
tests = root / 'modern/tests/pinctrl'
output = root / 'runtime/pinctrl-kunit'
output.mkdir(parents=True, exist_ok=True)
report_path = root / 'runtime/reports/pinctrl-kunit.json'
report_path.unlink(missing_ok=True)
provider = 'arch/arm/mach-celestial/pinctrl-cnc1800l.c'
native = 'drivers/gpio/gpio-cnc1800l.c'
legacy = 'arch/arm/mach-celestial/cnc1800l_mux.c'
types = 'arch/arm/mach-celestial/include/mach/mux.h'
paths = []
for name in (provider, native, legacy, types, 'include/linux/cnc1800l-pinmux.h',
             'include/linux/cnc1800l-gpio.h', 'arch/arm/boot/dts/celestial/cnc1800l-dsm232.dts'):
    assert (root / 'modern/overlay' / name).read_bytes() == (kernel / name).read_bytes(), name
    paths += [root / 'modern/overlay' / name, kernel / name]
text = (kernel / provider).read_text()
(kernel / 'lib/kunit/cnc-pinctrl-provider.h').write_text(text[text.index('struct cnc_mux_group {'):text.index('static const struct of_device_id')])
text = (kernel / native).read_text()
(kernel / 'lib/kunit/cnc-pinctrl-gpio.h').write_text(text[text.index('struct cnc_gpio {'):text.index('static void cnc_irq_mask(')])
text = (kernel / legacy).read_text()
helpers = ''
for signature in ('static int pinmux_apply_regs(', 'int pinmux_enable_gpio(', 'int pinmux_enable_i2c(', 'int pinmux_enable_uart(',
                  'int pinmux_enable_spi(', 'int pinmux_enable_smi(', 'int pinmux_set_dac1mode('):
    start = text.index(signature)
    helpers += text[start:text.index('\n}', start) + 3]
(kernel / 'lib/kunit/cnc-pinctrl-legacy.h').write_text(helpers)
shutil.copy2(kernel / types, kernel / 'lib/kunit/cnc-pinctrl-types.h')
vendor = root / 'modern/vendor-original' / legacy
vendor_types = root / 'modern/vendor-original' / types
manifest = {e['path']:e['sha256'] for e in json.loads((root / 'modern/vendor-source-manifest.json').read_text())['files']}
for p in (vendor, vendor_types):
    assert hashlib.sha256(p.read_bytes()).hexdigest() == manifest[str(p.relative_to(root / 'modern/vendor-original'))]
    paths.append(p)
assert (kernel / types).read_text().split('/* function declaration')[0] == vendor_types.read_text().split('/* function declaration')[0]
text = vendor.read_text()
sdk = text[text.index('int cnc_gpio_register_module_set('):text.index('EXPORT_SYMBOL(pinmux_update_fpc_status);')]
sdk = re.sub(r'\b(pinmux_\w+|cnc_gpio_register_module_set|gpio_configure_status_bit|gpio_base|rc_base|fpc_base)\b', r'sdk_\1', sdk)
sdk = ''.join('int '+n+'('+a+');\n' for n,a in re.findall(r'(?m)^ ?int\s+(\w+)\s*\(([^)]*)\)',sdk)) + sdk
(kernel / 'lib/kunit/cnc-pinctrl-sdk.h').write_text(sdk)
shutil.copy2(tests / 'test.c', kernel / 'lib/kunit/cnc-pinctrl-test.c')
shutil.copy2(tests / 'Kconfig', kernel / 'lib/kunit/Kconfig.cnc-pinctrl')
for name, rule in (('lib/kunit/Kconfig', '\nsource "lib/kunit/Kconfig.cnc-pinctrl"\n'),
                   ('lib/kunit/Makefile', '\nobj-$(CONFIG_CNC_PINCTRL_KUNIT_TEST) += cnc-pinctrl-test.o\n')):
    p=kernel/name
    if rule not in p.read_text(): p.write_text(p.read_text()+rule)
subprocess.run(['python3','tools/testing/kunit/kunit.py','run','--arch=um',
    '--kunitconfig='+str(tests/'kunitconfig'),'--build_dir='+str(output),
    '--jobs='+os.environ.get('KERNEL_JOBS','2'),'--timeout=60',
    '--json='+str(output/'results.json'),'cnc1800l-pinctrl*'], cwd=kernel, check=True)
results=json.loads((output/'results.json').read_text())
summary=results['misc']
assert summary['passed']==summary['tests'] and summary['passed']>=11
assert not any(summary[k] for k in ('failed','crashed','skipped','errors'))
log=(output/'test.log').read_text()
assert all(n not in log for n in ('WARNING:','BUG:','Oops:','Kernel panic'))
assert re.findall(r'Native mux SDK snapshots: (\d+)',log)==['24']
config=(output/'.config').read_text()
assert all('CONFIG_'+n+'=y\n' in config for n in ('PROVE_LOCKING','DEBUG_ATOMIC_SLEEP','PINCTRL','PINMUX'))
paths += [p for p in tests.iterdir() if p.is_file()]
for directory in ('drivers/pinctrl','drivers/gpio','drivers/base/regmap'):
    paths += [p for p in (kernel/directory).glob('*') if p.suffix in ('.c','.h')]
paths += [kernel/'include/linux/pinctrl'/n for n in ('pinctrl.h','pinmux.h','consumer.h','machine.h')]
record={'kernel':version,'hardware_tested':False,'main_application_started':False,
    'sdk_reference_cases':24,'batch_fault_points':12,
    'kernel_lock_checks':{'PROVE_LOCKING':True,'DEBUG_ATOMIC_SLEEP':True},
    'scope':'complete production pinctrl provider/probe, single and batched legacy write gates and actual GPIO/IRQ resource/accessor code; real Linux pinctrl/pinmux mapping and states, gpiolib, descriptor and IRQ resources, regmap, device/devres and competing kernel threads; actual GPIO/I2C/UART/SPI/SMI/DAC helper bodies and 24 manifest-checked SDK C final-register snapshots; full preflight, repeated-register coalescing, 12 read/write/refused-write/after-effect errors, masked rollback and retained uncertain-group exclusion until confirmed retry; RAM MMIO and syscon lookup fixtures; DT parser tested directly, no native DT bus probing or electrical effects; DVIO retains its separate existing arbiter',
    'sources_sha256':{str(p.relative_to(root)):hashlib.sha256(p.read_bytes()).hexdigest() for p in sorted(set(paths))},
    'test_kernel_sha256':hashlib.sha256((output/'linux').read_bytes()).hexdigest(),
    'test_config_sha256':hashlib.sha256((output/'.config').read_bytes()).hexdigest(),
    'raw_kernel_log_sha256':hashlib.sha256((output/'test.log').read_bytes()).hexdigest(),
    'kunit_results':results}
report_path.parent.mkdir(parents=True,exist_ok=True)
report_path.write_text(json.dumps(record,indent=2)+'\n')
print('PASS: native/legacy pinctrl:',summary)

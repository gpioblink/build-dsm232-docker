#!/usr/bin/env python3
"""Full CNC USB glue, real OF population/platform/regmap and EHCI reset wrapper."""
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
tests = root / 'modern/tests/usb'
output = root / 'runtime/usb-kunit'
output.mkdir(parents=True, exist_ok=True)
report = root / 'runtime/reports/usb-kunit.json'
report.unlink(missing_ok=True)
relative = 'drivers/usb/host/cnc1800l-usb.c'
dts = 'arch/arm/boot/dts/celestial/cnc1800l-dsm232.dts'
for name in (relative, dts):
    assert (root / 'modern/overlay' / name).read_bytes() == (kernel / name).read_bytes(), name
source = (kernel / relative).read_text()
body = re.sub(r'(?m)^#include[^\n]*\n', '', source)
body = re.sub(r'(?m)^(?:module_platform_driver|MODULE_\w+)\([^\n]*\);\s*$', '', body)
body = body.replace('ret = cnc_usb_populate(pdev);', 'ret = populate(pdev);')
(kernel / 'lib/kunit/cnc-usb-body.h').write_text(body)

def function(source, signature):
    start = source.index(signature)
    return source[start:source.index('\n}', start) + 3]

core = kernel / 'drivers/usb/host/ehci-platform.c'
(kernel / 'lib/kunit/cnc-usb-reset-wrapper.h').write_text(
    re.search(r'^#define BCM_USB_FIFO_THRESHOLD[^\n]*', core.read_text(), re.M)[0] + '\n' +
    function(core.read_text(), 'static int ehci_platform_reset('))
vendor_root = root / 'modern/vendor-original'
names = ('drivers/usb/host/ehci-cnc18xx.c', 'drivers/usb/host/ohci-cnc18xx.c',
         'arch/arm/mach-celestial/cnc1800l_power_clk.c',
         'arch/arm/mach-celestial/include/mach/cnc1800l_power_clk.h')
manifest = {e['path']:e['sha256'] for e in json.loads((root / 'modern/vendor-source-manifest.json').read_text())['files']}
for name in names:
    assert hashlib.sha256((vendor_root / name).read_bytes()).hexdigest() == manifest[name]
sdk = function((vendor_root / names[0]).read_text(), 'static int usb_hcd_cnc18xx_make_hc(')
source = (vendor_root / names[2]).read_text()
for name in ('clock_usb_reset', 'clock_usb1phy_bypassenable', 'clock_usb1phy_bypassdisable'):
    sdk += function(source, 'void ' + name + '(').replace('void ' + name + '(', 'static void ' + name + '(', 1)
sdk = re.sub(r'\b(usb_hcd_cnc18xx_make_hc|clock_usb_reset|clock_usb1phy_bypassenable|clock_usb1phy_bypassdisable)\b', r'sdk_\1', sdk)
(kernel / 'lib/kunit/cnc-usb-sdk.h').write_text(sdk)
shutil.copy2(vendor_root / names[3], kernel / 'lib/kunit/cnc-usb-sdk-clocks.h')
subprocess.run(['dtc', '-I', 'dts', '-O', 'dtb', '-o', str(output / 'model.dtb'), str(tests / 'model.dts')], check=True)
blob = (output / 'model.dtb').read_bytes()
(kernel / 'lib/kunit/cnc-usb-tree.h').write_text('static const u8 usb_model_tree[] __aligned(8) = {\n' +
    ','.join(str(b) for b in blob) + '\n};\n')
text = (kernel / dts).read_text()
for block in ('compatible = "celestial,cnc1800l-usb-host";', 'compatible = "generic-ehci";',
              'reg = <0x80200000 0x1000>;', 'interrupts = <22>;', 'companion = <&ohci>;',
              'compatible = "generic-ohci";', 'reg = <0x80210000 0x1000>;', 'interrupts = <27>;'):
    assert block in text, block
shutil.copy2(tests / 'test.c', kernel / 'lib/kunit/cnc-usb-test.c')
shutil.copy2(tests / 'Kconfig', kernel / 'lib/kunit/Kconfig.cnc-usb')
for name, rule in (('lib/kunit/Kconfig', '\nsource "lib/kunit/Kconfig.cnc-usb"\n'),
                   ('lib/kunit/Makefile', '\nobj-$(CONFIG_CNC_USB_KUNIT_TEST) += cnc-usb-test.o\n')):
    p = kernel / name
    if rule not in p.read_text(): p.write_text(p.read_text() + rule)
subprocess.run(['python3', 'tools/testing/kunit/kunit.py', 'run', '--arch=um',
    '--kunitconfig=' + str(tests / 'kunitconfig'), '--build_dir=' + str(output),
    '--jobs=' + os.environ.get('KERNEL_JOBS', '2'), '--timeout=60',
    '--json=' + str(output / 'results.json'), 'cnc1800l-usb*'], cwd=kernel, check=True)
results = json.loads((output / 'results.json').read_text())
summary = results['misc']
assert summary['passed'] == summary['tests'] and summary['passed'] >= 11
assert not any(summary[n] for n in ('failed', 'crashed', 'skipped', 'errors'))
log = (output / 'test.log').read_text()
assert not any(n in log for n in ('WARNING:', 'BUG:', 'Oops:', 'Kernel panic'))
assert re.findall(r'SDK USB start/stop snapshots: (\d+)', log) == ['64']
assert re.findall(r'SDK EHCI mode vectors: (\d+)', log) == ['256']
assert re.findall(r'USB regmap fault vectors: (\d+)', log) == ['11']
assert re.findall(r'USB child registration failure stages: (\d+)', log) == ['5']
assert '# CONFIG_SYSFS is not set\n' in (output / '.config').read_text()
config = (output / '.config').read_text()
assert all('CONFIG_' + n + '=y\n' in config for n in ('USB', 'OF_FLATTREE', 'PROVE_LOCKING', 'DEBUG_ATOMIC_SLEEP'))
assert 'CONFIG_OF_DYNAMIC=y\n' not in config and 'CONFIG_OF_DYNAMIC=m\n' not in config
for name in ('USB_EHCI_HCD', 'USB_OHCI_HCD'):
    assert '# CONFIG_' + name + ' is not set\n' in config
sources = [root / 'modern/versions.json', core] + [vendor_root / name for name in names]
for name in (relative, dts): sources += [root / 'modern/overlay' / name, kernel / name]
sources += [p for p in tests.iterdir() if p.is_file()]
for directory in ('drivers/of', 'drivers/base/regmap', 'drivers/usb/core'):
    sources += [p for p in (kernel / directory).iterdir() if p.suffix in ('.c', '.h')]
sources += [kernel / name for name in ('drivers/base/platform.c', 'drivers/base/core.c', 'drivers/base/dd.c',
    'include/linux/of.h', 'include/linux/of_platform.h', 'include/linux/of_device.h', 'include/linux/of_irq.h', 'include/linux/dma-mapping.h', 'include/linux/usb/ehci_def.h', 'include/linux/usb.h', 'include/linux/usb/hcd.h',
    'include/linux/usb/ehci_pdriver.h', 'drivers/usb/host/ehci.h')]
record = {'kernel':version, 'hardware_tested':False, 'main_application_started':False,
    'sdk_start_stop_snapshots':64, 'sdk_ehci_mode_vectors':256, 'regmap_fault_vectors':11, 'child_registration_failure_stages':5,
    'hcd_enumeration_tested':False, 'usb_data_transfers_tested':False,
    'kernel_lock_checks':{'PROVE_LOCKING':True, 'DEBUG_ATOMIC_SLEEP':True},
    'scope':'complete CNC USB parent probe/remove and actual EHCI platform reset wrapper; real Linux regmap, detached minimal FDT unflattening, address/resource translation, platform binding, OF child allocation/data-copy/add/find/depopulate and USB HCD allocation/free. No global DT replacement. Synthetic syscon lookup/registers/delay, usb_disabled query and HCD MMIO; EHCI setup is an explicit delegate fixture and host drivers are disabled. Missing-leaf failure is modeled by real child destruction after actual registration. Five allocation/data-copy/add error results are injected; successful calls are real Linux. Detached nodes have no sysfs attachment and SYSFS is disabled. Parent probe deferral is suppressed only by the fixture platform-driver flag for deterministic retries. No native full-DT boot, HCD/controller/root-hub or device enumeration, USB DMA/data/electrical transfer, input or application startup proof',
    'test_kernel_sha256':hashlib.sha256((output / 'linux').read_bytes()).hexdigest(),
    'test_config_sha256':hashlib.sha256((output / '.config').read_bytes()).hexdigest(),
    'raw_kernel_log_sha256':hashlib.sha256((output / 'test.log').read_bytes()).hexdigest(),
    'sources_sha256':{str(p.relative_to(root)):hashlib.sha256(p.read_bytes()).hexdigest() for p in sorted(set(sources))},
    'kunit_results':results}
report.parent.mkdir(parents=True, exist_ok=True)
report.write_text(json.dumps(record, indent=2) + '\n')
print('PASS: CNC USB parent/OF/SDK integration:', summary)

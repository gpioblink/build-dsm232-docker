#!/usr/bin/env python3
"""CNC init/ios and complete DW host through real Linux MMC, DMA and IRQ APIs."""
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
if not kernel.exists():
    subprocess.run(['python3', str(root / 'modern/prepare.py')], check=True)
tests = root / 'modern/tests/sdio'
output = root / 'runtime/sdio-kunit'
output.mkdir(parents=True, exist_ok=True)
reports = root / 'runtime/reports'
reports.mkdir(parents=True, exist_ok=True)
report = reports / 'sdio-kunit.json'
report.unlink(missing_ok=True)
relative = 'drivers/mmc/host/dw_mmc-cnc1800l.c'
assert (root / 'modern/overlay' / relative).read_bytes() == (kernel / relative).read_bytes(), 'Sync the saved CNC source before testing'
dts = 'arch/arm/boot/dts/celestial/cnc1800l-dsm232.dts'
assert (root / 'modern/overlay' / dts).read_bytes() == (kernel / dts).read_bytes()
node = re.search(r'pinmux_syscon: [^{]+\{([^}]+)\}', (kernel / dts).read_text()).group(1)
assert re.search(r'reg-io-width\s*=\s*<2>;', node)


def function(source, signature):
    start = source.index(signature)
    return source[start:source.index('\n}', start) + 3]


port = (kernel / relative).read_text()
(kernel / 'lib/kunit/cnc-sdio-init.h').write_text(
    '\n'.join(line for line in port.splitlines() if line.startswith('#define CNC_CLKSEL')) + '\n' +
    function(port, 'static int cnc_dw_init('))
(kernel / 'lib/kunit/cnc-sdio-ios.h').write_text(function(port, 'static void cnc_dw_set_ios('))
core = kernel / 'drivers/mmc/host/dw_mmc.c'
source = core.read_text()
(kernel / 'lib/kunit/cnc-sdio-command.h').write_text(
    function(source, 'static u32 dw_mci_prepare_command(') +
    function(source, 'static u32 dw_mci_prep_stop_abort('))
host_body = source.replace('#include "dw_mmc.h"', '#include "../../drivers/mmc/host/dw_mmc.h"')
host_body = re.sub(r'^(?:MODULE_\w+|EXPORT_SYMBOL(?:_GPL)?)\([^\n]*\);\s*$', '', host_body, flags=re.M)
(kernel / 'lib/kunit/cnc-sdio-host-body.h').write_text(host_body)
(kernel / 'lib/kunit/cnc-sdio-host-compat.h').write_text(
    '#define CNC_HOST_HAS_SLOT\n' if 'struct dw_mci_slot {' in core.with_suffix('.h').read_text() else '')
shutil.copy2(tests / 'host-test.c', kernel / 'lib/kunit/cnc-sdio-host-test.c')
vendor = root / 'modern/vendor-original/drivers/mmc/host/mshci.c'
vendor_header = vendor.with_suffix('.h')
manifest = {e['path']: e['sha256'] for e in json.loads((root / 'modern/vendor-source-manifest.json').read_text())['files']}
for path in (vendor, vendor_header):
    assert hashlib.sha256(path.read_bytes()).hexdigest() == manifest[str(path.relative_to(root / 'modern/vendor-original'))]
source = vendor.read_text()
(kernel / 'lib/kunit/cnc-sdio-sdk-command.h').write_text(
    function(source, 'static u32 mshci_set_transfer_mode(') +
    function(source, 'static void mshci_send_command(struct mshci_host *host,'))
shutil.copy2(vendor_header, kernel / 'lib/kunit/cnc-sdio-sdk-host.h')
shutil.copy2(tests / 'cnc-sdio-test.c', kernel / 'lib/kunit/cnc-sdio-test.c')
shutil.copy2(tests / 'Kconfig', kernel / 'lib/kunit/Kconfig.cnc-sdio')
for relative_rule, rule in (
    ('lib/kunit/Kconfig', '\nsource "lib/kunit/Kconfig.cnc-sdio"\n'),
    ('lib/kunit/Makefile', '\nobj-$(CONFIG_CNC_SDIO_KUNIT_TEST) += cnc-sdio-test.o\n'),
    ('lib/kunit/Makefile', '\nobj-$(CONFIG_CNC_SDIO_KUNIT_TEST) += cnc-sdio-host-test.o\n')):
    path = kernel / relative_rule
    text = path.read_text()
    if rule not in text: path.write_text(text + rule)
os.environ.setdefault('TMPDIR', '/tmp')
subprocess.run(['python3', 'tools/testing/kunit/kunit.py', 'run', '--arch=um',
                '--kunitconfig=' + str(tests / 'kunitconfig'), '--build_dir=' + str(output),
                '--jobs=' + os.environ.get('KERNEL_JOBS', '2'), '--timeout=60',
                '--json=' + str(output / 'results.json'), 'cnc1800l-sdio-*'], cwd=kernel, check=True)
results = json.loads((output / 'results.json').read_text())
summary = results['misc']
assert summary['passed'] == summary['tests'] and summary['passed'] == 12
assert not any(summary[n] for n in ('failed', 'crashed', 'skipped', 'errors'))
log = (output / 'test.log').read_text()
for marker in ('WARNING:', 'BUG:', 'Oops:', 'Kernel panic'):
    assert marker not in log, marker
comparisons = re.findall(r'SDK command comparisons: (\d+)', log)
assert comparisons == ['3', '6'], comparisons
assert re.findall(r'Host PIO roundtrips: (\d+)', log) == ['13']
assert re.findall(r'Host DMA payload bytes: (\d+); descriptors: (\d+)', log) == [('65536', '16')]
for option in ('PROVE_LOCKING', 'DEBUG_ATOMIC_SLEEP', 'UML_DMA_EMULATION', 'COMMON_CLK'):
    assert 'CONFIG_' + option + '=y\n' in (output / '.config').read_text()
host_cases = {case['name'] for group in results['sub_groups'] if group['name'] == 'cnc1800l-sdio-host'
              for case in group['test_cases']}
assert host_cases == {'real_probe_and_cmd52', 'pio_short_and_odd_cmd53_roundtrips',
                     'idmac_multiblock_scatter_roundtrip', 'dma_alignment_fallback_and_crc_recovery',
                     'command_timeout_returns_error_and_next_cmd52_works',
                     'fixed_address_cmd53_keeps_mailbox_address',
                     'sdio_function_irq_masks_rearms_and_preserves_clock'}
sources = [root / 'modern/versions.json', root / 'modern/overlay' / relative,
           kernel / relative, core, core.with_suffix('.h'), vendor, vendor_header,
           root / 'modern/overlay' / dts, kernel / dts]
sources += [p for p in (kernel / 'drivers/mmc/core').glob('*') if p.suffix in ('.c', '.h')]
sources += [p for p in (kernel / 'include/linux/mmc').glob('*') if p.suffix == '.h']
sources += [p for p in (kernel / 'drivers/base/regmap').glob('*') if p.suffix in ('.c', '.h')]
sources += [kernel / 'include/linux/regmap.h']
sources += [p for directory in ('kernel/dma', 'kernel/irq', 'drivers/clk')
            for p in (kernel / directory).glob('*') if p.suffix in ('.c', '.h')]
sources += [kernel / 'drivers/base' / name for name in (
    'core.c', 'dd.c', 'platform.c', 'property.c', 'swnode.c', 'devres.c')]
sources += [kernel / 'arch/um/include/asm/dma.h']
sources += [p for p in tests.glob('*') if p.is_file()]
record = {'kernel': version, 'hardware_tested': False, 'main_application_started': False,
          'pinmux_reg_io_width': 2,
          'sdk_command_comparisons': sum(map(int, comparisons)),
          'host_integration': {'cases': 7, 'pio_roundtrips': 13, 'dma_roundtrip_bytes': 65536,
                               'dma_roundtrip_descriptors': 16, 'data_crc_errors': 1,
                               'command_timeout_status_errors': 1, 'function_irqs': 2,
                               'model_fifo_depth': 32, 'model_fifo_width_bits': 32,
                               'synthetic_card_attachment': True, 'hardware_card_enumerated': False,
                               'arm_dma_cache_coherency_tested': False},
          'kernel_lock_checks': {'PROVE_LOCKING': True, 'DEBUG_ATOMIC_SLEEP': True},
          'scope': 'complete CNC init/set_ios callbacks and complete upstream DW host body, real Linux platform binding, host probe/remove, regmap, MMC host registration/claim, request state machine, workqueues, PIO scatter iterator, coherent descriptor allocation, streaming DMA map/unmap, IRQ dispatch and SDIO CMD52/CMD53/function-IRQ APIs; original five command/init cases retain synthetic completion and nine manifest-checked SDK command comparisons; new seven host cases use synthetic MMIO/FIFO/card memory, syscon lookup/delay, DMA device actions and command/data/error/SDIO interrupt delivery. Real rescan issues GO_IDLE but all discovery protocols are disabled; fixture attaches the card/function after unsuccessful rescan. CNC platform resource mapping, DT/power/reset probing, physical enumeration/electrical transfer, ARM cache coherency, target firmware and Wi-Fi association remain untested',
          'test_kernel_sha256': hashlib.sha256((output / 'linux').read_bytes()).hexdigest(),
          'test_config_sha256': hashlib.sha256((output / '.config').read_bytes()).hexdigest(),
          'raw_kernel_log_sha256': hashlib.sha256((output / 'test.log').read_bytes()).hexdigest(),
          'sources_sha256': {str(p.relative_to(root)): hashlib.sha256(p.read_bytes()).hexdigest() for p in sorted(set(sources))},
          'kunit_results': results}
report.write_text(json.dumps(record, indent=2) + '\n')
print('PASS: CNC SDIO and full Linux DW host request/DMA/IRQ integration:', summary)

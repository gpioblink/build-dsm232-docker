#!/usr/bin/env python3
"""Run production CNC I2C transactions through real Linux adapters under UML."""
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
tests = root / 'modern/tests/i2c'
output = root / 'runtime/i2c-kunit'
output.mkdir(parents=True, exist_ok=True)
reports = root / 'runtime/reports'
reports.mkdir(parents=True, exist_ok=True)
report_path = reports / 'i2c-kunit.json'
report_path.unlink(missing_ok=True)
relative = 'drivers/i2c/busses/i2c-cnc1800l.c'
assert (root / 'modern/overlay' / relative).read_bytes() == (kernel / relative).read_bytes(), 'Prepare/sync the current I2C overlay before testing'
source = (kernel / relative).read_text()
body = source[source.index('#define IC_ENABLE'):source.index('static int cnc_i2c_probe(')]
(kernel / 'lib/kunit/cnc-i2c-body.h').write_text(body)
manifest = {entry['path']: entry['sha256'] for entry in json.loads((root / 'modern/vendor-source-manifest.json').read_text())['files']}
vendor = root / 'modern/vendor-original/drivers/celestial/peripheral/cnc18xx_i2c.c'
vendor_header = vendor.with_suffix('.h')
for path in (vendor, vendor_header):
    assert hashlib.sha256(path.read_bytes()).hexdigest() == manifest[str(path.relative_to(root / 'modern/vendor-original'))]
old = vendor.read_text()
def function(text, signature):
    start = text.index(signature)
    return text[start:text.index('\n}', start) + 3]
sdk = '''#include "cnc-i2c-sdk-regs.h"
typedef unsigned char uchar;
static unsigned int sdk_ss_high, sdk_ss_total, sdk_fs_high, sdk_fs_total;
static unsigned int sdk_previous_speed;
static unsigned char sdk_previous_chip;
#define ss_ic_sclh_cnt sdk_ss_high
#define ss_ic_scl_cnt sdk_ss_total
#define fs_ic_sclh_cnt sdk_fs_high
#define fs_ic_scl_cnt sdk_fs_total
#define previous_speed_cnt sdk_previous_speed
#define previous_chip sdk_previous_chip
#define DEBUG(...) ((void)0)
#define i2c_readw(reg,id) model_read(models[id].bus.base+(reg))
#define i2c_writew(value,reg,id) model_write(value,models[id].bus.base+(reg))
#define i2c_read sdk_read
#define i2c_write sdk_write
'''
sdk += function(old, 'static int i2c_read(') + function(old, 'static int\ni2c_write(')
for name in ('ss_ic_sclh_cnt', 'ss_ic_scl_cnt', 'fs_ic_sclh_cnt', 'fs_ic_scl_cnt',
             'previous_speed_cnt', 'previous_chip', 'DEBUG', 'i2c_readw', 'i2c_writew', 'i2c_read', 'i2c_write'):
    sdk += '\n#undef ' + name
(kernel / 'lib/kunit/cnc-i2c-sdk.h').write_text(sdk + '\n')
shutil.copy2(vendor_header, kernel / 'lib/kunit/cnc-i2c-sdk-regs.h')
shutil.copy2(tests / 'cnc-i2c-test.c', kernel / 'lib/kunit/cnc-i2c-test.c')
shutil.copy2(tests / 'Kconfig', kernel / 'lib/kunit/Kconfig.cnc-i2c')
for relative_rule, rule in (
    ('lib/kunit/Kconfig', '\nsource "lib/kunit/Kconfig.cnc-i2c"\n'),
    ('lib/kunit/Makefile', '\nobj-$(CONFIG_CNC_I2C_KUNIT_TEST) += cnc-i2c-test.o\n')):
    path = kernel / relative_rule
    text = path.read_text()
    if rule not in text: path.write_text(text + rule)
os.environ.setdefault('TMPDIR', '/tmp')
subprocess.run(['python3', 'tools/testing/kunit/kunit.py', 'run', '--arch=um',
                '--kunitconfig=' + str(tests / 'kunitconfig'), '--build_dir=' + str(output),
                '--jobs=' + os.environ.get('KERNEL_JOBS', '2'), '--timeout=60',
                '--json=' + str(output / 'results.json'), 'cnc1800l-i2c-*'], cwd=kernel, check=True)
results = json.loads((output / 'results.json').read_text())
summary = results['misc']
assert summary['passed'] == summary['tests'] and summary['passed'] >= 9
assert not any(summary[name] for name in ('failed', 'crashed', 'skipped', 'errors'))
log = (output / 'test.log').read_text()
for marker in ('WARNING:', 'BUG:', 'Oops:', 'Kernel panic'):
    assert marker not in log, 'Kernel diagnostic: ' + marker
scenarios = re.findall(r'SDK reference scenarios: (\d+)', log)
assert scenarios == ['40'], 'Missing executed SDK reference comparisons'
sources = [root / 'modern/overlay' / relative, kernel / relative, vendor, vendor_header,
           root / 'modern/versions.json', kernel / 'include/linux/i2c.h',
           root / 'modern/overlay/include/linux/i2c-cnc1800l.h',
           kernel / 'include/linux/i2c-cnc1800l.h']
sources += [p for p in (kernel / 'drivers/i2c').glob('*') if p.is_file() and p.suffix in ('.c', '.h')]
sources += list((kernel / 'kernel/locking').glob('rtmutex*'))
sources += [p for p in sorted(tests.glob('*')) if p.is_file()]
report = {
    'kernel': version, 'hardware_tested': False, 'main_application_started': False,
    'scope': 'complete production CNC I2C transaction/recovery/native-xfer/legacy-xfer bodies and actual Linux I2C adapter registration, transfer, arbitration retry and RT-mutex bus locking; queued MMIO/controller fixture, synthetic read bytes; no physical bus/slave/IRQ/pinmux/probe test',
    'sdk_reference_scenarios': int(scenarios[0]),
    'sdk_reference_scope': 'verbatim manifest-checked vendor read/write C bodies, executed under little-endian UML with MMIO substitutes; compare all command words, integer speed timing and read bytes for two buses/two speeds/zero-to-four address bytes/read-write',
    'test_kernel_sha256': hashlib.sha256((output / 'linux').read_bytes()).hexdigest(),
    'test_config_sha256': hashlib.sha256((output / '.config').read_bytes()).hexdigest(),
    'raw_kernel_log_sha256': hashlib.sha256((output / 'test.log').read_bytes()).hexdigest(),
    'sources_sha256': {str(p.relative_to(root)): hashlib.sha256(p.read_bytes()).hexdigest() for p in sorted(set(sources))},
    'kunit_results': results,
}
report_path.write_text(json.dumps(report, indent=2) + '\n')
print('PASS: CNC I2C and real Linux adapter integration:', summary)

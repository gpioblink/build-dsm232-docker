#!/usr/bin/env python3
"""Run complete CNC NAND callbacks with real Linux raw-NAND/MTD/flash-BBT."""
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
tests = root / 'modern/tests/storage'
output = root / 'runtime/storage-kunit'
output.mkdir(parents=True, exist_ok=True)
reports = root / 'runtime/reports'
reports.mkdir(parents=True, exist_ok=True)
report_path = reports / 'storage-kunit.json'
report_path.unlink(missing_ok=True)
os.environ.setdefault('TMPDIR', '/tmp')
# Execute the saved SDK's actual short-pattern and block-scan C bodies with
# current raw-NAND OOB reads. Only the removed read_oob member/mode spelling
# changes; descriptor bytes and the two-page scan policy remain SDK inputs.
sdk_bbt = root / 'modern/vendor-original/drivers/mtd/nand/nand_bbt.c'
sdk_header = root / 'modern/vendor-original/include/linux/mtd/nand.h'
manifest = {e['path']: e['sha256'] for e in json.loads((root / 'modern/vendor-source-manifest.json').read_text())['files']}
for path in (sdk_bbt, sdk_header):
    assert hashlib.sha256(path.read_bytes()).hexdigest() == manifest[str(path.relative_to(root / 'modern/vendor-original'))]
sdk_source = sdk_bbt.read_text()
def function(text, signature):
    start = text.index(signature)
    return text[start:text.index('\n}', start) + 3]
flag = re.search(r'^#define\s+NAND_BBT_SCAN2NDPAGE\s+(0x[0-9a-fA-F]+)', sdk_header.read_text(), re.M)
assert flag
descriptor_start = sdk_source.index('static struct nand_bbt_descr largepage_flashbased = {')
descriptor = sdk_source[descriptor_start:sdk_source.index('\n};', descriptor_start) + 4]
assert '.options = NAND_BBT_SCAN2NDPAGE,' in descriptor
reference = '#define CNC_SDK_SCAN2NDPAGE ' + flag[1] + '\n'
pattern_start = sdk_source.index('static uint8_t scan_ff_pattern[]')
reference += sdk_source[pattern_start:sdk_source.index(';', pattern_start) + 1] + '\n' + descriptor
reference += function(sdk_source, 'static int check_short_pattern(')
reference += function(sdk_source, 'static int scan_block_fast(')
for before, after in (('NAND_BBT_SCAN2NDPAGE', 'CNC_SDK_SCAN2NDPAGE'),
                      ('scan_ff_pattern', 'cnc_sdk_ff_pattern'),
                      ('largepage_flashbased', 'cnc_sdk_factory_pattern'),
                      ('check_short_pattern', 'cnc_sdk_check_short_pattern'),
                      ('scan_block_fast', 'cnc_sdk_scan_block_fast'),
                      ('mtd->read_oob', 'mtd->_read_oob'), ('MTD_OOB_PLACE', 'MTD_OPS_PLACE_OOB')):
    reference = reference.replace(before, after)
(kernel / 'lib/kunit/cnc-nand-sdk-bbm.h').write_text(reference)
relative = 'drivers/mtd/nand/raw/cnc1800l.c'
assert (root / 'modern/overlay' / relative).read_bytes() == (kernel / relative).read_bytes(), 'Prepare/sync the current NAND overlay before testing'
source = (kernel / relative).read_text()
body = source[source.index('#define CNC_CE_FORCE_LOW'):source.index('static const struct of_device_id cnc_nand_of_match')]
layout_relative = 'arch/arm/boot/dts/celestial/cnc1800l-dsm232.dts'
layout_path = kernel / layout_relative
assert (root / 'modern/overlay' / layout_relative).read_bytes() == layout_path.read_bytes()
match = re.search(r'label\s*=\s*"filesystem";\s*reg\s*=\s*<(0x[0-9a-f]+)\s+(0x[0-9a-f]+)>', layout_path.read_text())
assert match, 'Missing actual filesystem partition geometry'
filesystem_offset, filesystem_size = (int(value, 16) for value in match.groups())
(kernel / 'lib/kunit/cnc-nand-layout.h').write_text(
    '#define TEST_FILESYSTEM_OFFSET %#xULL\n#define TEST_FILESYSTEM_SIZE %#xULL\n' % (filesystem_offset, filesystem_size))
(kernel / 'lib/kunit/cnc-nand-body.h').write_text(body)
shutil.copy2(tests / 'cnc-nand-test.c', kernel / 'lib/kunit/cnc-nand-test.c')
shutil.copy2(tests / 'Kconfig', kernel / 'lib/kunit/Kconfig.cnc-storage')
for relative_rule, rule in (
    ('lib/kunit/Kconfig', '\nsource "lib/kunit/Kconfig.cnc-storage"\n'),
    ('lib/kunit/Makefile', '\nobj-$(CONFIG_CNC_STORAGE_KUNIT_TEST) += cnc-nand-test.o\n')):
    path = kernel / relative_rule
    text = path.read_text()
    if rule not in text:
        path.write_text(text + rule)
subprocess.run(['python3', 'tools/testing/kunit/kunit.py', 'run', '--arch=um',
                '--kunitconfig=' + str(tests / 'kunitconfig'), '--build_dir=' + str(output),
                '--jobs=' + os.environ.get('KERNEL_JOBS', '2'), '--timeout=60',
                '--json=' + str(output / 'results.json'), 'cnc1800l-storage-*'], cwd=kernel, check=True)
results = json.loads((output / 'results.json').read_text())
summary = results['misc']
assert summary['passed'] == summary['tests'] and summary['passed'] > 0, summary
assert not any(summary[key] for key in ('failed', 'crashed', 'skipped', 'errors')), summary
log = (output / 'test.log').read_text()
for marker in ('WARNING:', 'BUG:', 'Oops:', 'Kernel panic'):
    assert marker not in log, 'Kernel diagnostic: ' + marker
sources = [root / 'modern/overlay' / relative, kernel / relative,
           root / 'modern/overlay/drivers/mtd/nand/raw/cnc1800l-ecc.h',
           kernel / 'drivers/mtd/nand/raw/cnc1800l-ecc.h',
           kernel / 'drivers/mtd/nand/raw/nand_base.c', kernel / 'drivers/mtd/nand/raw/nand_bbt.c',
           kernel / 'drivers/mtd/mtdcore.c', kernel / 'drivers/mtd/nand/raw/nand_ids.c',
           kernel / 'include/linux/mtd/rawnand.h', kernel / 'include/linux/mtd/mtd.h',
           kernel / 'include/linux/mtd/bbm.h',
           root / 'modern/versions.json']
sources += [sdk_bbt, sdk_header, root / 'modern/vendor-source-manifest.json',
            kernel / 'lib/kunit/cnc-nand-sdk-bbm.h']
for directory in ('drivers/mtd/nand/raw', 'drivers/mtd/nand', 'drivers/mtd', 'fs/jffs2'):
    for path in sorted((kernel / directory).glob('*')):
        if path.is_file() and path.suffix in ('.c', '.h'):
            sources.append(path)
sources += [layout_path, root / 'modern/overlay' / layout_relative]
sources += [kernel / 'fs/mount.h', kernel / 'fs/namespace.c', kernel / 'fs/open.c',
            kernel / 'fs/namei.c', kernel / 'include/uapi/linux/jffs2.h']
sources += [p for p in sorted(tests.glob('*')) if p.is_file()]
sources = list(dict.fromkeys(sources))
report = {'kernel': version,
          'scope': 'complete production CNC NAND hooks/probe/remove and actual Linux raw-NAND identification, MTD, ECC callback flow, OOB, factory-marker scanning, flash BBT, partial-sector writes/cached reads, MTD partition and actual JFFS2 VFS create/fsync/unmount/controller reprobe/read-only remount/readback; manifest-checked SDK factory scan/check C bodies with read_oob API spelling adapter; sparse RAM-backed command/data/register model with synthetic syndrome-derived ECC registers; no electrical bus, physical flash, ECC accumulation or persistence proof',
          'sdk_factory_marker_reference': {'vectors': 7, 'execution': 'SDK scan_block_fast/check_short_pattern C with current raw-NAND OOB callback; not SDK ARM instruction execution'},
          'filesystem_partition': {'offset': filesystem_offset, 'size': filesystem_size, 'source': layout_relative},
          'hardware_tested': False, 'main_application_started': False,
          'test_kernel_sha256': hashlib.sha256((output / 'linux').read_bytes()).hexdigest(),
          'test_config_sha256': hashlib.sha256((output / '.config').read_bytes()).hexdigest(),
          'raw_kernel_log_sha256': hashlib.sha256((output / 'test.log').read_bytes()).hexdigest(),
          'sources_sha256': {str(p.relative_to(root)): hashlib.sha256(p.read_bytes()).hexdigest() for p in sources},
          'kunit_results': results}
report_path.write_text(json.dumps(report, indent=2) + '\n')
print('PASS: real Linux NAND/MTD integration:', summary)

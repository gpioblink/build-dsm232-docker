#!/usr/bin/env python3
"""Actual ath6kl parser/BMI/upload code with explicit HIF response fixtures."""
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
tests = root / 'modern/tests/wifi-bmi'
output = root / 'runtime/wifi-bmi-kunit'
output.mkdir(parents=True, exist_ok=True)
# Independent fixed slices of the reviewed container, rather than using the
# driver's own parsed buffers as the only payload oracle.
container = root / 'runtime/vendor-rootfs/lib/firmware/ath6k/AR6003/hw2.1.1/fw-3.bin'
container_bytes = container.read_bytes()
container_sha = hashlib.sha256(container_bytes).hexdigest()
assert container_sha == 'f148a4f3fbb6f76c12c6fcc56dda149c269d8767f9d65ec595a0c8062c9dd7a3'
payload_reference = {'container_sha256': container_sha, 'slices': {}}
payload_paths = []
for name, offset, size, digest in (
    ('otp', 31, 3998, 'd087317525b05a2db759931d36df5d81106236dbaf36916e90ae938b96100460'),
    ('image', 4037, 102215, '72a33af6ceb19d66be01590fdd982834d97bfe0f73f5d174a07ffea1a607e6cc'),
    ('patch', 106260, 388, '8437e3b7af63fb556e385abd23e1071fdbab8bd80769a0ffd57db4c2ef56aeb3'),
):
    payload = container_bytes[offset:offset + size]
    assert hashlib.sha256(payload).hexdigest() == digest
    path = output / (name + '-reference.bin')
    path.write_bytes(payload)
    payload_paths.append(path)
    payload_reference['slices'][name] = {'offset': offset, 'bytes': size, 'sha256': digest}
reports = root / 'runtime/reports'
reports.mkdir(parents=True, exist_ok=True)
report_path = reports / 'wifi-bmi-kunit.json'
report_path.unlink(missing_ok=True)
ath = kernel / 'drivers/net/wireless/ath/ath6kl'
source = (ath / 'init.c').read_text()
patcher = root / 'modern/patches/ath6kl-upload.py'
patch_record = runpy.run_path(str(patcher))['verify'](kernel, version)


def function(text, signature):
    start = text.index(signature)
    return text[start:text.index('\n}', start) + 3]


start = source.index('static const struct ath6kl_hw hw_list[]')
generated = source[start:source.index('\n};', start) + 4]
for signature in ('static int ath6kl_get_fw(', 'static int ath6kl_fetch_board_file(',
                  'static int ath6kl_fetch_otp_file(', 'static int ath6kl_fetch_testmode_file(',
                  'static int ath6kl_fetch_fw_file(', 'static int ath6kl_fetch_patch_file(',
                  'static int ath6kl_fetch_testscript_file(', 'static int ath6kl_fetch_fw_api1(',
                  'static int ath6kl_fetch_fw_apin(', 'int ath6kl_init_fetch_firmwares(',
                  'static int ath6kl_upload_board_file(', 'static int ath6kl_upload_otp(',
                  'static int ath6kl_upload_firmware(', 'static int ath6kl_upload_patch(',
                  'static int ath6kl_upload_testscript(', 'static int ath6kl_init_upload(',
                  'int ath6kl_init_hw_params('):
    generated += function(source, signature)
# OF is absent on this UML test target, matching the original function's
# #else branch; production ARM still compiles its actual DT path.
no_of = source[source.rindex('static bool check_device_tree('):]
generated = source[:source.index('#define pr_fmt')] + function(no_of, 'static bool check_device_tree(') + generated
if 'dsm232_otp_board_data' in patch_record:
    generated = '#define CNC_DSM232_OTP_BOARD_DATA 1\n' + generated
(kernel / 'lib/kunit/cnc-wifi-upload.h').write_text(generated)
logs = (ath / 'debug.c').read_text()
(kernel / 'lib/kunit/cnc-wifi-logs.h').write_text(logs[:logs.index('#include')] + ''.join(function(logs, signature) for signature in (
    'void ath6kl_printk(', 'void ath6kl_info(', 'void ath6kl_err(', 'void ath6kl_warn(')))
shutil.copy2(tests / 'cnc-wifi-bmi-test.c', kernel / 'lib/kunit/cnc-wifi-bmi-test.c')
shutil.copy2(tests / 'Kconfig', kernel / 'lib/kunit/Kconfig.cnc-wifi-bmi')
for relative, rule in (
    ('lib/kunit/Kconfig', '\nsource "lib/kunit/Kconfig.cnc-wifi-bmi"\n'),
    ('lib/kunit/Makefile', '\nobj-$(CONFIG_CNC_WIFI_BMI_KUNIT_TEST) += cnc-wifi-bmi-test.o\n')):
    path = kernel / relative
    text = path.read_text()
    if rule not in text:
        path.write_text(text + rule)
os.environ.setdefault('TMPDIR', '/tmp')
subprocess.run(['python3', 'tools/testing/kunit/kunit.py', 'run', '--arch=um',
                '--kunitconfig=' + str(tests / 'kunitconfig'), '--build_dir=' + str(output),
                '--jobs=' + os.environ.get('KERNEL_JOBS', '2'), '--timeout=60',
                '--json=' + str(output / 'results.json'), 'cnc1800l-wifi-bmi-*'], cwd=kernel, check=True)
results = json.loads((output / 'results.json').read_text())
summary = results['misc']
assert summary['passed'] == summary['tests']
assert summary['passed'] >= (4 if 'dsm232_otp_board_data' in patch_record else 2)
assert not any(summary[n] for n in ('failed', 'crashed', 'skipped', 'errors'))
log = (output / 'test.log').read_text()
for marker in ('WARNING:', 'BUG:', 'Oops:', 'Kernel panic'):
    assert marker not in log, marker
faults = re.findall(r'BMI transfer failure points: (\d+)', log)
assert len(faults) == 1 and int(faults[0]) > 400
sources = [root / 'modern/versions.json', patcher, ath / 'init.c', ath / 'bmi.c', ath / 'debug.c',
           kernel / 'lib/kunit/cnc-wifi-upload.h', kernel / 'lib/kunit/cnc-wifi-logs.h']
sources += [p for p in ath.glob('*.h')]
sources += [p for p in tests.glob('*') if p.is_file()]
sources += [p for p in (kernel / 'drivers/base/firmware_loader').glob('*') if p.suffix in ('.c', '.h')]
sources += [root / 'runtime/vendor-rootfs/lib/firmware/ath6k/AR6003/hw2.1.1' / name
            for name in ('fw-3.bin', 'bdata_us.bin', 'bdata_gb.bin', 'bdata_jp.bin')]
sources += payload_paths
record = {'kernel': version, 'hardware_tested': False, 'wifi_association_tested': False,
          'main_application_started': False, 'bmi_transfer_failure_points': int(faults[0]),
          'ath6kl_upload_source_patch': patch_record,
          'firmware_payload_reference': payload_reference,
          'scope': 'complete actual BMI C file and selected production parser/hardware-parameter/upload/logging bodies with real ath6kl structs, Linux allocation and request_firmware; original non-OF board fallback; actual shipped API3 OTP/image/patch and three regional board files; HIF byte-stream transport, target control RAM/register replies and compressed-stream sink are explicit fixtures; no target decompression/execution, SDIO/MMC transfers, firmware-ready/WMI response, cfg80211 lifecycle, radio, association or main-app startup proof',
          'test_kernel_sha256': hashlib.sha256((output / 'linux').read_bytes()).hexdigest(),
          'test_config_sha256': hashlib.sha256((output / '.config').read_bytes()).hexdigest(),
          'raw_kernel_log_sha256': hashlib.sha256((output / 'test.log').read_bytes()).hexdigest(),
          'sources_sha256': {str(p.relative_to(root)): hashlib.sha256(p.read_bytes()).hexdigest() for p in sorted(set(sources))},
          'kunit_results': results}
report_path.write_text(json.dumps(record, indent=2) + '\n')
print('PASS: actual ath6kl firmware upload/BMI:', summary, 'transfer failures:', faults[0])

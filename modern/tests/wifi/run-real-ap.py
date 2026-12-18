#!/usr/bin/env python3
"""Actual built ARM hostapd config parsing; deliberate missing radio, no AP."""
from pathlib import Path
import hashlib
import json
import os
import shutil
import subprocess
import tempfile

root = Path('/work')
profile = Path(os.environ.get('BUILD_OUTPUT', '/work/build-modern-vendor'))
report_path = root / 'runtime/reports/wifi-real-ap.json'
report_path.unlink(missing_ok=True)
daemon = profile / 'rootfs/usr/sbin/hostapd'
assert daemon.is_file()
qemu = shutil.which('qemu-arm-static'); assert qemu
version = json.loads((root / 'modern/versions.json').read_text())['kernel']
with tempfile.TemporaryDirectory(prefix='cnc-real-ap-') as temporary:
    directory = Path(temporary)
    source = directory / 'writer.c'
    source.write_text('#include "wifi-ap.h"\nint main(int argc,char **argv) { return argc==3 ? !!cnc_wifi_prepare_ap_config(argv[1],"wlan1",argv[2],6) : 2; }\n')
    writer = directory / 'writer'
    subprocess.run(['cc', '-O2', '-Wall', '-Wextra', '-Werror', '-ffunction-sections', '-fdata-sections',
                    '-Wl,--gc-sections', '-I/work/modern/runtime', str(source),
                    '/work/modern/runtime/wifi-ap.c', '-o', str(writer)], check=True)
    address = directory / 'address'; address.write_text('02:11:22:33:aa:bc\n')
    configuration = directory / 'softap.conf'
    subprocess.run([str(writer), str(configuration), str(address)], check=True)
    good = subprocess.run([qemu, '-cpu', 'arm1176', str(daemon), '-t', str(configuration)],
                          stdin=subprocess.DEVNULL, capture_output=True, text=True, timeout=8)
    good_log = good.stdout + good.stderr
    assert good.returncode, 'No radio is supplied; AP startup must fail'
    assert 'nl80211:' in good_log, good_log
    assert 'errors found in configuration' not in good_log and 'unknown configuration item' not in good_log, good_log
    bad_configuration = directory / 'bad.conf'
    bad_configuration.write_text(configuration.read_text() + 'cnc_invalid_config=1\n')
    bad = subprocess.run([qemu, '-cpu', 'arm1176', str(daemon), '-t', str(bad_configuration)],
                         stdin=subprocess.DEVNULL, capture_output=True, text=True, timeout=8)
    bad_log = bad.stdout + bad.stderr
    assert bad.returncode and "unknown configuration item 'cnc_invalid_config'" in bad_log, bad_log
    assert 'errors found in configuration' in bad_log, bad_log
    evidence = root / 'runtime/wifi-real-ap'; evidence.mkdir(parents=True, exist_ok=True)
    for path in (writer, source, address, configuration, bad_configuration):
        shutil.copy2(path, evidence / path.name)
    (evidence / 'config.log').write_text(good_log)
    (evidence / 'bad-config.log').write_text(bad_log)
    sources = [root / name for name in ('modern/versions.json', 'modern/runtime/wifi-ap.c',
        'modern/runtime/wifi-ap.h', 'modern/runtime/hostapd.config', 'modern/tests/wifi/run-real-ap.py',
        'kernel/userspace/hostapd-2.12/hostapd/config_file.c', 'kernel/userspace/hostapd-2.12/src/ap/hostapd.c')]
    report = {'kernel':version, 'cases':2, 'hardware_tested':False, 'wifi_association_tested':False,
        'main_application_started':False, 'ap_started':False, 'interfaces_created':0,
        'configuration_parser_accepted':True, 'invalid_configuration_rejected':True,
        'expected_driver_initialization_failure':True,
        'scope':'complete production AP config writer with explicit MAC-file fixture, accepted by the built static ARM1176 hostapd 2.12 under QEMU user-mode; it reaches nl80211 then exits unsuccessfully without a radio. An intentional unknown option is rejected by the actual parser. No AP, firmware/driver success, client, RF, DHCP or board/application startup is supplied or proved',
        'daemon':str(daemon.relative_to(root)), 'daemon_sha256':hashlib.sha256(daemon.read_bytes()).hexdigest(),
        'sources_sha256':{str(p.relative_to(root)):hashlib.sha256(p.read_bytes()).hexdigest() for p in sources},
        'evidence_sha256':{str(p.relative_to(root)):hashlib.sha256(p.read_bytes()).hexdigest() for p in evidence.iterdir() if p.is_file()}}
    report_path.write_text(json.dumps(report,indent=2)+'\n')
    print('PASS: actual ARM hostapd accepted generated config and rejected bad option; no AP/radio')

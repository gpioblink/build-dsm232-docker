#!/usr/bin/env python3
"""Real shipped ARM supplicant global control, with zero network interfaces."""
from pathlib import Path
import hashlib
import json
import os
import shutil
import subprocess
import tempfile
import time
root = Path('/work')
profile = Path(os.environ.get('BUILD_OUTPUT', '/work/build-modern-vendor'))
report_path = root / 'runtime/reports/wifi-real-control.json'
report_path.unlink(missing_ok=True)
daemon = profile / 'rootfs/usr/sbin/wpa_supplicant'
assert daemon.is_file()
version = json.loads((root / 'modern/versions.json').read_text())['kernel']
with tempfile.TemporaryDirectory(prefix='cnc-wifi-real-') as temporary:
    directory = Path(temporary)
    client = directory / 'client'
    subprocess.run(['cc', '-O2', '-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter',
        '-Wno-misleading-indentation', '-pthread', '-I/work/modern/runtime',
        '/work/modern/tests/wifi/control-test.c', '-o', str(client)], check=True)
    socket_path = directory / 'global'
    log = directory / 'supplicant.log'
    qemu = shutil.which('qemu-arm-static'); assert qemu
    with log.open('wb') as stream:
        process = subprocess.Popen([qemu, '-cpu', 'arm1176', str(daemon), '-g', str(socket_path), '-dd'],
                                    stdin=subprocess.DEVNULL, stdout=stream, stderr=subprocess.STDOUT)
        try:
            deadline = time.monotonic() + 5
            while not socket_path.exists():
                assert process.poll() is None, log.read_text()
                assert time.monotonic() < deadline, log.read_text()
                time.sleep(.02)
            output = subprocess.check_output([str(client), str(socket_path)], text=True, timeout=8)
            assert output.strip() == 'REAL_DAEMON_CASES=2', output
            assert process.poll() is None
        finally:
            if process.poll() is None:
                process.terminate()
                try: process.wait(timeout=5)
                except subprocess.TimeoutExpired: process.kill(); process.wait(timeout=2)
    evidence = root / 'runtime/wifi-real-control'
    evidence.mkdir(parents=True, exist_ok=True)
    shutil.copy2(client, evidence / 'client')
    shutil.copy2(log, evidence / 'supplicant.log')
    (evidence / 'client.log').write_text(output)
    sources = [root / name for name in ('modern/versions.json', 'modern/runtime/wifi-control.c',
        'modern/runtime/wifi-control.h', 'modern/tests/wifi/control-test.c', 'modern/tests/wifi/run-real-control.py')]
    sources += [root / ('kernel/userspace/wpa_supplicant-2.12/' + name) for name in (
        'src/common/wpa_ctrl.c', 'wpa_supplicant/ctrl_iface_unix.c', 'wpa_supplicant/ctrl_iface.c')]
    record = {'kernel':version, 'cases':2, 'hardware_tested':False, 'wifi_association_tested':False,
        'main_application_started':False, 'interfaces_created':0,
        'scope':'complete production control transport talks through real Linux Unix datagrams to the built ARM1176 supplicant 2.12 under QEMU user-mode: ATTACH/PING, empty INTERFACES and heartbeat/close; no interface, driver, WMI, RF, association, DHCP or board/application startup',
        'daemon_sha256':hashlib.sha256(daemon.read_bytes()).hexdigest(),
        'daemon':str(daemon.relative_to(root)),
        'sources_sha256':{str(p.relative_to(root)):hashlib.sha256(p.read_bytes()).hexdigest() for p in sources},
        'evidence_sha256':{str(p.relative_to(root)):hashlib.sha256(p.read_bytes()).hexdigest() for p in evidence.iterdir() if p.is_file()}}
    report_path.parent.mkdir(parents=True, exist_ok=True)
    report_path.write_text(json.dumps(record,indent=2)+'\n')
    print('PASS: real ARM supplicant control; two cases; no interfaces or association')

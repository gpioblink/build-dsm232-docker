#!/usr/bin/env python3
"""ARM1176 execution of the scanner protocol fixture; no physical radio."""
from pathlib import Path
import hashlib
import json
import re
import shutil
import subprocess
root=Path('/work')
report_path=root/'runtime/reports/wifi-arm-channel.json'
report_path.unlink(missing_ok=True)
record=json.loads((root/'runtime/reports/wifi-runtime.json').read_text())
binary=root/'runtime/wifi-channel/channel-arm'
assert hashlib.sha256(binary.read_bytes()).hexdigest()==record['groups']['channel']['arm_binary_sha256']
qemu=shutil.which('qemu-arm-static');assert qemu
result=subprocess.run([qemu,'-cpu','arm1176',str(binary)],capture_output=True,text=True,timeout=30)
evidence=root/'runtime/wifi-arm-channel';evidence.mkdir(parents=True,exist_ok=True)
(evidence/'test.log').write_text(result.stdout+result.stderr)
assert result.returncode==0,result.stdout+result.stderr
cases=int(re.findall(r'PASSED_CASES=(\d+)',result.stdout)[0]);assert cases==record['groups']['channel']['cases']
sources=[root/p for p in ('modern/versions.json','modern/runtime/wifi-channel.c','modern/runtime/wifi-channel.h',
                         'modern/tests/wifi/channel-test.c','modern/tests/wifi/run-arm-channel.py')]
report={'kernel':record['kernel'],'cases':cases,'hardware_tested':False,'wifi_association_tested':False,
        'main_application_started':False,'ap_started':False,'interfaces_created':0,
        'scope':'same complete production scanner and protocol fixture executed as static ARMv6 code on QEMU ARM1176; actual Unix sockets, threads and deadlines, explicit netdev ioctl/kernel-frame/peer-identity substitutes. This is ARM instruction/ABI execution of the fixture, not a real nl80211 transaction or wireless scan. No SDIO/WMI/firmware/RF/association, AP/DHCP or board/application startup proof',
        'binary':'runtime/wifi-channel/channel-arm','binary_sha256':hashlib.sha256(binary.read_bytes()).hexdigest(),
        'sources_sha256':{str(p.relative_to(root)):hashlib.sha256(p.read_bytes()).hexdigest() for p in sources},
        'evidence_sha256':{str(p.relative_to(root)):hashlib.sha256(p.read_bytes()).hexdigest() for p in evidence.iterdir() if p.is_file()}}
report_path.write_text(json.dumps(report,indent=2)+'\n')
print('PASS: ARM1176 scanner fixture:',cases,'cases; no radio/nl80211 scan')

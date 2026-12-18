#!/usr/bin/env python3
"""Actual static ARMv6 monitor on host loopback and explicit fault fixtures."""
from pathlib import Path
import hashlib,json,re,runpy,shutil
root=Path('/work');output=root/'runtime/wifi-arm-ping';output.mkdir(parents=True,exist_ok=True)
report=root/'runtime/reports/wifi-arm-ping.json';report.unlink(missing_ok=True)
native=json.loads((root/'runtime/reports/wifi-ping.json').read_text());binaries=root/'runtime/wifi-ping'
for name,digest in native['arm_binaries_sha256'].items():assert hashlib.sha256((binaries/name).read_bytes()).hexdigest()==digest
qemu=shutil.which('qemu-arm-static');assert qemu
commands=runpy.run_path(str(root/'modern/tests/ping/run.py'))
def arm(name):return [qemu,'-cpu','arm1176',str(binaries/name)]
text=commands['capture'](arm('core-arm'),output/'core.log');core=int(re.findall(r'PING_CASES=(\d+)',text)[0]);assert core==native['groups']['core']==76
groups={'core':core,'host_loopback':commands['loopback'](arm('client-arm'),output/'host-loopback.log')}
assert commands['sdk_control'](arm('sdk-reference-arm'),output/'sdk-reference.log')==native['original_sdk_negative_controls']==2
record={'kernel':native['kernel'],'cases':sum(groups.values()),'groups':groups,
 'hardware_tested':False,'wifi_association_tested':False,'main_application_started':False,'original_sdk_negative_controls':2,
 'arm_binaries_sha256':native['arm_binaries_sha256'],
 'sources_sha256':{p:hashlib.sha256((root/p).read_bytes()).hexdigest() for p in native['sources_sha256']},
 'evidence_sha256':{str(p.relative_to(root)):hashlib.sha256(p.read_bytes()).hexdigest() for p in [*output.iterdir(),*[binaries/n for n in native['arm_binaries_sha256']]] if p.is_file()},
 'scope':'actual static ARMv6 production echo/monitor and exact SDK negative controls under QEMU ARM1176. Same 76 explicit packet/route/syscall fault cases, real host sockets/poll/pipes/threads, plus two actual raw-ICMP loopback echo transactions. QEMU translates CPU and forwards syscalls to the host kernel; this does not boot the DSM232 ARM kernel or prove physical Wi-Fi, Internet, HDMI/NAND or main-app startup'}
report.write_text(json.dumps(record,indent=2)+'\n');print('PASS: ARM ping:',record['cases'],groups,'; real host loopback, no board')

#!/usr/bin/env python3
"""Actual ARM client/SDK adapter/daemon over Linux loopback, without a board."""
from pathlib import Path
import hashlib
import json
import re
import runpy
import shutil
import subprocess

root=Path('/work')
native=json.loads((root/'runtime/reports/wifi-command.json').read_text())
report_path=root/'runtime/reports/wifi-arm-command.json';report_path.unlink(missing_ok=True)
output=root/'runtime/wifi-arm-command';output.mkdir(parents=True,exist_ok=True)
binaries=root/'runtime/wifi-command'
for name,digest in native['arm_binaries_sha256'].items():assert hashlib.sha256((binaries/name).read_bytes()).hexdigest()==digest,name
qemu=shutil.which('qemu-arm-static');assert qemu
groups={}
for name,label,key in (('control-arm','COMMAND_CLIENT_CASES','control-test'),('glue-arm','COMMAND_GLUE_CASES','glue-test')):
 result=subprocess.run([qemu,'-cpu','arm1176',str(binaries/name)],capture_output=True,text=True,stdin=subprocess.DEVNULL,timeout=20)
 (output/(name+'.log')).write_text(result.stdout+result.stderr)
 assert result.returncode==0,result.stdout+result.stderr
 groups[key]=int(re.findall(label+r'=(\d+)',result.stdout)[0]);assert groups[key]==native['groups'][key]
exercise=runpy.run_path(str(root/'modern/tests/command/run.py'))['exercise']
def arm(name):return [qemu,'-cpu','arm1176',str(binaries/name)]
cases,events=exercise(arm('daemon-arm'),arm('client-arm'),arm('legacy-client-arm'),Path('/var/syscmd_flag'),output/'daemon.log',arm('daemon-stop-arm'))
groups['daemon']=cases;assert groups==native['groups']
(output/'transactions.json').write_text(json.dumps(events,indent=2)+'\n')
sources=[root/p for p in native['sources_sha256']]+[Path(__file__),root/'modern/versions.json']
record={'kernel':json.loads((root/'modern/versions.json').read_text())['kernel'],'cases':sum(groups.values()),'groups':groups,
 'hardware_tested':False,'wifi_association_tested':False,'main_application_started':False,
 'arm_binaries_sha256':native['arm_binaries_sha256'],
 'scope':'static ARMv6 production command client, SDK adapter and actual daemon execute under QEMU ARM1176 over real Linux loopback UDP, threads, locks, signals, child process groups and deadlines. An unmodified SDK syscmd client source compiled as ARM proves legacy ACK compatibility. Shell jobs are native host /bin/sh commands in an isolated container and private temporary paths; reply/resource faults remain explicit fixtures in the client/adapter tests. No physical MTD/SDIO/WMI/RF, DHCP lease, native board or G-cluster startup is established. Legacy system()/ACK duration is preserved; only checked jobs opt into execution status/deadlines',
 'sources_sha256':{str(p.relative_to(root)):hashlib.sha256(p.read_bytes()).hexdigest() for p in sorted(set(sources))},
 'evidence_sha256':{str(p.relative_to(root)):hashlib.sha256(p.read_bytes()).hexdigest() for p in
                    [*output.iterdir(),*[binaries/n for n in native['arm_binaries_sha256']]] if p.is_file()}}
report_path.write_text(json.dumps(record,indent=2)+'\n')
print('PASS: ARM command transport/SDK adapter/actual daemon:',record['cases'],groups,'; no board hardware')

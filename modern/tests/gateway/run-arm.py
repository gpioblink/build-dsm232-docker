#!/usr/bin/env python3
"""Actual static ARMv6 route reader against the host kernel and fault fixtures."""
from pathlib import Path
import hashlib,json,re,runpy,shutil,subprocess
root=Path('/work');output=root/'runtime/wifi-arm-gateway';output.mkdir(parents=True,exist_ok=True)
report_path=root/'runtime/reports/wifi-arm-gateway.json';report_path.unlink(missing_ok=True)
native=json.loads((root/'runtime/reports/wifi-gateway.json').read_text());binaries=root/'runtime/wifi-gateway'
for name,digest in native['arm_binaries_sha256'].items():assert hashlib.sha256((binaries/name).read_bytes()).hexdigest()==digest
qemu=shutil.which('qemu-arm-static');assert qemu
commands=runpy.run_path(str(root/'modern/tests/gateway/run.py'))
def arm(name):return [qemu,'-cpu','arm1176',str(binaries/name)]
result=subprocess.run(arm('core-arm'),capture_output=True,text=True,stdin=subprocess.DEVNULL,timeout=15)
(output/'core.log').write_text(result.stdout+result.stderr);assert result.returncode==0,result.stdout+result.stderr
core=int(re.findall(r'GATEWAY_CASES=(\d+)',result.stdout)[0]);assert core==native['groups']['core']==64
groups={'core':core,'host_kernel':commands['real_kernel'](arm('client-arm'),output/'host-kernel.json')}
assert commands['sdk_controls'](arm('sdk-reference-arm'),output)==native['original_sdk_wrong_gateway_controls']==2
sources=[root/p for p in native['sources_sha256']]
record={'kernel':native['kernel'],'cases':sum(groups.values()),'groups':groups,'hardware_tested':False,
 'wifi_association_tested':False,'main_application_started':False,'route_changes_performed':False,'original_sdk_wrong_gateway_controls':2,
 'scope':'actual static ARMv6 production route parser/transport and exact SDK reference execute under QEMU ARM1176. Same 64 socket/parser/error/cancellation fixtures and read-only real host-kernel NETLINK_ROUTE queries, compared with stable /proc/net/route and concurrent client-process reads. QEMU forwards system calls to the host kernel; this is not booting the ported DSM232 kernel, physical radio, DHCP or application startup',
 'arm_binaries_sha256':native['arm_binaries_sha256'],
 'sources_sha256':{str(p.relative_to(root)):hashlib.sha256(p.read_bytes()).hexdigest() for p in sources},
 'evidence_sha256':{str(p.relative_to(root)):hashlib.sha256(p.read_bytes()).hexdigest() for p in [*output.iterdir(),*[binaries/n for n in native['arm_binaries_sha256']]] if p.is_file()}}
report_path.write_text(json.dumps(record,indent=2)+'\n');print('PASS: ARM gateway:',record['cases'],groups,'; real host kernel, no board')

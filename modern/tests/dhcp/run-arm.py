#!/usr/bin/env python3
"""Static ARMv6 checked DHCP implementation and its explicit OS/network fixture."""
from pathlib import Path
import hashlib,json,re,shutil,subprocess
root=Path('/work');output=root/'runtime/wifi-arm-dhcp';output.mkdir(parents=True,exist_ok=True)
report=root/'runtime/reports/wifi-arm-dhcp.json';report.unlink(missing_ok=True)
native=json.loads((root/'runtime/reports/wifi-dhcp.json').read_text());binaries=root/'runtime/wifi-dhcp'
for name,digest in native['arm_binaries_sha256'].items():assert hashlib.sha256((binaries/name).read_bytes()).hexdigest()==digest
qemu=shutil.which('qemu-arm-static');assert qemu
result=subprocess.run([qemu,'-cpu','arm1176',str(binaries/'core-arm')],capture_output=True,text=True,stdin=subprocess.DEVNULL,timeout=20)
(output/'core.log').write_text(result.stdout+result.stderr);assert result.returncode==0,result.stdout+result.stderr
count=int(re.findall(r'DHCP_CASES=(\d+)',result.stdout)[0]);assert count==native['cases']==81
sources=[root/p for p in native['sources_sha256']]+[root/'modern/versions.json']
record={'kernel':json.loads((root/'modern/versions.json').read_text())['kernel'],'cases':count,'groups':{'core':count},
 'hardware_tested':False,'wifi_association_tested':False,'main_application_started':False,
 'arm_binaries_sha256':native['arm_binaries_sha256'],
 'sources_sha256':{str(p.relative_to(root)):hashlib.sha256(p.read_bytes()).hexdigest() for p in sources},
 'evidence_sha256':{str(p.relative_to(root)):hashlib.sha256(p.read_bytes()).hexdigest() for p in [*output.iterdir(),*[binaries/n for n in native['arm_binaries_sha256']]] if p.is_file()},
 'scope':'static ARMv6 production DHCP startup/ticket/event implementation under QEMU ARM1176 runs the same complete explicit ioctl/route/command fixture. Actual files/FIFOs/locks/signals/cancellation and descriptor cleanup use the host kernel. No DHCP packet, radio, board/new-kernel boot or application startup; separate UML tests execute the ARM startup client/event helper and saved SDK client over actual virtual-radio DHCP'}
report.write_text(json.dumps(record,indent=2)+'\n');print('PASS: ARM checked DHCP:',count,'; explicit network fixture, no board')

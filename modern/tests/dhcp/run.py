#!/usr/bin/env python3
"""Production checked DHCP startup, environment/event and real file/FIFO tests."""
from pathlib import Path
import hashlib,json,re,subprocess
root=Path('/work');tests=root/'modern/tests/dhcp';runtime=root/'modern/runtime'
output=root/'runtime/wifi-dhcp'
def run():
 output.mkdir(parents=True,exist_ok=True)
 (root/'runtime/reports/wifi-dhcp.json').unlink(missing_ok=True)
 common=['-Wall','-Wextra','-Werror','-Wno-unused-parameter','-pthread','-I'+str(runtime)]
 subprocess.run(['cc','-O1','-g',*common,'-fsanitize=address,undefined','-fno-omit-frame-pointer','-fno-pie','-no-pie',str(tests/'dhcp-test.c'),'-o',str(output/'core')],check=True)
 result=subprocess.run([str(output/'core')],capture_output=True,text=True,stdin=subprocess.DEVNULL,timeout=20)
 (output/'core.log').write_text(result.stdout+result.stderr);assert result.returncode==0,result.stdout+result.stderr
 count=int(re.findall(r'DHCP_CASES=(\d+)',result.stdout)[0]);assert count==81
 for name,paths in (('event-arm',[runtime/'dhcp-event.c',runtime/'wifi-dhcp.c',runtime/'wifi-gateway.c']),
                    ('core-arm',[tests/'dhcp-test.c']),
                    ('start-arm',[tests/'start-client.c',runtime/'wifi-dhcp.c',runtime/'wifi-gateway.c',runtime/'wifi-mode.c',runtime/'command-control.c'])):
  subprocess.run(['arm-linux-gnueabi-gcc','-Os','-static','-march=armv6','-mfloat-abi=soft',*common,*[str(p) for p in paths],'-o',str(output/name)],check=True)
 sources=[p for p in tests.iterdir() if p.is_file()]
 sources+=[runtime/n for n in ('wifi-dhcp.c','wifi-dhcp.h','dhcp-event.c','dhcp-event.sh','wifi-gateway.c','wifi-gateway.h','wifi-mode.c','wifi-mode.h','command-control.c','command-control.h','command-protocol.h')]
 record={'kernel':json.loads((root/'modern/versions.json').read_text())['kernel'],'cases':count,'hardware_tested':False,
         'wifi_association_tested':False,'main_application_started':False,'groups':{'core':count},
         'arm_binaries_sha256':{p.name:hashlib.sha256(p.read_bytes()).hexdigest() for p in output.glob('*-arm')},
         'sources_sha256':{str(p.relative_to(root)):hashlib.sha256(p.read_bytes()).hexdigest() for p in sorted(set(sources))},
         'evidence_sha256':{str(p.relative_to(root)):hashlib.sha256(p.read_bytes()).hexdigest() for p in output.iterdir() if p.is_file()},
         'scope':'complete production DHCP startup and event implementation under ASan/UBSan. Real private completion files, inode/mode/length checks, atomic DNS/server-file replacement, FIFOs and bounded missing-reader/full/broken-reader handling, SIGPIPE masking/pending-signal preservation, cancellation and descriptor cleanup. Route/ioctl state and the bounded command/owned-stop callbacks are explicit fixtures. Includes ignored hook error, missing/malformed completion, current IPv4 postconditions and retired-generation checks. No actual DHCP packet, radio, board, new-kernel boot or application startup in this group; the separate UML integration uses real network operations and the saved SDK ARM client'}
 (root/'runtime/reports/wifi-dhcp.json').write_text(json.dumps(record,indent=2)+'\n')
 print('PASS: checked DHCP:',count,flush=True);return record
if __name__=='__main__':run()

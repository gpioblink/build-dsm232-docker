#!/usr/bin/env python3
"""Fresh bounded raw ICMP, monitor ownership, and original SDK controls."""
from pathlib import Path
import hashlib,json,re,subprocess
root=Path('/work');tests=root/'modern/tests/ping';runtime=root/'modern/runtime'
output=root/'runtime/wifi-ping'
def capture(command,path,timeout=20):
 result=subprocess.run(command,capture_output=True,text=True,stdin=subprocess.DEVNULL,timeout=timeout)
 path.write_text(result.stdout+result.stderr);assert result.returncode==0,result.stdout+result.stderr
 return result.stdout

def loopback(command,path):
 text=capture([*command,'lo','127.0.0.1','2','100'],path)
 match=re.fullmatch(r'PING_PROBES=(\d+) SENT=(\d+) REPLIES=(\d+) FAILURES=(\d+) CANCELLED=(\d+) IGNORED=(\d+) ERROR=(\d+) ELAPSED_MS=(\d+)\n',text)
 assert match,text
 probes,sent,replies,failures,cancelled,ignored,error,elapsed=map(int,match.groups())
 assert probes==sent==replies==2 and failures==cancelled==error==0 and 100<=elapsed<5000,text
 return replies

def sdk_control(command,path):
 text=capture(command,path)
 assert 'SDK_REUSED_RECEIVE_BUFFER first_type=8 second_type=69' in text
 assert 'SDK_UNBOUNDED_SEND_RETRY sends=100 waits=0 (fixture escape)' in text
 assert 'SDK_VALID_REPLY_CHECKSUMS=1' in text
 assert 'SDK_PING_NEGATIVE_CONTROLS=2' in text
 return 2

def run():
 output.mkdir(parents=True,exist_ok=True)
 (root/'runtime/reports/wifi-ping.json').unlink(missing_ok=True)
 common=['-Wall','-Wextra','-Werror','-Wno-unused-parameter','-pthread','-I'+str(runtime)]
 subprocess.run(['cc','-O1','-g',*common,'-fsanitize=address,undefined','-fno-omit-frame-pointer','-fno-pie','-no-pie',str(tests/'ping-test.c'),'-o',str(output/'core')],check=True)
 text=capture([str(output/'core')],output/'core.log');core=int(re.findall(r'PING_CASES=(\d+)',text)[0]);assert core==76
 subprocess.run(['cc','-O2',*common,str(tests/'client.c'),str(runtime/'wifi-ping.c'),str(runtime/'wifi-gateway.c'),'-o',str(output/'client')],check=True)
 subprocess.run(['cc','-O0','-I'+str(root/'runtime/vendor-sources/dlink/wlanmgr'),str(tests/'sdk-reference.c'),'-o',str(output/'sdk-reference')],check=True)
 groups={'core':core,'host_loopback':loopback([str(output/'client')],output/'host-loopback.log')}
 controls=sdk_control([str(output/'sdk-reference')],output/'sdk-reference.log')
 for name,paths in (('core-arm',[tests/'ping-test.c']),('client-arm',[tests/'client.c',runtime/'wifi-ping.c',runtime/'wifi-gateway.c']),('sdk-reference-arm',[tests/'sdk-reference.c'])):
  subprocess.run(['arm-linux-gnueabi-gcc','-Os','-static','-march=armv6','-mfloat-abi=soft','-pthread','-I'+str(runtime),'-I'+str(root/'runtime/vendor-sources/dlink/wlanmgr'),*[str(p) for p in paths],'-o',str(output/name)],check=True)
 sources=[p for p in tests.iterdir() if p.is_file()]+[runtime/n for n in ('wifi-ping.c','wifi-ping.h','wifi-ping-lifetime.inc','wifi-gateway.c','wifi-gateway.h','prepare-wlanmgr.py')]
 sources+=[root/'runtime/vendor-sources/dlink/wlanmgr/myping.c',root/'modern/versions.json']
 record={'kernel':json.loads((root/'modern/versions.json').read_text())['kernel'],'cases':sum(groups.values()),'groups':groups,
  'hardware_tested':False,'wifi_association_tested':False,'main_application_started':False,'original_sdk_negative_controls':controls,
  'arm_binaries_sha256':{p.name:hashlib.sha256(p.read_bytes()).hexdigest() for p in output.glob('*-arm')},
  'sources_sha256':{str(p.relative_to(root)):hashlib.sha256(p.read_bytes()).hexdigest() for p in sorted(set(sources))},
  'evidence_sha256':{str(p.relative_to(root)):hashlib.sha256(p.read_bytes()).hexdigest() for p in output.iterdir() if p.is_file()},
  'scope':'complete production raw-ICMP echo and monitor worker under ASan/UBSan: explicit packet/source/route/syscall fault fixtures use actual datagram sockets/poll/pipes/threads/monotonic deadlines and balanced descriptors. Covers malformed IPv4/ICMP/checksums/fragments/identity/payload, stale replies, noise deadline, fresh repeated requests, no tight send retry, per-round selected-interface gateway, fallback, init errors, echo/interval stop, concurrent/idempotent stop and retained ownership on wake/join failures. Two actual unmodified host-kernel raw-ICMP loopback echo transactions are separate from these fixtures. Exact SDK negative controls reproduce second-send type 69 and 100 sends without waiting. No Internet probe, physical radio, target-kernel/board boot or application startup'}
 (root/'runtime/reports/wifi-ping.json').write_text(json.dumps(record,indent=2)+'\n')
 print('PASS: ping:',record['cases'],groups,'; SDK negative controls',controls,flush=True);return record
if __name__=='__main__':run()

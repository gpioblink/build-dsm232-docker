#!/usr/bin/env python3
"""Bounded route snapshot, real host-kernel reads and original SDK controls."""
from pathlib import Path
from concurrent.futures import ThreadPoolExecutor
import hashlib,json,re,shutil,socket,struct,subprocess

root=Path('/work')
tests=root/'modern/tests/gateway'
runtime=root/'modern/runtime'
output=root/'runtime/wifi-gateway'

def snapshot():
 text=Path('/proc/net/route').read_text();routes=[]
 for line in text.splitlines()[1:]:
  fields=line.split()
  if len(fields)<8:continue
  interface,destination,gateway,flags,_,_,metric,mask=fields[:8]
  if int(destination,16) or int(mask,16) or not int(flags,16)&1 or int(flags,16)&0x200:continue
  ip=socket.inet_ntoa(struct.pack('<I',int(gateway,16))) if int(gateway,16) else ''
  routes.append({'interface':interface,'metric':int(metric),'gateway':ip})
 return text,routes

def real_kernel(client,evidence):
 before,routes=snapshot();events=[];cases=0
 interfaces=['all','lo',*sorted({r['interface'] for r in routes if r['interface']!='lo'})]
 def query(interface):
  result=subprocess.run([*client,interface],capture_output=True,text=True,timeout=4)
  match=re.fullmatch(r'RESULT=(-?\d+) ERROR=(\d+) GATEWAY=([^\n]*)\n',result.stdout);assert match,result.stdout+result.stderr
  parsed=(int(match[1]),int(match[2]),match[3]);return parsed
 for interface in interfaces:
  applicable=[r for r in routes if interface=='all' or r['interface']==interface]
  expected=min(applicable,key=lambda r:r['metric'])['gateway'] if applicable else ''
  result=query(interface);assert result==(0,0,expected),(interface,result,expected)
  events.append({'interface':interface,'result':result});cases+=1
 result=query('cnc-no-such0');assert result[0]==-1 and result[1]>0 and not result[2];cases+=1
 with ThreadPoolExecutor(max_workers=4) as pool:
  answers=list(pool.map(query,['all','lo']*8))
 assert answers==[events[0]['result'],events[1]['result']]*8;cases+=1
 after,current=snapshot();assert current==routes,'route snapshot changed during read-only verification; rerun'
 evidence.write_text(json.dumps({'proc_route_before':before,'proc_route_after':after,'queries':events,
                                 'missing_interface':result,'concurrent_queries':len(answers),'cases':cases},indent=2)+'\n')
 return cases

def sdk_controls(reference,directory):
 def route(interface,metric,gateway):
  attrs=b''.join(struct.pack('HHI',8,type,value) for type,value in ((4,interface),(6,metric)))
  attrs+=struct.pack('HH',8,5)+socket.inet_aton(gateway)
  payload=struct.pack('BBBBBBBBI',socket.AF_INET,0,0,0,254,16,0,1,0)+attrs
  return struct.pack('IHHII',16+len(payload),24,2,1,424242)+payload
 events=[]
 for label,wire,expected in (
  ('other-interface',route(7,0,'192.0.2.1')+route(8,0,'198.51.100.1'),'198.51.100.1'),
  ('worse-metric',route(7,10,'192.0.2.1')+route(7,100,'192.0.2.99'),'192.0.2.99')):
  fixture=directory/(label+'.bin');fixture.write_bytes(wire)
  result=subprocess.run([*reference,str(fixture)],capture_output=True,text=True,timeout=4)
  assert result.returncode==0 and result.stdout.strip()==expected,result.stdout+result.stderr
  events.append({'fixture':label,'original_result':expected,'required_selected_gateway':'192.0.2.1'})
 (directory/'sdk-controls.json').write_text(json.dumps(events,indent=2)+'\n');return len(events)

def run():
 output.mkdir(parents=True,exist_ok=True)
 common=['-Wall','-Wextra','-Werror','-Wno-unused-parameter','-pthread','-I'+str(runtime)]
 subprocess.run(['cc','-O1','-g',*common,'-fsanitize=address,undefined','-fno-omit-frame-pointer','-fno-pie','-no-pie',
                 str(tests/'gateway-test.c'),'-o',str(output/'core')],check=True)
 result=subprocess.run([str(output/'core')],capture_output=True,text=True,stdin=subprocess.DEVNULL,timeout=15)
 (output/'core.log').write_text(result.stdout+result.stderr);assert result.returncode==0,result.stdout+result.stderr
 count=int(re.findall(r'GATEWAY_CASES=(\d+)',result.stdout)[0]);assert count==64
 subprocess.run(['cc','-O2',*common,str(tests/'client.c'),str(runtime/'wifi-gateway.c'),'-o',str(output/'client')],check=True)
 subprocess.run(['cc','-O0','-I'+str(root/'runtime/vendor-sources/dlink/wlanmgr'),str(tests/'sdk-reference.c'),'-o',str(output/'sdk-reference')],check=True)
 groups={'core':count,'host_kernel':real_kernel([str(output/'client')],output/'host-kernel.json')}
 controls=sdk_controls([str(output/'sdk-reference')],output)
 for name,paths in (('core-arm',[tests/'gateway-test.c']),('client-arm',[tests/'client.c',runtime/'wifi-gateway.c']),('sdk-reference-arm',[tests/'sdk-reference.c'])):
  subprocess.run(['arm-linux-gnueabi-gcc','-Os','-static','-march=armv6','-mfloat-abi=soft','-pthread','-I'+str(runtime),
                  '-I'+str(root/'runtime/vendor-sources/dlink/wlanmgr'),*[str(p) for p in paths],'-o',str(output/name)],check=True)
 sources=[p for p in tests.iterdir() if p.is_file()]+[runtime/n for n in ('wifi-gateway.c','wifi-gateway.h','prepare-wlanmgr.py')]
 sources+=[root/'runtime/vendor-sources/dlink/wlanmgr/mygateway.c',root/'modern/versions.json']
 record={'kernel':json.loads((root/'modern/versions.json').read_text())['kernel'],'cases':sum(groups.values()),'groups':groups,
         'hardware_tested':False,'wifi_association_tested':False,'main_application_started':False,'route_changes_performed':False,
         'original_sdk_wrong_gateway_controls':controls,
         'arm_binaries_sha256':{p.name:hashlib.sha256(p.read_bytes()).hexdigest() for p in output.glob('*-arm')},
         'sources_sha256':{str(p.relative_to(root)):hashlib.sha256(p.read_bytes()).hexdigest() for p in sorted(set(sources))},
         'evidence_sha256':{str(p.relative_to(root)):hashlib.sha256(p.read_bytes()).hexdigest() for p in output.iterdir() if p.is_file()},
         'scope':'complete production route parser/transport under ASan/UBSan: real datagram socket/poll/deadline/cancellation/descriptor operations with explicit netlink peer-address/request-response and syscall faults; a 1200-route multi-datagram snapshot and 10000 malformed vectors. Actual unmodified host Linux route dumps through NETLINK_ROUTE are compared with stable /proc/net/route snapshots, including selected interface, loopback, missing interface and 16 concurrent client-process reads. Exact SDK parser reproduces wrong-interface and wrong-metric choices. No route mutation, DHCP lease, target-kernel boot, board hardware or G-cluster startup is established; unsupported multipath/via/nexthop-ID main defaults fail explicitly. Deferred cancellation waits at most the query deadline before socket cleanup'}
 (root/'runtime/reports/wifi-gateway.json').write_text(json.dumps(record,indent=2)+'\n')
 print('PASS: gateway:',record['cases'],groups,'; original wrong-gateway controls',controls,flush=True);return record

if __name__=='__main__':run()

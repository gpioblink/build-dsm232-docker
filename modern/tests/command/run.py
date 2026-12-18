#!/usr/bin/env python3
"""Real client/daemon execution and SDK UDP compatibility; no board hardware."""
from pathlib import Path
import errno
import hashlib
import json
import os
import re
import shlex
import shutil
import signal
import socket
import stat
import struct
import subprocess
import tempfile
import time

root=Path('/work')
tests=root/'modern/tests/command'
runtime=root/'modern/runtime'
output=root/'runtime/wifi-command'
REQUEST=b'\0CNCSC1\0'
REPLY=b'\0CNCSR1\0'
def build(source,target,*extra):
 subprocess.run(['cc','-O2','-Wall','-Wextra','-Werror','-Wno-unused-parameter','-pthread','-I'+str(runtime),str(source),'-o',str(target),*extra],check=True)
def exercise(daemon,client,legacy,ready,log_path,stop_race):
 """Native or ARM wrapper paths; all jobs touch private RAM test files."""
 cases=0;events=[]
 def wait_ready(process):
  deadline=time.monotonic()+3
  while not ready.exists():
   assert process.poll() is None,log_path.read_text()
   assert time.monotonic()<deadline,'command daemon readiness timeout'
   time.sleep(.005)
 def checked(command,timeout=1000):
  result=subprocess.run([*client,'50010',str(timeout),command],capture_output=True,text=True,timeout=3)
  match=re.search(r'RESULT=(-?\d+) ERROR=(\d+) STATUS=(-?\d+)',result.stdout);assert match,result.stdout+result.stderr
  parsed=tuple(map(int,match.groups()));events.append({'command':command,'result':parsed})
  return parsed
 def packet(data,expect=True):
  with socket.socket(socket.AF_INET,socket.SOCK_DGRAM) as channel:
   channel.connect(('127.0.0.1',50010));channel.settimeout(2 if expect else .04);channel.send(data)
   try:reply=channel.recv(1024)
   except TimeoutError:
    assert not expect;return None
   assert expect,reply
   return reply
 def wire(command,identifier,deadline):return REQUEST+struct.pack('!QQ',identifier,deadline)+command
 def stop(process):
  if process.poll() is None:
   process.terminate()
   try:process.wait(timeout=2)
   except subprocess.TimeoutExpired:process.kill();process.wait();raise
 with tempfile.TemporaryDirectory(prefix='cnc-command-jobs-') as temporary,log_path.open('w+') as stream:
  directory=Path(temporary);marker=directory/'marker';leaked=directory/'leaked'
  inherited=os.open('/dev/null',os.O_RDONLY)
  process=subprocess.Popen([*daemon,'-d'],stdout=stream,stderr=subprocess.STDOUT,stdin=subprocess.DEVNULL,pass_fds=(inherited,))
  try:
   wait_ready(process);assert int(ready.read_text())==process.pid
   assert stat.S_IMODE(ready.stat().st_mode)==0o644;cases+=1
   other=subprocess.run([*daemon,'-d'],capture_output=True,text=True,timeout=2)
   assert other.returncode!=0 and int(ready.read_text())==process.pid;cases+=1
   assert checked('printf checked > '+shlex.quote(str(marker)))==(0,0,0) and marker.read_text()=='checked';cases+=1
   assert checked('exit 7')==(-1,errno.EREMOTEIO,7);cases+=1
   assert checked('kill -TERM $$')==(-1,errno.EREMOTEIO,256+signal.SIGTERM);cases+=1
   assert checked('test ! -e /proc/self/fd/'+str(inherited))==(0,0,0);cases+=1
   reply=packet(b'printf legacy > '+str(marker).encode());assert reply==b'syscmd finish!!' and marker.read_text()=='legacy';cases+=1
   result=subprocess.run([*legacy,'printf original > '+shlex.quote(str(marker))],capture_output=True,text=True,timeout=3)
   assert result.returncode==0 and marker.read_text()=='original';cases+=1
   reply=packet(b'exit 9');assert reply==b'syscmd finish!!';cases+=1
   maximum=b'true'+b' '*251
   reply=packet(wire(maximum,27,time.monotonic_ns()+1000000000));assert reply==REPLY+struct.pack('!Qi',27,0);cases+=1
   for malformed in (b'',b'\0bogus',REQUEST+struct.pack('!QQ',0,time.monotonic_ns()+1000000000)+b'true',
                     REQUEST+struct.pack('!QQ',28,time.monotonic_ns()+1000000000),
                     wire(b'true\0evil',29,time.monotonic_ns()+1000000000),b'true\0ignored',b'x'*256,
                     wire(b'x'*256,30,time.monotonic_ns()+1000000000),b'\0'+b'x'*500):
    packet(malformed,False);cases+=1
   reply=packet(wire(('echo stale > '+str(leaked)).encode(),31,time.monotonic_ns()-1))
   assert reply==REPLY+struct.pack('!Qi',31,-errno.ETIMEDOUT) and not leaked.exists();cases+=1
   # Queue expiry must stop a command before fork, not execute it after its
   # caller's budget elapsed behind another command.
   with socket.socket(socket.AF_INET,socket.SOCK_DGRAM) as first,socket.socket(socket.AF_INET,socket.SOCK_DGRAM) as second:
    first.connect(('127.0.0.1',50010));second.connect(('127.0.0.1',50010));first.settimeout(2);second.settimeout(2)
    first.send(wire(b'sleep 0.15',32,time.monotonic_ns()+1000000000));time.sleep(.02)
    second.send(wire(('echo queued > '+str(leaked)).encode(),33,time.monotonic_ns()+30000000))
    assert first.recv(1024)==REPLY+struct.pack('!Qi',32,0)
    assert second.recv(1024)==REPLY+struct.pack('!Qi',33,-errno.ETIMEDOUT) and not leaked.exists();cases+=1
   result=checked('sleep 0.4; echo late > '+shlex.quote(str(leaked)),50)
   assert result[0]==-1 and result[1]==errno.ETIMEDOUT
   time.sleep(.5);assert not leaked.exists() and checked('true')==(0,0,0);cases+=1
   assert checked('sleep 0.1 >/dev/null 2>&1 &')==(0,0,0);cases+=1
   # Replacing the marker must not let an exiting daemon unlink another
   # inode. The current daemon owns only the inode it published.
   replacement=directory/'replacement';replacement.write_text('replacement\n');os.replace(replacement,ready)
   stop(process);assert ready.read_text()=='replacement\n';ready.unlink();cases+=1
   process=subprocess.Popen([*daemon,'-d'],stdout=stream,stderr=subprocess.STDOUT,stdin=subprocess.DEVNULL)
   wait_ready(process);stop(process);assert not ready.exists();cases+=1
   # Nonregular readiness paths fail without following or replacing them.
   target=directory/'target';target.write_text('preserve');ready.symlink_to(target)
   rejected=subprocess.run([*daemon,'-d'],capture_output=True,text=True,timeout=2)
   assert rejected.returncode!=0 and ready.is_symlink() and target.read_text()=='preserve';ready.unlink();cases+=1
   os.mkfifo(ready,0o600)
   rejected=subprocess.run([*daemon,'-d'],capture_output=True,text=True,timeout=2)
   assert rejected.returncode!=0 and stat.S_ISFIFO(ready.stat().st_mode);ready.unlink();cases+=1
   # Deterministic lost-wakeup regression: the fixture delivers SIGTERM
   # after the loop guard and immediately before the actual idle poll.
   raced=subprocess.run([*stop_race,'-d'],capture_output=True,text=True,timeout=2)
   assert raced.returncode==0 and 'STOP_BEFORE_IDLE_POLL' in raced.stderr and not ready.exists()
   events.append({'shutdown_before_idle_poll':'PASS'});cases+=1
  finally:
   stop(process);os.close(inherited)
 assert not any(marker in log_path.read_text() for marker in ('ERROR: AddressSanitizer','runtime error:')),log_path.read_text()
 return cases,events

def run():
 output.mkdir(parents=True,exist_ok=True)
 prepared=output/'manager';subprocess.run(['python3',str(runtime/'prepare-wlanmgr.py'),str(prepared)],check=True)
 sanitizer=['-O1','-g','-fsanitize=address,undefined','-fno-omit-frame-pointer','-fno-pie','-no-pie']
 groups={}
 for name,label in (('control-test','COMMAND_CLIENT_CASES'),('glue-test','COMMAND_GLUE_CASES')):
  binary=output/name
  build(tests/(name+'.c'),binary,*sanitizer,'-I'+str(prepared))
  result=subprocess.run([str(binary)],capture_output=True,text=True,stdin=subprocess.DEVNULL,timeout=15)
  (output/(name+'.log')).write_text(result.stdout+result.stderr)
  assert result.returncode==0,result.stdout+result.stderr
  groups[name]=int(re.findall(label+r'=(\d+)',result.stdout)[0])
 build(runtime/'command-daemon.c',output/'daemon',*sanitizer,'-DCNC_COMMAND_READY="/tmp/cnc-command-test-ready"')
 build(tests/'client.c',output/'client',str(runtime/'command-control.c'))
 build(tests/'daemon-stop-test.c',output/'daemon-stop',*sanitizer,'-DCNC_COMMAND_READY="/tmp/cnc-command-test-ready"')
 legacy=output/'legacy-client.c'
 legacy.write_text('#include "syscmd.h"\nint main(int argc,char **argv){if(argc!=2)return 2;syscmd_init();mysystem(argv[1]);syscmd_fin();return 0;}\n')
 subprocess.run(['cc','-O0','-pthread','-I'+str(root/'runtime/vendor-sources/dlink/wlanmgr'),str(legacy),
                 str(root/'runtime/vendor-sources/dlink/wlanmgr/syscmd.c'),'-o',str(output/'legacy-client')],check=True)
 cases,events=exercise([str(output/'daemon')],[str(output/'client')],[str(output/'legacy-client')],
                       Path('/tmp/cnc-command-test-ready'),output/'daemon.log',[str(output/'daemon-stop')])
 groups['daemon']=cases;(output/'transactions.json').write_text(json.dumps(events,indent=2)+'\n')
 for name,paths in (('control-arm',[tests/'control-test.c']),('glue-arm',[tests/'glue-test.c']),
                    ('client-arm',[tests/'client.c',runtime/'command-control.c']),('daemon-arm',[runtime/'command-daemon.c']),
                    ('daemon-stop-arm',[tests/'daemon-stop-test.c'])):
  subprocess.run(['arm-linux-gnueabi-gcc','-Os','-static','-march=armv6','-mfloat-abi=soft',
                  '-pthread','-I'+str(runtime),'-I'+str(prepared),*[str(p) for p in paths],'-o',str(output/name)],check=True)
 subprocess.run(['arm-linux-gnueabi-gcc','-O0','-static','-march=armv6','-mfloat-abi=soft','-pthread',
                 '-I'+str(root/'runtime/vendor-sources/dlink/wlanmgr'),str(legacy),
                 str(root/'runtime/vendor-sources/dlink/wlanmgr/syscmd.c'),'-o',str(output/'legacy-client-arm')],check=True)
 sources=[p for p in tests.iterdir() if p.is_file()]
 sources+=[runtime/n for n in ('command-control.c','command-control.h','command-protocol.h','command-daemon.c','wifi-syscmd.c','wifi-syscmd.h','prepare-wlanmgr.py')]
 sources+=[root/'runtime/vendor-sources/dlink/wlanmgr'/n for n in ('syscmd.c','syscmd.h')]
 record={'cases':sum(groups.values()),'groups':groups,'hardware_tested':False,'main_application_started':False,
         'arm_binaries_sha256':{p.name:hashlib.sha256(p.read_bytes()).hexdigest() for p in output.iterdir() if p.is_file() and p.name.endswith('-arm')},
         'sources_sha256':{str(p.relative_to(root)):hashlib.sha256(p.read_bytes()).hexdigest() for p in sorted(set(sources))},
         'evidence_sha256':{str(p.relative_to(root)):hashlib.sha256(p.read_bytes()).hexdigest() for p in output.iterdir() if p.is_file()},
         'scope':'complete checked UDP client and SDK lifecycle adapter run under ASan/UBSan with real loopback sockets/threads/deadlines and explicit reply/error fixtures. Actual daemon runs shell commands, reports status, rejects expired/malformed work, kills timed-out checked process groups and publishes/removes its own readiness inode. Exact original SDK syscmd client proves legacy command/ACK compatibility; long legacy command duration and system()/ACK semantics are retained. No physical device/radio, DHCP lease, native board or G-cluster startup is established'}
 (root/'runtime/reports/wifi-command.json').write_text(json.dumps(record,indent=2)+'\n')
 print('PASS: command transport/SDK adapter/actual daemon:',record['cases'],groups,flush=True)
 return record

if __name__=='__main__':run()

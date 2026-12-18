#!/usr/bin/env python3
"""Actual original/new ARM environment tools and startup, with RAM MTD files."""
from pathlib import Path
import hashlib
import json
import re
import shutil
import struct
import subprocess
import tempfile
import zlib

root=Path('/work')
output=root/'runtime/wifi-arm-factory';output.mkdir(parents=True,exist_ok=True)
report_path=root/'runtime/reports/wifi-arm-factory.json';report_path.unlink(missing_ok=True)
runtime=json.loads((root/'runtime/reports/wifi-runtime.json').read_text())
factory=runtime['groups']['factory']
fixture=root/'runtime/wifi-factory/factory-arm'
cli=root/'runtime/wifi-factory/env-arm'
assert hashlib.sha256(fixture.read_bytes()).hexdigest()==factory['arm_binary_sha256']
assert hashlib.sha256(cli.read_bytes()).hexdigest()==factory['arm_cli_sha256']
qemu=shutil.which('qemu-arm-static');assert qemu
result=subprocess.run([qemu,'-cpu','arm1176',str(fixture)],capture_output=True,text=True,stdin=subprocess.DEVNULL,timeout=60)
(output/'core.log').write_text(result.stdout+result.stderr)
assert result.returncode==0,result.stdout+result.stderr
core_cases=int(re.findall(r'PASSED_CASES=(\d+)',result.stdout)[0]);assert core_cases==factory['cases']==65
boarddata=output/'boarddata-arm'
subprocess.run(['arm-linux-gnueabi-gcc','-Os','-static','-march=armv6','-mfloat-abi=soft','-Wall','-Wextra','-Werror',
                str(root/'modern/runtime/wifi-boarddata.c'),'-o',str(boarddata)],check=True)
groups={'core':core_cases,'sdk_get_compatibility':0,'cli':0,'startup':0,'delegate':0}
log=[]
vendor=root/'runtime/vendor-rootfs'
firmware=vendor/'lib/firmware/ath6k/AR6003/hw2.1.1'
def image(entries):
 payload=entries.ljust(8188,b'\0');assert len(payload)==8188
 return struct.pack('<I',zlib.crc32(payload))+payload
def copy_binary(directory,path):
 path=Path(path);target=directory/path.relative_to('/');target.parent.mkdir(parents=True,exist_ok=True)
 shutil.copy2(path.resolve(),target)
 linked=subprocess.check_output(['ldd',str(path)],text=True)
 for item in re.findall(r'(/[^\s()]+)',linked):
  library=Path(item);target=directory/library.relative_to('/');target.parent.mkdir(parents=True,exist_ok=True);shutil.copy2(library.resolve(),target)
def script(directory,path,text):
 target=directory/path.lstrip('/');target.parent.mkdir(parents=True,exist_ok=True)
 target.write_text('#!/bin/sh\n'+text);target.chmod(0o755)
with tempfile.TemporaryDirectory(prefix='cnc-arm-factory-') as temporary:
 directory=Path(temporary)
 for name in ('dev','lib','dlink','sys/class/net','sys/module','fixture'):(directory/name).mkdir(parents=True,exist_ok=True)
 shutil.copy2(qemu,directory/'qemu');shutil.copy2(vendor/'dlink/env',directory/'sdk-env')
 shutil.copy2(cli,directory/'checked-env');shutil.copy2(boarddata,directory/'boarddata')
 for library in ('ld-linux.so.3','libc.so.6','libgcc_s.so.1'):
  shutil.copy2((vendor/'lib'/library).resolve(),directory/'lib'/library)
 for program in ('/bin/sh','/bin/cat','/usr/bin/tr','/bin/mv','/bin/rm','/bin/mkdir'):copy_binary(directory,program)
 def execute(binary,*arguments):
  result=subprocess.run(['chroot',str(directory),'/qemu','-cpu','arm1176',binary,*arguments],
                        capture_output=True,text=True,stdin=subprocess.DEVNULL,timeout=10)
  log.append({'binary':binary,'argv':list(arguments),'status':result.returncode,'stdout':result.stdout,'stderr':result.stderr})
  return result
 for leading in (True,False):
  for index in (1,6):
   data=(b'\0' if leading else b'')+f'location=mtd{index}\0wifimode=sta\0country=US\0wifiaddr=02:11:22:aa:bb:cc\0\0'.encode()
   (directory/'dev'/f'mtd{index}').write_bytes(image(data))
  for command,index in (('get',1),('gets',6)):
   for key in ('location','wifimode','country'):
    result=execute('/sdk-env',command,key)
    expected={'location':f'mtd{index}' if leading else '', 'wifimode':'sta','country':'US'}[key]
    assert result.returncode==1 and result.stdout==expected and not result.stderr
    groups['sdk_get_compatibility']+=1
  if leading:
   for command,index in (('get',1),('gets',6)):
    for key,expected in (('location',f'mtd{index}'),('wifimode','sta'),('country','US'),('wifiaddr','02:11:22:aa:bb:cc')):
     result=execute('/checked-env',command,key)
     assert result.returncode==0 and result.stdout==expected and not result.stderr
     groups['cli']+=1
  else:
   for command,index in (('get',1),('gets',6)):
    result=execute('/checked-env',command,'location')
    assert result.returncode==0 and result.stdout==f'mtd{index}'
    groups['cli']+=1
 (directory/'dev/mtd1').write_bytes(image(b'\0empty=\0\0'))
 result=execute('/checked-env','get','empty');assert result.returncode==0 and not result.stdout;groups['cli']+=1
 result=execute('/checked-env','get','absent');assert result.returncode==1 and not result.stdout;groups['cli']+=1
 good=image(b'\0country=US\0\0')
 for data in (bytes([good[0]^1])+good[1:],good[:100],image(b'x'*8188)):
  (directory/'dev/mtd1').write_bytes(data)
  result=execute('/checked-env','get','country');assert result.returncode==1 and not result.stdout;groups['cli']+=1
 result=execute('/checked-env','get','country','extra');assert result.returncode==2;groups['cli']+=1
 # The fallback is a harmless native script here, never the real write tool.
 script(directory,'/dlink/env.sdk','printf \'%s\\n\' "$@" > /delegated\nexit 23\n')
 arguments=['set','a','literal $(touch /unexpected)','x; y']
 result=execute('/checked-env',*arguments)
 assert result.returncode==23 and (directory/'delegated').read_text().splitlines()==arguments
 assert not (directory/'unexpected').exists();groups['delegate']+=1
 # Same production setup shell; only the env/boarddata programs run as ARM.
 shutil.copy2(root/'modern/runtime/setup-wlan.sh',directory/'setup')
 script(directory,'/usr/sbin/cnc1800l-wifi-boarddata','exec /qemu -cpu arm1176 /boarddata "$@"\n')
 script(directory,'/sbin/modprobe', '''echo "modprobe $*" >> /calls
mkdir -p /sys/module/ath6kl_sdio /sys/class/net/wlan0
echo '02:11:22:aa:bb:cc' > /sys/class/net/wlan0/address
''')
 script(directory,'/sbin/ifconfig','echo "ifconfig $*" >> /calls\n')
 script(directory,'/cavium/atheros/olca32/image/iw','echo "iw $*" >> /calls\ncase "$*" in *"interface add"*) exit 22 ;; esac\n')
 script(directory,'/bin/sleep','echo sleep >> /calls\n')
 fw=directory/'lib/firmware/ath6k/AR6003/hw2.1.1';fw.mkdir(parents=True)
 for country in ('us','gb','jp'):shutil.copy2(firmware/('bdata_'+country+'.bin'),fw)
 for backend,country in (('sdk-env','US'),('checked-env','US'),('checked-env','GB'),('checked-env','JP')):
  shutil.rmtree(directory/'sys/module');(directory/'sys/module').mkdir()
  shutil.rmtree(directory/'sys/class/net');(directory/'sys/class/net').mkdir()
  for name in ('calls','factory-calls'):(directory/name).unlink(missing_ok=True)
  (fw/'bdata.bin').unlink(missing_ok=True)
  (directory/'dev/mtd1').write_bytes(image(b'\0country='+country.encode()+b'\0wifiaddr=02:11:22:aa:bb:cc\0\0'))
  script(directory,'/dlink/env',f'echo "$*" >> /factory-calls\nexec /qemu -cpu arm1176 /{backend} "$@"\n')
  result=subprocess.run(['chroot',str(directory),'/bin/sh','/setup'],capture_output=True,text=True,timeout=15)
  calls=(directory/'calls').read_text() if (directory/'calls').exists() else ''
  reads=(directory/'factory-calls').read_text().splitlines()
  log.append({'startup_backend':backend,'country':country,'status':result.returncode,'stdout':result.stdout,'stderr':result.stderr,'commands':calls,'factory_reads':reads})
  if backend=='sdk-env':
   assert result.returncode==1 and reads==['get wifiaddr'] and not calls
  else:
   assert result.returncode==0 and reads==['get wifiaddr','get country'],log[-1]
   assert 'modprobe ath6kl_sdio' in calls and 'iw reg set '+country in calls and 'ifconfig wlan0 up' in calls
   assert 'interface add' not in calls
   original=(firmware/('bdata_'+country.lower()+'.bin')).read_bytes();patched=(fw/'bdata.bin').read_bytes()
   assert patched[22:28]==bytes.fromhex('021122aabbcc')
   assert all(a==b for i,(a,b) in enumerate(zip(original,patched)) if i not in (4,5,22,23,24,25,26,27))
   check=0
   for i in range(0,1024,2):check^=patched[i]|patched[i+1]<<8
   assert check==0xffff
  groups['startup']+=1
(output/'transactions.json').write_text(json.dumps(log,indent=2)+'\n')
sources=[root/'modern/versions.json',root/'modern/runtime/setup-wlan.sh',root/'modern/runtime/wifi-boarddata.c',
         root/'modern/runtime/factory-env.c',root/'modern/runtime/factory-env.h',root/'modern/runtime/factory-env-cli.c',
         root/'modern/tests/wifi/factory-test.c',root/'runtime/vendor-sources/dlink/wlanmgr/crc32.c',
         root/'runtime/vendor-sources/dlink/wlanmgr/env.h',Path(__file__),vendor/'dlink/env']
sources+=[firmware/('bdata_'+country+'.bin') for country in ('us','gb','jp')]
sources+=[(vendor/'lib'/name).resolve() for name in ('ld-linux.so.3','libc.so.6','libgcc_s.so.1')]
record={'kernel':runtime['kernel'],'cases':sum(groups.values()),'groups':groups,
 'hardware_tested':False,'wifi_association_tested':False,'main_application_started':False,'physical_mtd_tested':False,
 'original_get_success_exit_status':1,'original_setup_stopped_before_driver':True,'checked_setup_countries':['US','GB','JP'],
 'scope':'static ARMv6 production factory reader/CLI and its complete 65-case file/error fixture run under QEMU ARM1176. The actual original SDK ARM env tool and glibc read CRC-valid regular-file fixtures through /dev/mtd1 and /dev/mtd6, proving get/gets mapping, leading-NUL encoding and exit status 1 after valid output. Actual setup-wlan.sh stops at that SDK status and reaches checked country/MAC/boarddata preparation with the new ARM CLI and ARM boarddata helper for US/GB/JP. Native shell, module/netdev/iw/ifconfig responses and a harmless legacy-command delegate are explicit fixtures. No physical MTD/SDIO/WMI/RF, association/AP/network or board/application startup is established; real SDK write commands are never executed',
 'arm_binary_sha256':factory['arm_binary_sha256'],'arm_cli_sha256':factory['arm_cli_sha256'],
 'sources_sha256':{str(p.relative_to(root)):hashlib.sha256(p.read_bytes()).hexdigest() for p in sorted(set(sources))},
 'evidence_sha256':{str(p.relative_to(root)):hashlib.sha256(p.read_bytes()).hexdigest() for p in
                    (output/'core.log',output/'transactions.json',boarddata,fixture,cli)}}
report_path.write_text(json.dumps(record,indent=2)+'\n')
print('PASS: ARM factory reader/CLI and actual SDK startup regression:',record['cases'],groups,'; no physical MTD/radio')

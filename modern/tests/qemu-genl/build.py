#!/usr/bin/env python3
"""Build a hash-pinned, opt-in test transport; never change production ARM code."""
from pathlib import Path
import hashlib,json,os,platform,runpy,shutil,subprocess,sys,tarfile,tempfile,urllib.request
root=Path('/work');tests=root/'modern/tests/qemu-genl';output=root/'runtime/qemu-genl';output.mkdir(exist_ok=True)
archive=output/'qemu-8.2.2.tar.xz';archive_sha='847346c1b82c1a54b2c38f6edbd85549edeb17430b7d4d3da12620e2962bc4f3'
assert platform.machine()=='x86_64' and sys.byteorder=='little'
if not archive.exists():
 with urllib.request.urlopen('https://download.qemu.org/qemu-8.2.2.tar.xz',timeout=60) as response,archive.open('wb') as out:shutil.copyfileobj(response,out)
assert hashlib.sha256(archive.read_bytes()).hexdigest()==archive_sha
patch=runpy.run_path(str(tests/'patch.py'))
patch_sha=hashlib.sha256((tests/'patch.py').read_bytes()).hexdigest()
source=output/('source-'+patch_sha[:16])
if not source.exists():
 with tempfile.TemporaryDirectory(dir=output,prefix='extract-safe-') as staging:
  with tarfile.open(archive) as tar:tar.extractall(staging,members=(m for m in tar if not m.name.startswith('qemu-8.2.2/roms/')),filter='data')
  (Path(staging)/'qemu-8.2.2').rename(source)
 p=source/'linux-user/syscall.c';p.write_bytes(patch['patched'](p.read_bytes()))
def tree_hash(path):
 digest=hashlib.sha256()
 for p in sorted(path.rglob('*')):
  if p.is_file():digest.update(str(p.relative_to(path)).encode()+b'\0'+hashlib.sha256(p.read_bytes()).digest())
 return digest.hexdigest()
source_sha=tree_hash(source)
input_paths=[p for p in tests.iterdir() if p.is_file()]+[root/'modern/runtime/wifi-channel.c',root/'modern/runtime/wifi-channel.h']
inputs={str(p.relative_to(root)):hashlib.sha256(p.read_bytes()).hexdigest() for p in input_paths}
record_path=output/'build.json';cached=json.loads(record_path.read_text()) if record_path.exists() else {}
binary=output/'qemu-arm-nl80211'
if cached.get('sources_sha256')==inputs and cached.get('source_tree_sha256')==source_sha and binary.exists() and hashlib.sha256(binary.read_bytes()).hexdigest()==cached.get('binary_sha256'):
 print('Test QEMU cache matches pinned source, patch, scripts and binary');raise SystemExit(0)
build=output/('build-'+patch_sha[:16]);build.mkdir(exist_ok=True)
arguments=[str(source/'configure'),'--target-list=arm-linux-user','--static','--disable-system','--enable-linux-user','--disable-bsd-user','--disable-tools','--disable-guest-agent','--disable-docs','--disable-plugins','--without-default-features','--disable-download','--disable-werror']
if not (build/'build.ninja').exists():subprocess.run(arguments,cwd=build,check=True)
assert '\n#define CONFIG_RTNETLINK\n' in (build/'config-host.h').read_text()
subprocess.run(['ninja','-j'+os.environ.get('KERNEL_JOBS','2'),'qemu-arm'],cwd=build,check=True)
shutil.copy2(build/'qemu-arm',binary)
subprocess.run(['strip',str(binary)],check=True)
assert 'INTERP' not in subprocess.check_output(['readelf','-l',str(binary)],text=True)
# Keep the installed translator's refusal as a separate observed control.
common=['-O2','-Wall','-Wextra','-Werror','-Wno-misleading-indentation','-static','-pthread','-I'+str(root/'modern/runtime')]
for compiler,name,extra in (('cc','nlctrl-native',[]),('arm-linux-gnueabi-gcc','nlctrl-arm',['-march=armv6','-mfloat-abi=soft'])):
 subprocess.run([compiler,*common,*extra,str(tests/'nlctrl.c'),'-o',str(output/name)],check=True)
stock=shutil.which('qemu-arm-static');assert stock
probes=[('native',[str(output/'nlctrl-native')],{},0),('stock',[stock,'-cpu','arm1176',str(output/'nlctrl-arm')],{},1),('patched-off',[str(binary),'-cpu','arm1176',str(output/'nlctrl-arm')],{},1),('patched-on',[str(binary),'-cpu','arm1176',str(output/'nlctrl-arm')],{'DSM232_QEMU_NL80211':'1'},0)]
for label,command,extra,expected in probes:
 env=os.environ.copy();env.pop('DSM232_QEMU_NL80211',None);env.update(extra)
 result=subprocess.run(command,env=env,capture_output=True,text=True,timeout=5)
 (output/(label+'.log')).write_text(result.stdout+result.stderr)
 assert result.returncode==expected,(label,result.stdout,result.stderr)
 assert ('NLCTRL_RESULT=0 ERROR=0 FAMILY=16' if not expected else 'NLCTRL_RESULT=-1 ERROR=93 FAMILY=0') in result.stdout,(label,result.stdout)
record={'version':'8.2.2','archive_url':'https://download.qemu.org/qemu-8.2.2.tar.xz','archive_sha256':archive_sha,'excluded_archive_subtree':'roms/ firmware (unused by arm-linux-user; contains absolute build-host symlinks)','original_syscall_sha256':patch['ORIGINAL'],'patched_syscall_sha256':hashlib.sha256((source/'linux-user/syscall.c').read_bytes()).hexdigest(),'source_directory':str(source.relative_to(root)),'source_tree_sha256':tree_hash(source),'configure':arguments,'cases':4,'hardware_tested':False,'main_application_started':False,'binary_sha256':hashlib.sha256(binary.read_bytes()).hexdigest(),'stock_qemu_sha256':hashlib.sha256(Path(stock).read_bytes()).hexdigest(),'sources_sha256':inputs,'evidence_sha256':{str(p.relative_to(root)):hashlib.sha256(p.read_bytes()).hexdigest() for p in [binary,output/'nlctrl-native',output/'nlctrl-arm',*[output/(label+'.log') for label,_,_,_ in probes]]},'scope':'test-only ARM32 little-endian on x86_64 Generic Netlink pass-through, explicit DSM232_QEMU_NL80211=1 opt-in; real nlctrl lookup compared to native host kernel. Stock and unenabled translator refusal retained. No synthetic response or wiphy/state/key/packet injection, no general Generic Netlink-family or cross-endian support claim; separate hwsim test covers actual nl80211/ARM WPA2 execution'}
record_path.write_text(json.dumps(record,indent=2)+'\n');print('PASS: pinned opt-in QEMU transport and four actual-kernel probes')

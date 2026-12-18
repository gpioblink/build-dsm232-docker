#!/usr/bin/env python3
"""Real Linux nl80211/scan/AP/association/DHCP, with virtual hwsim radios."""
from pathlib import Path
import hashlib
import json
import os
import errno
import pty
import re
import select
import subprocess
import shutil
import time
import struct
import zlib
root=Path('/work')
tests=root/'modern/tests/wifi-hwsim'
output=root/'runtime/wifi-channel-sim'
output.mkdir(parents=True,exist_ok=True)
version=json.loads((root/'modern/versions.json').read_text())['kernel']
kernel=root/'kernel'/('linux-'+version)
report_path=root/'runtime/reports/wifi-channel-sim.json'
report_path.unlink(missing_ok=True)
# Compile the checked ARM helper/startup fixture if its bound inputs changed.
dhcp_report=root/'runtime/reports/wifi-dhcp.json'
dhcp=json.loads(dhcp_report.read_text()) if dhcp_report.is_file() else {}
dhcp_current=bool(dhcp.get('sources_sha256')) and all((root/p).is_file() and hashlib.sha256((root/p).read_bytes()).hexdigest()==digest for group in ('sources_sha256','evidence_sha256') for p,digest in dhcp.get(group,{}).items())
if not dhcp_current:
 subprocess.run(['python3',str(root/'modern/tests/dhcp/run.py')],check=True)
 dhcp=json.loads(dhcp_report.read_text())
ping_report=root/'runtime/reports/wifi-ping.json'
ping=json.loads(ping_report.read_text()) if ping_report.is_file() else {}
ping_current=bool(ping.get('sources_sha256')) and all((root/p).is_file() and hashlib.sha256((root/p).read_bytes()).hexdigest()==digest for group in ('sources_sha256','evidence_sha256') for p,digest in ping.get(group,{}).items())
if not ping_current:
 subprocess.run(['python3',str(root/'modern/tests/ping/run.py')],check=True)
 ping=json.loads(ping_report.read_text())
manager_root=root/'build-modern-vendor'
manager_build=json.loads((manager_root/'userspace/wlanmgr-build.json').read_text())
manager=manager_root/'rootfs/dlink/wlanmgr'
manager_supplicant=manager_root/'rootfs/usr/sbin/wpa_supplicant'
manager_supplicant_sha256=hashlib.sha256(manager_supplicant.read_bytes()).hexdigest()
assert manager_supplicant_sha256==json.loads((root/'runtime/reports/wifi-real-control.json').read_text())['daemon_sha256'],'Build and check the current ARM supplicant first'
assert hashlib.sha256(manager.read_bytes()).hexdigest()==manager_build['binary_sha256'],'Build the current vendor profile first'
for name,digest in manager_build['prepared_sha256'].items():assert hashlib.sha256((manager_root/'userspace/wlanmgr'/name).read_bytes()).hexdigest()==digest,'Stale prepared manager: '+name
for p,digest in manager_build['sources_sha256'].items():assert hashlib.sha256((root/p).read_bytes()).hexdigest()==digest,'Stale manager build: '+p
# Explicit CRC-valid factory-file fixture, never a physical factory dump.
factory_payload=b'\0wifimode=sta\0FIRST_BOOT=0\0\0'.ljust(8188,b'\xff')
(output/'manager-factory.bin').write_bytes(struct.pack('<I',zlib.crc32(factory_payload)&0xffffffff)+factory_payload)
test_qemu_report=root/'runtime/qemu-genl/build.json'
assert test_qemu_report.exists(),'Run build-test-qemu-genl first'
test_qemu=json.loads(test_qemu_report.read_text());assert test_qemu['cases']==4
for mapping in ('sources_sha256','evidence_sha256'):
 for p,digest in test_qemu[mapping].items():assert hashlib.sha256((root/p).read_bytes()).hexdigest()==digest,'Stale test QEMU input/evidence: '+p
qemu_genl=root/'runtime/qemu-genl/qemu-arm-nl80211'
assert hashlib.sha256(qemu_genl.read_bytes()).hexdigest()==test_qemu['binary_sha256']
native_inputs=[tests/name for name in ('test-ap.c','build-native.sh','busybox.config','netns-station.c')]+[root/'modern/tests/gateway/client.c',root/'modern/tests/dhcp/ui-reader.c']
native_inputs+=[root/'modern/runtime'/name for name in ('wifi-channel.c','wifi-channel.h','wifi-ap.c','wifi-ap.h','wifi-ap-glue.inc','wifi-mode.c','wifi-mode.h','wifi-station.c','wifi-station.h','wifi-control.c','wifi-control.h','wifi-gateway.c','wifi-gateway.h','command-daemon.c','command-protocol.h','hostapd.config','wpa_supplicant.config')]
for package in ('userspace/hostapd-2.12','userspace/wpa_supplicant-2.12','userspace/libnl-3.12.0','busybox-1.37.0'):
 native_inputs+=[p for p in (root/'kernel'/package).rglob('*') if p.is_file() and
                 'build' not in p.relative_to(root/'kernel'/package).parts and
                 (p.suffix in ('.c','.h','.in','.m4','.am','.ac','.mk','.sh','.pl','.py') or p.name.startswith('Makefile') or p.name in ('configure','Config.in','Kconfig','VERSION'))]
native_manifest=output/'native/manifest.json'
native_sources={str(p.relative_to(root)):hashlib.sha256(p.read_bytes()).hexdigest() for p in sorted(set(native_inputs))}
compiler=subprocess.check_output(['cc','--version'],text=True).splitlines()[0]
cached=json.loads(native_manifest.read_text()) if native_manifest.exists() else {}
valid=(cached.get('sources_sha256')==native_sources and cached.get('compiler')==compiler and
       bool(cached.get('binaries_sha256')) and all((root/p).is_file() and hashlib.sha256((root/p).read_bytes()).hexdigest()==d for p,d in cached.get('binaries_sha256',{}).items()))
if not valid:
 subprocess.run(['bash',str(tests/'build-native.sh')],check=True)
 cached={'sources_sha256':native_sources,'compiler':compiler,'binaries_sha256':{str(p.relative_to(root)):hashlib.sha256(p.read_bytes()).hexdigest() for p in (output/'native/bin').iterdir() if p.is_file()}}
 native_manifest.write_text(json.dumps(cached,indent=2)+'\n')
else: print('Native hwsim userspace cache matches checked sources/binaries',flush=True)
(output/'seed').write_bytes(os.urandom(32))
entries=[]
for directory in ('/manager-arm-bin','/manager-exec','/sdk','/sdk/bin','/sdk/sbin','/sdk/lib','/sdk-exec','/sdk-tools','/etc','/cavium','/dev','/proc','/sys','/tmp','/runconfig','/var','/var/run','/bin','/usr','/usr/sbin','/sbin','/dlink','/dlink/udhcp_script','/lib','/lib/firmware'):
    entries.append('dir '+directory+' 0755 0 0')
for name,major,minor in (('console',5,1),('null',1,3),('random',1,8),('urandom',1,9)):
    entries.append(f'nod /dev/{name} 0600 0 0 c {major} {minor}')
def file(target,source,mode='0755'):
    entries.append(f'file {target} {source} {mode} 0 0')
file('/init',tests/'guest-init.sh')
file('/lease.sh',tests/'lease.sh')
file('/station-init.sh',tests/'station-init.sh')
file('/manager-init.sh',tests/'manager-init.sh')
file('/manager-arm',manager)
file('/manager-arm-bin/wpa_supplicant',manager_supplicant)
file('/manager-wpa-arm.sh',tests/'manager-wpa-arm.sh')
file('/manager-dhcpd.conf',tests/'manager-dhcpd.conf','0600')
entries.append('slink /manager-exec/wpa_supplicant /qemu-arm-nl80211 0777 0 0')
file('/dev/mtd1',output/'manager-factory.bin','0400')
# The saved SDK build's actual ARM BusyBox client uses its original glibc.
# QEMU is a user-mode CPU translator inside this isolated UML guest.
qemu=root/'runtime/wifi-sdk-dhcp/qemu-arm'
installed=shutil.which('qemu-arm-static')
if installed:
 qemu.parent.mkdir(parents=True,exist_ok=True);shutil.copy2(installed,qemu)
assert qemu.is_file(), 'Run the test-wifi-hwsim runtime-checker service for QEMU'
file('/qemu-arm',qemu)
file('/qemu-arm-nl80211',qemu_genl)
# Preserve the SDK client's native exec-name for production owned-PID checks.
# This is the same translator byte-for-byte, invoked through a named alias.
entries.append('slink /sdk-exec/udhcpc /qemu-arm 0777 0 0')
sdk=root/'runtime/vendor-rootfs'
file('/sdk/bin/busybox',sdk/'bin/busybox')
entries.append('slink /sdk/sbin/udhcpc ../bin/busybox 0777 0 0')
for name in ('ld-linux.so.3','libc.so.6','libgcc_s.so.1'):
 file('/sdk/lib/'+name,(sdk/'lib'/name).resolve())
file('/lease-fail.sh',tests/'lease-fail.sh')
file('/sbin/udhcpc',tests/'sdk-udhcpc.sh')
file('/dhcp-event-arm',root/'runtime/wifi-dhcp/event-arm')
file('/dhcp-start-arm',root/'runtime/wifi-dhcp/start-arm')
file('/ping-arm',root/'runtime/wifi-ping/client-arm')
file('/usr/sbin/cnc1800l-dhcp-event',tests/'dhcp-event-arm.sh')
file('/checked-dhcp-script',root/'modern/runtime/dhcp-event.sh')
file('/dlink/udhcp_script/udhcpc.script',tests/'dhcp-script-arm.sh')
file('/sdk-tools/dispatch',tests/'sdk-tool.sh')
for applet in ('ifconfig','route','arping'):
 entries.append('slink /sdk-tools/'+applet+' dispatch 0777 0 0')
file('/dlink/udhcp_script/udhcpc.sdk',sdk/'dlink/udhcp_script/udhcpc.script')
file('/dlink/udhcp_script/udhcpc.notify',sdk/'dlink/udhcp_script/udhcpc.notify')
file('/seed',output/'seed','0400')
file('/neighbor.conf',tests/'neighbor.conf','0600')
file('/dlink/udhcp_script/udhcpd.conf',tests/'dhcpd.conf','0600')
regulatory=root/'kernel/userspace/wireless-regdb-2026.09.03'
for name in ('regulatory.db','regulatory.db.p7s'):
 file('/lib/firmware/'+name,regulatory/name,'0644')
file('/bin/busybox',output/'native/bin/busybox')
for applet in ('sh','mount','mkdir','cat','echo','grep','sed','sleep','printf','ifconfig','route','ping','mkfifo','rm','kill','arping','poweroff'):
    entries.append(f'slink /bin/{applet} busybox 0777 0 0')
entries+=['slink /sbin/ifconfig /bin/busybox 0777 0 0','slink /dlink/udhcpd /bin/busybox 0777 0 0','slink /dlink/udhcpc /bin/busybox 0777 0 0']
for program in ('hostapd','hostapd_cli','wpa_supplicant','wpa_cli'):
    file('/usr/sbin/'+program,output/'native/bin'/program)
file('/test-ap',output/'native/bin/test-ap')
file('/gateway',output/'native/bin/gateway')
file('/netns-station',output/'native/bin/netns-station')
file('/command-daemon',output/'native/bin/command-daemon')
file('/ui-reader',output/'native/bin/ui-reader')
(output/'rootfs.list').write_text('\n'.join(entries)+'\n')
os.environ.setdefault('TMPDIR','/tmp')
subprocess.run(['python3','tools/testing/kunit/kunit.py','build','--arch=um','--kunitconfig='+str(tests/'kunitconfig'),
                '--build_dir='+str(output/'linux-build'),'--jobs='+os.environ.get('KERNEL_JOBS','2')],cwd=kernel,check=True)
master,slave=pty.openpty()
process=subprocess.Popen([str(output/'linux-build/linux'),'mem=512M','console=tty','con=null','con0=fd:0',
                          'mac80211_hwsim.radios=3','kunit.enable=0','init=/init'],stdin=slave,stdout=slave,stderr=slave)
os.close(slave)
try:
 deadline=time.monotonic()+150
 with (output/'kernel.log').open('wb') as capture:
  while True:
   if time.monotonic()>=deadline:raise subprocess.TimeoutExpired(process.args,150)
   readable,_,_=select.select([master],[],[],0.5)
   if not readable:continue
   try:data=os.read(master,65536)
   except OSError as error:
    if error.errno==errno.EIO:break
    raise
   if not data:break
   capture.write(data);capture.flush()
 process.wait(timeout=max(0.1,deadline-time.monotonic()))
finally:
 if process.poll() is None:process.kill();process.wait()
 os.close(master)
log=(output/'kernel.log').read_text(errors='replace')
assert process.returncode==0 and 'CNC_VIRTUAL_WIFI_PASS' in log,log[-9000:]
assert 'CNC_VIRTUAL_WIFI_FAILED' not in log
for marker in ('CNC_VIRTUAL_AP_ENABLED','CNC_VIRTUAL_ASSOCIATED'):
 assert marker in log,marker
channel=int(re.findall(r'CNC_VIRTUAL_CHANNEL=(\d+)',log)[0]);assert 1<=channel<=13 and channel!=6
scanned_channel,fresh_bss=map(int,re.findall(r'Selected AP channel (\d+) from (\d+) fresh BSS records',log)[0])
assert scanned_channel==channel and fresh_bss>=1 and 'Wi-Fi scan failed' not in log
lease=re.findall(r'CNC_VIRTUAL_DHCP=(192\.168\.8\.\d+)',log)[0]
assert 100<=int(lease.rsplit('.',1)[1])<=200
assert 'CNC_VIRTUAL_GATEWAY=192.168.8.1' in log
assert 'CNC_VIRTUAL_NETNS_SEPARATE' in log and 'CNC_VIRTUAL_IPV4_DATA_PASS' in log
assert '2 packets transmitted, 2 packets received, 0% packet loss' in log
assert 'CNC_VIRTUAL_SDK_ARM_DHCP_PASS' in log and 'CNC_VIRTUAL_SDK_HOOK_FAILURE_IGNORED' in log
for marker in ('CNC_VIRTUAL_CHECKED_DHCP_PASS','CNC_VIRTUAL_CHECKED_DHCP_RENEW_PASS','CNC_VIRTUAL_CHECKED_DHCP_FAILURE_REJECTED'):
 assert marker in log,marker
assert 'CNC_VIRTUAL_ARM_KEEPALIVE_PASS' in log
ping_match=re.findall(r'PING_PROBES=(\d+) SENT=(\d+) REPLIES=(\d+) FAILURES=(\d+) CANCELLED=(\d+) IGNORED=(\d+) ERROR=(\d+) ELAPSED_MS=(\d+)',log)
assert len(ping_match)==1,ping_match
probes,sent,replies,failures,cancelled,ignored,error,elapsed=map(int,ping_match[0])
assert probes==sent==replies==2 and failures==cancelled==error==0 and 30000<=elapsed<45000,ping_match
for marker in ('CNC_VIRTUAL_MANAGER_PRIVATE_MOUNTS','CNC_VIRTUAL_ARM_MANAGER_CONNECTED','CNC_VIRTUAL_ARM_MANAGER_STOPPED','CNC_VIRTUAL_MANAGER_ROUTER_RETAINED','CNC_VIRTUAL_ARM_SUPPLICANT_WPA2_CCMP'):
 assert marker in log,marker
assert 'CNC_VIRTUAL_MANAGER_FAILED' not in log
manager_lease=re.findall(r'ip_address=(192\.168\.9\.\d+)',log)[0]
assert 100<=int(manager_lease.rsplit('.',1)[1])<=200
for marker in ('WARNING:','BUG:','Oops:','Kernel panic'):
    assert marker not in log,marker
sources=list(tests.glob('*'))+[root/'modern/versions.json',regulatory/'regulatory.db',regulatory/'regulatory.db.p7s']+native_inputs
sources+=[root/'modern/runtime'/name for name in ('wifi-channel.c','wifi-channel.h','wifi-ap.c','wifi-ap.h','wifi-ap-glue.inc',
            'wifi-mode.c','wifi-mode.h','wifi-station.c','wifi-station.h','wifi-control.c','wifi-control.h','wifi-gateway.c','wifi-gateway.h','command-daemon.c','command-protocol.h','hostapd.config','wpa_supplicant.config')]
for directory in ('net/wireless','net/mac80211','drivers/net/wireless/virtual','net/ipv4','net/core','net/netlink','include/net','include/uapi/linux'):
    sources+=[p for p in (kernel/directory).rglob('*') if p.suffix in ('.c','.h')]
sources += [root/p for p in dhcp['sources_sha256']]
sources += [root/p for p in ping['sources_sha256']]
sources += [root/p for p in manager_build['sources_sha256']]
sources += [manager_root/'userspace/wpa_supplicant.config']
sources += [root/p for p in test_qemu['sources_sha256']]
sources += [root/test_qemu['source_directory']/'linux-user/syscall.c']
sources += [qemu,sdk/'bin/busybox',sdk/'dlink/udhcp_script/udhcpc.script',sdk/'dlink/udhcp_script/udhcpc.notify',*[(sdk/'lib'/n).resolve() for n in ('ld-linux.so.3','libc.so.6','libgcc_s.so.1')]]
sources += [kernel/name for name in ('net/socket.c','kernel/nsproxy.c','kernel/fork.c','fs/nsfs.c','include/linux/nsproxy.h','include/linux/proc_ns.h')]
report={'kernel':version,'cases':13,'hardware_tested':False,'wifi_association_tested':False,'main_application_started':False,
        'virtual_ap_started':True,'virtual_association_tested':True,'virtual_dhcp_tested':True,'virtual_gateway_tested':True,'virtual_ipv4_data_tested':True,'station_separate_netns':True,'sdk_arm_dhcp_tested':True,'sdk_hook_failure_ignored':True,'checked_sdk_dhcp_startup':True,'checked_sdk_dhcp_renewal':True,'checked_sdk_dhcp_failure_rejected':True,'arm_keepalive_tested':True,'full_arm_manager_station_tested':True,'full_arm_supplicant_station_tested':True,'manager_wpa2_psk_ccmp_tested':True,'manager_dhcp_address':manager_lease,'manager_factory_source':'explicit CRC-valid regular-file fixture','manager_runtime_mounts_private':True,'keepalive_replies':replies,'keepalive_interval_ms':30000,'keepalive_elapsed_ms':elapsed,'selected_gateway':'192.168.8.1',
        'selected_channel':channel,'neighbor_channel':6,'fresh_bss':fresh_bss,'scan_completed':True,'dhcp_address':lease,'radio_backend':'mac80211_hwsim',
        'scope':'production channel/AP/config/control/process helpers and station launcher execute without network syscall/daemon substitutes in isolated Linux UML with three hwsim radios and separate station netns. Native hostapd/supplicant/current BusyBox perform scan/AP/association/DHCP and IPv4 data. The saved SDK build BusyBox 1.19.4 client, shell and networking applets execute as actual ARM code under QEMU ARM1176; the checked DHCP startup/event helpers are the actual production static ARM binaries, with the native production checked command daemon, real guest netlink/ioctls/routes/DNS files and FIFO writes to an explicit test receiver. Tests cover SDK ignored hook exit 23, checked startup/data, SIGUSR1 renewal after ticket retirement, owned-PID stop and a real DNS rename-to-directory failure that the SDK client exits zero after but the checked caller rejects/cleans up without net_status 1. QEMU uses fixed translated base -B 0x100000000 because its automatic guest-base search failed intermittently in UML, and an exec alias named udhcpc preserves the native client comm for the unchanged production PID guard. The actual production ARM raw-ICMP worker then refreshes the real selected-interface gateway and receives two matching echo replies over virtual-radio IPv4, with its normal 30-second post-round interval and joined stop. An additional scenario starts the exact GUI-profile static ARM wlanmgr main in a fresh network namespace and private runtime mounts with the moved real hwsim radio initialized as wlan0. Factory input is an explicit CRC-valid regular-file fixture and saved settings describe only the virtual AP. Main executes factory selection, production mode/launcher/control, saved-config restoration, real checked commands and SDK DHCP, DNS/FIFO commit and actual IPv4 data, remains live, then exits through real supplicant/control shutdown with joined workers. This scenario also uses the exact GUI-profile static ARM wpa_supplicant over actual nl80211/packet sockets; the secured virtual peer requires WPA2-PSK/CCMP and serves a distinct 192.168.9.0/24 subnet. Native wpa_cli observes COMPLETED/WPA2-PSK/CCMP, actual DNS/IP/FIB/IPv4 data and unchanged daemon comm are checked. AP peers and command server remain native guest executables. The fixture explicitly stops its DHCP daemon after manager shutdown. Stock QEMU refuses NETLINK_GENERIC; only the full-manager supplicant uses a separately hash-pinned test translator with opt-in same-endian ARM32/x86_64 nlctrl/nl80211 pass-through. Kernel replies and keys/packets are not synthesized; this is not general Generic Netlink-family/cross-endian support. Actual board factory MTD, SDIO and GUI consumption are outside this guest. No ARM board kernel boot, ath6kl/AR6003 SDIO/WMI/RF, NAND/HDMI or G-cluster startup proof',
        'sources_sha256':{str(p.relative_to(root)):hashlib.sha256(p.read_bytes()).hexdigest() for p in sorted(set(sources)) if p.is_file()},
        'dhcp_arm_binaries_sha256':dhcp['arm_binaries_sha256'],
        'ping_arm_binaries_sha256':ping['arm_binaries_sha256'],
        'manager_arm_binary_sha256':manager_build['binary_sha256'],
        'manager_supplicant_arm_binary_sha256':manager_supplicant_sha256,
        'qemu_generic_netlink_sha256':test_qemu['binary_sha256'],
        'qemu_generic_netlink_opt_in':'DSM232_QEMU_NL80211=1',
        'evidence_sha256':{str(p.relative_to(root)):hashlib.sha256(p.read_bytes()).hexdigest() for p in
                          (qemu_genl,test_qemu_report,manager_supplicant,manager,manager_root/'userspace/wlanmgr-build.json',output/'manager-factory.bin',root/'runtime/wifi-ping/client-arm',root/'runtime/wifi-dhcp/event-arm',root/'runtime/wifi-dhcp/start-arm',output/'native/manifest.json',output/'kernel.log',output/'rootfs.list',output/'linux-build/linux',output/'linux-build/.config',*(output/'native/bin').iterdir()) if p.is_file()}}
report_path.parent.mkdir(parents=True,exist_ok=True)
report_path.write_text(json.dumps(report,indent=2)+'\n')
print('PASS: real Linux hwsim scan/AP/association/DHCP; thirteen virtual-radio cases including full production ARM manager startup, checked SDK ARM DHCP, ARM raw-ICMP keepalive and selected-interface DHCP gateway and cross-netns IPv4 data; no DSM232 hardware')

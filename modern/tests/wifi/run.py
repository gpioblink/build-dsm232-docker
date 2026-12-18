#!/usr/bin/env python3
"""Check real firmware parsing and the single-interface runtime adapter.

No card, radio, WMI exchange or network association is emulated. Process,
netdev ioctl and startup-command substitutes are confined to these fixtures.
"""
from pathlib import Path
import hashlib
import json
import os
import re
import runpy
import shutil
import subprocess
import tempfile
import struct
import zlib

root = Path('/work')
tests = root / 'modern/tests/wifi'
reports = root / 'runtime/reports'
reports.mkdir(parents=True, exist_ok=True)
report_path = reports / 'wifi-runtime.json'
report_path.unlink(missing_ok=True)
version = json.loads((root / 'modern/versions.json').read_text())['kernel']
kernel = root / 'kernel' / ('linux-' + version)
ath = kernel / 'drivers/net/wireless/ath/ath6kl'
firmware = root / 'runtime/vendor-rootfs/lib/firmware/ath6k/AR6003/hw2.1.1'
sources = list(tests.glob('*')) + [root / 'modern/runtime' / name for name in (
    'wifi-mode.c', 'wifi-mode.h', 'prepare-wlanmgr.py', 'setup-wlan.sh',
    'wifi-boarddata.c', 'build-userspace.sh', 'wifi-station.c', 'wifi-station.h', 'wifi-receive.inc', 'wifi-control.c', 'wifi-control.h', 'wifi-wps.c', 'wifi-wps.h', 'wifi-ap.c', 'wifi-ap.h', 'wifi-channel.c', 'wifi-channel.h', 'factory-env.c', 'factory-env.h', 'factory-env-cli.c', 'wifi-gateway.c', 'wifi-gateway.h', 'wifi-dhcp.c', 'wifi-dhcp.h', 'dhcp-event.c', 'dhcp-event.sh', 'wifi-ap-glue.inc', 'wifi-control-glue.inc', 'wifi-station-worker.inc', 'wifi-ping-lifetime.inc', 'wifi-ping.c', 'wifi-ping.h')]
sources += list((root / 'runtime/vendor-sources/dlink/wlanmgr').glob('*.c'))
sources += list((root / 'runtime/vendor-sources/dlink/wlanmgr').glob('*.h'))
sources += [ath / name for name in ('core.c', 'core.h', 'init.c', 'cfg80211.c')]
sources += [firmware / name for name in ('fw-3.bin', 'bdata_us.bin', 'bdata_gb.bin', 'bdata_jp.bin')]
sources += [root / 'kernel/userspace/wpa_supplicant-2.12/wpa_supplicant/ctrl_iface.c']
sources += [root / 'runtime/vendor-rootfs/dlink/env']
sources += [p for p in (root/'modern/tests/command').iterdir() if p.is_file()]
sources += [p for p in (root/'modern/tests/gateway').iterdir() if p.is_file()]
sources += [p for p in (root/'modern/tests/dhcp').iterdir() if p.is_file()]
sources += [p for p in (root/'modern/tests/ping').iterdir() if p.is_file()]
sources += [root/'modern/runtime'/n for n in ('command-control.c','command-control.h','command-protocol.h','command-daemon.c','wifi-syscmd.c','wifi-syscmd.h')]
sources += [root/'runtime/vendor-rootfs/dlink/mysyscmd',root/'runtime/vendor-sources/dlink/mysyscmd/mysyscmd.c']
sources += [root / 'modern/versions.json', root / 'runtime/vendor-rootfs/cavium/atheros/olca31/image/sta.conf']
sources += [kernel.parent / 'busybox-1.37.0/networking/udhcp/dhcpd.c',
            root / 'runtime/vendor-sources/dlink/config/busybox.config']


def function(source, signature):
    start = source.index(signature)
    return source[start:source.index('\n}', start) + 3]


def compile(source, output, *extra):
    subprocess.run(['cc', '-O2', '-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter',
                    str(source), '-o', str(output), *extra], check=True)


def firmware_test(directory):
    header = (ath / 'core.h').read_text()
    init = (ath / 'init.c').read_text()
    core = (ath / 'core.c').read_text()
    defaults = {}
    for name in ('vif_max', 'max_norm_iface'):
        matches = re.findall(r'ar->' + name + r' = (\d+);', function(core, 'struct ath6kl *ath6kl_core_create('))
        assert len(matches) == 1
        defaults[name] = int(matches[0])
    enum_start = header.index('enum ath6kl_fw_ie_type {')
    enum_end = header.index('\n};', header.index('struct ath6kl_fw_ie {', enum_start)) + 3
    definitions = header[enum_start:enum_end]
    # Keep the actual firmware enums, capability length and IE layout.
    source = '''#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define ALIGN(n,a) (((n)+(a)-1)&~((a)-1))
#define __packed __attribute__((packed))
typedef uint8_t u8;
typedef uint32_t __le32;
struct ath6kl;
struct wiphy { struct ath6kl *ar; char fw_version[32]; };
struct ath6kl {
 struct { struct { const char *dir; } fw;
 unsigned int reserved_ram_size, dataset_patch_addr, board_addr; } hw;
 struct wiphy *wiphy; void *dev;
 u8 *fw_otp, *fw, *fw_patch;
 size_t fw_otp_len, fw_len, fw_patch_len;
 unsigned long fw_capabilities[1];
 unsigned int vif_max, max_norm_iface, num_vif, p2p, fw_api;
};
struct firmware { const u8 *data; size_t size; };
static struct firmware blob;
static int requests;
static int request_firmware(const struct firmware **result, const char *path, void *dev) {
 requests++;
 if (!strstr(path, "/fw-3.bin")) return -ENOENT;
 *result=&blob; return 0;
}
#define release_firmware(fw) ((void)0)
#define ath6kl_err(...) ((void)0)
#define ath6kl_dbg(...) ((void)0)
#define ath6kl_dbg_dump(...) ((void)0)
#define GFP_KERNEL 0
#define min(a,b) ((a)<(b)?(a):(b))
#define min_t(t,a,b) min((t)(a),(t)(b))
#define vmalloc(n) malloc(n)
#define __set_bit(n,p) (*(p)|=1UL<<(n))
static void *kmemdup(const void *data, size_t len, int flags) {
 void *p=malloc(len); if(p) memcpy(p,data,len); return p;
}
static uint32_t le32_to_cpup(const void *p) {
 const u8 *b=p; return b[0]|(uint32_t)b[1]<<8|(uint32_t)b[2]<<16|(uint32_t)b[3]<<24;
}
static void strscpy(char *dst, const u8 *src, size_t len) {
 if(len) { size_t n=strnlen((const char *)src,len-1); memcpy(dst,src,n); dst[n]=0; }
}
static int ath6kl_fetch_board_file(struct ath6kl *ar) { return 0; }
static int ath6kl_fetch_testmode_file(struct ath6kl *ar) { return 0; }
static int ath6kl_fetch_fw_api1(struct ath6kl *ar) { abort(); }
#define ATH6KL_FIRMWARE_MAGIC "QCA-ATH6KL"
#define ATH6KL_VIF_MAX 3
'''
    source += definitions + '\n'
    for name in ('ATH6KL_FW_API2_FILE', 'ATH6KL_FW_API3_FILE', 'ATH6KL_FW_API4_FILE', 'ATH6KL_FW_API5_FILE'):
        source += next(line for line in header.splitlines() if line.startswith('#define ' + name)) + '\n'
    source += function(init, 'static int ath6kl_fetch_fw_apin(')
    source += function(init, 'int ath6kl_init_fetch_firmwares(')
    source += '''
enum nl80211_iftype { NL80211_IFTYPE_STATION = 2 };
struct vif_params { int unused; };
struct wireless_dev { int unused; };
#define wiphy_priv(w) ((w)->ar)
#define ERR_PTR(n) ((void *)(intptr_t)(n))
static bool ath6kl_is_valid_iftype(struct ath6kl *ar, enum nl80211_iftype type, u8 *idx, u8 *nw) { abort(); }
static struct wireless_dev *ath6kl_interface_add(struct ath6kl *ar, const char *name, unsigned char assign, enum nl80211_iftype type, u8 idx, u8 nw) { abort(); }
'''
    source += function((ath / 'cfg80211.c').read_text(), 'static struct wireless_dev *ath6kl_cfg80211_add_iface(')
    source += '''
int main(int argc, char **argv) {
 assert(argc==2); FILE *file=fopen(argv[1],"rb"); assert(file);
 assert(!fseek(file,0,SEEK_END)); long size=ftell(file); assert(size>0); rewind(file);
 u8 *data=malloc(size); assert(data); assert(fread(data,1,size,file)==(size_t)size); fclose(file);
 blob=(struct firmware){.data=data,.size=size};
 struct ath6kl ar={.vif_max=DEFAULT_VIFS,.max_norm_iface=DEFAULT_NORMAL,
                  .hw.fw.dir="ath6k/AR6003/hw2.1.1"};
 struct wiphy wiphy={.ar=&ar}; ar.wiphy=&wiphy;
 assert(!ath6kl_init_fetch_firmwares(&ar));
 assert(ar.fw_api==3 && requests==3);
 assert(ar.fw_otp_len==3998 && ar.fw_len==102215 && ar.fw_patch_len==388);
 assert(ar.hw.dataset_patch_addr==0x57fe7c && ar.fw_capabilities[0]==0x96);
 assert(ar.vif_max==1 && ar.max_norm_iface==1);
 ar.num_vif=1;
 assert(ath6kl_cfg80211_add_iface(&wiphy,"wlan1",0,NL80211_IFTYPE_STATION,NULL)==ERR_PTR(-EINVAL));
 free(ar.fw_otp); free(ar.fw); free(ar.fw_patch); free(data);
 puts("2"); return 0;
}
'''
    source = source.replace('DEFAULT_VIFS', str(defaults['vif_max'])).replace('DEFAULT_NORMAL', str(defaults['max_norm_iface']))
    path = directory / 'firmware-test.c'
    path.write_text(source)
    compile(path, directory / 'firmware-test', '-Wno-sign-compare')
    assert subprocess.check_output([str(directory / 'firmware-test'), str(firmware / 'fw-3.bin')], text=True).strip() == '2'
    return {'cases': 2, 'fw_api': 3, 'vif_max': 1, 'otp_bytes': 3998,
            'image_bytes': 102215, 'patch_bytes': 388, 'capabilities': '0x96',
            'scope': 'complete current ath6kl API selection/parser and add-interface guard, shipped fw-3.bin; modeled allocation/request-firmware helpers and structs, defaults read from core_create; no BMI/WMI execution'}


def manager_test(directory):
    prepared = directory / 'wlanmgr'
    subprocess.run(['python3', str(root / 'modern/runtime/prepare-wlanmgr.py'), str(prepared)], check=True)
    text = (prepared / 'wlanmgr.c').read_text()
    source = r"""#include "wlanmgr.h"
#include "wifi-channel.h"
#include <assert.h>
#include <sys/stat.h>
static unsigned char hostapd_flag;
static int failure, stages, stop_calls, down_calls, fallback_error;
#define CNC_AP_MAC_FILE "/fixture/address"
#define CNC_AP_CONTROL "/fixture/hostapd"
static int step(int stage) { stages++; if (failure==stage) { errno=EIO+stage; return -1; } return 0; }
static int cnc_wifi_stop_ap(void) { stop_calls++; if(failure==7) { errno=EPERM; return -1; } return 0; }
int cnc_wifi_select_ap_channel(const char *interface,unsigned int timeout,struct cnc_wifi_channel_result *result) {
 assert(!strcmp(interface,AP_DEVICE)&&timeout==15000); memset(result,0,sizeof(*result));
 result->channel=11;result->scan_error=fallback_error;result->scan_completed=!fallback_error;return step(1); }
static int cnc_wifi_prepare_ap_config(const char *conf,const char *interface,const char *mac,unsigned int channel) {
 assert(!strcmp(conf,SOFTAP_CONF)&&!strcmp(interface,AP_DEVICE)&&!strcmp(mac,CNC_AP_MAC_FILE)&&channel==11); return step(2); }
static int cnc_wifi_start_hostapd(const char *binary,const char *conf,const char *pid) {
 assert(!strcmp(binary,"/usr/sbin/hostapd")&&!strcmp(conf,SOFTAP_CONF)&&!strcmp(pid,"/var/run/hostapd.pid")); return step(3); }
static int cnc_wifi_ap_wait_enabled(const char *endpoint,unsigned int timeout) { assert(!strcmp(endpoint,CNC_AP_CONTROL)&&timeout==5000); return step(4); }
static int cnc_wifi_run_program(char *const arguments[],unsigned int timeout) {
 assert(timeout==3000);
 if(!strcmp(arguments[0],"/sbin/ifconfig")) {
  assert(!strcmp(arguments[1],AP_DEVICE));
  if(!strcmp(arguments[2],"down")) { down_calls++; if(failure==8) { errno=EACCES; return -1; } return 0; }
  assert(!strcmp(arguments[2],"192.168.8.1")&&!strcmp(arguments[3],"up")&&!arguments[4]); return step(5);
 }
 assert(!strcmp(arguments[0],"/dlink/udhcpd")&&!strcmp(arguments[1],"/dlink/udhcp_script/udhcpd.conf")&&!arguments[2]); return step(6);
}
static int cnc_wifi_start_station(const char *binary,const char *interface,const char *conf,const char *pid) {
 assert(!strcmp(binary,"/usr/sbin/wpa_supplicant")&&!strcmp(interface,STA_DEVICE));
 assert(!strcmp(conf,STA_CONF)&&!strcmp(pid,"/var/run/wpa_supplicant.pid")); return 0; }
static void reset(void) { hostapd_flag=0; failure=stages=stop_calls=down_calls=fallback_error=0; }
"""
    source += function(text, 'int hostapd_stop(') + function(text, 'int hostapd_start(')
    source += function(text, 'int start_wpa_supplicant(')
    source += r"""
int main(void) {
 int cases=0;
 reset(); hostapd_flag=1; assert(!hostapd_start(AP_DEVICE,1)&&hostapd_flag&&!stages&&!stop_calls&&!down_calls); cases++;
 reset(); assert(!hostapd_start(AP_DEVICE,0)&&hostapd_flag&&stages==6&&!stop_calls); cases++;
 assert(!start_wpa_supplicant(STA_DEVICE)); cases++;
 for(int i=1;i<=6;i++) {
  reset(); failure=i; assert(hostapd_start(AP_DEVICE,0)==-1&&errno==EIO+i&&!hostapd_flag&&stages==i);
  assert(stop_calls==(i>2)&&down_calls==(i>2)); cases++;
 }
 reset(); assert(hostapd_start("wlan0",0)==-1&&errno==EINVAL&&!stages&&!stop_calls); cases++;
 reset(); assert(hostapd_start(NULL,0)==-1&&errno==EINVAL&&!stages&&!stop_calls); cases++;
 reset(); hostapd_flag=1; failure=7; assert(hostapd_start(AP_DEVICE,0)==-1&&errno==EPERM&&hostapd_flag&&!stages&&!down_calls); cases++;
 reset(); hostapd_flag=1; failure=8; assert(hostapd_start(AP_DEVICE,0)==-1&&errno==EACCES&&hostapd_flag&&!stages&&stop_calls==1&&down_calls==1); cases++;
 reset(); hostapd_flag=1; assert(!hostapd_start(AP_DEVICE,0)&&hostapd_flag&&stages==6&&stop_calls==1&&down_calls==1); cases++;
 reset(); fallback_error=ETIMEDOUT; assert(!hostapd_start(AP_DEVICE,0)&&hostapd_flag&&stages==6); cases++;
 printf("%d\n",cases); return 0;
}
"""
    path = directory / 'manager-test.c'
    path.write_text(source)
    compile(path, directory / 'manager-test', '-I' + str(prepared), '-Wno-unused-result')
    count = int(subprocess.check_output([str(directory / 'manager-test')], text=True).strip()); assert count >= 15
    # Build the entire adapted manager as well; device routines are not
    # started here. Control lifecycle is executed in control_glue_test below.
    subprocess.run(['cc', '-O2', '-pthread', '-o', str(directory / 'wlanmgr-build-check'),
                    *[str(prepared / name) for name in ('wlanmgr.c', 'wifi-mode.c', 'wifi-station.c', 'wifi-control.c', 'wifi-wps.c', 'wifi-ap.c', 'wifi-channel.c', 'factory-env.c', 'command-control.c', 'wifi-dhcp.c', 'myping.c', 'mygateway.c', 'syscmd.c')]],
                   check=True, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
    return {'cases': count, 'scope': 'complete adapted SDK AP start/stop and station launch bodies; explicit helper/process/control substitutes check ordered setup, each failure boundary, cleanup, hidden-AP no-op, invalid interface and stop/restart errors; full manager compile. No hostapd/radio/DHCP execution in this group'}


def station_test(directory):
    binary = directory / 'station-test'
    compile(tests / 'station-test.c', binary, '-I' + str(root / 'modern/runtime'))
    output = subprocess.check_output([str(binary), str(root / 'runtime/vendor-rootfs/cavium/atheros/olca31/image/sta.conf')], text=True)
    count = int(re.findall(r'PASSED_CASES=(\d+)', output)[0])
    assert count >= 30
    return {'cases':count, 'scope':'complete production station config/launch helper with real temporary files, atomic link publication and saved-config rename, retaining active/source files on copy errors, permissions, fork/exec/wait/reap, child status and inherited descriptor checks; selected file errors and deadline clock injected. The child is an explicit process fixture, not a supplicant/radio. Template equals the saved SDK olca31 file; existing config is preserved; no association or main-app proof'}


def receive_test(directory):
    prepared = directory / 'wlanmgr'
    text = (prepared / 'wlanmgr.c').read_text()
    original = (root / 'runtime/vendor-sources/dlink/wlanmgr/wlanmgr.c').read_text()
    prefix = r"""#include "wlanmgr.h"
#include <assert.h>
static int connected, disconnected, timeouts, dumps;
static char wifi_device[16];
static unsigned char waiting_response, pong_received;
static int current_wpa_state __attribute__((unused));
static pthread_mutex_t snapshot_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t snapshot_ready = PTHREAD_COND_INITIALIZER;
static apinfo_cmd last_info;
static void wpa_connected(char *data) { connected++; }
static void wpa_disconnected(char *data) { disconnected++; }
static void wps_timeout(char *data) { timeouts++; }
"""
    def body(source):
        result = prefix + '#define AP_CR 0x0d\n#define AP_LF 0x0a\n' + function(source, 'int PoolGetLine(') + function(source, 'int parseargv(')
        a = source.index('static const char *cypher_name')
        b = source.index('static int wpa_save_wps(void);' if 'static int wpa_save_wps(void);' in source else 'void strip_other_ap(', a)
        helpers = source[a:b].replace('void dump_apinfo(', 'static void actual_dump_apinfo(')
        result += helpers + r"""
static void dump_apinfo(apinfo_cmd *info) {
 actual_dump_apinfo(info);
 pthread_mutex_lock(&snapshot_lock); last_info=*info; dumps++;
 pthread_cond_signal(&snapshot_ready); pthread_mutex_unlock(&snapshot_lock);
}
"""
        if 'static int wpa_event_is(' in source:
            result += function(source, 'static int wpa_event_is(')
        if 'static int wpa_receive_packet(' in source:
            result += function(source, 'static int wpa_receive_packet(')
            result += 'void wpa_recv(unsigned char *data, int length) { if (wpa_receive_packet(data, length, waiting_response)) waiting_response=0; }\n'
        else:
            result += function(source, 'void wpa_recv(')
        return result + (tests / 'receive-test-body.c').read_text()
    path = directory / 'receive-test.c'; path.write_text(body(text))
    binary = directory / 'receive-test'
    sanitizers = ['-O1', '-g', '-fsanitize=address,undefined', '-fno-omit-frame-pointer',
                  '-fno-pie', '-no-pie', '-pthread', '-Wno-unused-but-set-variable', '-I' + str(prepared)]
    compile(path, binary, *sanitizers)
    output = subprocess.check_output([str(binary)], text=True)
    count = int(re.findall(r'PASSED_CASES=(\d+)', output)[0])
    assert count >= 28 and 'state:UNKNOWN' in output
    (reports / 'wifi-receive-test.log').write_text(output)
    # A narrow negative control: exact SDK callback and exact 256-byte
    # receive capacity. Only that packet is run; expected ASan failure.
    path_before = directory / 'receive-before.c'; path_before.write_text(body(original))
    old_header = directory / 'old-sdk'; old_header.mkdir()
    shutil.copy2(root / 'runtime/vendor-sources/dlink/wlanmgr/wlanmgr.h', old_header)
    before = directory / 'receive-before'
    compile(path_before, before, *[arg for arg in sanitizers if not arg.startswith('-I')], '-I' + str(old_header), '-Wno-misleading-indentation', '-Wno-pointer-sign')
    result = subprocess.run([str(before), 'baseline'], text=True, capture_output=True)
    assert result.returncode and 'heap-buffer-overflow' in result.stderr
    (reports / 'wifi-receive-before.log').write_text(result.stdout + result.stderr)
    evidence = root / 'runtime/wifi-receive'
    evidence.mkdir(parents=True, exist_ok=True)
    for source, name in ((path, 'positive.c'), (path_before, 'before.c'), (binary, 'positive'), (before, 'before'),
                         (prepared / 'wlanmgr.h', 'positive-wlanmgr.h'), (old_header / 'wlanmgr.h', 'before-wlanmgr.h')):
        shutil.copy2(source, evidence / name)
    evidence_hashes = {str(p.relative_to(root)):hashlib.sha256(p.read_bytes()).hexdigest() for p in evidence.iterdir() if p.is_file()}
    for p in (reports / 'wifi-receive-test.log', reports / 'wifi-receive-before.log'):
        evidence_hashes[str(p.relative_to(root))] = hashlib.sha256(p.read_bytes()).hexdigest()
    return {'cases':count, 'sdk_capacity_negative_control':True,
            'negative_sdk_source_sha256':hashlib.sha256(original.encode()).hexdigest(),
            'evidence_sha256':evidence_hashes,
            'scope':'complete production packet decoder and actual SDK mapping helpers under ASan/UBSan; explicit fixture selects reply phase and records callbacks/status. Socket transport is tested separately; exact-capacity packets are checked here. Event/reply separation, bounded fields, equals in SSID and unknown state handling checked. Exact old SDK 256-byte capacity/callback fails ASan as expected. No actual supplicant/WMI/radio/association/application proof'}


def control_test(directory):
    binary = directory / 'control-test'
    compile(tests / 'control-test.c', binary, '-I' + str(root / 'modern/runtime'), '-pthread',
            '-O1', '-g', '-fsanitize=address,undefined', '-fno-omit-frame-pointer', '-fno-pie', '-no-pie',
            '-Wno-misleading-indentation')
    output = subprocess.check_output([str(binary)], text=True, timeout=20)
    count = int(re.findall(r'PASSED_CASES=(\d+)', output)[0]); assert count >= 35
    evidence = root / 'runtime/wifi-control'; evidence.mkdir(parents=True, exist_ok=True)
    shutil.copy2(binary, evidence / 'control-test')
    (evidence / 'test.log').write_text(output)
    return {'cases':count, 'registration_failure_stages':14,
            'evidence_sha256':{str(p.relative_to(root)):hashlib.sha256(p.read_bytes()).hexdigest() for p in evidence.iterdir() if p.is_file()},
            'scope':'complete production Unix-datagram control transport under ASan/UBSan; real sockets, private paths, threads, monotonic poll deadlines, stop wakeups, callback pinning and serialized requests. An explicit daemon-protocol fixture injects events/replies, late/empty/oversized/NUL packets, no replies and heartbeat loss; fourteen allocation/socket/thread failure stages retry with balanced resources. No actual daemon/card/WMI/RF/association/application proof in this group'}


def control_glue_test(directory):
    prepared = directory / 'glue-manager'
    subprocess.run(['python3', str(root / 'modern/runtime/prepare-wlanmgr.py'), str(prepared)], check=True)
    binary = directory / 'control-glue-test'
    compile(tests / 'control-glue-test.c', binary, '-I' + str(tests),
            '-I' + str(root / 'modern/runtime'), '-I' + str(prepared), '-I' + str(directory),
            str(root / 'modern/runtime/wifi-station.c'), str(root / 'modern/runtime/wifi-mode.c'), str(root / 'modern/runtime/wifi-wps.c'), str(root / 'modern/runtime/wifi-ap.c'), str(root / 'modern/runtime/wifi-channel.c'), str(root / 'modern/runtime/factory-env.c'),
            '-pthread', '-O1', '-g', '-fsanitize=address,undefined', '-fno-omit-frame-pointer',
            '-fno-pie', '-no-pie', '-ffunction-sections', '-fdata-sections', '-Wl,--gc-sections',
            '-Wno-misleading-indentation', '-Wno-pointer-sign', '-Wno-unused-function',
            '-Wno-unused-variable', '-Wno-unused-result', '-Wno-parentheses', '-Wno-format-overflow')
    output = subprocess.check_output([str(binary)], text=True, timeout=20)
    count = int(re.findall(r'PASSED_CASES=(\d+)', output)[0]); assert count >= 22
    evidence = root / 'runtime/wifi-control-glue'; evidence.mkdir(parents=True, exist_ok=True)
    shutil.copy2(binary, evidence / 'control-glue-test')
    (evidence / 'test.log').write_text(output)
    return {'cases':count,
            'evidence_sha256':{str(p.relative_to(root)):hashlib.sha256(p.read_bytes()).hexdigest() for p in evidence.iterdir() if p.is_file()},
            'scope':'complete prepared SDK manager control registration/request/stop, event callbacks, saved-config worker and keepalive ownership under ASan/UBSan; actual production file/control helpers, Unix sockets and threads. Explicit daemon fixture, UI command recorder, real WPS flag/marker files, monitor API lifecycle substitute and shortened SDK sleep. Tests initial/restart failure, strict replies and new WPA states, config retention, completion catch-up/event deduplication, serialized connection/disconnection side effects, heartbeat loss, stop with an outstanding request/callback, joined workers and descriptor balance. WPS success/save/copy failure markers and selected-network persistence are checked. Raw ICMP protocol, actual interface/daemon/WMI/RF/association/application startup are not tested in this group'}


def wps_test(directory):
    binary = directory / 'wps-test'
    options = ['-I' + str(root / 'modern/runtime'), '-I' + str(directory), '-pthread',
               '-O1', '-g', '-fsanitize=address,undefined', '-fno-omit-frame-pointer', '-fno-pie', '-no-pie',
               '-Wno-misleading-indentation']
    compile(tests / 'wps-test.c', binary, str(root / 'modern/runtime/wifi-station.c'), *options)
    output = subprocess.check_output([str(binary)], text=True, timeout=20)
    count = int(re.findall(r'PASSED_CASES=(\d+)', output)[0]); assert count >= 38
    original = (root / 'runtime/vendor-sources/dlink/wlanmgr/wlanmgr.c').read_text()
    prefix = r"""#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static int rows=33, removed_current;
static FILE *fixture_popen(const char *command, const char *mode) {
 FILE *file=tmpfile(); assert(file); fputs("network id / ssid / bssid / flags\n",file);
 for(int i=0;i<rows;i++) fprintf(file,"%d\tSSID\tany\t%s\n",i,i==0?"[CURRENT]":"");
 rewind(file); return file;
}
#define popen fixture_popen
#define pclose fclose
static void mysystem(char *command) { if(strstr(command,"remove_network 0;")) removed_current=1; }
"""
    before_source = directory / 'wps-before.c'
    before_source.write_text(prefix + function(original, 'void strip_other_ap(') + '\nint main(int argc,char **argv) { if(argc>1)rows=3; strip_other_ap("wlan0"); if(rows==3) { assert(removed_current); puts("LEGACY_DELETED_CURRENT=1"); } return 0; }\n')
    before = directory / 'wps-before'
    compile(before_source, before, *options, '-Wno-unused-result')
    result = subprocess.run([str(before)], text=True, capture_output=True, timeout=5)
    assert result.returncode and 'stack-buffer-overflow' in result.stderr
    wrong_current = subprocess.check_output([str(before), 'wrong-current'], text=True, timeout=5)
    assert wrong_current.strip() == 'LEGACY_DELETED_CURRENT=1'
    evidence = root / 'runtime/wifi-wps'; evidence.mkdir(parents=True, exist_ok=True)
    for source, name in ((binary, 'wps-test'), (before, 'before'), (before_source, 'before.c'),
                         (directory / 'wps-upstream.inc', 'upstream-list.inc')):
        shutil.copy2(source, evidence / name)
    (evidence / 'test.log').write_text(output)
    (evidence / 'before-current.log').write_text(wrong_current)
    (evidence / 'before.log').write_text(result.stdout + result.stderr)
    return {'cases':count, 'sdk_list_overflow_negative_control':True, 'sdk_current_network_removed_negative_control':True,
            'evidence_sha256':{str(p.relative_to(root)):hashlib.sha256(p.read_bytes()).hexdigest() for p in evidence.iterdir() if p.is_file()},
            'scope':'complete production WPS save helper and Unix control transport under ASan/UBSan, real sockets/threads/tempfiles and atomic saved-file replacement. Protocol fixture uses verbatim supplicant 2.12 LIST_NETWORKS formatter/pagination with modeled structs and SSID printer; daemon STATUS/remove/save state is explicit fixture. Covers 40 entries/current ID not last, 4096-entry bound, malformed pages/status, changed connection, rejected remove/save, failed copy/allocation and stop during request. Exact old SDK strip_other_ap with 33 fixture rows fails ASan. No actual WPS negotiation, radio/association, DHCP or application proof'}


def ap_test(directory):
    options = ['-I' + str(root / 'modern/runtime'), '-pthread', '-O1', '-g',
               '-fsanitize=address,undefined', '-fno-omit-frame-pointer', '-fno-pie', '-no-pie',
               '-Wno-misleading-indentation']
    evidence = root / 'runtime/wifi-ap'; evidence.mkdir(parents=True, exist_ok=True)
    counts = {}
    for name, minimum, extra in (('ap-file-test', 52, ['modern/runtime/wifi-control.c']),
                                 ('ap-control-test', 13, [])):
        binary = directory / name
        compile(tests / (name + '.c'), binary, str(root / 'modern/runtime/wifi-station.c'),
                *[str(root / path) for path in extra], *options)
        output = subprocess.check_output([str(binary)], text=True, timeout=20)
        counts[name] = int(re.findall(r'PASSED_CASES=(\d+)', output)[0]); assert counts[name] >= minimum
        shutil.copy2(binary, evidence / name); (evidence / (name + '.log')).write_text(output)
    original = (root / 'runtime/vendor-sources/dlink/wlanmgr/wlanmgr.c').read_text()
    prefix = r"""#include "wlanmgr.h"
#include <assert.h>
#include <sys/stat.h>
static unsigned char hostapd_flag;
static void mysystem(char *command) { (void)command; }
void hostapd_stop(void) {}
static int fixture_stat(const char *path,struct stat *status) { memset(status,0,sizeof(*status)); status->st_size=128; return 0; }
static FILE *fixture_fopen(const char *path,const char *mode) {
 FILE *file=tmpfile(); assert(file); for(int i=0;i<128;i++)fputc('1',file); rewind(file); return file;
}
#define stat(path,status) fixture_stat(path,status)
#define fopen fixture_fopen
"""
    for kind in ('acs', 'mac'):
        source = directory / ('ap-before-' + kind + '.c')
        binary = directory / ('ap-before-' + kind)
        text = prefix
        if kind == 'acs':
            text += '#define DEFAULT_ACS_OUTPUT "/var/acs.bin"\n' + function(original, 'int ACS(')
            text += '\nint main(void) { return ACS(); }\n'
        else:
            text += 'static int ACS(void) { return 6; }\n' + function(original, 'void hostapd_start(')
            text += '\nint main(void) { hostapd_start("wlan1",0); return 0; }\n'
        source.write_text(text)
        compile(source, binary, '-I' + str(root / 'runtime/vendor-sources/dlink/wlanmgr'), *options,
                '-Wno-unused-result', '-Wno-unused-function', '-Wno-unused-variable', '-U_FORTIFY_SOURCE', '-D_FORTIFY_SOURCE=0')
        result = subprocess.run([str(binary)], text=True, capture_output=True, timeout=5)
        (evidence / (kind + '-before.log')).write_text(result.stdout + result.stderr)
        assert result.returncode and 'stack-buffer-overflow' in result.stderr, (kind, result.stderr[-1200:])
        shutil.copy2(source, evidence / source.name); shutil.copy2(binary, evidence / binary.name)
        (evidence / (kind + '-before.log')).write_text(result.stdout + result.stderr)
    return {'cases':sum(counts.values()), 'subgroups':counts, 'sdk_acs_mac_overflow_negative_controls':True,
            'evidence_sha256':{str(p.relative_to(root)):hashlib.sha256(p.read_bytes()).hexdigest() for p in evidence.iterdir() if p.is_file()},
            'scope':'complete production AP config/process/status helpers under ASan/UBSan; real temporary files, private atomic replacement, fork/exec/wait/reap and inherited-descriptor cleanup. Explicit child process and Unix hostapd-protocol fixtures cover checked ENABLED/pending/disabled/malformed status and deadlines. Exact SDK ACS/MAC readers with oversized fixture files both fail ASan. Real hostapd, radio, AP clients, regulatory operation and DHCP are outside this fixture group; selected write/sync/close/rename errors are injected'}


def channel_test(directory):
    binary = directory / 'channel-test'
    compile(tests / 'channel-test.c', binary, '-I' + str(root / 'modern/runtime'), '-pthread',
            '-O1', '-g', '-fsanitize=address,undefined', '-fno-omit-frame-pointer', '-fno-pie', '-no-pie', '-Wno-misleading-indentation')
    output = subprocess.check_output([str(binary)], text=True, timeout=20)
    count = int(re.findall(r'PASSED_CASES=(\d+)', output)[0]); assert count >= 70
    real = directory / 'channel-real'
    compile(tests / 'channel-real.c', real, '-I' + str(root / 'modern/runtime'), '-Wno-misleading-indentation')
    actual = subprocess.check_output([str(real)], text=True, timeout=5)
    assert actual.strip() == 'REAL_NLCTRL=PASS'
    arm = directory / 'channel-arm'
    subprocess.run(['arm-linux-gnueabi-gcc', '-Os', '-static', '-march=armv6', '-mfloat-abi=soft',
                    '-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter', '-Wno-misleading-indentation',
                    '-pthread', '-I' + str(root / 'modern/runtime'), str(tests / 'channel-test.c'), '-o', str(arm)], check=True)
    evidence = root / 'runtime/wifi-channel'; evidence.mkdir(parents=True, exist_ok=True)
    shutil.copy2(arm, evidence / 'channel-arm')
    shutil.copy2(binary, evidence / 'channel-test'); shutil.copy2(real, evidence / 'channel-real')
    (evidence / 'test.log').write_text(output); (evidence / 'real-nlctrl.log').write_text(actual)
    return {'cases':count, 'native_netlink_controller_query_passed':True,
            'arm_binary_sha256':hashlib.sha256(arm.read_bytes()).hexdigest(),
            'evidence_sha256':{str(p.relative_to(root)):hashlib.sha256(p.read_bytes()).hexdigest() for p in evidence.iterdir() if p.is_file()},
            'scope':'complete production nl80211 channel-selection/transport/parser code under ASan/UBSan over real Unix datagrams with explicit kernel-frame, netdev ioctl and peer-identity substitutes. Scan requests, split wiphy data including zero-index bands/frequencies, regulatory exclusions, event/ACK order, fresh BSS, choice, fallback, timeout and type/flag restoration are exercised. A separate native binary queries the actual generic-netlink nlctrl controller only. No real nl80211 scan, WMI/SDIO/RF, association, AP/DHCP/board/application startup is proved'}


def factory_test(directory):
    evidence=root/'runtime/wifi-factory';evidence.mkdir(parents=True,exist_ok=True)
    crc=root/'runtime/vendor-sources/dlink/wlanmgr/crc32.c'
    binary=directory/'factory-test'
    compile(tests/'factory-test.c',binary,'-I'+str(root/'modern/runtime'),str(crc),
            '-O1','-g','-fsanitize=address,undefined','-fno-omit-frame-pointer','-fno-pie','-no-pie')
    output=subprocess.check_output([str(binary)],text=True,timeout=30,stdin=subprocess.DEVNULL)
    count=int(re.findall(r'PASSED_CASES=(\d+)',output)[0]);assert count>=65
    shutil.copy2(binary,evidence/'factory-test');(evidence/'test.log').write_text(output)
    original=function((root/'runtime/vendor-sources/dlink/wlanmgr/env.c').read_text(),'int env_get_value(')
    prefix='''#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
typedef struct {uint32_t crc;unsigned char data[8188];} env_t;
static env_t *env_pool;
'''
    for kind in ('overflow','unterminated'):
        main='''int main(void) {
 env_pool=malloc(sizeof(*env_pool));assert(env_pool);
 memset(env_pool,0,sizeof(*env_pool));char value[16];
'''
        if kind=='overflow':main+='memcpy(env_pool->data,"\\0wifimode=",10);memset(env_pool->data+10,\'s\',128);\n'
        else:main+='memset(env_pool->data,\'x\',sizeof(env_pool->data));\n'
        main+='env_get_value((unsigned char *)"wifimode",(unsigned char *)value);free(env_pool);return 0;}\n'
        path=evidence/('sdk-'+kind+'.c');path.write_text(prefix+original+main)
        compile(path,evidence/('sdk-'+kind),'-O1','-g','-fsanitize=address','-fno-omit-frame-pointer','-fno-pie','-no-pie')
        result=subprocess.run([str(evidence/('sdk-'+kind))],capture_output=True,text=True,timeout=5)
        (evidence/('sdk-'+kind+'.log')).write_text(result.stdout+result.stderr)
        assert result.returncode!=0 and 'buffer-overflow' in result.stderr,kind
    arm=evidence/'factory-arm'
    subprocess.run(['arm-linux-gnueabi-gcc','-Os','-static','-march=armv6','-mfloat-abi=soft',
                    '-Wall','-Wextra','-Werror','-I'+str(root/'modern/runtime'),str(tests/'factory-test.c'),str(crc),'-o',str(arm)],check=True)
    cli_sources=[str(root/'modern/runtime'/n) for n in ('factory-env.c','factory-env-cli.c')]
    subprocess.run(['cc','-O2','-static','-Wall','-Wextra','-Werror',*cli_sources,'-o',str(evidence/'env-native')],check=True)
    subprocess.run(['arm-linux-gnueabi-gcc','-Os','-static','-march=armv6','-mfloat-abi=soft',
                    '-Wall','-Wextra','-Werror',*cli_sources,'-o',str(evidence/'env-arm')],check=True)
    return {'cases':count,'crc_fuzz_vectors':256,'sdk_unbounded_lookup_negative_controls':True,
            'arm_binary_sha256':hashlib.sha256(arm.read_bytes()).hexdigest(),
            'arm_cli_sha256':hashlib.sha256((evidence/'env-arm').read_bytes()).hexdigest(),
            'evidence_sha256':{str(p.relative_to(root)):hashlib.sha256(p.read_bytes()).hexdigest() for p in evidence.iterdir() if p.is_file()},
            'scope':'complete factory reader and Wi-Fi mode selection under ASan/UBSan, with real regular files and exact SDK CRC reference. Fixed little-endian ARM block layout, both list encodings, bounded lookup, short/EINTR/error reads, close/fstat faults, descriptor zero, malformed/oversized values, integer bounds, defaults and explicit temporary AP selection. Selected syscall results are fixtures. Exact original getter fails two ASan controls; no physical MTD, driver/radio or application startup'}


def factory_manager_test(directory):
    prepared=directory/'wlanmgr'
    text=(prepared/'wlanmgr.c').read_text()
    prefix=r'''#define _GNU_SOURCE
#include "wlanmgr.h"
#include <assert.h>
#include <stdint.h>
static char factory_path[128];
#define CNC_FACTORY_ENV_DEVICE factory_path
#include "factory-env.h"
unsigned long mycrc32(unsigned long,const unsigned char *,unsigned int);
static int firstboot,wifimode,selected,selected_ap,ap_calls,sta_calls,control_calls,stop_calls,commands,select_error,ap_error;
static int syscmd_init(void) {return 0;}
static int get_eth(char *device) {return 0;}
static int mysystem(char *command) {commands++;return 0;}
static int connect_process(char *device) {assert(0);return -1;}
static int cnc_wifi_select_mode(int ap) {selected++;selected_ap=ap;if(select_error){errno=EIO;return -1;}return 0;}
int hostapd_start(char *device,int invisible) {assert(!strcmp(device,"wlan1")&&!invisible);ap_calls++;return ap_error?-1:0;}
static int start_wpa_supplicant(char *device) {assert(!strcmp(device,"wlan0"));sta_calls++;return 0;}
static int wpa_start(char *device) {assert(!strcmp(device,"wlan0"));control_calls++;return 0;}
static int wpa_is_active(void) {return 0;}
static int wpa_last_error(void) {return ECONNRESET;}
static void wpa_stop(void) {stop_calls++;}
static unsigned int fixture_sleep(unsigned int seconds) {return 0;}
static int fixture_usleep(unsigned int usec) {return 0;}
#define sleep fixture_sleep
#define usleep fixture_usleep
'''
    body=function(text,'int main(').replace('int main(','static int sdk_main(',1)
    suffix=r'''
#undef sleep
#undef usleep
static void fixture(const char *entries,size_t size,int corrupt) {
 unsigned char image[8192]={0};assert(size<8188);memcpy(image+4,entries,size);
 uint32_t crc=mycrc32(0,image+4,8188);image[0]=crc;image[1]=crc>>8;image[2]=crc>>16;image[3]=crc>>24;
 if(corrupt==1)image[0]^=1;
 if(corrupt==2){memset(image+4,'x',8188);crc=mycrc32(0,image+4,8188);image[0]=crc;image[1]=crc>>8;image[2]=crc>>16;image[3]=crc>>24;}
 int fd=open(factory_path,O_WRONLY|O_TRUNC);assert(fd>=0&&write(fd,image,sizeof(image))==sizeof(image)&&!close(fd));
}
static void run(int temporary,int good,int ap,int boot) {
 char *argv[]={"wlanmgr","tmp",NULL};
 firstboot=wifimode=selected=selected_ap=ap_calls=sta_calls=control_calls=stop_calls=commands=0;
 int ret=sdk_main(temporary?2:1,argv);
 if(!good) {assert(ret==1&&!selected&&!ap_calls&&!sta_calls&&!commands);return;}
 assert(selected==1&&selected_ap==ap&&firstboot==boot);
 if(select_error){assert(ret==1&&!ap_calls&&!sta_calls&&!commands);return;}
 if(ap){assert(ap_calls==1&&!sta_calls&&ret==(ap_error?1:0));}
 else {assert(ret==1&&sta_calls==1&&control_calls==1&&stop_calls==1&&!ap_calls);}
}
int main(void) {
 strcpy(factory_path,"/tmp/cnc-factory-manager-XXXXXX");int fd=mkstemp(factory_path);assert(fd>=0&&!close(fd));
 int cases=0;
#define VECTOR(data,temporary,good,ap,boot,corrupt) do {fixture(data,sizeof(data),corrupt);run(temporary,good,ap,boot);cases++;} while(0)
 VECTOR("\0wifimode=sta\0",0,1,0,0,0);
 VECTOR("wifimode=sta\0FIRST_BOOT=1\0",0,1,0,1,0);
 VECTOR("\0wifimode=ap\0FIRST_BOOT=1\0",0,1,1,1,0);
 VECTOR("\0country=US\0",0,1,1,0,0);
 VECTOR("\0wifimode=\0FIRST_BOOT=\0",0,1,1,0,0);
 VECTOR("\0wifimode=sta\0",0,0,0,0,1);
 VECTOR("\0wifimode=sta\0",0,0,0,0,2);
 VECTOR("\0wifimode=unknown\0",0,0,0,0,0);
 VECTOR("\0wifimode=sta\0FIRST_BOOT=2147483648\0",0,0,0,0,0);
 char large[256]={0};memcpy(large,"\0wifimode=",10);memset(large+10,'s',128);fixture(large,sizeof(large),0);run(0,0,0,0);cases++;
 assert(!unlink(factory_path));run(0,0,0,0);cases++;
 run(1,1,1,0);cases++;
 fd=open(factory_path,O_CREAT|O_WRONLY,0600);assert(fd>=0&&!close(fd));
 VECTOR("\0wifimode=unknown\0",1,1,1,0,1);
 select_error=1;VECTOR("\0wifimode=sta\0",0,1,0,0,0);select_error=0;
 ap_error=1;VECTOR("\0wifimode=ap\0",0,1,1,0,0);ap_error=0;
 assert(!unlink(factory_path));printf("FACTORY_MANAGER_CASES=%d\n",cases);return 0;
}
'''
    source=directory/'factory-manager.c';source.write_text(prefix+body+suffix)
    binary=directory/'factory-manager'
    compile(source,binary,'-I'+str(prepared),str(root/'modern/runtime/factory-env.c'),
            str(root/'runtime/vendor-sources/dlink/wlanmgr/crc32.c'),'-O1','-g','-fsanitize=address,undefined',
            '-fno-omit-frame-pointer','-fno-pie','-no-pie')
    output=subprocess.check_output([str(binary)],text=True)
    count=int(re.findall(r'FACTORY_MANAGER_CASES=(\d+)',output)[0]);assert count>=15
    evidence=root/'runtime/wifi-factory-manager';evidence.mkdir(parents=True,exist_ok=True)
    shutil.copy2(source,evidence/'test.c');shutil.copy2(binary,evidence/'test');(evidence/'test.log').write_text(output)
    return {'cases':count,'evidence_sha256':{str(p.relative_to(root)):hashlib.sha256(p.read_bytes()).hexdigest() for p in evidence.iterdir() if p.is_file()},
            'scope':'complete prepared SDK main body and actual factory file reader execute under ASan/UBSan. Invalid settings stop before mode rename or daemon startup; valid STA/AP/defaults and explicit temporary AP reach the expected branches. Network selection, daemons/control/UI/syscmd/ethernet query and sleeps are explicit substitutes; this does not start actual radios or the G-cluster application'}


def copy_binary(chroot, path):
    path = Path(path)
    target = chroot / path.relative_to('/')
    target.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(path.resolve(), target)
    linked = subprocess.check_output(['ldd', str(path)], text=True)
    for name in re.findall(r'(/[^\s()]+)', linked):
        library = Path(name)
        target = chroot / library.relative_to('/')
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(library.resolve(), target)


def startup_test(directory):
    template = directory / 'startup-template'
    template.mkdir()
    for name in ('/bin/sh', '/bin/cat', '/usr/bin/tr', '/bin/mv', '/bin/rm', '/bin/mkdir'):
        copy_binary(template, name)

    def script(path, text):
        target = template / path.lstrip('/')
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_text('#!/bin/sh\n' + text)
        target.chmod(0o755)

    (template/'dlink').mkdir()
    shutil.copy2(root/'runtime/wifi-factory/env-native',template/'dlink/env')
    script('/sbin/modprobe', '''echo "modprobe $*" >> /calls
test ! -e /fixture/modprobe-fail || exit 1
mkdir -p /sys/module/ath6kl_sdio
if [ ! -e /fixture/no-interface ]; then
 mkdir -p /sys/class/net/wlan0
 cat /fixture/wifiaddr | tr 'A-F' 'a-f' > /sys/class/net/wlan0/address
fi
''')
    script('/cavium/atheros/olca32/image/iw', '''echo "iw $*" >> /calls
case "$*" in
 *'interface add'*) exit 22 ;;
 'reg set '*) test ! -e /fixture/reg-fail ;;
 *'power_save off') test ! -e /fixture/power-fail ;;
 *) exit 23 ;;
esac
''')
    script('/sbin/ifconfig', 'echo "ifconfig $*" >> /calls\ntest ! -e /fixture/ifconfig-fail\n')
    script('/bin/sleep', 'echo sleep >> /calls\n')
    target = template / 'usr/sbin/cnc1800l-wifi-boarddata'
    target.parent.mkdir(parents=True)
    subprocess.run(['cc', '-O2', '-static', '-Wall', '-Wextra', '-Werror',
                    str(root / 'modern/runtime/wifi-boarddata.c'), '-o', str(target)], check=True)
    shutil.copy2(root / 'modern/runtime/setup-wlan.sh', template / 'setup')
    fw = template / 'lib/firmware/ath6k/AR6003/hw2.1.1'
    fw.mkdir(parents=True)
    for country in ('us', 'gb', 'jp'):
        shutil.copy2(firmware / ('bdata_' + country + '.bin'), fw)
    (template / 'fixture').mkdir()
    (template / 'dev').mkdir()
    (template / 'sys/class/net').mkdir(parents=True)
    cases = 0

    def run(name, *, country='US', existing=None, bad_mac=False, failure=None, success=True):
        nonlocal cases
        chroot = directory / name
        shutil.copytree(template, chroot)
        (chroot / 'fixture/country').write_text(country + '\n')
        (chroot / 'fixture/wifiaddr').write_text('02:11:22:AA:BB:CC\n')
        entries=b'\0'
        if failure!='env-missing-country':entries+=b'country='+country.encode()+b'\0'
        if failure!='env-missing-mac':entries+=b'wifiaddr=02:11:22:AA:BB:CC\0'
        payload=(entries+b'\0').ljust(8188,b'\0')
        if failure=='env-unterminated':payload=b'x'*8188
        blob=struct.pack('<I',zlib.crc32(payload))+payload
        if failure=='env-crc':blob=bytes([blob[0]^1])+blob[1:]
        if failure!='env-missing':(chroot/'dev/mtd1').write_bytes(blob)
        if failure:
            (chroot / 'fixture' / failure).touch()
        if existing:
            (chroot / 'sys/module/ath6kl_sdio').mkdir(parents=True)
            interface = chroot / 'sys/class/net' / existing
            interface.mkdir()
            (interface / 'address').write_text('02:11:22:aa:bb:' + ('dd' if bad_mac else 'cc') + '\n')
        result = subprocess.run(['chroot', str(chroot), '/bin/sh', '/setup'], text=True, capture_output=True)
        assert (result.returncode == 0) == success, (name, result.returncode, result.stdout, result.stderr)
        calls = (chroot / 'calls').read_text() if (chroot / 'calls').exists() else ''
        assert 'interface add' not in calls, (name, calls)
        if success:
            assert 'iw reg set ' + country in calls
            if existing == 'wlan1':
                assert 'ifconfig' not in calls and 'power_save' not in calls
            else:
                assert 'iw dev wlan0 set power_save off' in calls and 'ifconfig wlan0 up' in calls
            if existing:
                assert 'modprobe' not in calls
            else:
                bdata = (chroot / 'lib/firmware/ath6k/AR6003/hw2.1.1/bdata.bin').read_bytes()
                assert bdata[22:28] == bytes.fromhex('021122aabbcc')
                original = (firmware / ('bdata_' + country.lower() + '.bin')).read_bytes()
                assert all(a == b for i, (a, b) in enumerate(zip(bdata, original)) if i not in (4, 5, 22, 23, 24, 25, 26, 27))
        elif failure == 'no-interface':
            assert calls.count('sleep\n') == 9 and 'ifconfig' not in calls
        elif bad_mac:
            assert 'iw' not in calls and 'ifconfig' not in calls
        elif failure and failure.startswith('env-'):
            assert not calls,(name,calls)
        cases += 1

    for country in ('US', 'GB', 'JP'):
        run('fresh-' + country, country=country)
    run('retry-sta', existing='wlan0')
    run('retry-ap', existing='wlan1')
    run('retry-wrong-mac', existing='wlan0', bad_mac=True, success=False)
    run('unknown-country', country='XX', success=False)
    for failure in ('modprobe-fail', 'no-interface', 'reg-fail', 'power-fail', 'ifconfig-fail'):
        run(failure, failure=failure, success=False)
    for failure in ('env-missing','env-crc','env-missing-mac','env-missing-country','env-unterminated'):
        run(failure,failure=failure,success=False)
    return {'cases': cases, 'scope': 'unmodified production setup-wlan.sh in isolated chroot, actual factory-env CLI reading CRC-valid RAM MTD-file fixtures and actual boarddata executable/calibrations. Module/netdev/iw/ifconfig are explicit substitutes; one-interface model rejects second-interface requests. Invalid/missing factory fields stop before driver setup; no physical MTD/radio'}


with tempfile.TemporaryDirectory() as temporary:
    directory = Path(temporary)
    runpy.run_path(str(tests / 'wps-reference.py'))['prepare'](root, directory)
    groups = {'firmware': firmware_test(directory)}
    binary = directory / 'mode-test'
    compile(tests / 'mode-test.c', binary, '-I' + str(root / 'modern/runtime'))
    count = int(subprocess.check_output([str(binary)], text=True))
    assert count >= 23
    groups['mode'] = {'cases': count, 'scope': 'complete production mode adapter; PID file, process identity/termination/wait, interface flags/rename and failure paths with explicit process/ioctl substitutes'}
    groups['manager'] = manager_test(directory)
    groups['factory'] = factory_test(directory)
    groups['factory_startup'] = factory_manager_test(directory)
    groups['station'] = station_test(directory)
    groups['receive'] = receive_test(directory)
    groups['control'] = control_test(directory)
    groups['control_glue'] = control_glue_test(directory)
    groups['wps'] = wps_test(directory)
    groups['ap'] = ap_test(directory)
    groups['channel'] = channel_test(directory)
    groups['startup'] = startup_test(directory)
    groups['ping'] = runpy.run_path(str(root/'modern/tests/ping/run.py'))['run']()
    groups['dhcp'] = runpy.run_path(str(root/'modern/tests/dhcp/run.py'))['run']()
    groups['gateway'] = runpy.run_path(str(root/'modern/tests/gateway/run.py'))['run']()
    groups['command'] = runpy.run_path(str(root/'modern/tests/command/run.py'))['run']()
    # The original server's PID-file feature is disabled, so the built
    # profile routes udhcpd to the current applet. Preserve SDK notify hooks.
    assert '# CONFIG_FEATURE_PIDFILE is not set' in (root / 'runtime/vendor-sources/dlink/config/busybox.config').read_text()
    dhcpd = (kernel.parent / 'busybox-1.37.0/networking/udhcp/dhcpd.c').read_text()
    assert 'write_pidfile(server_data.pidfile)' in dhcpd and '"notify_file"' in dhcpd
report = {
    'kernel': version, 'hardware_tested': False, 'wifi_association_tested': False,
    'main_application_started': False,
    'cases': sum(group['cases'] for group in groups.values()), 'groups': groups,
    'sources_sha256': {str(p.relative_to(root)): hashlib.sha256(p.read_bytes()).hexdigest()
                       for p in sorted(set(sources)) if p.is_file()},
}
report_path.write_text(json.dumps(report, indent=2) + '\n')
print('PASS: Wi-Fi firmware/single-interface runtime:', report['cases'], 'cases')

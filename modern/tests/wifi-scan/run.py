#!/usr/bin/env python3
"""Actual scan/probe and WMI builders in Linux, with a WMI send fixture."""
from pathlib import Path
import hashlib
import json
import os
import runpy
import shutil
import subprocess
import struct
import sys

root=Path('/work')
version=json.loads((root/'modern/versions.json').read_text())['kernel']
kernel=root/'kernel'/('linux-'+version)
if not kernel.exists():
    subprocess.run(['python3',str(root/'modern/prepare.py')],check=True)
tests=root/'modern/tests/wifi-scan'
baseline='--baseline' in sys.argv
output=root/'runtime'/('wifi-scan-before' if baseline else 'wifi-scan-kunit')
output.mkdir(parents=True,exist_ok=True)
reports=root/'runtime/reports';reports.mkdir(parents=True,exist_ok=True)
report=reports/('wifi-scan-before.json' if baseline else 'wifi-scan-kunit.json')
report.unlink(missing_ok=True)
patcher=root/'modern/patches/ath6kl-scan.py'
operations=runpy.run_path(str(patcher))
operations['prepare'](kernel,version)
patch_record=operations['verify'](kernel,version)
firmware=root/'runtime/vendor-rootfs/lib/firmware/ath6k/AR6003/hw2.1.1/fw-3.bin'
firmware_bytes=firmware.read_bytes()
assert hashlib.sha256(firmware_bytes).hexdigest()=='f148a4f3fbb6f76c12c6fcc56dda149c269d8767f9d65ec595a0c8062c9dd7a3'
assert firmware_bytes.startswith(b'QCA-ATH6KL\0')
position=len(b'QCA-ATH6KL\0');capabilities=None
while position<len(firmware_bytes):
    kind,length=struct.unpack_from('<II',firmware_bytes,position);position+=8
    assert position+length<=len(firmware_bytes)
    if kind==6:capabilities=int.from_bytes(firmware_bytes[position:position+length],'little')
    position+=length
assert capabilities==0x96

ath=kernel/'drivers/net/wireless/ath/ath6kl'
source=(ath/'cfg80211.c').read_bytes()
if baseline:source=operations['original'](source,version)
source=source.decode()
(output/'cfg80211-reference.c').write_text(source)

def function(text,signature):
    start=text.index(signature)
    return text[start:text.index('\n}',start)+3]

generated=[]
name='cnc-wifi-scan-cfg.h'
start=source.index('struct ath6kl_cfg80211_match_probe_ssid {')
text=source[start:source.index('\n};',start)+4]
for signature in ('static bool ath6kl_cfg80211_ready(', 'static int ath6kl_set_probed_ssids(', 'static int ath6kl_cfg80211_scan('):
    text+=function(source,signature)
(kernel/'lib/kunit'/name).write_text(text);generated.append(kernel/'lib/kunit'/name)
source=(ath/'init.c').read_text()
name='cnc-wifi-scan-buf.h'
text=next(line+'\n' for line in source.splitlines() if line.startswith('#define ATH6KL_DATA_OFFSET'))+function(source,'struct sk_buff *ath6kl_buf_alloc(').replace('struct sk_buff *ath6kl_buf_alloc(', 'static struct sk_buff *cnc_real_buf_alloc(')
(kernel/'lib/kunit'/name).write_text(text);generated.append(kernel/'lib/kunit'/name)
source=(ath/'wmi.c').read_text()
name='cnc-wifi-scan-wmi.h'
text=''.join(function(source,signature) for signature in (
 'static inline struct sk_buff *ath6kl_wmi_get_new_buf(', 'static int ath6kl_wmi_startscan_cmd(',
 'int ath6kl_wmi_beginscan_cmd(', 'int ath6kl_wmi_bssfilter_cmd(', 'int ath6kl_wmi_probedssid_cmd(', 'int ath6kl_wmi_set_appie_cmd('))
(kernel/'lib/kunit'/name).write_text(text);generated.append(kernel/'lib/kunit'/name)
source=(ath/'debug.c').read_text()
name='cnc-wifi-scan-logs.h'
text=''.join(function(source,signature) for signature in ('void ath6kl_printk(', 'void ath6kl_info(', 'void ath6kl_err(', 'void ath6kl_warn('))
(kernel/'lib/kunit'/name).write_text(text);generated.append(kernel/'lib/kunit'/name)
shutil.copy2(tests/'cnc-wifi-scan-test.c',kernel/'lib/kunit/cnc-wifi-scan-test.c')
shutil.copy2(tests/'Kconfig',kernel/'lib/kunit/Kconfig.cnc-wifi-scan')
for relative,rule in (('lib/kunit/Kconfig','\nsource "lib/kunit/Kconfig.cnc-wifi-scan"\n'),
                      ('lib/kunit/Makefile','\nobj-$(CONFIG_CNC_WIFI_SCAN_KUNIT_TEST) += cnc-wifi-scan-test.o\n')):
    path=kernel/relative;text=path.read_text()
    if rule not in text:path.write_text(text+rule)
os.environ.setdefault('TMPDIR','/tmp')
pattern='cnc1800l-wifi-scan*'
command=['python3','tools/testing/kunit/kunit.py','run','--arch=um','--kunitconfig='+str(tests/'kunitconfig'),
         '--build_dir='+str(output),'--jobs='+os.environ.get('KERNEL_JOBS','2'),'--timeout=60','--json='+str(output/'results.json'),pattern]
result=subprocess.run(command,cwd=kernel)
if not (output/'test.log').is_file():
    raise AssertionError('No kernel execution log; build/launch failed')
log=(output/'test.log').read_text(errors='replace')
for path in generated:shutil.copy2(path,output/path.name)
shutil.copy2(tests/'cnc-wifi-scan-test.c',output/'cnc-wifi-scan-test.c')
sources=[root/'modern/versions.json',firmware,patcher,ath/'cfg80211.c',ath/'wmi.c',ath/'core.c',ath/'init.c',ath/'debug.c']
sources+=list(ath.glob('*.h'))+[p for p in tests.iterdir() if p.is_file()]
sources+=[p for p in (kernel/'net/core').glob('*') if p.suffix in ('.c','.h')]
sources+=generated
record={'kernel':version,'hardware_tested':False,'wifi_association_tested':False,'main_application_started':False,
    'ath6kl_scan_source_patch':patch_record,'firmware_capabilities':capabilities,
    'scope':'complete production readiness/scan/probe-table and six WMI payload/allocation bodies with real ath6kl structs, Linux netdev/SKB/allocation APIs; actual firmware capability value 0x96. Scheduled-scan shutdown and final WMI transmission are explicit fixtures, with selected allocation/transport errors. No firmware command execution/replies, scan completion, cfg80211 core lifecycle, nl80211 userspace scan/ACS, SDIO/RF/association/DHCP/board/application proof',
    'test_kernel_sha256':hashlib.sha256((output/'linux').read_bytes()).hexdigest(),
    'test_config_sha256':hashlib.sha256((output/'.config').read_bytes()).hexdigest(),
    'raw_kernel_log_sha256':hashlib.sha256((output/'test.log').read_bytes()).hexdigest(),
    'sources_sha256':{str(p.relative_to(root)):hashlib.sha256(p.read_bytes()).hexdigest() for p in sorted(set(sources))},
    'evidence_sha256':{str(p.relative_to(root)):hashlib.sha256(p.read_bytes()).hexdigest() for p in output.iterdir()
                       if p.is_file() and p.name in ('linux','.config','test.log','cfg80211-reference.c','cnc-wifi-scan-test.c',*[x.name for x in generated])}}
if baseline:
    results=json.loads((output/'results.json').read_text());summary=results['misc']
    assert result.returncode and summary['failed']>=3 and not summary['crashed'],summary
    assert 'channel_allocation_failure_leaves_no_scan_request' in log
    record['expected_unpatched_test_failures']=True
    record['original_cfg80211_sha256']=operations['ORIGINAL_SHA256'][version]
    record['kunit_results']=results
    report.write_text(json.dumps(record,indent=2)+'\n')
    print('PASS negative control: original scan ignores WMI errors and widens channels on allocation failure',summary)
else:
    assert result.returncode==0
    results=json.loads((output/'results.json').read_text());summary=results['misc']
    assert summary['passed']==summary['tests'] and summary['passed']>=9
    assert not any(summary[k] for k in ('failed','crashed','skipped','errors'))
    for marker in ('WARNING:','BUG:','Oops:','Kernel panic'):assert marker not in log,marker
    config=(output/'.config').read_text()
    assert 'CONFIG_PROVE_LOCKING=y\n' in config and 'CONFIG_DEBUG_ATOMIC_SLEEP=y\n' in config
    record.update({'kunit_results':results,'wmi_failure_points':19,'command_allocation_failure_points':19,
                   'kernel_lock_checks':{'PROVE_LOCKING':True,'DEBUG_ATOMIC_SLEEP':True}})
    report.write_text(json.dumps(record,indent=2)+'\n')
    print('PASS actual Linux ath6kl scan/WMI:',summary)

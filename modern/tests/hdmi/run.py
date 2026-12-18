#!/usr/bin/env python3
"""Run the complete production HDMI control file with real Linux primitives."""
from pathlib import Path
import hashlib
import json
import os
import re
import runpy
import shutil
import subprocess

root = Path('/work')
version = json.loads((root / 'modern/versions.json').read_text())['kernel']
kernel = root / 'kernel' / ('linux-' + version)
if not kernel.exists():
    subprocess.run(['python3', str(root / 'modern/prepare.py')], check=True)
tests = root / 'modern/tests/hdmi'
output = root / 'runtime/hdmi-kunit'
output.mkdir(parents=True, exist_ok=True)
reports = root / 'runtime/reports'
reports.mkdir(parents=True, exist_ok=True)
report_path = reports / 'hdmi-kunit.json'
report_path.unlink(missing_ok=True)
relative = 'drivers/celestial/hdmi'
for name in ('hdmi_api.c', 'hdmi_api.h', 'hdmi_i2c.c', 'SiITX.c', 'SiITXInfoPkts.c',
             'SiIVRTables.c', 'SiIVRTables.h', 'TypeDefs.h', 'cnc-hdmi-vic.h', 'cnc-hdmi-cec-edid.h', 'EDID.c', 'EDID.h',
             'SiITXHDCP.c', 'SiITXHDCP.h', 'cnc-hdmi-ddc.h', 'cnc-hdmi-edid.h', 'cnc-hdmi-dvi.h', 'cnc-hdmi-auth.h', 'SiIIIC.c'):
    assert (root / 'modern/overlay' / relative / name).read_bytes() == (kernel / relative / name).read_bytes(), 'Prepare/sync current HDMI sources before testing'
source = (kernel / relative / 'hdmi_api.c').read_text()
(kernel / 'lib/kunit/cnc-hdmi-headers.h').write_text(source[:source.index('#define HDMI_MAJOR')].replace('#include "', '#include "../../drivers/celestial/hdmi/').replace(
    '<mach/cnc1800l_df.h>', '"../../arch/arm/mach-celestial/include/mach/cnc1800l_df.h"'))
body = source[source.index('#define HDMI_MAJOR'):source.index('module_init(cnc_hdmi_init);')]
(kernel / 'lib/kunit/cnc-hdmi-body.h').write_text(body.replace('__init ', '').replace('__exit ', ''))
mmio = (kernel / relative / 'hdmi_i2c.c').read_text()
def function(text, signature):
    start = text.index(signature)
    return text[start:text.index('\n}', start) + 3]
mmio_body = '\n'.join(line for line in mmio.splitlines() if line.startswith(('#define  HDMI_REG_BASE', '#define  HDMI_CLK_BASE'))) + '\n'
for signature in ('unsigned char HDMI_I2C_SeqRead(', 'unsigned char HDMI_I2C_SeqWrite(',
                  'void HW_REG_WRITE(', 'unsigned int HW_REG_READ('):
    mmio_body += function(mmio, signature)
(kernel / 'lib/kunit/cnc-hdmi-mmio.h').write_text(mmio_body)
transmitter = (kernel / relative / 'SiITX.c').read_text()
(kernel / 'lib/kunit/cnc-hdmi-initial.h').write_text(
    function(transmitter, 'void siiTXInitParameter(') + function(transmitter, 'void ChangeInitVideoMode(') +
    function(transmitter, 'BOOL HD_Mode(') + function((kernel / relative / 'SiITXInfoPkts.c').read_text(), 'void siiTXSetAVIInfoFramePacket('))
sdk_module = runpy.run_path(str(tests / 'sdk-reference.py'))
sdk_evidence, sdk_header, sdk_paths = sdk_module['prepare'](root, tests)
(kernel / 'lib/kunit/cnc-hdmi-sdk.h').write_text(sdk_header)
# Independent, manifest-checked DF timings are the basis of the added PC rows.
df_path = root / 'modern/vendor-original/drivers/celestial/df/df_output_format.h'
manifest = {e['path']: e['sha256'] for e in json.loads((root / 'modern/vendor-source-manifest.json').read_text())['files']}
assert hashlib.sha256(df_path.read_bytes()).hexdigest() == manifest[str(df_path.relative_to(root / 'modern/vendor-original'))]
df_text = df_path.read_text()
expected = []
for name in ('DISP_RGB_800x480', 'DISP_RGB_DMT_1440x900_60', 'DISP_RGB_DMT_1280x1024_60'):
    match = re.search(r'^\s*\{([^{}]*),\s*' + name + r'\s*,', df_text, re.M)
    assert match, name
    values = [int(v.strip()) for v in match[1].split(',')]
    assert len(values) == 22
    expected.append('{' + ','.join(str(v) for v in values) + ',0,NULL}')
(kernel / 'lib/kunit/cnc-hdmi-df-timings.h').write_text(
    'static const df_out_if_timing sdk_df_timings[3] = {\n' + ',\n'.join(expected) + '\n};\n')
edid = (kernel / relative / 'EDID.c').read_text()
(kernel / 'lib/kunit/cnc-hdmi-cec-body.h').write_text(
    function(edid, 'BYTE Parse861CEC('))
shutil.copy2(tests / 'cec-vectors.h', kernel / 'lib/kunit/cec-vectors.h')
ddc = (kernel / relative / 'SiITXHDCP.c').read_text()
(kernel / 'lib/kunit/cnc-hdmi-ddc-body.h').write_text(
    function(ddc, 'static int cnc_ddc_sleep_us(') + function(ddc, 'void BlockRead_MDDC(') +
    function(edid, 'BYTE BlockReadEDID('))
shutil.copy2(tests / 'ddc-model.h', kernel / 'lib/kunit/ddc-model.h')
(kernel / 'lib/kunit/cnc-hdmi-edid-body.h').write_text(''.join(function(edid, signature) for signature in (
    'static int cnc_edid_read_block(', 'static void *cnc_edid_allocate(', 'static void cnc_edid_release(',
    'static int cnc_edid_reset_segment(', 'void EDIDProcessing(', 'const BYTE * CSTVOUT_GetHDMIEdidRawData(')))
shutil.copy2(tests / 'edid-vectors.h', kernel / 'lib/kunit/edid-vectors.h')
# Compile the production DVI init and its real native video/DE/PLL/interrupt
# helpers. Rename functions to keep the separate lifecycle fixtures intact.
dvi_functions = [function(transmitter, signature) for signature in (
    'void siiTXSetToHDMIMode(', 'void UpdateTX_656(', 'void SetDE(', 'void siiTXDEconfig(',
    'BYTE siiTXConfigVideoMode(', 'void siiTXSetInputClockEdge(', 'BYTE siiTX_TMDS_Setup(',
    'void SiI_Mpll_setup(', 'void SiI_FApost_setup(', 'void AssertHDMITX_SWReset(',
    'void ReleaseHDMITX_SWReset(', 'void siiTX_SW_Reset(', 'void siiTXSetVideoPath (',
    'void siiTXWakeUp(', 'void siiInitDVIInterruptMasks(', 'void siiTX_DVI_Init(')]
iic = (kernel / relative / 'SiIIIC.c').read_text()
dvi_functions += [function(iic, signature) for signature in ('void hlWriteWord_8BA(', 'void siiModifyBits(')]
prefix = transmitter[transmitter.index('const BYTE inRGB24'):transmitter.index('//---', transmitter.index('const BYTE inRGB24'))]
dvi_body = prefix + '\n' + ''.join(body[:body.index('{')]+';\n' for body in dvi_functions) + ''.join(dvi_functions)
names = [re.search(r'\b(\w+)\s*\(', body).group(1) for body in dvi_functions]
for name in names:
    dvi_body = re.sub(r'\b'+name+r'\b', 'dvi_native_'+name, dvi_body)
(kernel / 'lib/kunit/cnc-hdmi-dvi-body.h').write_text(dvi_body)
shutil.copy2(tests / 'dvi-model.h', kernel / 'lib/kunit/dvi-model.h')
hpd_functions = [function(transmitter, signature) for signature in (
    'static void siiTXHPDInterrupt(', 'void HotPlugInOrOut(', 'void siiTXHotPlugInOrOutHandler(',
    'void siiTXInterruptHandler(', 'void siiTXTaskHandler(', 'void siiTXWakeUp(')]
hpd_functions += [function(iic, 'void siiModifyBits(')]
hpd_body = ''.join(body[:body.index('{')]+';\n' for body in hpd_functions) + ''.join(hpd_functions)
for body in hpd_functions:
    name = re.search(r'\b(\w+)\s*\(', body).group(1)
    hpd_body = re.sub(r'\b'+name+r'\b', 'hpd_native_'+name, hpd_body)
(kernel / 'lib/kunit/cnc-hdmi-hpd-body.h').write_text(hpd_body)
shutil.copy2(tests / 'hotplug-model.h', kernel / 'lib/kunit/hotplug-model.h')
ri_functions = [function(ddc, signature) for signature in (
    'void siiTXSetEncryption(',
    'static int cnc_ddc_sleep_us(', 'void BlockRead_MDDC(', 'void BlockWrite_MDDC(',
    'void MDDCBlockReadHDCPRX(', 'void MDDCBlockWriteHDCPRX(', 'BYTE CheckValidityHDCPDevice(',
    'void ReleaseCPReset(', 'static BYTE IsRepeater(', 'static void RepeaterBitInTX(',
    'static void GenerateAN(', 'static BYTE IsBKSVError(', 'void AreR0sMatch(', 'static void MakeCopyM0(',
    'static  BYTE IsRiReady(', 'void RiCheckInterruptMask(', 'void printAuthState(',
    'BYTE siiTXHDCP_CheckHPDChanged(', 'static BYTE siiTXHDCP_Authentication(', 'void siiTXHDCP_AuthenticationPart1(')]
ri_functions += [function(transmitter, 'BYTE IsTXInHDMIMode('), function(transmitter, 'void HDCPHandler('),
    function((kernel / relative / 'SiITXInfoPkts.c').read_text(), 'void siiTXSendCP_Packet(')]
ri_body = ''.join(body[:body.index('{')]+';\n' for body in ri_functions) + ''.join(ri_functions)
for body in ri_functions:
    name = re.search(r'\b(\w+)\s*\(', body).group(1)
    ri_body = re.sub(r'\b'+name+r'\b', 'ri_native_'+name, ri_body)
(kernel / 'lib/kunit/cnc-hdmi-ri-body.h').write_text(ri_body)
shutil.copy2(tests / 'ri-model.h', kernel / 'lib/kunit/ri-model.h')
sha_functions = [function(ddc, signature) for signature in (
    'void siiTXSetEncryption(', 'static int cnc_ddc_sleep_us(', 'void BlockRead_MDDC(',
    'void MDDCBlockReadHDCPRX(', 'void MDDCInitReadBlockFromFIFO(', 'void MDDCTakeBlockFromFIFO(', 'static void CompleteFIFORead(',
    'void RiCheckInterruptMask(', 'BYTE siiTXHDCP_CheckHPDChanged(', 'static BYTE GetFIFOSize(',
    'static void SHAInit(', 'static void LEndianBEndianConvert(', 'static void StoreKSVBytes(',
    'static BYTE GetKSVList(', 'static void SHSTransform(', 'static BYTE GetByteBStatusMX(',
    'static BYTE GetBStatusMX(', 'static BYTE PlacePadBitCounter(', 'static void PlaceBitCounter(',
    'static BOOL CompareVi(', 'BYTE SHAHandler(')]
sha_functions += [function(transmitter, 'BYTE IsTXInHDMIMode('),
    function((kernel / relative / 'SiITXInfoPkts.c').read_text(), 'void siiTXSendCP_Packet(')]
sha_body = ''.join(body[:body.index('{')]+';\n' for body in sha_functions) + ''.join(sha_functions)
for body in sha_functions:
    name = re.search(r'\b(\w+)\s*\(', body).group(1)
    sha_body = re.sub(r'\b'+name+r'\b', 'sha_native_'+name, sha_body)
(kernel / 'lib/kunit/cnc-hdmi-sha-body.h').write_text(sha_body)
shutil.copy2(tests / 'sha-model.h', kernel / 'lib/kunit/sha-model.h')
rptr_functions = [function(ddc, signature) for signature in (
    'void siiTXHDCP_RetryAuthentication(', 'int siiTXHDCP_GetAuthenticationPart2WDTime(',
    'int si_hdmi_tx_hdcp_get_downstream_info(')]
rptr_functions += [function(transmitter, signature) for signature in (
    'BYTE CheckFIFOReady(', 'BYTE CheckEXCEEDED(', 'static void siiTXHPDInterrupt(',
    'void HotPlugInOrOut(', 'void siiTXHotPlugInOrOutHandler(', 'void siiTXInterruptHandler(',
    'void siiTXTaskHandler(', 'void siiTXWakeUp(')]
rptr_functions += [function(iic, 'void siiModifyBits(')]
rptr_body = ''.join(body[:body.index('{')]+';\n' for body in rptr_functions) + ''.join(rptr_functions)
for body in rptr_functions:
    name = re.search(r'\b(\w+)\s*\(', body).group(1)
    rptr_body = re.sub(r'\b'+name+r'\b', 'rptr_native_'+name, rptr_body)
(kernel / 'lib/kunit/cnc-hdmi-repeater-body.h').write_text(rptr_body)
shutil.copy2(tests / 'cnc-hdmi-test.c', kernel / 'lib/kunit/cnc-hdmi-test.c')
shutil.copy2(tests / 'Kconfig', kernel / 'lib/kunit/Kconfig.cnc-hdmi')
for relative_rule, rule in (
    ('lib/kunit/Kconfig', '\nsource "lib/kunit/Kconfig.cnc-hdmi"\n'),
    ('lib/kunit/Makefile', '\nobj-$(CONFIG_CNC_HDMI_KUNIT_TEST) += cnc-hdmi-test.o\n')):
    path = kernel / relative_rule
    text = path.read_text()
    if rule not in text: path.write_text(text + rule)
os.environ.setdefault('TMPDIR', '/tmp')
subprocess.run(['python3', 'tools/testing/kunit/kunit.py', 'run', '--arch=um',
                '--kunitconfig=' + str(tests / 'kunitconfig'), '--build_dir=' + str(output),
                '--jobs=' + os.environ.get('KERNEL_JOBS', '2'), '--timeout=60',
                '--json=' + str(output / 'results.json'), 'cnc1800l-hdmi-*'], cwd=kernel, check=True)
results = json.loads((output / 'results.json').read_text())
summary = results['misc']
assert summary['passed'] == summary['tests'] and summary['passed'] >= 40
assert not any(summary[name] for name in ('failed', 'crashed', 'skipped', 'errors'))
log = (output / 'test.log').read_text()
for marker in ('WARNING:', 'BUG:', 'Oops:', 'Kernel panic'):
    assert marker not in log, 'Kernel diagnostic: ' + marker
sources = [root / 'modern/versions.json', kernel / 'fs/char_dev.c', kernel / 'fs/open.c',
           kernel / 'drivers/base/class.c', kernel / 'drivers/base/core.c']
sources += [p for p in (kernel / relative).glob('*') if p.is_file() and p.suffix in ('.c', '.h')]
sources += [p for p in (root / 'modern/overlay' / relative).glob('*') if p.is_file() and p.suffix in ('.c', '.h')]
sources += [p for p in sorted(tests.glob('*')) if p.is_file()]
sources += sdk_paths + [df_path, root / 'modern/overlay/arch/arm/mach-celestial/include/mach/cnc1800l_df.h',
                        kernel / 'arch/arm/mach-celestial/include/mach/cnc1800l_df.h']
report = {
    'kernel': version, 'hardware_tested': False, 'main_application_started': False,
    'sdk_arm_reference': sdk_evidence,
    'cec_edid_vectors': 16, 'cec_bounds_vectors': 8160,
    'edid_acquisition_vectors':18,'edid_native_allocation_reset_faults':2,
    'ddc_transport_vectors':22,
    'dvi_initialization_vectors':42,
    'hpd_native_debounce_vectors':64,
    'hdcp_ri_vectors':13,
    'ddc_write_vectors':21, 'hdcp_ddc_fault_vectors':28,
    'repeater_sha_vectors':sdk_evidence['repeater_sha']['vectors'],
    'repeater_task_vectors':sdk_evidence['repeater_state']['task_vectors'],
    'repeater_info_vectors':sdk_evidence['repeater_state']['info_vectors'],
    'scope': 'complete production HDMI control/lifecycle/worker/secure-chip bodies, native mode/timing/AVI and register helpers, checked master-DDC read and complete EDID acquisition/validation/classification/cache publication and DVI programming with native video/DE/TMDS/PLL/interrupt helpers. Real Linux chrdev/class/device/VFS/usercopy/mutex/spinlock/waitqueue/kthread and native allocation/free; explicit register/FIFO/status/elapsed-wait and sink/CEC peers. Native full acquisition uses a block-read peer, with the real production DDC transport checked separately; SDK full acquisition runs the shared real transport against FIFO peers. Native whole task/interrupt/HPD bodies check a missing interrupt and all 64 debounce decisions; unrelated EDID/init/CEC/HDCP branches are held off and fail if called in those native cases. Actual original SDK ARM mode/worker/CEC/DDC/EDID/DVI/HPD negative controls and original-glibc direct/late binding, including 224 complete actual SDK task ticks with real HDMI/DVI audio/video/packet initialization, CEC/HDCP disabled, and explicit sink/register/reset/clock/time peers. Native full HDCP part-one helpers compare states, poll bounds and 512 register bytes with 416 ARM calls including real SDK task authentication and repeater part-one entry; synthetic receiver/keys/status/delays, not physical authentication. Checked DDC writes and full Part-1/periodic-Ri transfer failures compare complete native register images with 960 ARM fault calls and 168 guarded write calls, including native retries from failed live state. Native complete task/interrupt/HPD/ready/topology/watchdog and bounded downstream-information bodies compare full traces, state, output and 512 registers with 2,240 corrected ARM task/getter calls after genuine part-one register/M0/timestamp setup. Expiry, backward/failed SDK realtime clock, 16-bit overflow, fresh exchange after a stale watchdog and checked 164-byte output are covered; native time uses jiffies and the SDK retains realtime. No physical monitor/HPD/DDC/HDCP/CEC/pixels, physical transmitter/firmware initialization or main-app proof',
    'test_kernel_sha256': hashlib.sha256((output / 'linux').read_bytes()).hexdigest(),
    'test_config_sha256': hashlib.sha256((output / '.config').read_bytes()).hexdigest(),
    'raw_kernel_log_sha256': hashlib.sha256((output / 'test.log').read_bytes()).hexdigest(),
    'sources_sha256': {str(p.relative_to(root)): hashlib.sha256(p.read_bytes()).hexdigest() for p in sorted(set(sources))},
    'kunit_results': results,
}
report_path.write_text(json.dumps(report, indent=2) + '\n')
print('PASS: HDMI Linux control/lifetime:', summary)

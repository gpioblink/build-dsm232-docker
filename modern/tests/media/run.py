#!/usr/bin/env python3
"""Run production media entry points with real Linux misc/VFS/firmware code."""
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
tests = root / 'modern/tests/media'
os.environ.setdefault('TMPDIR', '/tmp')
output = root / 'runtime/media-kunit'
output.mkdir(parents=True, exist_ok=True)
reports = root / 'runtime/reports'
reports.mkdir(parents=True, exist_ok=True)
report_path = reports / 'media-kunit.json'
report_path.unlink(missing_ok=True)
relative = 'drivers/celestial/audio/cnc1800_audio.c'
production = root / 'modern/overlay' / relative
saved_production = kernel / relative
source = saved_production.read_text()
memory_header = kernel / 'arch/arm/mach-celestial/include/mach/mem_define.h'
vendor_config = root / 'modern/vendor-kernel.config'
names = set(re.findall(r'CONFIG_\w+', memory_header.read_text()))
board_config = ''
for name, value in re.findall(r'^(CONFIG_\w+)=(.*)$', vendor_config.read_text(), re.M):
    if name in names and value != 'n':
        board_config += '#define %s %s\n' % (name, '1' if value == 'y' else value)
(kernel / 'lib/kunit/cnc-audio-board-config.h').write_text(board_config)
start = source.index('static unsigned int process_num;')
generated = source[start:source.index('DEFINE_SPINLOCK(cnc_audio_lock)', start)]
if 'static bool audio_ready;' in generated:
    generated='#define CNC_AUDIO_READY_GATED 1\n'+generated
for signature in ('static void __load_audio_firmware(', 'static void audio_load_firmware(',
                  'static int audio_fw_reset(', 'static void cnc_audio_release_firmware(',
                  'static int __kernel_load_audio_firmware(', 'static int cnc_audio_open(',
                  'static int cnc_audio_release('):
    start = source.index(signature)
    generated += source[start:source.index('\n}', start) + 3]
(kernel / 'lib/kunit/cnc-audio-slice.h').write_text(generated)
shutil.copy2(tests / 'cnc-audio-test.c', kernel / 'lib/kunit/cnc-audio-test.c')
video_relative = 'drivers/celestial/video/cnc1800l_video.c'
video_production = root / 'modern/overlay' / video_relative
saved_video = kernel / video_relative
video_source = saved_video.read_text()
start = video_source.index('static unsigned int process_num;')
generated = video_source[start:video_source.index('DEFINE_SPINLOCK(csm_video_lock)', start)]
generated += '\n'.join(line for line in video_source.splitlines()
                       if line.startswith(('#define BACKGROUND_SIZE', '#define DIRWPRP_SIZE'))) + '\n'
for signature in ('static int cnc_video_check_firmware(', 'static void cnc_video_free_firmware(',
                  'static int __video_firmware_to_mips(', 'static int __video_init(',
                  'static int __kernel_load_firmware(', 'static int csm_video_open(',
                  'static int cnc_video_reload_firmware(', 'static int __csm_video_release_firmware(',
                  'static int csm_video_release('):
    start = video_source.rindex(signature)
    generated += video_source[start:video_source.index('\n}', start) + 3]
# Exercise the exact production reload-ioctl branch without unrelated ioctls.
start = video_source.index('case CSVID_IOC_RELOAD_FIRMWARE:')
branch = video_source[start:video_source.index('\n\t\tdefault:', start)]
generated += 'static long video_reload_ioctl(struct file *file,unsigned int cmd,unsigned long arg) { switch(cmd) {\n'
generated += branch + '\ndefault: return -EOPNOTSUPP; } }\n'
(kernel / 'lib/kunit/cnc-video-slice.h').write_text(generated)
manifest = json.loads((root / 'modern/vendor-source-manifest.json').read_text())
vendor_hashes = {e['path']: e['sha256'] for e in manifest['files']}
old_video = root / 'modern/vendor-original' / video_relative
assert hashlib.sha256(old_video.read_bytes()).hexdigest() == vendor_hashes[video_relative]
old_source = old_video.read_text()
start = old_source.index('static int __video_firmware_to_mips(')
reference = old_source[start:old_source.index('\n}', start) + 3]
start = old_source.index('memset((char *)start_addr,0xff,VIDEO_STUFF_SIZE);')
block = old_source[start:old_source.index('\n\t__video_init(1);', start)]
reference += '\nstatic void sdk_prepare_memory(void) { volatile char *start_addr=(volatile char *)sdk_mcu;\n'
reference += '_HOST_FW_IF_t *host2videofw_if=sdk_host;\n' + block + '\n}\n'
(kernel / 'lib/kunit/cnc-video-sdk-upload.h').write_text(reference)
for name in ('cnc1800l_video.h', 'video_reg_def_cnc1800l.h'):
    relative = 'drivers/celestial/video/' + name
    original = root / 'modern/vendor-original' / relative
    assert hashlib.sha256(original.read_bytes()).hexdigest() == vendor_hashes[relative]
    assert original.read_text() == (kernel / relative).read_text(), 'SDK comparison headers changed: ' + name
shutil.copy2(tests / 'cnc-video-test.c', kernel / 'lib/kunit/cnc-video-test.c')
xport_relative = 'drivers/celestial/xport/xport_drv1800.c'
xport_production = root / 'modern/overlay' / xport_relative
saved_xport = kernel / xport_relative
xport_source = saved_xport.read_text()
mips_relative = 'drivers/celestial/xport/xport_mips1800.c'
mips_production = root / 'modern/overlay' / mips_relative
saved_mips = kernel / mips_relative
mips_source = saved_mips.read_text()
generated = 'static DEFINE_MUTEX(xport_mips_lock);\n'
for signature in ('int xport_mips_transaction_begin(', 'void xport_mips_transaction_end(',
                  'int xport_mips_wait_idle_locked(', 'int xport_mips_write_locked(',
                  'int xport_mips_write(', 'int xport_mips_read_locked(',
                  'int xport_mips_read(', 'int xport_mips_read_ex('):
    start = mips_source.index(signature)
    generated += mips_source[start:mips_source.index('\n}', start) + 3]
(kernel / 'lib/kunit/cnc-xport-mips-body.h').write_text(generated)
generated += '\n'.join(line for line in xport_source.splitlines()
                       if line.startswith(('#define MAX_FW_DATA_SIZE', '#define MAX_FW_TEXT_SIZE',
                                           '#define XPORT_FW_LOAD', '#define XPORT_FW_CONFIGURE'))) + '\n'
firmware_body = generated[generated.index('#define MAX_FW_DATA_SIZE'):]
for signature in ('static int __xport_load_firmware(', 'static int __xport_config_buf(',
                  'static int xport_firmware_update(', 'static int xport_load_firmware(', 'static int xport_config_buf(',
                  'static int xport_firmware_initialize('):
    start = xport_source.index(signature)
    body = xport_source[start:xport_source.index('\n}', start) + 3]
    generated += body
    firmware_body += body
(kernel / 'lib/kunit/cnc-xport-firmware-body.h').write_text(firmware_body)
start = xport_source.index('case XPORT_FW_INIT:')
branch = xport_source[start:xport_source.index('\n\t\t\tcase ', start + 1)]
generated += 'static long xport_test_ioctl(struct file *file,unsigned int cmd,unsigned long arg) { switch(cmd) {\n'
generated += branch + '\ndefault: return -EOPNOTSUPP; } }\n'
(kernel / 'lib/kunit/cnc-xport-slice.h').write_text(generated)
generated = ''
for signature in ('static int xport_setup_dev(', 'static void xport_destroy_devices(',
                  'static void xport_mask_irqs(', 'static int __init xport_init(',
                  'static void __exit xport_exit('):
    start = xport_source.index(signature)
    generated += xport_source[start:xport_source.index('\n}', start) + 3]
# KUnit executes after init memory has been freed. Keep the production
# function bodies unchanged, omitting only their section annotations.
generated = generated.replace('__init ', '').replace('__exit ', '')
(kernel / 'lib/kunit/cnc-xport-lifetime.h').write_text(generated)
dma_relative = 'drivers/celestial/xport/xport_dma1800.c'
saved_dma = kernel / dma_relative
dma_production = root / 'modern/overlay' / dma_relative
dma_source = saved_dma.read_text()
input_state = '#include <linux/bitmap.h>\n#define TS_SIZE 188\n' + '\n'.join(line for line in xport_source.splitlines() if line.startswith(
    ('static DEFINE_MUTEX(xport_input_lock)', 'static u32 xport_input_generation[',
     'static bool xport_input_faulted[', 'static unsigned int xport_input_type[',
     'static unsigned int xport_input_packet_size[', 'static bool xport_fw_loaded,',
     'static DECLARE_BITMAP(xport_filter_opened,'))) + '\n'
(kernel / 'lib/kunit/cnc-xport-input-state.h').write_text(input_state)
start = xport_source.index('static int xport_ioctl(')
input_wrapper = xport_source[start:xport_source.index('\n}', start) + 3]
start = xport_source.index('static bool xport_metadata_ioctl(')
input_wrapper = xport_source[start:xport_source.index('\n}', start) + 3] + input_wrapper
start = xport_source.index('case XPORT_CHL_IOC_CLEAR:')
input_branches = xport_source[start:xport_source.index('\n\t\t\tcase XPORT_VID_IOC_OUTPUT_MODE:', start)]
def input_dispatcher(extra=''):
    return ('static int __xport_ioctl(struct inode *inode, struct file *file,unsigned int cmd,unsigned long arg) {\n'
            'XPORT_DEV *xport_dev=file->private_data; unsigned int mnr=xport_dev->dev_minor,regs_val,tmp_val,mask_val,value; unsigned long argument=arg;\nswitch(cmd) {\n'
            + input_branches + extra + 'default: return -ENOTTY; } return 0; }\n' + input_wrapper)
generated = dma_source[dma_source.index('static XPORT_DMA xport_dma[2];'):dma_source.index('static u32 xport_list_address(')]
for signature in ('static u32 xport_list_address(', 'static u32 xport_list_buffer(',
                  'static bool xport_list_valid(', 'static int __xport_dma_set_locked(',
                  'static int __xport_dma_reset_locked(', 'static int xport_external_head_valid(',
                  'static int __xport_dma_control_idle_locked(',
                  'int xport_dma_half_empty_check(', 'int xport_dma_reset(',
                  'int xport_dma_input_check(', 'int xport_dma_enable(', 'int xport_dma_control_idle('):
    start = dma_source.index(signature)
    generated += dma_source[start:dma_source.index('\n}', start) + 3]
start = xport_source.index('static bool xport_dma_target_faulted(')
generated += xport_source[start:xport_source.index('\n}', start) + 3]
start = xport_source.index('static int xport_set_input_type_locked(')
generated += xport_source[start:xport_source.index('\n}', start) + 3]
start = xport_source.index('typedef int (*WRITE_FN)')
generated += xport_source[start:xport_source.index('\n\nstatic inline int uncached_access', start)]
start = xport_source.index('static unsigned int xport_poll(')
generated += xport_source[start:xport_source.index('\n}', start) + 3]
generated += input_dispatcher()
generated += 'static long input_mode_ioctl(struct file *file,unsigned int cmd,unsigned long arg) { return xport_ioctl(NULL,file,cmd,arg); }\n'
(kernel / 'lib/kunit/cnc-xport-input.h').write_text(generated)
old_dma = root / 'modern/vendor-original' / dma_relative
assert hashlib.sha256(old_dma.read_bytes()).hexdigest() == vendor_hashes[dma_relative]
old_dma_source = old_dma.read_text()
dma_oracle, dma_oracle_paths = runpy.run_path(str(tests / 'dma-reference.py'))['prepare'](
    root, kernel, tests, vendor_hashes, board_config)
(kernel / 'lib/kunit/cnc-xport-dma-body.h').write_text(dma_source[dma_source.index('static_assert('):])
shutil.copy2(tests / 'dma-scenarios.h', kernel / 'lib/kunit/dma-scenarios.h')
start = xport_source.index('typedef int (*WRITE_FN)')
(kernel / 'lib/kunit/cnc-xport-dma-write.h').write_text(
    xport_source[start:xport_source.index('\n\nstatic inline int uncached_access', start)])
generated = '#define TS_SIZE 188\n'
for signature in ('static int xport_open(', 'static int xport_release(', 'static int xport_set_input_type_locked(',
                  'static int xport_control_mips_write(', 'static bool xport_dma_target_faulted(', 'static int xport_hw_write('):
    start = xport_source.index(signature)
    generated += xport_source[start:xport_source.index('\n}', start) + 3]
start = xport_source.index('case XPORT_DMA_IOC_ENABLE:')
branch = xport_source[start:xport_source.index('case XPORT_FLT_IOC_CLEAR:', start)]
generated += input_dispatcher(branch + '\n')
generated += 'static long dma_control_ioctl(struct file *file,unsigned int cmd,unsigned long arg) { return xport_ioctl(NULL,file,cmd,arg); }\n'
(kernel / 'lib/kunit/cnc-xport-dma-control.h').write_text(generated)
start = old_dma_source.index('int xport_dma_half_empty_check(')
(kernel / 'lib/kunit/cnc-xport-sdk-ready.h').write_text(
    old_dma_source[start:old_dma_source.index('\n}', start) + 3])
old_xport = root / 'modern/vendor-original' / xport_relative
old_mips = root / 'modern/vendor-original' / mips_relative
for original, relative in ((old_xport, xport_relative), (old_mips, mips_relative)):
    assert hashlib.sha256(original.read_bytes()).hexdigest() == vendor_hashes[relative]
security_relative = 'drivers/celestial/security/cnc1800l-sec.c'
saved_security = kernel / security_relative
security_source = saved_security.read_text().replace(
    '#include <mach/mem_define.h>', '#include "../../arch/arm/mach-celestial/include/mach/mem_define.h"').replace(
    '#include "cnc1800l-sec-channel.h"', '#include "../../drivers/celestial/security/cnc1800l-sec-channel.h"')
# Probe is compiled but never invoked by this fixture. Remove the automatic
# platform registration; tests publish real fixture misc devices explicitly.
security_source = security_source.replace('module_platform_driver(sec_driver);', '')
(kernel / 'lib/kunit/cnc-security-frontend.h').write_text(security_source)
start = xport_source.index('typedef struct __ioctl_params__')
end = xport_source.index('} xport_ioctl_params;', start) + len('} xport_ioctl_params;')
generated = xport_source[start:end] + '\n'
start = xport_source.index('static int xport_set_descrambler_key(')
generated += xport_source[start:xport_source.index('\n}', start) + 3]
start = xport_source.index('case XPORT_PIDFT_IOC_DESC_ODDKEY:')
branch = xport_source[start:xport_source.index('\n\t\t\tcase XPORT_PIDFT_IOC_DESC_ENABLE:', start)]
generated += 'static long xport_key_ioctl(struct file *file,unsigned int cmd,unsigned long arg) { switch(cmd) {\n'
generated += branch + '\ndefault: return -ENOTTY; } }\n'
(kernel / 'lib/kunit/cnc-xport-key.h').write_text(generated)
old_source = old_xport.read_text()
start = old_source.index('static int desckey_write(')
reference = old_source[start:old_source.index('\n}', start) + 3]
start = old_source.index('#define TIMEOUT_MAX')
reference = old_source[start:old_source.index('void __iomem *sec_mb_base;', start)] + reference
# Independently preserve the SDK's actual odd/even userspace-to-key conversion.
start = old_source.index('typedef struct __ioctl_params__')
reference = old_source[start:old_source.index('static int xport_ioctl(', start)] + reference
start = old_source.index('case XPORT_PIDFT_IOC_DESC_ODDKEY:')
reference += 'static long sdk_xport_key_ioctl(unsigned int cmd,unsigned long arg) { xport_ioctl_params ioc_params; int i; switch(cmd) {\n'
reference += old_source[start:old_source.index('\n\t\t\tcase XPORT_PIDFT_IOC_DESC_ENABLE:', start)]
reference += '\ndefault: return -ENOTTY; } return 0; }\n'
(kernel / 'lib/kunit/cnc-xport-sdk-key.h').write_text(reference)
filter_relative = 'drivers/celestial/xport/xport_filter1800.c'
filter_production = root / 'modern/overlay' / filter_relative
saved_filter = kernel / filter_relative
filter_source = saved_filter.read_text()
(kernel / 'lib/kunit/cnc-xport-filter-body.h').write_text(filter_source[filter_source.index('#define FLT_CMD_BASE'):])
start = xport_source.index('typedef struct __ioctl_params__')
end = xport_source.index('} xport_ioctl_params;', start) + len('} xport_ioctl_params;')
frontend = xport_source[start:end] + '\n'
for signature in ('static irqreturn_t xport_irq0(', 'static irqreturn_t xport_irq1(',
                  'static int xport_open(', 'static int xport_release(', 'static ssize_t xport_read(',
                  'static unsigned int xport_poll(', 'static bool xport_dma_target_faulted(',
                  'static int xport_filter_ioctl(', 'static bool xport_metadata_ioctl('):
    start = xport_source.index(signature)
    frontend += xport_source[start:xport_source.index('\n}', start) + 3]
frontend += 'static int __xport_ioctl(struct inode *inode,struct file *file,unsigned int cmd,unsigned long arg) { return xport_filter_ioctl(file,cmd,arg); }\n'
start = xport_source.index('static int xport_ioctl(')
frontend += xport_source[start:xport_source.index('\n}', start) + 3]
(kernel / 'lib/kunit/cnc-xport-filter-frontend.h').write_text(frontend)
old_filter = root / 'modern/vendor-original' / filter_relative
assert hashlib.sha256(old_filter.read_bytes()).hexdigest() == vendor_hashes[filter_relative]
old_filter_source = old_filter.read_text()
filter_oracle, filter_oracle_paths = runpy.run_path(str(tests / 'filter-payload-reference.py'))['prepare'](
    root, kernel, tests, vendor_hashes, board_config)
shutil.copy2(tests / 'filter-payload-scenarios.h', kernel / 'lib/kunit/filter-payload-scenarios.h')
sdk_control = old_filter_source[old_filter_source.index('/*mips cmd */'):old_filter_source.index('/* seciton filter */')]
sdk_names = re.findall(r'^(?:inline )?(?:unsigned int|int) (\w+)\(', sdk_control, re.M)
sdk_macros = re.findall(r'^#define\s+(\w+)', sdk_control, re.M)
reference = '\n'.join('#undef ' + name for name in sdk_macros) + '\n'
reference += '\n'.join('#define %s sdk_%s' % (name, name) for name in sdk_names) + '\n'
# Only out-of-line linkage is normalized for the UML C dialect; SDK function bodies stay verbatim.
reference += sdk_control.replace('inline unsigned int ', 'unsigned int ')
reference += '\n'.join('#undef ' + name for name in sdk_names + sdk_macros) + '\n'
reference += '\n'.join(line for line in filter_source.splitlines() if line.startswith('#define ')) + '\n'
(kernel / 'lib/kunit/cnc-xport-filter-sdk.h').write_text(reference)
reference = 'static DEFINE_SEMAPHORE(mips_cmd_sem, 1);\n#define DEBUG(...) ((void)0)\n#define FW_PREPARED 1\n#define FW_NO_REPLAY 0\n'
old_mips_source = old_mips.read_text()
for signature in ('static unsigned int xport_pull_mips(', 'int xport_mips_write(',
                  'int xport_mips_read(', 'int xport_mips_read_ex('):
    start = old_mips_source.index(signature)
    reference += old_mips_source[start:old_mips_source.index('\n}', start) + 3]
for signature in ('static int xport_load_firmware(', 'static int xport_config_buf('):
    text = old_xport.read_text()
    start = text.index(signature)
    reference += text[start:text.index('\n}', start) + 3]
(kernel / 'lib/kunit/cnc-xport-sdk.h').write_text(reference)
# The firmware/mailbox code does not use fixed virtual I/O mappings. Keep
# the actual driver header otherwise verbatim, supplying its one needed
# physical-base constant from the actual board header instead of ARM asm.
board_header = kernel / 'arch/arm/mach-celestial/include/mach/cnc1800l.h'
base_line = next(line for line in board_header.read_text().splitlines()
                 if line.startswith('#define PA_XPORT_REG_BASE'))
driver_header = kernel / 'drivers/celestial/xport/xport_drv1800.h'
test_header = base_line + '\n' + driver_header.read_text().replace('#include <mach/hardware.h>', '')
for name in ('xport_regs1800.h', 'xport_filter1800.h'):
    test_header = test_header.replace('"' + name + '"', '"../../drivers/celestial/xport/' + name + '"')
(kernel / 'lib/kunit/cnc-xport-header.h').write_text(test_header)
for name in ('xport_regs1800.h', 'xport_drv1800.h'):
    relative = 'drivers/celestial/xport/' + name
    original = root / 'modern/vendor-original' / relative
    assert hashlib.sha256(original.read_bytes()).hexdigest() == vendor_hashes[relative]
    expected = original.read_text()
    if name == 'xport_drv1800.h':
        # The sole ABI normalization is an explicit 16-byte hardware node.
        # Its size/offsets and bytes are independently checked against ARM SDK execution.
        old_node = ('\tunsigned int buf_addr;\n\tunsigned int data_size;\n'
                    '\tstruct DMA_LIST_NODE_t *next_addr;\n\tunsigned int next_valid;')
        new_node = ('\t__be32 buf_addr;\n\t__be32 data_size;\n'
                    '\t__be32 next_addr; /* Hardware bus address, never a CPU pointer. */\n\t__be32 next_valid;')
        assert expected.count(old_node) == 1
        expected = expected.replace(old_node, new_node).replace(
            '\tDMA_LIST_NODE *head_node;', '\tDMA_LIST_NODE __iomem *head_node;')
    assert expected == (kernel / relative).read_text(), 'SDK comparison header changed: ' + name
shutil.copy2(tests / 'cnc-xport-test.c', kernel / 'lib/kunit/cnc-xport-test.c')
shutil.copy2(tests / 'cnc-xport-lifetime-test.c', kernel / 'lib/kunit/cnc-xport-lifetime-test.c')
shutil.copy2(tests / 'cnc-xport-input-test.c', kernel / 'lib/kunit/cnc-xport-input-test.c')
shutil.copy2(tests / 'cnc-xport-dma-test.c', kernel / 'lib/kunit/cnc-xport-dma-test.c')
shutil.copy2(tests / 'cnc-xport-security-test.c', kernel / 'lib/kunit/cnc-xport-security-test.c')
shutil.copy2(tests / 'cnc-xport-filter-test.c', kernel / 'lib/kunit/cnc-xport-filter-test.c')
shutil.copy2(tests / 'Kconfig', kernel / 'lib/kunit/Kconfig.cnc-media')
for relative, rule in (
    ('lib/kunit/Kconfig', '\nsource "lib/kunit/Kconfig.cnc-media"\n'),
    ('lib/kunit/Makefile', '\nobj-$(CONFIG_CNC_MEDIA_KUNIT_TEST) += cnc-audio-test.o\n'),
    ('lib/kunit/Makefile', '\nobj-$(CONFIG_CNC_MEDIA_KUNIT_TEST) += cnc-video-test.o\n'),
    ('lib/kunit/Makefile', '\nobj-$(CONFIG_CNC_MEDIA_KUNIT_TEST) += cnc-xport-test.o\n'),
    ('lib/kunit/Makefile', '\nobj-$(CONFIG_CNC_MEDIA_KUNIT_TEST) += cnc-xport-lifetime-test.o\n'),
    ('lib/kunit/Makefile', '\nobj-$(CONFIG_CNC_MEDIA_KUNIT_TEST) += cnc-xport-input-test.o\n'),
    ('lib/kunit/Makefile', '\nobj-$(CONFIG_CNC_MEDIA_KUNIT_TEST) += cnc-xport-dma-test.o\n'),
    ('lib/kunit/Makefile', '\nobj-$(CONFIG_CNC_MEDIA_KUNIT_TEST) += cnc-xport-security-test.o\n'),
    ('lib/kunit/Makefile', '\nobj-$(CONFIG_CNC_MEDIA_KUNIT_TEST) += cnc-xport-filter-test.o\n')):
    path = kernel / relative
    text = path.read_text()
    if rule not in text:
        path.write_text(text + rule)
initramfs = output / 'initramfs.list'
entries = (tests / 'initramfs.list').read_text() + '\ndir /lib/firmware/cnc-xport-dma 0755 0 0\n'
for name in sorted(dma_oracle['fixture_sha256']):
    entries += 'file /lib/firmware/cnc-xport-dma/%s %s 0444 0 0\n' % (name, root / 'runtime/dma-reference/fixtures' / name)
entries += 'dir /lib/firmware/cnc-filter-payload 0755 0 0\n'
for name in sorted(filter_oracle['fixture_sha256']):
    entries += 'file /lib/firmware/cnc-filter-payload/%s %s 0444 0 0\n' % (name, root / 'runtime/filter-payload-reference/fixtures' / name)
initramfs.write_text(entries)
test_config = output / 'kunitconfig'
test_config.write_text((tests / 'kunitconfig').read_text().replace(
    '/work/modern/tests/media/initramfs.list', str(initramfs)))
command = ['python3', 'tools/testing/kunit/kunit.py', 'run', '--arch=um',
           '--kunitconfig=' + str(test_config), '--build_dir=' + str(output),
           '--jobs=' + os.environ.get('KERNEL_JOBS', '2'), '--timeout=60',
           '--json=' + str(output / 'results.json'), 'cnc1800l-media-*']
subprocess.run(command, cwd=kernel, check=True)
results = json.loads((output / 'results.json').read_text())
summary = results['misc']
assert summary['passed'] > 0 and summary['passed'] == summary['tests'], summary
assert not any(summary[name] for name in ('failed', 'crashed', 'skipped', 'errors')), summary
raw_output = (output / 'test.log').read_text()
for marker in ('WARNING:', 'BUG:', 'Oops:', 'Kernel panic'):
    assert marker not in raw_output, 'Kernel diagnostic in media tests: ' + marker
sources = [production, saved_production, kernel / 'drivers/char/misc.c',
           kernel / 'drivers/base/firmware_loader/main.c',
           kernel / 'drivers/celestial/audio/cnc1800_audio.h',
           kernel / 'drivers/celestial/audio/audio_reg_def.h',
           memory_header, vendor_config, video_production, saved_video, old_video,
           root / 'modern/versions.json',
           kernel / 'fs/char_dev.c', kernel / 'fs/file_table.c',
           kernel / 'arch/arm/mach-celestial/include/mach/cnc1800l_power_clk.h',
           kernel / 'drivers/celestial/video/cnc1800l_video.h',
           kernel / 'drivers/celestial/video/video_reg_def_cnc1800l.h',
           root / 'modern/vendor-original/drivers/celestial/video/cnc1800l_video.h',
           root / 'modern/vendor-original/drivers/celestial/video/video_reg_def_cnc1800l.h']
sources += [xport_production, saved_xport, mips_production, saved_mips, old_xport, old_mips,
            root / 'modern/overlay/drivers/celestial/xport/Kconfig',
            kernel / 'drivers/celestial/xport/Kconfig',
            root / 'modern/overlay/drivers/celestial/xport/xport_mips1800.h',
            board_header, driver_header, kernel / 'drivers/celestial/xport/xport_regs1800.h',
            kernel / 'drivers/celestial/xport/xport_mips1800.h',
            kernel / 'drivers/celestial/xport/xport_filter1800.h']
sources += [dma_production, saved_dma, old_dma,
            root / 'modern/overlay/drivers/celestial/xport/xport_drv1800.h',
            root / 'modern/overlay/drivers/celestial/xport/xport_dma1800.h',
            kernel / 'drivers/celestial/xport/xport_dma1800.h']
sources += dma_oracle_paths + filter_oracle_paths + [initramfs]
sources += [filter_production, saved_filter, old_filter,
            root / 'modern/overlay/drivers/celestial/xport/xport_filter1800.h']
sources += [root / 'modern/overlay' / security_relative, saved_security,
            root / 'modern/overlay/include/linux/cnc1800l-security.h',
            kernel / 'include/linux/cnc1800l-security.h']
sources += [p for p in (root / 'modern/overlay/drivers/celestial/security').glob('*') if p.is_file()]
sources += [p for p in (kernel / 'drivers/celestial/security').glob('cnc1800l-*')
            if p.is_file() and p.suffix in ('.c', '.h')]
old_misc = root / 'modern/vendor-original/drivers/char/misc.c'
manifest = json.loads((root / 'modern/vendor-source-manifest.json').read_text())
expected = next(e['sha256'] for e in manifest['files'] if e['path'] == 'drivers/char/misc.c')
assert hashlib.sha256(old_misc.read_bytes()).hexdigest() == expected
sources.append(old_misc)
sources += [p for p in sorted(tests.glob('*')) if p.is_file()]
sources += [root / 'runtime/vendor-rootfs/lib/firmware' / name for name in
            ('audio_fw_text.bin', 'audio_fw_data.bin', 'audio_fw_ext_data.bin',
             'video_fw_text.bin', 'video_fw_data.bin', 'video_fw_coda.bin',
             'xport_fw_text.bin', 'xport_fw_data.bin')]
report = {'kernel': version,
          'dma_sdk_arm_reference': dma_oracle,
          'filter_payload_sdk_arm_reference': filter_oracle,
          'filter_sdk_control_reference': {'vectors': 252, 'filters': 63, 'types': 4,
              'scope': 'manifest-checked SDK filter control bodies, with only out-of-line linkage normalized, executed under little-endian Linux UML using 32-bit command words and the same production mailbox protocol model; MCU commands, not physical filtering'},
          'scope': 'production audio/video/xport firmware, lifetime and mailbox routines under real Linux VFS/request_firmware/locks; actual SDK comparisons and synthetic MMIO/replies; xport platform setup/cleanup with modeled resource APIs; real write/poll waits/signals and input-control wrapper with payload/pinmux/MCU-result fixtures; complete production DMA payload, mailbox, firmware coordinator and loader code with real usercopy/request_firmware/locks and 19 ARM1176 SDK snapshots; actual open/release/raw-head/native/raw-format/control entry points with manual file contexts, producer handoff, input format generations/fault retry, 79 modeled output-status checks, firmware reload/configuration/retry, restored formats and pointer origins, and competing real kernel threads; filter control/full character callbacks with real VFS/usercopy/file references/locks, 252 SDK command comparisons, shared IRQ bookkeeping, direct production IRQ-handler calls with all 63 real Linux waitqueues and synthetic status bits, clear extents, first-section read/copy fault and competing control threads; complete bounded TS/section/PES ring parsing, staged real usercopy, partial-PES cursor retention, malformed-stream recovery, allocation/copy faults and competing reader/poll/clear threads; 21 ARM1176 original SDK payload snapshots with 17 compatibility vectors and 4 explicit bug corrections; producer publication and physical transport behavior remain unproven; complete security frontend/core and xport key ioctls with real misc/VFS, provider krefs/mutexes/removal/concurrency, SDK key-handler trace comparison and synthetic firmware/IRQ resources; MCU acknowledgements/restart and I/O are synthetic, with no transport/security firmware instruction execution, physical IRQ/DMA or crypto execution',
          'hardware_tested': False, 'main_application_started': False,
          'test_kernel_sha256': hashlib.sha256((output / 'linux').read_bytes()).hexdigest(),
          'test_config_sha256': hashlib.sha256((output / '.config').read_bytes()).hexdigest(),
          'raw_kernel_log_sha256': hashlib.sha256((output / 'test.log').read_bytes()).hexdigest(),
          'sources_sha256': {str(p.relative_to(root)): hashlib.sha256(p.read_bytes()).hexdigest() for p in sources},
          'kunit_results': results}
report_path.write_text(json.dumps(report, indent=2) + '\n')
print('PASS: real media file/firmware tests:', summary)

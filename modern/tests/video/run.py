#!/usr/bin/env python3
"""Video ioctl/poll/IRQ bodies with Linux VFS, faults, waits and IRQ context."""
from pathlib import Path
import hashlib
import json
import os
import re
import shutil
import subprocess

root = Path('/work')
version = json.loads((root / 'modern/versions.json').read_text())['kernel']
kernel = root / 'kernel' / ('linux-' + version)
tests = root / 'modern/tests/video'
output = root / 'runtime/video-control-kunit'
output.mkdir(parents=True, exist_ok=True)
report = root / 'runtime/reports/video-control-kunit.json'
report.unlink(missing_ok=True)
relative = 'drivers/celestial/video/cnc1800l_video.c'
production = root / 'modern/overlay' / relative
saved = kernel / relative
baseline = os.environ.get('VIDEO_CONTROL_BASELINE') == '1'
source = (root / 'runtime/video-control-before/video.c').read_text() if baseline else saved.read_text()
if not baseline:
    assert production.read_bytes() == saved.read_bytes()
vendor = root / 'modern/vendor-original' / relative
manifest = {p['path']: p['sha256'] for p in json.loads((root / 'modern/vendor-source-manifest.json').read_text())['files']}
headers = ['arch/arm/mach-celestial/include/mach/mem_define.h',
           'arch/arm/mach-celestial/include/mach/cnc1800l_power_clk.h',
           'drivers/celestial/video/cnc1800l_video.h',
           'drivers/celestial/video/video_reg_def_cnc1800l.h',
           'drivers/celestial/xport/xport_drv1800.h']
for name in [relative] + headers:
    original = root / 'modern/vendor-original' / name
    assert hashlib.sha256(original.read_bytes()).hexdigest() == manifest[name]
    if name == relative:
        continue
    assert (kernel / name).read_bytes() == (root / 'modern/overlay' / name).read_bytes()
    if 'xport' not in name:
        assert original.read_text() == (kernel / name).read_text()


def function(value, signature):
    a = value.index(signature)
    return value[a:value.index('\n}', a) + 3] + '\n'


def state(value):
    a = value.index('union video_flags {')
    b = value.index(';', value.index('static union video_flags vid_flags;', a)) + 1
    return value[a:b] + '\nstatic DEFINE_SPINLOCK(notify_lock);\nstatic DECLARE_WAIT_QUEUE_HEAD(notify_queue);\nstatic int fix_bug_av_sync;\n'


def bodies(value):
    result = state(value)
    if 'static bool video_ready;' in value:
        result += 'static DEFINE_MUTEX(video_lifecycle_lock);\nstatic bool video_ready;\n'
    if 'static DEFINE_MUTEX(video_notify_user_lock);' in value:
        result += 'static DEFINE_MUTEX(video_notify_user_lock);\n'
    for signature in ('static unsigned int cnc_video_pending_notify(', 'static int cnc_video_put_u32(',
                      'static int csm_video_ioctl_active(', 'static int csm_video_ioctl(', 'static unsigned int csm_video_poll('):
        if signature in value:
            result += function(value, signature)
    a = value.index('#define VID_INT_CMDACCEPT')
    b = value.index('irqreturn_t csm_vid_irq', a)
    return result + value[a:b] + function(value, 'irqreturn_t csm_vid_irq(')


(kernel / 'lib/kunit/cnc-video-control-body.h').write_text(
    '#define CNC_VIDEO_CONTROL_CHECKED ' + str(int('video_notify_user_lock' in source)) + '\n' + bodies(source))
sdk = bodies(vendor.read_text())
for name in ('video_flags', 'vid_flags', 'notify_lock', 'notify_queue', 'fix_bug_av_sync',
             'csm_video_ioctl', 'csm_video_poll', 'csm_vid_irq', 'host2videofw_if', 'vidint_base'):
    sdk = re.sub(r'\b' + name + r'\b', 'sdk_' + name, sdk)
(kernel / 'lib/kunit/cnc-video-control-sdk.h').write_text(sdk)
old = vendor.read_text()
a = old.index('typedef enum _I2C_ID_')
b = old.index('extern int pinmux_enable_i2c', a)
(kernel / 'lib/kunit/cnc-video-control-types.h').write_text(old[a:b])
compat = (kernel / 'drivers/celestial/cnc-compat.h').read_text()
(kernel / 'lib/kunit/cnc-video-control-compat.h').write_text(
    compat[compat.index('#define CNC_IOCTL_WRAPPER'):compat.index('typedef int (*cnc_proc_read_fn)')])
(kernel / 'lib/kunit/cnc-video-control-schedule.h').write_text(
    function((kernel / 'fs/select.c').read_text(), 'static int poll_schedule_timeout('))
configuration = root / 'modern/vendor-kernel.config'
memory = (kernel / headers[0]).read_text()
names = set(re.findall(r'CONFIG_\w+', memory))
defines = ''
for name, value in re.findall(r'^(CONFIG_\w+)=(.*)$', configuration.read_text(), re.M):
    if name in names and value != 'n':
        defines += '#define ' + name + ' ' + ('1' if value == 'y' else value) + '\n'
(kernel / 'lib/kunit/cnc-video-control-board.h').write_text(defines)


def layout(value):
    a = value.index('#define  AUD_TEST')
    b = value.index('\n', value.index('#define MIPS_EXTERNAL_SIZE', a))
    return value[a:b] + '\n'


layout_source = layout((kernel / headers[-1]).read_text())
assert layout_source == layout((root / 'modern/vendor-original' / headers[-1]).read_text())
(kernel / 'lib/kunit/cnc-video-control-layout.h').write_text(layout_source)
resource = re.sub(r'^#include[^\n]*\n', '', source, flags=re.M)
resource = re.sub(r'^(?:module_init|module_exit|MODULE_\w+|EXPORT_SYMBOL(?:_GPL)?)\([^\n]*\);\s*$', '', resource, flags=re.M)
resource = resource.replace('__init ', '').replace('__exit ', '')
(kernel / 'lib/kunit/cnc-video-resource-body.h').write_text(resource)
compat_c = (kernel / 'drivers/celestial/cnc-compat.c').read_text()
a = compat_c.index('/* Original pinmux/GPIO'); b = compat_c.index('static ssize_t cnc_proc_read(')
(kernel / 'lib/kunit/cnc-video-resource-proc.h').write_text(compat_c[compat_c.index('struct cnc_proc {'):a] + compat_c[b:])
compat = (kernel / 'drivers/celestial/cnc-compat.h').read_text()
(kernel / 'lib/kunit/cnc-video-resource-compat.h').write_text(compat[compat.index('typedef int (*cnc_proc_read_fn)'):compat.index('unsigned int cnc_irq_map')])
shutil.copy2(tests / 'resource-test.c', kernel / 'lib/kunit/cnc-video-resource-test.c')
df_relative = 'drivers/celestial/df/cnc1800l_df.c'
df_source = (kernel / df_relative).read_text()
assert df_source == (root / 'modern/overlay' / df_relative).read_text()
(kernel / 'lib/kunit/cnc-video-feeder-wrapper.h').write_text(function(df_source, 'static int cnc_tve_ioctl('))
state = '\n'.join(line for line in df_source.splitlines() if line.startswith('#define DF_MINOR_')) + '\n'
for array in ('tve_2_df', 'tve_2_clock'):
    match = re.search(r'static int ' + array + r'\[\] = \{(.*?)\};', df_source, re.S)
    assert match
    elements = [v.strip() for v in re.sub(r'/\*.*?\*/|//[^\n]*', '', match[1], flags=re.S).split(',') if v.strip()]
    state += 'static int ' + array + '[' + str(len(elements)) + '];\n'
(kernel / 'lib/kunit/cnc-video-feeder-state.h').write_text(state)

shutil.copy2(tests / 'test.c', kernel / 'lib/kunit/cnc-video-control-test.c')
shutil.copy2(tests / 'Kconfig', kernel / 'lib/kunit/Kconfig.cnc-video-control')
for name, rule in (
        ('lib/kunit/Kconfig', '\nsource "lib/kunit/Kconfig.cnc-video-control"\n'),
        ('lib/kunit/Makefile', '\nobj-$(CONFIG_CNC_VIDEO_CONTROL_KUNIT_TEST) += cnc-video-control-test.o\n'),
        ('lib/kunit/Makefile', '\nobj-$(CONFIG_CNC_VIDEO_CONTROL_KUNIT_TEST) += cnc-video-resource-test.o\n')):
    p = kernel / name
    if rule not in p.read_text():
        p.write_text(p.read_text() + rule)
subprocess.run(['python3', 'tools/testing/kunit/kunit.py', 'run', '--arch=um',
                '--kunitconfig=' + str(tests / 'kunitconfig'), '--build_dir=' + str(output),
                '--jobs=' + os.environ.get('KERNEL_JOBS', '2'), '--timeout=60',
                '--json=' + str(output / 'results.json'), 'cnc1800l-video-*'], cwd=kernel, check=True)
results = json.loads((output / 'results.json').read_text())
summary = results['misc']
assert not baseline and summary['passed'] == summary['tests'] and summary['passed'] >= 22
assert not any(summary[n] for n in ('failed', 'crashed', 'skipped', 'errors'))
log = (output / 'test.log').read_text()
assert all(marker not in log for marker in ('BUG:', 'WARNING:', 'Oops:', 'Kernel panic'))
config = (output / '.config').read_text()
assert all('CONFIG_' + n + '=y\n' in config for n in ('PROVE_LOCKING', 'DEBUG_ATOMIC_SLEEP'))
vectors = {}
for name, label in (('sdk_ioctl_vectors', 'Video original C ioctl vectors'),
                    ('sdk_irq_vectors', 'Video original C IRQ vectors'),
                    ('decode_finished_corrections', 'Video decode-finished corrections'),
                    ('user_fault_vectors', 'Video user fault vectors'),
                    ('cold_user_mappings', 'Video cold user mappings'),
                    ('registration_failure_stages', 'Video resource failure stages')):
    match = re.search(label + r': (\d+)', log)
    assert match, label
    vectors[name] = int(match.group(1))
paths = [production, saved, vendor, configuration, root / 'modern/versions.json',
         kernel / 'drivers/celestial/cnc-compat.h', root / 'modern/overlay/drivers/celestial/cnc-compat.h']
for name in headers:
    paths += [kernel / name, root / 'modern/overlay' / name, root / 'modern/vendor-original' / name]
paths += [root / 'modern/overlay' / df_relative, kernel / df_relative, root / 'modern/overlay/include/linux/cnc1800l-video.h', kernel / 'include/linux/cnc1800l-video.h', root / 'modern/overlay/arch/arm/mach-celestial/include/mach/cnc1800l_df.h', kernel / 'arch/arm/mach-celestial/include/mach/cnc1800l_df.h', kernel / 'drivers/celestial/cnc-compat.c', root / 'modern/overlay/drivers/celestial/cnc-compat.c']
paths += [p for p in tests.iterdir() if p.is_file()]
paths += [kernel / name for name in ('fs/select.c', 'fs/ioctl.c', 'fs/char_dev.c',
          'include/linux/uaccess.h', 'include/linux/poll.h', 'include/linux/wait.h',
          'kernel/sched/wait.c', 'kernel/sched/core.c', 'kernel/softirq.c',
          'kernel/resource.c', 'kernel/irq/manage.c', 'kernel/irq/irqdomain.c',
          'drivers/base/class.c', 'drivers/base/platform.c', 'fs/proc/inode.c', 'fs/proc/generic.c')]
record = {'kernel': version, 'hardware_tested': False, 'main_application_started': False,
          'kernel_lock_checks': {'PROVE_LOCKING': True, 'DEBUG_ATOMIC_SLEEP': True}, **vectors,
          'resource_scope': 'complete production video initialization, teardown, firmware and control bodies with real Linux resources in a private tree, platform/class/character/proc/VFS and IRQ request/free/dispatch on a fixture domain; thirteen failure/retry stages, partial publication, stopped files, actual concurrent usercopy/proc rundown and actual feeder admission wrapper pinning host/register lifetime; feeder mode-programming delegate, MMIO, firmware payload/replies and clock/reset/pinmux are fixtures; physical MCU/DMA shutdown and live mode/decoder behavior remain unverified',
          'scope': 'complete production video ioctl/poll/IRQ bodies with real Linux character VFS, usercopy/faulting mappings, poll wait registration/scheduling, locks and hard-IRQ accounting; original manifest-checked SDK C bodies and 32-bit headers; register storage, host-interface storage, clock/reset/pinmux callbacks, reload delegates and IRQ delivery are fixtures; invalid-channel tests include padded host backing to avoid crashing the old unbounded baseline; no native DT/device boot, firmware execution, physical decoder/HDMI or application-startup proof',
          'sources_sha256': {str(p.relative_to(root)): hashlib.sha256(p.read_bytes()).hexdigest() for p in sorted(set(paths))},
          'test_kernel_sha256': hashlib.sha256((output / 'linux').read_bytes()).hexdigest(),
          'test_config_sha256': hashlib.sha256((output / '.config').read_bytes()).hexdigest(),
          'raw_kernel_log_sha256': hashlib.sha256((output / 'test.log').read_bytes()).hexdigest(),
          'kunit_results': results}
report.write_text(json.dumps(record, indent=2) + '\n')
print('PASS: video controls:', summary, vectors)

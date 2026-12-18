#!/usr/bin/env python3
"""Run real Linux fbdev and VT interfaces; the display hardware is absent."""
from pathlib import Path
import hashlib
import json
import os
import runpy
import shutil
import subprocess

root = Path('/work')
version = json.loads((root / 'modern/versions.json').read_text())['kernel']
kernel = root / 'kernel' / ('linux-' + version)
if not kernel.exists():
    subprocess.run(['python3', str(root / 'modern/prepare.py')], check=True)
tests = root / 'modern/tests/display'
os.environ.setdefault('TMPDIR', '/tmp')
output = root / 'runtime/display-kunit'
output.mkdir(parents=True, exist_ok=True)
reports = root / 'runtime/reports'
reports.mkdir(parents=True, exist_ok=True)
report_path = reports / 'display-kunit.json'
report_path.unlink(missing_ok=True)
production = root / 'modern/overlay/drivers/video/celestial/cncfb.c'
saved_production = kernel / 'drivers/video/celestial/cncfb.c'
source = saved_production.read_text()
start = source.index('static struct fb_ops cncfb_ops = {')
table = source[start:source.index('\n};', start) + 4]
# vfs_ioctl is private in this kernel; compile its exact dispatcher body.
ioctl_path = kernel / 'fs/ioctl.c'
ioctl_source = ioctl_path.read_text()
start = ioctl_source.index('static int vfs_ioctl(')
dispatcher = ioctl_source[start:ioctl_source.index('\n}', start) + 3]
open_release = '#define DEBUG(...) ((void)0)\n'
for name in ('cncfb_open', 'cncfb_release'):
    start = source.rindex('static int ' + name + '(')
    open_release += source[start:source.index('\n}', start) + 3]
# The table is verbatim production code, using current fb.h's real defaults.
(kernel / 'lib/kunit/cnc-fb-ops-slice.h').write_text(dispatcher + open_release + table)
df_relative = 'drivers/celestial/df/cnc1800l_df.c'
baseline = os.environ.get('DISPLAY_CLOCK_BASELINE') == '1'
df_source = (root / 'runtime/display-clock-before/df.c').read_text() if baseline else (kernel / df_relative).read_text()
compat = (kernel / 'drivers/celestial/cnc-compat.h').read_text()
generated = compat[compat.index('#define CNC_IOCTL_WRAPPER'):compat.index('typedef int (*cnc_proc_read_fn)')]
generated += '\n'.join(line for line in df_source.splitlines() if line.startswith(('#define DF_MAJOR', '#define DF_MINOR_'))) + '\n'
start = df_source.index('static dfdev df_dev[')
generated += df_source[start:df_source.index('static int tve_2_df', start)]
start = df_source.index('struct df_mapping {')
generated += df_source[start:df_source.index('static int df_proc_write(', start)]
start = df_source.index('static struct class *cnc_df_class;')
end = df_source.index('irqreturn_t cnc_outif0_irq(', start)
state = df_source[start:end]
# The fops wrapper needs the actual dispatcher/open callbacks declared first.
state = state.replace('CNC_IOCTL_WRAPPER(cnc_df_ioctl);', '')
start_ops = state.index('static struct file_operations cnc_df_fops')
end_ops = state.index('\n};', start_ops) + 4
operations = state[start_ops:end_ops]
state = state[:start_ops] + state[end_ops:]
generated += state
for signature in ('static int cnc_df_ioctl(', 'static int df_proc_write_locked(',
                  'static int cnc_df_open(', 'static int cnc_df_release(',
                  'irqreturn_t cnc_outif0_irq('):
    start = df_source.index(signature)
    generated += df_source[start:df_source.index('\n}', start) + 3]
generated += 'CNC_IOCTL_WRAPPER(cnc_df_ioctl);\n' + operations
start = df_source.index('static const char * const cnc_df_names')
generated += df_source[start:df_source.index('postcore_initcall(cnc_df_init);', start)]
hw_relative = 'drivers/video/celestial/cnc1800l_fb_hw.c'
hw_source = (kernel / hw_relative).read_text()
for signature in ('int cncfb_hw_init(', 'int cncfb_hw_waitforvsync('):
    start = hw_source.index(signature)
    generated += hw_source[start:hw_source.index('\n}', start) + 3]
# Tests run after init sections have been freed; only annotations are omitted.
(kernel / 'lib/kunit/cnc-df-body.h').write_text(generated.replace('__init ', '').replace('__exit ', ''))
tve_module = runpy.run_path(str(tests / 'tve-reference.py'))
tve_oracle, tve_paths, tve_directory = tve_module['prepare'](root, kernel, tests)
tve_state, tve_body = tve_module['fragments'](df_source)
(kernel / 'lib/kunit/cnc-tve-state.h').write_text(tve_state)
(kernel / 'lib/kunit/cnc-tve-body.h').write_text(tve_body)
# The DSM232 mini profile compiles out first-mode analog DAC wakeup. Execute
# that exact small prefix separately for all four existing board selections;
# this does not claim to run a complete alternate-board mode transaction.
power_checked='cnc1800l_tve_enable' in df_source
prefix_header='#define CNC_TVE_POWER_CHECKED '+str(int(power_checked))+'\n'
if power_checked:
    a=df_source.index('if(__Is_first){',df_source.index('case CSTVE_IOC_SET_MODE:'))
    a=df_source.index('{',a)+1;b=df_source.index('__df_update_start();',a)
    dac_prefix=df_source[a:b];assert 'cnc1800l_dac_power' in dac_prefix

    for i,(mini,dual) in enumerate(((True,False),(False,False),(True,True),(False,True))):
        for symbol,enabled in (('CONFIG_CELESTIAL_TIGA_MINI',mini),('CONFIG_HD2SD_ENABLE',dual)):
            prefix_header+='#pragma push_macro("'+symbol+'")\n#undef '+symbol+'\n'
            if enabled:prefix_header+='#define '+symbol+' 1\n'
        prefix_header+='static int tve_first_dac_'+str(i)+'(void) { int ret __maybe_unused;\n'+dac_prefix+'\nreturn 0; }\n'
        for symbol in ('CONFIG_HD2SD_ENABLE','CONFIG_CELESTIAL_TIGA_MINI'):prefix_header+='#pragma pop_macro("'+symbol+'")\n'
    prefix_header+='static int (* const tve_first_dac[])(void)={'+','.join('tve_first_dac_'+str(i) for i in range(4))+'};\n'
(kernel/'lib/kunit/cnc-tve-first-dac.h').write_text(prefix_header)

# Compile the identical mode body once with a synthetic nonempty HD2SD buffer.
# The DSM232 configuration still rejects HD2SD; this exercises dormant cleanup.
(kernel / 'lib/kunit/cnc-tve-hd2sd-body.h').write_text(tve_body.replace('HD2SD_DATA_SIZE', 'TVE_TEST_HD2SD_SIZE'))
reference_headers = kernel / 'lib/kunit/tve-reference'
reference_headers.mkdir(exist_ok=True)
for path in tve_directory.glob('*.h'):
    shutil.copy2(path, reference_headers / path.name)
for name in ('tve-fixture.h', 'tve-scenarios.h'):
    shutil.copy2(tests / name, kernel / 'lib/kunit' / name)
shutil.copy2(tests / 'cnc-df-test.c', kernel / 'lib/kunit/cnc-df-test.c')
shutil.copy2(tests / 'cnc-display-test.c', kernel / 'lib/kunit/cnc-display-test.c')
shutil.copy2(tests / 'Kconfig', kernel / 'lib/kunit/Kconfig.cnc-display')
for relative, rule in (
    ('lib/kunit/Kconfig', '\nsource "lib/kunit/Kconfig.cnc-display"\n'),
    ('lib/kunit/Makefile', '\nobj-$(CONFIG_CNC_DISPLAY_KUNIT_TEST) += cnc-display-test.o\n'),
    ('lib/kunit/Makefile', '\nobj-$(CONFIG_CNC_DISPLAY_KUNIT_TEST) += cnc-df-test.o\n')):
    path = kernel / relative
    text = path.read_text()
    if rule not in text:
        path.write_text(text + rule)
initramfs = output / 'initramfs.list'
entries = (tests / 'initramfs.list').read_text() + '\ndir /lib 0755 0 0\ndir /lib/firmware 0755 0 0\ndir /lib/firmware/cnc-tve 0755 0 0\n'
for name in sorted(tve_oracle['fixture_sha256']):
    entries += 'file /lib/firmware/cnc-tve/%s %s 0444 0 0\n' % (name, tve_directory / 'fixtures' / name)
initramfs.write_text(entries)
test_config = output / 'kunitconfig'
test_config.write_text((tests / 'kunitconfig').read_text().replace('/work/modern/tests/display/initramfs.list', str(initramfs)))
command = ['python3', 'tools/testing/kunit/kunit.py' , 'run', '--arch=um',
           '--kunitconfig=' + str(test_config), '--build_dir=' + str(output),
           '--jobs=' + os.environ.get('KERNEL_JOBS', '2'), '--timeout=60',
           # UML's default tty console overlaps the real VT device numbers.
           '--kernel_args=console=ttyS0', '--kernel_args=ssl0=fd:0,fd:1',
           '--kernel_args=stderr=1',
           '--json=' + str(output / 'results.json'), 'cnc1800l-display-feeder.clock_*' if baseline else 'cnc1800l-display-*']
subprocess.run(command, cwd=kernel, check=True)
results = json.loads((output / 'results.json').read_text())
summary = results['misc']
assert not baseline and summary['passed'] >= 25 and summary['passed'] == summary['tests'], summary
assert not any(summary[name] for name in ('failed', 'crashed', 'skipped', 'errors')), summary
raw_output = (output / 'test.log').read_text()
for marker in ('WARNING:', 'BUG:', 'Oops:', 'Kernel panic'):
    assert marker not in raw_output, 'Kernel diagnostic in display tests: ' + marker
assert 'TVE clock failure/retry vectors: 32' in raw_output
assert 'TVE synthetic-buffer HD2SD enable vectors: 29' in raw_output
sources = [production, saved_production,
           root / 'modern/overlay/drivers/video/celestial/Kconfig',
           kernel / 'drivers/video/celestial/Kconfig',
           root / 'modern/kernel.config', kernel / 'include/linux/fb.h',
           kernel / 'drivers/video/fbdev/core/fb_io_fops.c',
           kernel / 'drivers/video/fbdev/core/fb_chrdev.c',
           ioctl_path,
           kernel / 'drivers/tty/vt/vt_ioctl.c',
           root / 'modern/vendor-kernel.config']
sources += [root / 'modern/overlay' / df_relative, kernel / df_relative,
            root / 'modern/overlay' / hw_relative, kernel / hw_relative,
            root / 'modern/overlay/arch/arm/mach-celestial/include/mach/cnc1800l_df.h',
            kernel / 'arch/arm/mach-celestial/include/mach/cnc1800l_df.h',
            kernel / 'arch/arm/mach-celestial/include/mach/df_reg_def_1800l.h',
            kernel / 'drivers/video/celestial/cncfb.h', kernel / 'drivers/celestial/cnc-compat.h',
            kernel / 'include/linux/cnc1800l-clock.h', root / 'modern/overlay/include/linux/cnc1800l-clock.h']
sources += tve_paths + [initramfs]
sources += [p for p in sorted(tests.glob('*')) if p.is_file()]
report = {'kernel': version, 'tve_sdk_arm_reference': tve_oracle, 'scope': 'real Linux fbdev registration/VFS/ioctl/read/write/mmap and VT ioctl paths under UML; synthetic framebuffer backing, framebuffer hardware callbacks unsupported; actual display-feeder memory/lifetime/IRQ/open/release/dispatcher bodies and framebuffer vblank-arm/bind routines with real VFS/usercopy/locks/waiters and modeled resources; complete production TVE ioctl and position bodies compared with 632 original ARM1176 SDK snapshots, including 62 explicit pinmux-before-first-update trace corrections; rejected pinmux results reach actual VFS ioctls without display-clock/DF/TVE/video publication or cached-mode changes; pinmux callbacks, clocks/registers/video replies remain fixtures, no transmitter or firmware instruction execution',
          'hardware_tested': False, 'main_application_started': False,
          'tve_output_control_failure_vectors':16,'analog_first_mode_prefix_variants':4,
          'tve_output_scope':'complete production TVE ENABLE/DISABLE bodies through real chrdev/VFS propagate explicit monitor-helper errors and preserve cached modes and unrelated video/DF state. The exact first-mode DAC prefix is separately compiled for four board selections; no complete alternate-board mode/analog hardware claim. Actual DAC/TMDS/reset regmap transactions and caller cases are covered in the clock suite',
          'display_clock_failure_retry_vectors':32, 'synthetic_hd2sd_enable_vectors':29,
          'display_clock_scope':'pure preflight and per-stage display/HDMI failures through real Linux VFS; requested mode stays unpublished and GET_MODE returns EIO after partial clock errors until retry; same production body also compiled with a synthetic nonempty HD2SD region to check secondary publication, while actual DSM232 HD2SD remains unavailable; clock results, register storage and firmware replies are fixtures, no physical rollback/recovery proof',
          'test_kernel_sha256': hashlib.sha256((output / 'linux').read_bytes()).hexdigest(),
          'test_config_sha256': hashlib.sha256((output / '.config').read_bytes()).hexdigest(),
          'raw_kernel_log_sha256': hashlib.sha256((output / 'test.log').read_bytes()).hexdigest(),
          'sources_sha256': {str(p.relative_to(root)): hashlib.sha256(p.read_bytes()).hexdigest() for p in sources},
          'kunit_results': results}
report_path.write_text(json.dumps(report, indent=2) + '\n')
print('PASS: real fbdev/VT interface tests:', summary)

"""Manifest-checked TVE ioctl and position bodies executed as ARM1176 code."""
import hashlib
import re
import shutil
import subprocess


def fragments(source):
    state = '#define CNC_TVE_CLOCK_CHECKED '+str(int('tve_clock_failed[2]' in source))+'\n#define USE_VIDEO_LAYER2 0\n' + source[source.index('#ifdef CONFIG_CELESTIAL_TIGA_MINI'):source.index('extern int outputmode;')]
    state += source[source.index('static int tve_2_df'):source.index('DEFINE_SPINLOCK(cnc_df_lock);')]
    start = source.index('DF_OUTPUT_CONFIG_t df_output_config =')
    state += source[start:source.index('\n};', start) + 4]
    start = source.index('static int dfreg_comp[')
    state += source[start:source.index('\n};', start) + 4]
    state += '#define BOOT_HAS_OUTPUT 0\n'
    state += '\n'.join(line for line in source.splitlines() if line.startswith('#define DF_MINOR_')) + '\n'
    body = ''
    for signature in ('void __df_calc_video_position(', 'static int cnc_df_put_u32(', 'static TVOUT_MODE cnc_tve_sd_mode(', 'static int cnc_tve_ioctl_active(', 'static int cnc_tve_ioctl('):
        if signature not in source:
            continue
        start = source.index(signature)
        body += source[start:source.index('\n}', start) + 3]
    return state, '#define HAND_SHAKE_WITH_VIDEO_FIRMWARE DF_STATUS_SWITCH_REG\n' + body


def prepare(root, kernel, tests):
    output = root / 'runtime/tve-reference'
    output.mkdir(parents=True, exist_ok=True)
    fixtures = output / 'fixtures'
    if fixtures.exists():
        shutil.rmtree(fixtures)
    fixtures.mkdir()
    manifest = {e['path']: e['sha256'] for e in __import__('json').loads((root / 'modern/vendor-source-manifest.json').read_text())['files']}
    relatives = ['drivers/celestial/df/cnc1800l_df.c',
                 'arch/arm/mach-celestial/include/mach/cnc1800l_df.h',
                 'arch/arm/mach-celestial/include/mach/cnc1800l_power_clk.h',
                 'arch/arm/mach-celestial/include/mach/mux.h',
                 'arch/arm/mach-celestial/include/mach/df_reg_def_1800l.h',
                 'arch/arm/mach-celestial/include/mach/mem_define.h',
                 'drivers/celestial/video/cnc1800l_video.h',
                 'drivers/celestial/video/video_reg_def_cnc1800l.h',
                 'drivers/celestial/df/df_output_format.h']
    paths = []
    includes = '#include "board-config.h"\n'
    for relative in relatives:
        original = root / 'modern/vendor-original' / relative
        assert hashlib.sha256(original.read_bytes()).hexdigest() == manifest[relative], relative
        paths.append(original)
        if relative.endswith('.h'):
            current = kernel / relative
            text = current.read_text()
            if relative.endswith('/cnc1800l_df.h'):
                text = text.replace('bool cnc_df_is_ready(void);\n\n', '')
            if relative.endswith('/mux.h'):
                # Only these new prototypes may differ. The SDK oracle still
                # compiles its original header, and every enum/type/constant
                # and all remaining text must match the pinned original.
                for declaration in ('int pinmux_enable_gpio(GPIO_ID GPIO);',
                                    'int pinmux_enable_ttlout(void);',
                                    'int cnc_gpio_register_module_set(const char *module, unsigned int status);',
                                    'int cnc18xx_pinmux_init_setting(void);'):
                    assert text.count(declaration + '\n') == 1, relative
                    text = text.replace(declaration + '\n', '')
            assert text == original.read_text(), 'TVE reference header drift: ' + relative
            paths.append(current)
            overlay = root / 'modern/overlay' / relative
            if overlay.exists():
                assert overlay.read_bytes() == current.read_bytes(), relative
                paths.append(overlay)
        if relative.endswith('.c') or relative.endswith('df_output_format.h'):
            continue
        source = re.sub(r'^#include.*$', '', original.read_text(), flags=re.M)
        (output / original.name).write_text(source)
        includes += '#include "%s"\n' % original.name
    (output / 'tve-headers.h').write_text(includes)
    config = (root / 'modern/vendor-kernel.config').read_text()
    memory = (output / 'mem_define.h').read_text()
    names = set(re.findall(r'CONFIG_\w+', memory)) | {'CONFIG_CELESTIAL_TIGA_MINI', 'CONFIG_HD2SD_ENABLE'}
    board = ''
    for name, value in re.findall(r'^(CONFIG_\w+)=(.*)$', config, re.M):
        if name in names and value != 'n':
            board += '#define %s %s\n' % (name, '1' if value == 'y' else value)
    (output / 'board-config.h').write_text(board)
    sdk = (root / 'modern/vendor-original/drivers/celestial/df/cnc1800l_df.c').read_text()
    # Retain the complete original SD-selection switch independently of the
    # refactored production helper. Its local SDK device cache is the oracle.
    start = sdk.index('switch (df_dev[minor_id].tve_format)')
    end = sdk.index('clock_dispset_clockmode0(1,', start)
    sd_switch = sdk[start:end]
    (kernel / 'lib/kunit/cnc-tve-sd-reference.h').write_text(
        'static TVOUT_MODE sdk_hd2sd_mode(TVOUT_MODE mode) {\n'
        'dfdev df_dev[9] = {}; int minor_id = 6; df_dev[6].tve_format = mode;\n'
        + sd_switch + '\nreturn df_dev[7].tve_format;\n}\n')
    state, body = fragments(sdk)
    (output / 'tve-state.h').write_text(state)
    (output / 'tve-sdk-body.h').write_text(body)
    for name in ('tve-fixture.h', 'tve-scenarios.h'):
        shutil.copy2(tests / name, output / name)
    # The timing table independently confirms the two corrected axis pairs.
    timing = (root / 'modern/vendor-original/drivers/celestial/df/df_output_format.h').read_text()
    for width, height, mode in ((800, 480, 'DISP_RGB_800x480'), (1440, 900, 'DISP_RGB_DMT_1440x900_60')):
        assert re.search(r'\{\s*0,\s*%d,\s*%d,.*?\b%s\b' % (width, height, mode), timing)
    executable = output / 'sdk-tve-arm'
    subprocess.run(['arm-linux-gnueabi-gcc', '-static', '-O2', '-std=gnu11', '-mcpu=arm1176jzf-s',
                    '-fno-strict-overflow', '-fno-aggressive-loop-optimizations', '-I' + str(output), str(tests / 'tve-sdk-reference.c'), '-o', str(executable)], check=True)
    subprocess.run(['qemu-arm-static', '-cpu', 'arm1176', str(executable), str(fixtures)], check=True, timeout=30)
    files = sorted(fixtures.glob('*.bin'))
    assert len(files) == 632
    return {'scope': 'original TVE ioctl, position and table bodies compiled with manifest-checked 32-bit headers and run as ARM1176 code; synthetic register/clock/video replies, usercopy and tick environment; original out-of-subobject stores observed inside the allocated complete host interface with aggressive loop optimization disabled; no firmware, physical timings or pixels',
            'scenarios': 632, 'mode_vectors': 116, 'picture_vectors': 512, 'legacy_timeout_vectors': 4,
            'corrected_geometry_vectors': 8, 'corrected_bounds_vectors': 60,
            'corrected_pinmux_order_vectors': 62, 'compatible_vectors': 539, 'corrected_vectors': 93,
            'elf_sha256': hashlib.sha256(executable.read_bytes()).hexdigest(),
            'qemu': subprocess.check_output(['qemu-arm-static', '--version'], text=True).splitlines()[0],
            'fixture_sha256': {p.name: hashlib.sha256(p.read_bytes()).hexdigest() for p in files}}, paths + files + [executable], output

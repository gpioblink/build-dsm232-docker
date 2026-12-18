"""Manifest-checked vendor ARM C oracle; no ported implementation input."""
import hashlib
import re
import shutil
import struct
import subprocess


def prepare(root, tests, kernel):
    output = root / 'runtime/blit-reference'
    output.mkdir(parents=True, exist_ok=True)
    manifest = {p['path']: p['sha256'] for p in
                __import__('json').loads((root / 'modern/vendor-source-manifest.json').read_text())['files']}
    paths = []
    for name in ('cnc18xx_blit.c', 'blit_hw.c', 'blit_ioctl.c', 'blit_hw.h',
                 'blit_ioctl.h', 'cnc18xx_gfxobj.h', 'blit_cmd_reg_def.h'):
        relative = 'drivers/celestial/graphics/' + name
        original = root / 'modern/vendor-original' / relative
        assert hashlib.sha256(original.read_bytes()).hexdigest() == manifest[relative]
        paths.append(original)
        value = original.read_text()
        value = re.sub(r'^#include <[^\n]*\n', '', value, flags=re.M)
        if name == 'cnc18xx_blit.c':
            defines = value[value.index('#define BLIT_MAGIC'):value.index('#define BLIT_MAXNR')]
            start = value.index('static int blit_ioctl (struct inode *inode, struct file *file, unsigned int cmd, unsigned long arg)\n{')
            end = value.index('case BLIT_GET_FB0_ADDR:', start)
            value = defines + value[start:end] + 'default: goto ERR_INVAL; }\nspin_unlock(&blit_lock); return err;\nERR_INVAL: spin_unlock(&blit_lock); return -EINVAL;\n}\n'
            value = value.replace('static int blit_ioctl (', 'static int reference_ioctl (')
            value = value.replace('struct inode *inode, struct file *file,', 'void *inode, void *file,')
            name = 'frontend.h'
        (output / name).write_text(value)
    # The SDK pointer field really is 32 bits here; the Linux port uses u32.
    shutil.copy2(tests / 'scenarios.h', output / 'scenarios.h')
    executable = output / 'sdk-blit-arm'
    subprocess.run(['arm-linux-gnueabi-gcc', '-static', '-O2', '-mcpu=arm1176jzf-s',
                    '-fno-strict-overflow', '-DBLIT_REFERENCE_WORDS=512',
                    '-I' + str(output), str(tests / 'reference.c'), '-o', str(executable)], check=True)
    fixture = output / 'sdk.bin'
    subprocess.run(['qemu-arm-static', '-cpu', 'arm1176', str(executable), str(fixture)], check=True, timeout=30)
    layout = struct.unpack_from('<7I', fixture.read_bytes())
    assert len(fixture.read_bytes()) == 28 + 384 * (8 + 512 * 4 + layout[5])
    (kernel / 'lib/kunit/cnc-blit-reference.h').write_text(
        'asm(".pushsection .rodata\\n.global blit_reference\\nblit_reference:\\n.incbin \\\"' + str(fixture) + '\\\"\\n.popsection\\n");\n'
        'extern const unsigned char blit_reference[];\n')
    return {'cases': 384, 'layout': layout,
            'scope': 'original manifest-checked frontend drawing dispatch, complete parameter conversion and command engine compiled for ARM1176 with original 32-bit headers; healthy register replies are fixtures',
            'elf_sha256': hashlib.sha256(executable.read_bytes()).hexdigest(),
            'fixture_sha256': hashlib.sha256(fixture.read_bytes()).hexdigest()}, paths + [executable, fixture]

"""Run manifest-checked SDK DMA code as actual 32-bit ARM1176 machine code."""
from pathlib import Path
import hashlib
import shutil
import subprocess


def prepare(root, kernel, tests, vendor_hashes, board_config):
    output = root / 'runtime/dma-reference'
    output.mkdir(parents=True, exist_ok=True)
    fixtures = output / 'fixtures'
    if fixtures.exists():
        shutil.rmtree(fixtures)
    fixtures.mkdir()
    paths = []
    for name in ('xport_drv1800.h', 'xport_dma1800.h', 'xport_regs1800.h',
                 'xport_filter1800.h', 'xport_dma1800.c'):
        relative = 'drivers/celestial/xport/' + name
        path = root / 'modern/vendor-original' / relative
        assert hashlib.sha256(path.read_bytes()).hexdigest() == vendor_hashes[relative], relative
        paths.append(path)
        source = path.read_text()
        if name.endswith('.c'):
            # Includes are kernel-only; the entire following SDK body is verbatim.
            source = source[source.index('#define  ML_ALIGN'):]
            (output / 'sdk-dma-body.h').write_text(source)
        else:
            source = source.replace('#include <mach/hardware.h>', '')
            if name == 'xport_drv1800.h':
                line = next(line for line in (kernel / 'arch/arm/mach-celestial/include/mach/cnc1800l.h').read_text().splitlines()
                            if line.startswith('#define PA_XPORT_REG_BASE'))
                source = line + '\n' + source
            (output / name).write_text(source)
    shutil.copy2(kernel / 'arch/arm/mach-celestial/include/mach/mem_define.h', output / 'mem_define.h')
    shutil.copy2(tests / 'dma-scenarios.h', output / 'dma-scenarios.h')
    (output / 'board-config.h').write_text(board_config)
    executable = output / 'sdk-dma-arm'
    subprocess.run(['arm-linux-gnueabi-gcc', '-static', '-O2', '-mcpu=arm1176jzf-s',
                    '-fno-strict-overflow', '-I' + str(output), str(tests / 'dma-sdk-reference.c'),
                    '-o', str(executable)], check=True)
    subprocess.run(['qemu-arm-static', '-cpu', 'arm1176', str(executable), str(fixtures)], check=True, timeout=30)
    binaries = sorted(fixtures.glob('*.bin'))
    assert len(binaries) == 19, 'Missing ARM SDK DMA vectors'
    return {'scope': 'actual SDK C compiled for ARM1176 with 32-bit original headers; synthetic register/usercopy/semaphore environment, no physical DMA',
            'qemu': subprocess.check_output(['qemu-arm-static', '--version'], text=True).splitlines()[0],
            'elf_sha256': hashlib.sha256(executable.read_bytes()).hexdigest(),
            'scenarios': len(binaries),
            'fixture_sha256': {p.name: hashlib.sha256(p.read_bytes()).hexdigest() for p in binaries}}, paths + binaries + [executable]

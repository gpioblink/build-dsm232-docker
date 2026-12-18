"""Execute manifest-checked filter payload C with original headers on ARM1176."""
import hashlib
import shutil
import subprocess


def prepare(root, kernel, tests, vendor_hashes, board_config):
    output = root / 'runtime/filter-payload-reference'
    output.mkdir(parents=True, exist_ok=True)
    fixtures = output / 'fixtures'
    if fixtures.exists():
        shutil.rmtree(fixtures)
    fixtures.mkdir()
    paths = []
    for name in ('xport_drv1800.h', 'xport_regs1800.h', 'xport_filter1800.h', 'xport_filter1800.c'):
        relative = 'drivers/celestial/xport/' + name
        path = root / 'modern/vendor-original' / relative
        assert hashlib.sha256(path.read_bytes()).hexdigest() == vendor_hashes[relative], relative
        paths.append(path)
        source = path.read_text()
        if name.endswith('.c'):
            # Kernel includes and unrelated control functions are omitted.
            # All getters and payload function bodies are otherwise verbatim.
            prefix = source[source.index('/*mips cmd */'):source.index('typedef enum')]
            getters = source[source.index('inline unsigned int get_filter_buf_base_addr('):source.index('int xport_filter_reset(')]
            payload = source[source.index('/* seciton filter */'):]
            (output / 'sdk-filter-payload.h').write_text(prefix + getters + payload)
        else:
            source = source.replace('#include <mach/hardware.h>', '')
            if name == 'xport_drv1800.h':
                line = next(line for line in (kernel / 'arch/arm/mach-celestial/include/mach/cnc1800l.h').read_text().splitlines()
                            if line.startswith('#define PA_XPORT_REG_BASE'))
                source = line + '\n' + source
            (output / name).write_text(source)
    shutil.copy2(kernel / 'arch/arm/mach-celestial/include/mach/mem_define.h', output / 'mem_define.h')
    shutil.copy2(tests / 'filter-payload-scenarios.h', output / 'filter-payload-scenarios.h')
    (output / 'board-config.h').write_text(board_config)
    executable = output / 'sdk-filter-arm'
    subprocess.run(['arm-linux-gnueabi-gcc', '-static', '-O2', '-std=gnu11', '-fgnu89-inline',
                    '-mcpu=arm1176jzf-s', '-fno-strict-overflow', '-I' + str(output),
                    str(tests / 'filter-payload-sdk-reference.c'), '-o', str(executable)], check=True)
    subprocess.run(['qemu-arm-static', '-cpu', 'arm1176', str(executable), str(fixtures)], check=True, timeout=30)
    binaries = sorted(fixtures.glob('*.bin'))
    assert len(binaries) == 21, 'Missing ARM SDK filter payload vectors'
    return {'scope': 'original SDK getters and TS/section/PES payload bodies, original 32-bit headers, ARM1176 execution; synthetic registers, memory and usercopy; 17 compatibility vectors and 4 intentional bug corrections',
            'qemu': subprocess.check_output(['qemu-arm-static', '--version'], text=True).splitlines()[0],
            'elf_sha256': hashlib.sha256(executable.read_bytes()).hexdigest(),
            'scenarios': len(binaries), 'compatible': 17, 'corrected': 4,
            'fixture_sha256': {p.name: hashlib.sha256(p.read_bytes()).hexdigest() for p in binaries}}, paths + binaries + [executable]

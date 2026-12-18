#!/usr/bin/env python3
"""Compare the actual media/DMA layout against the vendor build configuration."""
from pathlib import Path
import json
import re
import struct
import subprocess
import tempfile
import os

root = Path('/work')
output = Path(os.environ.get('BUILD_OUTPUT', '/work/build-modern'))
names = ('FB0_REGION', 'FB0_SIZE', 'FB1_REGION', 'FB1_SIZE',
         'FB2_REGION', 'FB2_SIZE', 'FB3_REGION', 'FB3_SIZE',
         'BLOB_REGION', 'ETHERNET_REGION', 'CRYPTO_MEM_REGION',
         'HD2SD_DATA_REGION', 'VIDEO_DPB_REGION', 'VIDEO_CPB_REGION',
         'VIDEO_CPB_DIR_REGION', 'VIDEO_USER_DATA_REGION',
         'AUDIO_CAB_REGION', 'AUDIO_PTS_REGION', 'AUDIO_MIX_REGION',
         'AUDIO_STUFF_REGION', 'XPORT_REGION', 'XPORT_SIZE')
versions = json.loads((root / 'modern/versions.json').read_text())
kernel = root / 'kernel' / ('linux-' + versions['kernel'])

def definitions(config):
    lines = []
    for key, value in re.findall(r'^(CONFIG_\w+)=(.*)$', config, flags=re.M):
        if value == 'y':
            lines.append('#define %s 1' % key)
        elif value != 'm':
            lines.append('#define %s %s' % (key, value))
    return '\n'.join(lines) + '\n'

def compile_values(header, config, directory):
    (directory / 'config.h').write_text(definitions(config))
    source = '#include "%s"\n' % header
    source += 'const unsigned int layout[] __attribute__((section(".carveouts"))) = {'
    source += ','.join(names) + '};\n'
    (directory / 'layout.c').write_text(source)
    subprocess.run(['arm-linux-gnueabi-gcc', '-c', '-include', str(directory / 'config.h'),
                    str(directory / 'layout.c'), '-o', str(directory / 'layout.o')], check=True)
    subprocess.run(['arm-linux-gnueabi-objcopy', '-O', 'binary', '-j', '.carveouts',
                    str(directory / 'layout.o'), str(directory / 'layout.bin')], check=True)
    data = (directory / 'layout.bin').read_bytes()
    assert len(data) == len(names) * 4
    return dict(zip(names, struct.unpack('<' + 'I' * len(names), data)))

with tempfile.TemporaryDirectory() as temporary:
    directory = Path(temporary)
    old = compile_values(root / 'modern/vendor-original/arch/arm/mach-celestial/include/mach/mem_define.h',
                         (root / 'modern/vendor-kernel.config').read_text(), directory)
    new = compile_values(kernel / 'arch/arm/mach-celestial/include/mach/mem_define.h',
                         (output / 'linux/.config').read_text(), directory)
assert old == new, 'Media/DMA carveouts differ from vendor image: %r' % {
    name: (hex(old[name]), hex(new[name])) for name in names if old[name] != new[name]}
assert new['XPORT_REGION'] >= 112 * 1024 * 1024, 'Media overlaps DT system RAM'
(output / 'vendor-carveouts.json').write_text(json.dumps(
    {'vendor_match': True, 'addresses': {k: hex(v) for k, v in new.items()}}, indent=2) + '\n')
print('PASS: all %d media/DMA carveouts match the vendor kernel configuration' % len(names))

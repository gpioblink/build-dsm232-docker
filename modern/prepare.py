#!/usr/bin/env python3
"""Fetch pinned sources and apply the initial port without overwriting edits."""
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import runpy

root = Path('/work')
versions = json.loads((root / 'modern/versions.json').read_text())
cache = root / 'kernel/downloads'
cache.mkdir(parents=True, exist_ok=True)

def fetch(name, url, digest):
    archive = cache / name
    if not archive.exists():
        temporary = archive.with_suffix(archive.suffix + '.part')
        subprocess.run(['curl', '-fL', '--retry', '3', url, '-o', str(temporary)], check=True)
        temporary.rename(archive)
    assert hashlib.sha256(archive.read_bytes()).hexdigest() == digest, 'Checksum: ' + name
    return archive

kv = versions['kernel']
archive = fetch('linux-' + kv + '.tar.xz',
                'https://cdn.kernel.org/pub/linux/kernel/v%s.x/linux-%s.tar.xz' % (kv.split('.')[0], kv),
                versions['kernel_sha256'])
tree = root / 'kernel' / ('linux-' + kv)
if not tree.exists():
    subprocess.run(['tar', '-xf', str(archive), '-C', str(root / 'kernel')], check=True)
    shutil.copytree(root / 'modern/overlay', tree, dirs_exist_ok=True)
    path = tree / 'arch/arm/Kconfig'
    path.write_text(path.read_text() + '\nsource "arch/arm/mach-celestial/Kconfig"\n')
    path = tree / 'arch/arm/Makefile'
    text = path.read_text()
    anchor = 'machine-$(CONFIG_ARCH_ACTIONS)'
    assert text.count(anchor) == 1
    path.write_text(text.replace(anchor, 'machine-$(CONFIG_ARCH_CELESTIAL) += celestial\n' + anchor))
    path = tree / 'drivers/clocksource/Makefile'
    path.write_text(path.read_text() + '\nobj-$(CONFIG_ARCH_CELESTIAL) += timer-cnc1800l.o\n')
    path = tree / 'arch/arm/boot/dts/Makefile'
    path.write_text(path.read_text() + '\nsubdir-y += celestial\n')
    for subdir, rule in (
        ('drivers/mtd/nand/raw', 'obj-$(CONFIG_MTD_NAND_CNC1800L) += cnc1800l.o'),
        ('drivers/gpio', 'obj-$(CONFIG_GPIO_CNC1800L) += gpio-cnc1800l.o'),
        ('drivers/mmc/host', 'obj-$(CONFIG_MMC_DW_CNC1800L) += dw_mmc-cnc1800l.o'),
        ('drivers/usb/host', 'obj-$(CONFIG_USB_CNC1800L) += cnc1800l-usb.o'),
        ('drivers/i2c/busses', 'obj-$(CONFIG_I2C_CNC1800L) += i2c-cnc1800l.o')):
        path = tree / subdir / 'Makefile'
        path.write_text(path.read_text() + '\n' + rule + '\n')
    for name, line in (
        ('drivers/Makefile', 'obj-$(CONFIG_CELESTIAL_LEGACY_MEDIA) += celestial/'),
        ('drivers/video/fbdev/Makefile', 'obj-$(CONFIG_FB_CELESTIAL) += ../celestial/'),
        ('drivers/net/ethernet/Makefile', 'obj-$(CONFIG_CELESTIAL_CN100) += celestial/')):
        path = tree / name
        path.write_text(path.read_text() + '\n' + line + '\n')
    (tree / '.dsm232-modern-port').write_text('experimental-v1\n')
assert (tree / '.dsm232-modern-port').read_text().strip() == 'experimental-v1', 'Unknown source tree; move it aside first'
# Update a prepared tree that still contains the previous unedited board DTS.
board_dts = Path('arch/arm/boot/dts/celestial/cnc1800l-dsm232.dts')
tracked_dts = (root / 'modern/overlay' / board_dts).read_bytes()
previous_dts = tracked_dts.replace(
    b'\t\t\twifi@1 {\n\t\t\t\treg = <1>;\n\t\t\t\tdlink,preserve-otp-board-data;\n\t\t\t};',
    b'\t\t\twifi@1 { reg = <1>; };',
)
if tracked_dts != previous_dts and (tree / board_dts).read_bytes() == previous_dts:
    (tree / board_dts).write_bytes(tracked_dts)
runpy.run_path(str(root / 'modern/patches/ath6kl-upload.py'))['prepare'](tree, kv)
runpy.run_path(str(root / 'modern/patches/ath6kl-scan.py'))['prepare'](tree, kv)
runpy.run_path(str(root / 'modern/patches/ath6kl-ap.py'))['prepare'](tree, kv)
runpy.run_path(str(root / 'modern/patches/dw-spi-mem.py'))['prepare'](tree, kv)

bv = versions['busybox']
archive = fetch('busybox-' + bv + '.tar.bz2',
                'https://busybox.net/downloads/busybox-%s.tar.bz2' % bv,
                versions['busybox_sha256'])
tree = root / 'kernel' / ('busybox-' + bv)
if not tree.exists():
    subprocess.run(['tar', '-xf', str(archive), '-C', str(root / 'kernel')], check=True)

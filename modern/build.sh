#!/bin/bash
set -euo pipefail
cd /work
export ARCH=arm CROSS_COMPILE=arm-linux-gnueabi-
output=${BUILD_OUTPUT:-/work/build-modern}
export BUILD_OUTPUT="$output"
profile=${ROOTFS_PROFILE:-rescue}
start_mode=${DSM232_START_MODE:-rescue}
case "$profile/$start_mode" in
    rescue/rescue|vendor/rescue|vendor/gui|vendor/vendor|media/media) ;;
    *) echo "Unsupported rootfs profile and startup mode: $profile/$start_mode" >&2; exit 1 ;;
esac
rm -f "$output/verification.json"
python3 modern/prepare.py
version=$(python3 -c 'import json; print(json.load(open("modern/versions.json"))["kernel"])')
busybox_version=$(python3 -c 'import json; print(json.load(open("modern/versions.json"))["busybox"])')
source_tree="/work/kernel/linux-$version"
mkdir -p "$output/busybox" "$output/rootfs" "$output/linux"
if [ -f "$output/rootfs-profile" ]; then
    test "$(cat "$output/rootfs-profile")" = "$profile" || {
        echo 'Use a separate BUILD_OUTPUT when changing rootfs profile.' >&2; exit 1;
    }
elif [ "$profile" = vendor ]; then
    cp -a runtime/vendor-rootfs/. "$output/rootfs/"
fi
printf '%s\n' "$profile" > "$output/rootfs-profile"

bb_source="/work/kernel/busybox-$busybox_version"
if [ ! -f "$output/busybox/.config" ]; then
    make -C "$bb_source" O="$output/busybox" defconfig
fi
python3 - "$output/busybox/.config" <<'PY'
import sys
from pathlib import Path
p = Path(sys.argv[1]); s = p.read_text()
s = s.replace('# CONFIG_STATIC is not set', 'CONFIG_STATIC=y')
s = s.replace('CONFIG_TC=y', '# CONFIG_TC is not set')
s = s.replace('CONFIG_SHA1_HWACCEL=y', '# CONFIG_SHA1_HWACCEL is not set')
s = s.replace('CONFIG_SHA256_HWACCEL=y', '# CONFIG_SHA256_HWACCEL is not set')
for daemon in ('TELNETD', 'INETD'):
    s = s.replace(f'CONFIG_{daemon}=y\n', f'# CONFIG_{daemon} is not set\n')
if s != p.read_text():
    p.write_text(s)
PY
make -C "$bb_source" O="$output/busybox" oldconfig < /dev/null
make -C "$bb_source" O="$output/busybox" -j"${KERNEL_JOBS:-2}"
bb_prefix="$output/rootfs"
if [ "$profile" = vendor ]; then bb_prefix="$output/busybox-rootfs"; fi
make -C "$bb_source" O="$output/busybox" CONFIG_PREFIX="$bb_prefix" install
mkdir -p "$output/rootfs/rescue" "$output/rootfs/usr/sbin"
cp "$output/busybox/busybox" "$output/rootfs/rescue/busybox"
cp modern/runtime/start-diagnostics.sh "$output/rootfs/usr/sbin/start-diagnostics"
chmod +x "$output/rootfs/usr/sbin/start-diagnostics"
if [ "$profile" != media ]; then
    install -m 0755 modern/runtime/run-gcluster.sh "$output/rootfs/usr/sbin/run-gcluster"
fi
# The RAM image supports local diagnostics through the UART console.
rm -f "$output/rootfs/usr/sbin/"{telnetd,inetd,start-telnet,dsm232-login} \
    "$output/rootfs/etc/"{telnetrc,telnetrc.sdk} "$output/rootfs/dlink/fwimg"
mkdir -p "$output/rootfs/etc"
if [ ! -f "$output/rootfs/etc/passwd" ]; then
    printf 'root:x:0:0:root:/root:/bin/sh\n' > "$output/rootfs/etc/passwd"
    printf 'root:!:0:0:99999:7:::\n' > "$output/rootfs/etc/shadow"
    printf 'root:x:0:\n' > "$output/rootfs/etc/group"
fi
mkdir -p "$output/rootfs/"{dev,proc,sys,tmp}
cp modern/init "$output/rootfs/init"
chmod +x "$output/rootfs/init"
test -s runtime/vendor-rootfs/lib/firmware/ath6k/AR6003/hw2.1.1/fw-3.bin
mkdir -p "$output/rootfs/lib/firmware"
cp -a runtime/vendor-rootfs/lib/firmware/ath6k "$output/rootfs/lib/firmware/"
# The common source tests also compare the pinned supplicant reference.
python3 modern/runtime/prepare.py wireless-regdb wpa_supplicant
cp kernel/userspace/wireless-regdb-2026.09.03/regulatory.db{,.p7s} "$output/rootfs/lib/firmware/"
arm-linux-gnueabi-gcc -Os -march=armv6 -mfloat-abi=soft -static \
    -Wall -Wextra -Werror modern/runtime/wifi-boarddata.c \
    -o "$output/rootfs/usr/sbin/cnc1800l-wifi-boarddata"
if [ "$profile" = vendor ]; then
    /bin/bash modern/runtime/build-userspace.sh
    cp modern/runtime/setup-wlan.sh "$output/rootfs/cavium/setup-wlan.sh"
    cp modern/runtime/start-gcluster.sh "$output/rootfs/usr/sbin/start-gcluster"
    chmod +x "$output/rootfs/usr/sbin/start-gcluster"
    # Kernel 7.x devtmpfs must not be hidden by the old 64 KiB /dev tmpfs.
    sed -i '\|^::sysinit:/bin/mount -t tmpfs.* /dev$|d' "$output/rootfs/etc/inittab"
fi
if [ "$profile" = media ]; then
    /bin/bash modern/runtime/assemble-usb-media.sh "$output"
fi
# Release builds capture a clean Git commit on the host, before compilation.
if [ -n "${DSM232_SOURCE_COMMIT:-}" ]; then
    python3 - "$output" <<'PROVENANCE'
import json, os, re, shutil, sys
from pathlib import Path
output = Path(sys.argv[1])
commit, tree = os.environ['DSM232_SOURCE_COMMIT'], os.environ['DSM232_SOURCE_TREE']
assert re.fullmatch('[0-9a-f]{40}', commit) and re.fullmatch('[0-9a-f]{40}', tree)
record = {'source_commit': commit, 'source_tree': tree,
          'tracked_tree_clean_at_build_start': True,
          'source_date_epoch': int(os.environ['SOURCE_DATE_EPOCH']),
          'kbuild': {key: os.environ[key] for key in ('KBUILD_BUILD_USER', 'KBUILD_BUILD_HOST', 'KBUILD_BUILD_VERSION', 'KBUILD_BUILD_TIMESTAMP')},
          'kernel_sources': json.loads(Path('modern/versions.json').read_text())}
if (output / 'rootfs-profile').read_text().strip() == 'media':
    record['image_profile'] = 'usb-media'
path = output / 'source-provenance.json'
path.write_text(json.dumps(record, indent=2, sort_keys=True) + '\n')
shutil.copyfile(path, output / 'rootfs/etc/dsm232-build.json')
PROVENANCE
fi
printf 'nod /dev/console 0600 0 0 c 5 1\nnod /dev/null 0666 0 0 c 1 3\n' > "$output/devices.list"

if [ ! -f "$output/linux/.config" ]; then
    # The compression choice is invisible while INITRAMFS_SOURCE is empty.
    # Seed its real path before allnoconfig, or Kconfig drops the requested XZ
    # choice and olddefconfig later reverts to gzip when the path is added.
    python3 - "$output" <<'PY'
import json
from pathlib import Path
import sys
directory = Path(sys.argv[1])
source = str(directory / 'rootfs') + ' ' + str(directory / 'devices.list')
(directory / 'kernel.seed.config').write_text(
    Path('/work/modern/kernel.config').read_text() +
    '\nCONFIG_INITRAMFS_SOURCE=' + json.dumps(source) + '\n')
PY
    make -C "$source_tree" O="$output/linux" KCONFIG_ALLCONFIG="$output/kernel.seed.config" allnoconfig
fi
make -C "$source_tree" O="$output/linux" olddefconfig
cc -O2 -Wall -Wextra -Werror modern/tests/nand-ecc.c -o "$output/nand-ecc-test"
"$output/nand-ecc-test"
python3 modern/tests/check-nand-layout.py
python3 modern/tests/check-sdio.py
python3 modern/tests/check-wifi-boarddata.py
python3 modern/tests/wifi/run.py
python3 modern/tests/check-carveouts.py
python3 modern/tests/check-pcmcia.py
# Rebuild vmlinux exports too when a driver changes from built-in to modular.
make -C "$source_tree" O="$output/linux" -j"${KERNEL_JOBS:-2}" vmlinux modules
make -C "$source_tree" O="$output/linux" INSTALL_MOD_PATH="$output/rootfs" \
    INSTALL_MOD_STRIP=1 DEPMOD=true modules_install
release=$(cat "$output/linux/include/config/kernel.release")
depmod -b "$output/rootfs" "$release"
# Source lives on the build host, not at these paths on the DSM232.
rm -f "$output/rootfs/lib/modules/$release/build" "$output/rootfs/lib/modules/$release/source"
make -C "$source_tree" O="$output/linux" -j"${KERNEL_JOBS:-2}" zImage celestial/cnc1800l-dsm232.dtb
cp "$output/linux/arch/arm/boot/zImage" "$output/zImage"
cp "$output/linux/arch/arm/boot/dts/celestial/cnc1800l-dsm232.dtb" "$output/dsm232.dtb"
if [ "$start_mode" != rescue ]; then
    # ATAG merging is disabled to protect the media carveouts. Embed the
    # selected mode in the actual appended DT rather than relying on ATAGs.
    bootargs=$(fdtget -t s "$output/dsm232.dtb" /chosen bootargs | sed -E 's/(^| )dsm232.start=[^ ]*//g')
    fdtput -t s "$output/dsm232.dtb" /chosen bootargs "$bootargs dsm232.start=$start_mode"
fi
cat "$output/zImage" "$output/dsm232.dtb" > "$output/zImage-dtb"
mkimage -A arm -O linux -T kernel -C none -a 0x8000 -e 0x8000 \
    -n "DSM232 $version EXPERIMENTAL" -d "$output/zImage-dtb" "$output/uImage"
python3 modern/verify.py

#!/bin/bash
# Reuse the media profile rootfs and its SDK payload. Never modify either input.
set -euo pipefail
cd "$(dirname "$0")/.."
: "${OBJ:?provide an empty build directory}"
: "${MEDIA_ROOTFS:?point to the built media rootfs}"
: "${SDK_ROOTFS:?point to the DSM232 SDK vendor rootfs}"
sdk=${SDK_IMAGE:-build-dsm232-docker-build-gpl-image:latest}
cc=${CC_IMAGE:-dsm232-modern-builder:local}
mkdir -p "$OBJ"
OBJ=$(realpath "$OBJ")
test ! -e "$OBJ/modern"
mkdir -p "$OBJ/modern/tests/media"
cp -a modern/runtime "$OBJ/modern/"
cp modern/tests/media/usb-player.c "$OBJ/modern/tests/media/"
patch --batch --fuzz=0 -d "$OBJ" -p1 <legacy/media-legacy.patch
patch --batch --fuzz=0 -d "$OBJ" -p1 <legacy/compat.patch
mounts=(-v "$OBJ:/obj" -v "$PWD:/src:ro")
patch --batch --fuzz=0 -d "$OBJ" -p1 <stock/userspace.patch
bb_src=${BUSYBOX_SRC:-$PWD/kernel/busybox-1.37.0}
test -f "$bb_src/Makefile"
mkdir "$OBJ/busybox"
cp "$MEDIA_ROOTFS/../busybox/.config" "$OBJ/busybox/"
r="$OBJ/rootfs"
test ! -e "$r"
cp -a "$MEDIA_ROOTFS" "$r"
test -f "$r/usr/sbin/usb-media-player"
mv "$r/etc/dsm232-build.json" "$r/etc/media-rootfs-input.json"
printf 'DSM-232 OLCA31 Linux 2.6.32.45-SDK-0.2\n' >"$r/etc/issue"
rm -rf "$r/lib/modules" "$r/cavium/atheros"
mkdir -p "$r/cavium/atheros" "$r/var/run" "$r/lib/modules/2.6.32.45-SDK-0.2"
cp -a "$SDK_ROOTFS/cavium/atheros/olca31" "$r/cavium/atheros/"
ln -s atheros/olca31 "$r/cavium/current_wifi_path"
for n in wpa_supplicant wpa_cli hostapd hostapd_cli; do
    install -m755 "$r/cavium/atheros/olca31/image/$n" "$r/usr/sbin/$n"
done
for n in bmiloader eeprom wmiconfig plat_SANDGATEII_ARM-SDIO.sh; do
    chmod +x "$r/cavium/atheros/olca31/image/$n"
done
chmod +x "$r/cavium/atheros/olca31/host/support/loadAR6000.sh"
install -m755 legacy/init "$r/init"
install -m755 legacy/setup-wlan.sh "$r/cavium/setup-wlan.sh"
install -m755 "$OBJ"/modern/runtime/remote-wifi.sh "$r/usr/sbin/"
install -m755 "$OBJ"/modern/runtime/start-usb-media.sh "$r/usr/sbin/start-usb-media"
docker run --rm --network none "${mounts[@]}" "$cc" bash /src/stock/test.sh
docker run --rm --network none "${mounts[@]}" -v "$bb_src:/bb:ro" "$sdk" bash /src/stock/userspace.sh
(cd "$r" && find . -print0 | LC_ALL=C sort -z | cpio --null -o -H newc --owner=root:root) | gzip -n -9 >"$OBJ/legacy.cpio.gz"
docker run --rm --network none "${mounts[@]}" "$sdk" bash /src/stock/kernel.sh
python3 stock/verify.py "$OBJ" | tee "$OBJ/verification.json"

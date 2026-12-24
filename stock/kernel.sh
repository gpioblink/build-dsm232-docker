#!/bin/bash
# Compile through the original DSM-232 SDK, then only wrap its zImage and initrd.
set -eu
cd "$ROOTDIR"
export ARCH=arm CROSS_COMPILE=arm-none-linux-gnueabi-
export KBUILD_BUILD_VERSION=1 KBUILD_BUILD_TIMESTAMP="$(LC_ALL=C date -u)"
export MAKEFLAGS=-j6
bash ./buildgpl.sh kernel </dev/null
cd "$ROOTDIR/crisprelease/kernel/linux-2.6.32"
grep -qx '2.6.32.45-SDK-0.2' include/config/kernel.release
cmp <(tail -c +65 uImage) arch/arm/boot/zImage
cp uImage /obj/sdk-uImage
cp arch/arm/boot/zImage /obj/sdk-zImage
cp .config /obj/sdk.config
sha256sum fs/stat.c > /obj/sdk-sources.sha256
make INITRD=/obj/legacy.cpio.gz bootpImage
cmp /obj/sdk-zImage arch/arm/boot/zImage
cmp /obj/sdk.config .config
sha256sum -c /obj/sdk-sources.sha256
mkimage -a 0x8000 -A arm -O linux -T kernel -C none -e 0x8000 -d arch/arm/boot/bootpImage -n DSM232-STOCK /obj/uImage
mkdir -p /obj/linux-2.6.32/{arch/arm/boot,include/config}
cp arch/arm/boot/zImage /obj/linux-2.6.32/arch/arm/boot/
cp .config /obj/linux-2.6.32/
cp include/config/kernel.release /obj/linux-2.6.32/include/config/

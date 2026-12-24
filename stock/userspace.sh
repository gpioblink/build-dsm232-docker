#!/bin/bash
# All init-time filesystem operations must work on 2.6.32 without AT_EMPTY_PATH.
set -eu
cd /obj
export ARCH=arm CROSS_COMPILE=arm-none-linux-gnueabi-
cc=(arm-none-linux-gnueabi-gcc -std=gnu99 -D_FILE_OFFSET_BITS=64 -Os -march=armv6 -mfloat-abi=soft -static
    -Wall -Wextra -Werror -Wno-missing-braces -Wno-missing-field-initializers)
for name in usb-media-player remote-http; do
    "${cc[@]}" "modern/runtime/$name.c" -lrt -o "rootfs/usr/sbin/$name"
done
"${cc[@]}" modern/runtime/factory-env{,-cli}.c -o rootfs/dlink/env

# These optional features need a newer userspace ABI or newer kernel headers.
sed -i 's/^CONFIG_\(FEATURE_IP_LINK_CAN\|SEEDRNG\|NSENTER\|FEATURE_SYNC_FANCY\)=y$/# CONFIG_\1 is not set/' busybox/.config
make -C /bb O=/obj/busybox oldconfig </dev/null
make -C /bb O=/obj/busybox -j6
grep -qx 'CONFIG_STATIC=y' busybox/.config
install -m755 busybox/busybox rootfs/bin/busybox
install -m755 busybox/busybox rootfs/rescue/busybox
for applet in rootfs/usr/bin/nsenter rootfs/usr/sbin/seedrng; do
    test ! -L "$applet" || unlink "$applet"
done
"${cc[@]}" modern/tests/media/usb-player.c -lrt -o usb-player-arm-test
"${cc[@]}" -Imodern/runtime /src/stock/large-file.c -lrt -o large-file-arm-test

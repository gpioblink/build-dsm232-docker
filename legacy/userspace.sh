#!/bin/bash
# Run in the same builder as the modern player, with a fresh copied rootfs.
set -eu
cd /obj
cc -O2 -Wall -Wextra -Werror modern/tests/media/usb-player.c -o usb-player-test
./usb-player-test /obj/rootfs
for name in usb-media-player remote-http; do
    arm-linux-gnueabi-gcc -Os -march=armv6 -mfloat-abi=soft -static -Wall -Wextra -Werror \
        "modern/runtime/$name.c" -o "/obj/rootfs/usr/sbin/$name"
done

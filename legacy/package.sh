#!/bin/bash
set -eu
cd /obj/linux-2.6.32
export ARCH=arm CROSS_COMPILE=arm-none-linux-gnueabi-
# The old bootp build system does not track updates to .incbin inputs.
rm -f arch/arm/boot/bootp/{initrd.o,kernel.o,bootp} arch/arm/boot/bootpImage
make -j12 INITRD=/obj/legacy.cpio.gz bootpImage
mkimage -a 0x8000 -A arm -O linux -T kernel -C none -e 0x8000 -d arch/arm/boot/bootpImage -n DSM232-OLCA31 /obj/uImage

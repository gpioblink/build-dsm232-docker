#!/bin/bash
# Run inside the DSM-232 GPL SDK builder.
set -eu
export ARCH=arm
export CROSS_COMPILE=arm-none-linux-gnueabi-
tree=/obj/linux-2.6.32
if ! test -e "$tree/.sdk-configured"; then
    test ! -e "$tree"
    tar xjf "$ROOTDIR/crisprelease/buildroot/tarfiles/linux-2.6.32.tar.bz2" -C /obj
    patch --batch -p1 -d "$tree" < "$ROOTDIR/crisprelease/buildroot/linux/kernel-patch/linux-1800l-2-6-32.patch"
    for pair in nand.c:arch/arm/mach-celestial/nand.c \
        spidev_cnc18xx.c:drivers/mtd/devices/spidev_cnc18xx.c \
        cnc1800l_df.c:drivers/celestial/df/cnc1800l_df.c \
        nand.h:include/linux/mtd/nand.h \
        nand_ids.c:drivers/mtd/nand/nand_ids.c \
        mem_define.h:arch/arm/mach-celestial/include/mach/mem_define.h \
        cnc1800_audio.h:drivers/celestial/audio/cnc1800_audio.h; do
        cp "$ROOTDIR/dlink/kernel-patch/${pair%%:*}" "$tree/${pair#*:}"
    done
    cp "$ROOTDIR/dlink/config/kernel.config" "$tree/.config"
    patch --batch --fuzz=0 -d "$tree" -p1 < /src/legacy/fstatat.patch
    touch "$tree/.sdk-configured"
fi
cd "$tree"
make oldconfig </dev/null
make -j12 zImage
cat include/config/kernel.release
grep -qx '2.6.32.45-SDK-0.2' include/config/kernel.release

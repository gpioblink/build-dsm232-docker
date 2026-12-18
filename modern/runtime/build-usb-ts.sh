#!/bin/sh
set -eu
cd /work
sdk=/env/ott/crisprelease
rootfs=/work/runtime/vendor-rootfs
xml=/work/runtime/media-xml-include
output=/work/runtime/usb-ts
mkdir -p "$output"
test -f "$xml/libxml2/libxml/parser.h"
cp "$sdk/extensions/lib/libcncdfb.so" "$output/libcncdfb.so"
arm-none-linux-gnueabi-gcc -std=gnu99 -Wall -Wextra -Werror -Os \
    -march=armv6 -mfloat-abi=soft -marm \
    -I"$sdk/core/include" -I"$sdk/extensions/include" -isystem "$xml/libxml2" -isystem "$xml" \
    modern/runtime/play-usb-ts.c -L"$rootfs/usr/lib" -L"$output" \
    -Wl,-rpath-link,"$rootfs/usr/lib" -Wl,-rpath-link,"$rootfs/lib" -Wl,--no-as-needed \
    -lcncmedia -lcnchttp -lcncav -lcncdemux -lcncsystem -lcncutils -lcncosd \
    -lcncsubtitleRender -lcncdfb -lcncfilemgr -l:libdirectfb-1.4.so.6 \
    -lpng -lfreetype -lcncnetwork -lavformat -lavcodec -lavutil -ljpeg -lxml2 \
    -ljansson -lcurl -lcsplayer -lcsdemux -lcsvid -lcsaud -lcstvout -lcsi2c \
    -lcsosd -lcsblit -lcsevt -lcspwrctl -lcsgpio -lcsfrontpanel -lcsrec -lcssec \
    -lpthread -lm -lrt -o "$output/play-usb-ts"
sha256sum modern/runtime/play-usb-ts.c modern/runtime/play-usb-ts-end.h \
    modern/runtime/play-usb-ts-output.h modern/runtime/usb-media-formats.h \
    modern/runtime/build-usb-ts.sh \
    runtime/usb-ts/play-usb-ts runtime/usb-ts/libcncdfb.so > "$output/SHA256SUMS"

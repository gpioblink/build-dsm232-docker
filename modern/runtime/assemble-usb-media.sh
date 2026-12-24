#!/bin/bash
set -euo pipefail
output=$1
rootfs="$output/rootfs"
sdk=/work/runtime/vendor-rootfs
test -s runtime/usb-ts/SHA256SUMS
sha256sum -c runtime/usb-ts/SHA256SUMS

mkdir -p "$rootfs/usr/lib" "$rootfs/lib/firmware" "$output/userspace"
install -d -m 0755 "$rootfs/mnt"
for file in ld-linux.so.3 libc.so.6 libm.so.6 libpthread.so.0 libgcc_s.so.1 libdl.so.2 librt.so.1; do
    cp -L "$sdk/lib/$file" "$rootfs/lib/$file"
done

# ELF dependencies of the worker and the SDK helpers that it loads for playback.
for file in libcncmedia.so libcnchttp.so libcncav.so libcncdemux.so libcncsystem.so \
    libcncutils.so libcncosd.so libcncsubtitleRender.so libcncfilemgr.so \
    libdirectfb-1.4.so.6 libdirect-1.4.so.6 libfusion-1.4.so.6 \
    libpng12.so.0 libfreetype.so.6 libcncnetwork.so libavformat.so.53 libavcodec.so.53 \
    libavutil.so.51 libjpeg.so.8 libxml2.so.2 libjansson.so.4 libcurl.so.4 \
    libcsplayer.so libcsdemux.so libcsaud.so libcsi2c.so libcsosd.so \
    libcsevt.so libcspwrctl.so libcsgpio.so libcsfrontpanel.so libcsrec.so libcssec.so \
    libstdc++.so.6 libz.so.1 libiconv.so.2 libssl.so.1.0.0 libcrypto.so.1.0.0; do
    cp -L "$sdk/usr/lib/$file" "$rootfs/usr/lib/$file"
done
for file in systems/libdirectfb_fbdev.so gfxdrivers/libdirectfb_orion.so \
    inputdrivers/libdirectfb_linux_input.so wm/libdirectfbwm_default.so \
    interfaces/IDirectFBFont/libidirectfbfont_dgiff.so interfaces/IDirectFBFont/libidirectfbfont_ft2.so; do
    install -D -m 0755 "$sdk/usr/lib/directfb-1.4-6/$file" "$rootfs/usr/lib/directfb-1.4-6/$file"
done
install -m 0644 "$sdk/etc/directfbrc" "$rootfs/etc/directfbrc"
for file in audio_fw_text.bin audio_fw_data.bin audio_fw_ext_data.bin \
    video_fw_text.bin video_fw_data.bin video_fw_coda.bin xport_fw_text.bin xport_fw_data.bin; do
    cp "$sdk/lib/firmware/$file" "$rootfs/lib/firmware/$file"
done

bash modern/runtime/build-hdmi-compat.sh "$rootfs/usr/lib/libcnc-hdmi-compat.so"
mv "$rootfs/usr/lib/libcnc-hdmi-compat.so.json" "$output/userspace/hdmi-compat-build.json"
for patch in 'hdmi libcstvout.so' 'video libcsvid.so' 'blit libcsblit.so'; do
    read -r subsystem library <<< "$patch"
    python3 "modern/runtime/prepare-$subsystem.py" "$sdk/usr/lib/$library" "$rootfs/usr/lib/$library"
    mv "$rootfs/usr/lib/$library.json" "$output/userspace/$subsystem-sdk-patch.json"
done

cc -O2 -Wall -Wextra -Werror modern/tests/media/usb-player.c -o "$output/usb-player-test"
"$output/usb-player-test" "$rootfs"
arm-linux-gnueabi-gcc -Os -march=armv6 -mfloat-abi=soft -static \
    -Wall -Wextra -Werror modern/runtime/usb-media-player.c -o "$rootfs/usr/sbin/usb-media-player"
install -m 0755 runtime/usb-ts/play-usb-ts "$rootfs/usr/sbin/play-usb-ts"
install -m 0755 runtime/usb-ts/libcncdfb.so "$rootfs/usr/lib/libcncdfb.so"
install -m 0755 modern/runtime/start-usb-media.sh "$rootfs/usr/sbin/start-usb-media"

# Standalone nl80211 tools only, without the factory GUI or command daemon.
bash modern/runtime/build-userspace.sh
install -D -m 0755 modern/runtime/setup-wlan.sh "$rootfs/cavium/setup-wlan.sh"
install -D -m 0755 "$sdk/cavium/atheros/olca32/image/iw" "$rootfs/cavium/atheros/olca32/image/iw"
cp -L "$sdk/usr/lib/libnl.so.1" "$rootfs/usr/lib/"
mkdir -p "$rootfs/dlink" "$rootfs/run"
arm-linux-gnueabi-gcc -Os -march=armv6 -mfloat-abi=soft -static -Wall -Wextra -Werror \
    modern/runtime/factory-env{,-cli}.c -o "$rootfs/dlink/env"
arm-linux-gnueabi-gcc -Os -march=armv6 -mfloat-abi=soft -static -Wall -Wextra -Werror \
    modern/runtime/remote-http.c -o "$rootfs/usr/sbin/remote-http"
install -m 0755 kernel/userspace/wpa_supplicant-2.12/wpa_supplicant/wpa_passphrase "$rootfs/usr/sbin/"
install -m 0755 modern/runtime/remote-wifi*.sh "$rootfs/usr/sbin/"
install -D -m 0644 modern/runtime/remote.html "$rootfs/usr/share/remote.html"

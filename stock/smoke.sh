#!/bin/bash
# Run only in the network-isolated runtime checker with /obj bound read-only.
set -eu
mkdir -p /tmp/stock-test/dev
python3 - <<'PY'
from pathlib import Path
import struct, zlib
payload = bytes(1) + b'country=JP\0\0'
payload = payload.ljust(8188, b'\0')
with Path('/tmp/stock-test/dev/mtd1').open('xb') as stream:
    stream.write(struct.pack('<I', zlib.crc32(payload)) + payload)
PY
q=(qemu-arm-static -L /tmp/stock-test -cpu arm1176 -r 2.6.32 -strace)
r=/obj/rootfs
"${q[@]}" "$r/rescue/busybox" ls -1 "$r/usr/sbin" >/tmp/list 2>/tmp/bb.trace
grep -qx usb-media-player /tmp/list
value=$("${q[@]}" "$r/dlink/env" get country 2>/tmp/env.trace)
test "$value" = JP
for name in bb env; do
    grep -F 'fstat64(' "/tmp/$name.trace" |head -3
    grep -q 'fstat64(' "/tmp/$name.trace"
    if grep -q 'fstatat64(.*,"",.*4096)' "/tmp/$name.trace"; then exit 1; fi
done
echo 'PASS: ARM1176 BusyBox directory traversal and factory environment descriptor reads'
"${q[@]}" /obj/usb-player-arm-test "$r" 2>/tmp/player.trace
grep -q 'fstat64(' /tmp/player.trace
"${q[@]}" /obj/large-file-arm-test 2>/tmp/lfs.trace
grep -q 'fstat64(' /tmp/lfs.trace
grep -q 'lstat64(' /tmp/lfs.trace
# Validate the separately linked SDK decoder's file-size check. A dummy HDMI
# marker stops it immediately afterward, before any hardware calls.
root=/tmp/worker-check
mkdir -p "$root/mnt/dsm232-media" "$root/dev"
ln -s "$r/lib" "$root/lib"
ln -s "$r/usr" "$root/usr"
touch "$root/dev/cnc_hdmi"
truncate -s 2684702939 "$root/mnt/dsm232-media/large.mp4"
rc=0
qemu-arm-static -L "$root" -cpu arm1176 -r 2.6.32 -E LD_LIBRARY_PATH=/usr/lib:/lib \
    "$r/usr/sbin/play-usb-ts" /mnt/dsm232-media/large.mp4 3 3>/dev/null 2>/tmp/worker.log || rc=$?
test "$rc" = 2
grep -qx 'HDMI transmitter is owned by the kernel' /tmp/worker.log
echo 'PASS: SDK worker accepts 2684702939-byte MP4 before HDMI initialization'

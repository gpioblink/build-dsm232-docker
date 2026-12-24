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

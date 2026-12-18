#!/bin/sh
# Real saved SDK networking applet, without substituting its kernel calls.
applet=${0##*/}
exec /qemu-arm -B 0x100000000 -cpu arm1176 -L /sdk /sdk/bin/busybox "$applet" "$@"

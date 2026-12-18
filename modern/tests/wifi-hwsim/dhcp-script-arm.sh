#!/bin/sh
# Interpret the exact deployed script with the saved SDK ARM shell.
exec /qemu-arm -B 0x100000000 -cpu arm1176 -L /sdk /sdk/bin/busybox sh /checked-dhcp-script "$@"

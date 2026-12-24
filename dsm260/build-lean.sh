#!/bin/bash
set -eu
# Only omit the desktop installers from the temporary initramfs tree.
makefile=dongle/rootfs/Makefile
grep -q 'chmod 4755 $(TMPDIR)/bin/busybox' "$makefile"
if ! grep -q 'MirrorOpSender.zip' "$makefile"; then
    sed -i '/chmod 4755 $(TMPDIR)\/bin\/busybox/i\	rm $(TMPDIR)/cavium/www/MirrorOpSender.zip $(TMPDIR)/cavium/www/MirrorOpSender.exe' "$makefile"
fi
./build.sh
cd dongle
./gen.sh

#!/bin/bash
set -eu
destination=/runtime/vendor-rootfs
if [ ! -s /runtime/vendor-sources/dlink/wlanmgr/wlanmgr.c ]; then
    mkdir -p /runtime/vendor-sources
    cp -a "$ROOTDIR/dlink" /runtime/vendor-sources/dlink
fi
if [ -d "$destination" ]; then
    test -s "$destination/dlink/remote/dsm232"
    test -s "$destination/GCG/gcclient"
    test -s "$destination/lib/firmware/ath6k/AR6003/hw2.1.1/fw-3.bin"
    echo "Using locally saved original SDK userspace and firmware."
    exit 0
fi
cd "$ROOTDIR"
./buildgpl.sh all RD > /runtime/vendor-build.log 2>&1
test -s mediademo/work/target/dlink/remote/dsm232
test -s mediademo/work/target/GCG/gcclient
test -s mediademo/work/target/lib/firmware/ath6k/AR6003/hw2.1.1/fw-3.bin
staging=$(mktemp -d /runtime/.vendor-rootfs-XXXXXX)
trap 'rm -rf "$staging"' EXIT
cp -a mediademo/work/target/. "$staging/"
mv "$staging" "$destination"
echo "Saved original SDK userspace and firmware in $destination."

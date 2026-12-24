#!/bin/bash
set -euo pipefail
output=${BUILD_OUTPUT:-/work/build-modern}
rootfs="$output/rootfs"
python3 /work/modern/runtime/prepare.py
export CC=arm-linux-gnueabi-gcc AR=arm-linux-gnueabi-ar RANLIB=arm-linux-gnueabi-ranlib
export CFLAGS='-Os -march=armv6 -mfloat-abi=soft'
prefix="$output/userspace/sysroot"
mkdir -p "$output/userspace/libnl" "$prefix"
cd "$output/userspace/libnl"
if [ ! -f Makefile ]; then
    /work/kernel/userspace/libnl-3.12.0/configure --host=arm-linux-gnueabi \
        --prefix="$prefix" --disable-shared --enable-static --disable-cli
fi
make -j"${KERNEL_JOBS:-2}"
make install

for program in hostapd wpa_supplicant; do
    directory="/work/kernel/userspace/$program-2.12/$program"
    configuration="$output/userspace/$program.config"
    if [ ! -f "$configuration" ]; then
        cp "/work/modern/runtime/$program.config" "$configuration"
        cat >> "$configuration" <<EOF
CC=$CC
CFLAGS += $CFLAGS -I$prefix/include/libnl3
DRV_CFLAGS += -I$prefix/include/libnl3
DRV_LIBS += -L$prefix/lib -lnl-genl-3 -lnl-3 -lpthread
LDFLAGS += -static -L$prefix/lib
EOF
    fi
    # Preserve local .config changes while supplying the build prefix to the
    # current Makefile (its driver rules rebuild DRV_LIBS internally).
    if ! grep -q -- "-static -L$prefix/lib" "$configuration"; then
        printf '\nLDFLAGS += -static -L%s/lib\n' "$prefix" >> "$configuration"
    fi
    make -C "$directory" -j"${KERNEL_JOBS:-2}" PKG_CONFIG=false \
        CONFIG_FILE="$configuration" BUILDDIR="$output/userspace/objects/$program"
    install -m 0755 "$directory/$program" "$rootfs/usr/sbin/$program"
    client=wpa_cli
    if [ "$program" = hostapd ]; then client=hostapd_cli; fi
    install -m 0755 "$directory/$client" "$rootfs/usr/sbin/$client"
done

if [ "${ROOTFS_PROFILE:-}" = media ]; then exit 0; fi

# Rebuild from fresh SDK sources so changes never depend on a stale sentinel.
destination="$output/userspace/wlanmgr"
python3 /work/modern/runtime/prepare-wlanmgr.py "$destination"
cd "$destination"
"$CC" $CFLAGS -static -pthread -o "$rootfs/dlink/wlanmgr" \
    wlanmgr.c wifi-mode.c wifi-station.c wifi-control.c wifi-wps.c wifi-ap.c wifi-channel.c factory-env.c command-control.c wifi-dhcp.c myping.c mygateway.c syscmd.c
python3 - "$output" <<'PYRECORD'
from pathlib import Path
import hashlib
import json
import sys
root = Path('/work')
output = Path(sys.argv[1])
sources = list((root / 'runtime/vendor-sources/dlink/wlanmgr').glob('*.c'))
sources += list((root / 'runtime/vendor-sources/dlink/wlanmgr').glob('*.h'))
sources += [root / 'modern/runtime' / name for name in (
    'prepare-wlanmgr.py', 'wifi-mode.c', 'wifi-mode.h', 'wifi-station.c', 'wifi-station.h', 'wifi-receive.inc', 'wifi-control.c', 'wifi-control.h', 'wifi-wps.c', 'wifi-wps.h', 'wifi-ap.c', 'wifi-ap.h', 'wifi-channel.c', 'wifi-channel.h', 'factory-env.c', 'factory-env.h', 'wifi-gateway.c', 'wifi-gateway.h', 'wifi-ping.c', 'wifi-ping.h', 'wifi-dhcp.c', 'wifi-dhcp.h', 'command-control.c', 'command-control.h', 'command-protocol.h', 'wifi-syscmd.c', 'wifi-syscmd.h', 'wifi-ap-glue.inc', 'wifi-control-glue.inc', 'wifi-station-worker.inc', 'wifi-ping-lifetime.inc', 'build-userspace.sh')]
prepared = output / 'userspace/wlanmgr'
record = {
    'sources_sha256': {str(p.relative_to(root)): hashlib.sha256(p.read_bytes()).hexdigest()
                       for p in sorted(sources)},
    'prepared_sha256': {p.name: hashlib.sha256(p.read_bytes()).hexdigest()
                        for p in sorted(prepared.iterdir()) if p.suffix in ('.c', '.h')},
    'binary_sha256': hashlib.sha256((output / 'rootfs/dlink/wlanmgr').read_bytes()).hexdigest(),
}
(output / 'userspace/wlanmgr-build.json').write_text(json.dumps(record, indent=2) + '\n')
PYRECORD

# SDK env get emits the value but always exits 1. The checked reader returns
# zero for a complete valid lookup; other SDK commands keep their executable.
install -m 0755 /work/runtime/vendor-rootfs/dlink/env "$rootfs/dlink/env.sdk"
"$CC" $CFLAGS -static -Wall -Wextra -Werror -I/work/modern/runtime \
    /work/modern/runtime/factory-env.c /work/modern/runtime/factory-env-cli.c -o "$rootfs/dlink/env"
python3 - "$output" <<'PYFACTORY'
from pathlib import Path
import hashlib,json,sys
root=Path('/work');output=Path(sys.argv[1])
sources=[root/'modern/runtime'/n for n in ('factory-env.c','factory-env.h','factory-env-cli.c','build-userspace.sh')]
sources+=[root/'runtime/vendor-rootfs/dlink/env']
record={'sources_sha256':{str(p.relative_to(root)):hashlib.sha256(p.read_bytes()).hexdigest() for p in sources},
        'binary_sha256':hashlib.sha256((output/'rootfs/dlink/env').read_bytes()).hexdigest(),
        'sdk_binary_sha256':hashlib.sha256((output/'rootfs/dlink/env.sdk').read_bytes()).hexdigest()}
(output/'userspace/factory-env-build.json').write_text(json.dumps(record,indent=2)+'\n')
PYFACTORY

install -m 0755 /work/runtime/vendor-rootfs/dlink/udhcp_script/udhcpc.script "$rootfs/dlink/udhcp_script/udhcpc.sdk"
install -m 0755 /work/modern/runtime/dhcp-event.sh "$rootfs/dlink/udhcp_script/udhcpc.script"
"$CC" $CFLAGS -static -pthread -Wall -Wextra -Werror -I/work/modern/runtime \
    /work/modern/runtime/dhcp-event.c /work/modern/runtime/wifi-dhcp.c /work/modern/runtime/wifi-gateway.c \
    -o "$rootfs/usr/sbin/cnc1800l-dhcp-event"
python3 - "$output" <<'PYDHCP'
from pathlib import Path
import hashlib,json,sys
root=Path('/work');output=Path(sys.argv[1])
sources=[root/'modern/runtime'/n for n in ('wifi-dhcp.c','wifi-dhcp.h','dhcp-event.c','dhcp-event.sh','wifi-gateway.c','wifi-gateway.h','build-userspace.sh')]
sources += [root/'runtime/vendor-rootfs/dlink/udhcp_script/udhcpc.script']
record={'sources_sha256':{str(p.relative_to(root)):hashlib.sha256(p.read_bytes()).hexdigest() for p in sources},
        'binary_sha256':hashlib.sha256((output/'rootfs/usr/sbin/cnc1800l-dhcp-event').read_bytes()).hexdigest(),
        'script_sha256':hashlib.sha256((output/'rootfs/dlink/udhcp_script/udhcpc.script').read_bytes()).hexdigest(),
        'sdk_script_sha256':hashlib.sha256((output/'rootfs/dlink/udhcp_script/udhcpc.sdk').read_bytes()).hexdigest()}
(output/'userspace/dhcp-build.json').write_text(json.dumps(record,indent=2)+'\n')
PYDHCP

install -m 0755 /work/runtime/vendor-rootfs/dlink/mysyscmd "$rootfs/dlink/mysyscmd.sdk"
"$CC" $CFLAGS -static -pthread -Wall -Wextra -Werror /work/modern/runtime/command-daemon.c -o "$rootfs/dlink/mysyscmd"
python3 - "$output" <<'PYCOMMAND'
from pathlib import Path
import hashlib,json,sys
root=Path('/work');output=Path(sys.argv[1])
sources=[root/'modern/runtime'/n for n in ('command-daemon.c','command-protocol.h','build-userspace.sh')]
sources+=[root/'runtime/vendor-rootfs/dlink/mysyscmd']
record={'sources_sha256':{str(p.relative_to(root)):hashlib.sha256(p.read_bytes()).hexdigest() for p in sources},
        'binary_sha256':hashlib.sha256((output/'rootfs/dlink/mysyscmd').read_bytes()).hexdigest(),
        'sdk_binary_sha256':hashlib.sha256((output/'rootfs/dlink/mysyscmd.sdk').read_bytes()).hexdigest()}
(output/'userspace/command-daemon-build.json').write_text(json.dumps(record,indent=2)+'\n')
PYCOMMAND

# /dlink precedes BusyBox in the original PATH; use the rebuilt daemons.
ln -sf /usr/sbin/wpa_supplicant "$rootfs/dlink/wpa_supplicant"
ln -sf /usr/sbin/wpa_cli "$rootfs/dlink/wpa_cli"
ln -sf /usr/sbin/hostapd "$rootfs/dlink/hostapd"
ln -sf /usr/sbin/hostapd_cli "$rootfs/dlink/hostapd_cli"
# The SDK BusyBox disables FEATURE_PIDFILE for udhcpd (udhcpc separately
# forces it on). Use the already embedded current applet so AP termination
# has a real PID file. Its notify_file/lease configuration remains supported.
ln -sf /rescue/busybox "$rootfs/dlink/udhcpd"

bash /work/modern/runtime/build-hdmi-compat.sh "$rootfs/usr/lib/libcnc-hdmi-compat.so"
mv "$rootfs/usr/lib/libcnc-hdmi-compat.so.json" "$output/userspace/hdmi-compat-build.json"
python3 /work/modern/runtime/prepare-hdmi.py \
    /work/runtime/vendor-rootfs/usr/lib/libcstvout.so "$rootfs/usr/lib/libcstvout.so"
mv "$rootfs/usr/lib/libcstvout.so.json" "$output/userspace/hdmi-sdk-patch.json"
python3 /work/modern/runtime/prepare-video.py \
    /work/runtime/vendor-rootfs/usr/lib/libcsvid.so "$rootfs/usr/lib/libcsvid.so"
mv "$rootfs/usr/lib/libcsvid.so.json" "$output/userspace/video-sdk-patch.json"
python3 /work/modern/runtime/prepare-blit.py \
    /work/runtime/vendor-rootfs/usr/lib/libcsblit.so "$rootfs/usr/lib/libcsblit.so"
mv "$rootfs/usr/lib/libcsblit.so.json" "$output/userspace/blit-sdk-patch.json"

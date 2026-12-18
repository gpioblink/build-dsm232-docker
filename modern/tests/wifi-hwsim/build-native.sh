#!/bin/bash
set -euo pipefail
output=/work/runtime/wifi-channel-sim/native
mkdir -p "$output/libnl" "$output/bin"
export CC=cc AR=ar RANLIB=ranlib
unset ARCH CROSS_COMPILE
prefix="$output/sysroot"
cd "$output/libnl"
if [ ! -f Makefile ]; then
 /work/kernel/userspace/libnl-3.12.0/configure --prefix="$prefix" --disable-shared --enable-static --disable-cli
fi
make -j"${KERNEL_JOBS:-2}"
make install
for program in hostapd wpa_supplicant; do
 directory="$output/sources/$program-2.12/$program"
 python3 - "$program" "$output" <<'PYCOPY'
from pathlib import Path
import shutil,sys
program,output=sys.argv[1:]
source=Path('/work/kernel/userspace')/(program+'-2.12')
destination=Path(output)/'sources'/(program+'-2.12')
def ignore(directory,names):
 return [name for name in names if (name in ('build','__pycache__') and (Path(directory)/name).is_dir()) or
         ((Path(directory)/name).is_file() and (name in ('hostapd','hostapd_cli','wpa_supplicant','wpa_cli') or name.endswith(('.o','.d'))))]
shutil.copytree(source,destination,dirs_exist_ok=True,ignore=ignore)
PYCOPY
 configuration="$output/$program.config"
 cp "/work/modern/runtime/$program.config" "$configuration"
 cat >> "$configuration" <<CONFIG
CC=cc
CFLAGS += -O2 -I$prefix/include/libnl3
DRV_CFLAGS += -I$prefix/include/libnl3
DRV_LIBS += -L$prefix/lib -lnl-genl-3 -lnl-3 -lpthread
LDFLAGS += -static -L$prefix/lib
CONFIG
 make -C "$directory" -j"${KERNEL_JOBS:-2}" PKG_CONFIG=false CONFIG_FILE="$configuration" BUILDDIR="$output/objects/$program"
 install -m 0755 "$directory/$program" "$output/bin/$program"
 client=wpa_cli
 if [ "$program" = hostapd ]; then client=hostapd_cli; fi
 install -m 0755 "$directory/$client" "$output/bin/$client"
done
busybox=/work/kernel/busybox-1.37.0
if ! cmp -s /work/modern/tests/wifi-hwsim/busybox.config "$output/busybox/input-config"; then
 mkdir -p "$output/busybox"
 make -C "$busybox" O="$output/busybox" allnoconfig
 python3 - "$output/busybox" <<'PYCONFIG'
from pathlib import Path
import re,subprocess,sys
output=Path(sys.argv[1]);configuration=output/'.config'
text=configuration.read_text()
for line in Path('/work/modern/tests/wifi-hwsim/busybox.config').read_text().splitlines():
 if not line.startswith('CONFIG_'):continue
 name=line.split('=',1)[0]
 text,count=re.subn(r'^(?:'+re.escape(name)+r'=.*|# '+re.escape(name)+r' is not set)$',line,text,flags=re.M)
 assert count==1,(name,count)
configuration.write_text(text)
subprocess.run(['make','-C','/work/kernel/busybox-1.37.0','O='+str(output),'oldconfig'],input=b'\n'*16384,check=True)
actual=configuration.read_text().splitlines()
for line in Path('/work/modern/tests/wifi-hwsim/busybox.config').read_text().splitlines():
 if line.startswith('CONFIG_'):assert line in actual,line
PYCONFIG
 cp /work/modern/tests/wifi-hwsim/busybox.config "$output/busybox/input-config"
fi
make -C "$busybox" O="$output/busybox" -j"${KERNEL_JOBS:-2}"
install -m 0755 "$output/busybox/busybox" "$output/bin/busybox"
readelf -l "$output/bin/busybox" | { if grep -q INTERP; then echo 'hwsim BusyBox must be static' >&2; exit 1; fi; }
cc -O2 -static -pthread -Wall -Wextra -Werror -Wno-misleading-indentation -I/work/modern/runtime \
 /work/modern/tests/wifi-hwsim/test-ap.c \
 /work/modern/runtime/wifi-channel.c /work/modern/runtime/wifi-ap.c \
 /work/modern/runtime/wifi-mode.c /work/modern/runtime/wifi-station.c \
 /work/modern/runtime/wifi-control.c -o "$output/bin/test-ap"

cc -O2 -static -pthread -Wall -Wextra -Werror -I/work/modern/runtime \
 /work/modern/tests/gateway/client.c /work/modern/runtime/wifi-gateway.c \
 -o "$output/bin/gateway"

cc -O2 -static -pthread -Wall -Wextra -Werror -Wno-misleading-indentation -I/work/modern/runtime \
 /work/modern/tests/wifi-hwsim/netns-station.c -o "$output/bin/netns-station"

cc -O2 -static -pthread -Wall -Wextra -Werror -I/work/modern/runtime \
 /work/modern/runtime/command-daemon.c -o "$output/bin/command-daemon"
cc -O2 -static -Wall -Wextra -Werror /work/modern/tests/dhcp/ui-reader.c \
 -o "$output/bin/ui-reader"

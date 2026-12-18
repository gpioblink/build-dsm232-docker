#!/bin/sh
# Diagnostic startup using the real SDK programs. Logs go to RAM.
# This is not a hardware emulator and does not fabricate readiness files.
set -u
export PATH=/dlink:/usr/sbin:/usr/bin:/sbin:/bin:/cavium/atheros/olca32/image:/cavium
export LD_LIBRARY_PATH=/usr/lib:/lib
log=/tmp/gcluster-check
if [ -L /runconfig ]; then
    echo 'Diagnostic startup needs /runconfig in RAM; boot a fresh vendor-profile image.'
    exit 1
fi
mkdir -p "$log" /runconfig /var/run
hostname DSM232
ifconfig lo up
echo "Starting the real SDK tvcenter and DSM232 GUI; output is not yet verified."
uname -a > "$log/kernel.txt"
cat /proc/mtd > "$log/mtd.txt"
# The initial config copy is read-only on NAND; runtime edits stay in RAM.
device=$(sed -n 's/^mtd\([0-9]*\):.*"filesystem"$/mtdblock\1/p' /proc/mtd)
if [ -n "$device" ]; then
    mkdir -p /mnt/jffs2
    if mount -t jffs2 -o ro "/dev/$device" /mnt/jffs2; then
        if [ -d /mnt/jffs2/runconfig ]; then
            cp -a /mnt/jffs2/runconfig/. /runconfig/
        fi
    fi
fi
if [ ! -f /runconfig/sta.conf ]; then
    if [ -f /runconfig/wpa_supplicant.conf ]; then
        cp /runconfig/wpa_supplicant.conf /runconfig/sta.conf
    else
        printf 'ctrl_interface=/var/run/wpa_supplicant\nupdate_config=1\n' > /runconfig/sta.conf
    fi
fi
for pipe in remotectl fwup hls tvcenter wlanmgr gcc; do
    [ -p "/cavium/${pipe}_pipe" ] || mkfifo "/cavium/${pipe}_pipe"
done
/dlink/runcmd.sh > "$log/runcmd.log" 2>&1 &
count=0
while [ ! -e /var/syscmd_flag ]; do
    count=$((count + 1))
    if [ "$count" -ge 30 ]; then
        echo "runcmd did not become ready; inspect $log/runcmd.log"
        exit 1
    fi
    sleep 1
done
/dlink/tvcenter > "$log/tvcenter.log" 2>&1 &
tv_pid=$!
printf '%s\n' "$tv_pid" > "$log/tvcenter.pid"
count=0
while [ ! -e /var/tvcenter_ready ]; do
    count=$((count + 1))
    if ! kill -0 "$tv_pid" 2>/dev/null || [ "$count" -ge 60 ]; then
        echo "tvcenter failed to signal readiness; inspect $log/tvcenter.log"
        dmesg > "$log/dmesg.txt"
        exit 1
    fi
    sleep 1
done
if /bin/sh /cavium/setup-wlan.sh > "$log/wifi.log" 2>&1; then
    # wlanmgr preserves the SDK's socket/pipe protocol with nl80211 daemons.
    /dlink/wlanmgr > "$log/wlanmgr.log" 2>&1 &
else
    echo "Wi-Fi initialization failed; see $log/wifi.log"
fi
/dlink/remote/dsm232 wlan0 sta 0 > "$log/gui.log" 2>&1 &
gui_pid=$!
printf '%s\n' "$gui_pid" > "$log/gui.pid"
sleep 30
if ! kill -0 "$gui_pid" 2>/dev/null; then
    echo "DSM232 GUI exited; inspect $log/gui.log"
    dmesg > "$log/dmesg.txt"
    exit 1
fi
dmesg > "$log/dmesg.txt"
cat /proc/fb > "$log/framebuffers.txt"
echo "GUI process remained alive for 30 seconds after real tvcenter readiness."
echo "HDMI picture, input, Wi-Fi association and game-client launch still need direct observation."
if [ ! -s /runconfig/gcclient_setting.ini ]; then
    echo "Game client config is absent: /runconfig/gcclient_setting.ini"
fi

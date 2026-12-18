#!/bin/sh
# Full production ARM wlanmgr. Only factory bytes, saved network, radio/AP
# peers and FIFO receiver are test fixtures; no manager/helper syscalls or
# supplicant/command/DHCP replies are replaced. Runtime files are private mounts.
umask 077
export PATH=/sdk-tools:/sbin:/usr/sbin:/bin:/dlink
fail()
{
 echo CNC_VIRTUAL_MANAGER_FAILED
 cat /tmp/manager.log /tmp/command.log /runconfig/manager-ui.log 2>/dev/null
 exit 1
}
ifconfig lo 127.0.0.1 up || fail
mkdir -p /var/run /var/run/wpa_supplicant || fail
cat /manager-station.conf >/runconfig/wpa_supplicant.conf || fail
mkfifo /cavium/remotectl_pipe || fail
/ui-reader /cavium/remotectl_pipe >/runconfig/manager-ui.log &
receiver_pid=$!
/command-daemon -d >/tmp/command.log 2>&1 &
command_pid=$!
for attempt in 1 2 3 4 5; do
 [ -f /var/syscmd_flag ] && break
 sleep 1
done
[ -f /var/syscmd_flag ] || fail
/qemu-arm -B 0x100000000 -cpu arm1176 /manager-arm >/tmp/manager.log 2>&1 &
manager_pid=$!
for attempt in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20 21 22 23 24 25 26 27 28 29 30; do
 kill -0 "$manager_pid" 2>/dev/null || fail
 grep -q '^net_status 1$' /runconfig/manager-ui.log && break
 sleep 1
done
grep -q '^httpd_restart$' /runconfig/manager-ui.log || fail
grep -q '^network_connect$' /runconfig/manager-ui.log || fail
grep -q '^net_status 1$' /runconfig/manager-ui.log || fail
station_state=$(/usr/sbin/wpa_cli -p /var/run/wpa_supplicant -i wlan0 status) || fail
printf '%s\n' "$station_state"
for field in 'wpa_state=COMPLETED' 'key_mgmt=WPA2-PSK' 'pairwise_cipher=CCMP' 'ssid=CNC-virtual-neighbor'; do
 printf '%s\n' "$station_state" | grep -qx "$field" || fail
done
supplicant_name=$(cat /proc/"$(cat /var/run/wpa_supplicant.pid)"/comm) || fail
[ "$supplicant_name" = wpa_supplicant ] || fail
echo CNC_VIRTUAL_ARM_SUPPLICANT_WPA2_CCMP
/gateway wlan0 | grep -q '^RESULT=0 ERROR=0 GATEWAY=192.168.9.1$' || fail
grep -q '^search dsm232.manager.test$' /etc/resolv.conf || fail
grep -q '^nameserver 192.168.9.1$' /etc/resolv.conf || fail
ping -I wlan0 -c 2 -W 2 192.168.9.1 || fail
sleep 3
kill -0 "$manager_pid" 2>/dev/null || fail
[ "$(grep -c '^network_connect$' /runconfig/manager-ui.log)" -eq 1 ] || fail
[ "$(grep -c '^net_status 1$' /runconfig/manager-ui.log)" -eq 1 ] || fail
echo CNC_VIRTUAL_ARM_MANAGER_CONNECTED
# End through the actual control transport, so main stops its owned workers.
/usr/sbin/wpa_cli -p /var/run/wpa_supplicant -i wlan0 terminate || fail
for attempt in 1 2 3 4 5 6 7 8 9 10; do
 kill -0 "$manager_pid" 2>/dev/null || break
 sleep 1
done
if kill -0 "$manager_pid" 2>/dev/null; then fail; fi
wait "$manager_pid"
status=$?
[ "$status" -eq 1 ] || fail
cat /tmp/manager.log
# Control termination intentionally fails the station main; this is a clean
# test shutdown after observing a connected, configured and live manager.
echo CNC_VIRTUAL_ARM_MANAGER_STOPPED
# Main joins its control/config/keepalive workers. The fixture explicitly
# stops its DHCP daemon, whose retained SDK lifetime is independent of main.
/qemu-arm -B 0x100000000 -cpu arm1176 /dhcp-start-arm --stop || fail
kill "$receiver_pid" "$command_pid" 2>/dev/null
exit 0

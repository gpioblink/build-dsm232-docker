#!/bin/sh
# Actual STA/IP stack separate from the AP/router; shared guest files remain.
ifconfig lo 127.0.0.1 up || exit 1
/test-ap --sta >/tmp/client.log 2>&1 || exit 1
for attempt in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15; do
 /usr/sbin/wpa_cli -p /var/run/wpa_supplicant -i wlan2 status | grep -q '^wpa_state=COMPLETED$' && break
 sleep 1
done
/usr/sbin/wpa_cli -p /var/run/wpa_supplicant -i wlan2 status | grep -q '^wpa_state=COMPLETED$' || exit 1
echo CNC_VIRTUAL_ASSOCIATED
/dlink/udhcpc -i wlan2 -f -n -q -t 3 -T 1 -s /lease.sh || exit 1
lease=$(cat /runconfig/lease)
case "$lease" in 192.168.8.1[0-9][0-9]|192.168.8.200) ;; *) exit 1 ;; esac
echo CNC_VIRTUAL_DHCP=$lease
# A competing on-link default on another interface must not replace the
# station's DHCP gateway. All changes stay within this isolated child netns.
/gateway lo | grep -q '^RESULT=0 ERROR=0 GATEWAY=$' || exit 1
route add default dev lo metric 0 || exit 1
/gateway wlan2 | grep -q '^RESULT=0 ERROR=0 GATEWAY=192.168.8.1$' || exit 1
/gateway all | grep -q '^RESULT=0 ERROR=0 GATEWAY=$' || exit 1
echo CNC_VIRTUAL_GATEWAY=192.168.8.1
ping -I wlan2 -c 2 -W 2 192.168.8.1 || exit 1
echo CNC_VIRTUAL_IPV4_DATA_PASS

# Run the actual saved SDK ARM client against the same virtual AP/real server.
route del default dev lo || exit 1
route del default gw 192.168.8.1 dev wlan2 || exit 1
ifconfig wlan2 0.0.0.0 || exit 1
/qemu-arm -B 0x100000000 -cpu arm1176 -L /sdk /sdk/bin/busybox udhcpc -i wlan2 -f -n -q -t 3 -T 1 -s /lease.sh || exit 1
/gateway wlan2 | grep -q '^RESULT=0 ERROR=0 GATEWAY=192.168.8.1$' || exit 1
ping -I wlan2 -c 2 -W 2 192.168.8.1 || exit 1
echo CNC_VIRTUAL_SDK_ARM_DHCP_PASS
# The exact SDK client also succeeds when a bound hook exits 23. Preserve
# that evidence before fixing the manager's success criterion.
route del default gw 192.168.8.1 dev wlan2 || exit 1
ifconfig wlan2 0.0.0.0 || exit 1
/qemu-arm -B 0x100000000 -cpu arm1176 -L /sdk /sdk/bin/busybox udhcpc -i wlan2 -f -n -q -t 3 -T 1 -s /lease-fail.sh || exit 1
[ "$(cat /runconfig/sdk-hook-failed)" = failed ] || exit 1
/gateway wlan2 | grep -q '^RESULT=0 ERROR=0 GATEWAY=$' || exit 1
echo CNC_VIRTUAL_SDK_HOOK_FAILURE_IGNORED

# The real production ARM ticket/startup helper and event CLI run through the
# actual checked command daemon, SDK ARM DHCP client, and real network/FIFO.
mkdir -p /etc /cavium || exit 1
mkfifo /cavium/remotectl_pipe || exit 1
/ui-reader /cavium/remotectl_pipe >/runconfig/dhcp-ui.log &
ui_pid=$!
PATH=/sdk-tools:$PATH /command-daemon -d >/tmp/dhcp-daemon.log 2>&1 &
for attempt in 1 2 3 4 5; do
 [ -f /var/syscmd_flag ] && break
 sleep 1
done
[ -f /var/syscmd_flag ] || exit 1
/qemu-arm -B 0x100000000 -cpu arm1176 /dhcp-start-arm wlan2 >/tmp/dhcp-start.log 2>&1 || { cat /tmp/dhcp-start.log /tmp/dhcp-daemon.log; exit 1; }
cat /tmp/dhcp-start.log
grep -q '^DHCP_COMMAND_RESULT=0 ERROR=0 STATUS=0$' /tmp/dhcp-start.log || exit 1
grep -q '^DHCP_START_RESULT=0 ERROR=0 CLEANUPS=0 RETIRED=1$' /tmp/dhcp-start.log || exit 1
grep -q '^net_status 1$' /runconfig/dhcp-ui.log || exit 1
/gateway wlan2 | grep -q '^RESULT=0 ERROR=0 GATEWAY=192.168.8.1$' || exit 1
ping -I wlan2 -c 2 -W 2 192.168.8.1 || exit 1
grep -q '^search dsm232.test$' /etc/resolv.conf || exit 1
grep -q '^nameserver 192.168.8.1$' /etc/resolv.conf || exit 1
echo CNC_VIRTUAL_CHECKED_DHCP_PASS
before=$(grep -c '^net_status 1$' /runconfig/dhcp-ui.log)
kill -USR1 "$(cat /var/run/udhcpc.pid)" || exit 1
for attempt in 1 2 3 4 5 6 7 8 9 10; do
 after=$(grep -c '^net_status 1$' /runconfig/dhcp-ui.log)
 [ "$after" -gt "$before" ] && break
 sleep 1
done
[ "$after" -gt "$before" ] || exit 1
echo CNC_VIRTUAL_CHECKED_DHCP_RENEW_PASS
# Actual production ARM raw-ICMP monitor: refresh selected wlan2 gateway on
# each round, and retain the manager's normal 30-second post-round interval.
/qemu-arm -B 0x100000000 -cpu arm1176 /ping-arm wlan2 auto 2 30000 >/tmp/ping-arm.log 2>&1 || { cat /tmp/ping-arm.log; exit 1; }
cat /tmp/ping-arm.log
echo CNC_VIRTUAL_ARM_KEEPALIVE_PASS
echo CNC_SDK_DHCP_PROCESS_NAME
cat /proc/"$(cat /var/run/udhcpc.pid)"/comm
/qemu-arm -B 0x100000000 -cpu arm1176 /dhcp-start-arm --stop || exit 1
# A real filesystem configuration failure: resolver pathname is a directory.
# The SDK client still exits zero; the checked caller must reject its failed
# hook receipt and stop the owned daemon without notifying net_status 1.
rm -f /etc/resolv.conf || exit 1
mkdir /etc/resolv.conf || exit 1
ifconfig wlan2 0.0.0.0 || exit 1
before=$(grep -c '^net_status 1$' /runconfig/dhcp-ui.log)
if /qemu-arm -B 0x100000000 -cpu arm1176 /dhcp-start-arm wlan2 >/tmp/dhcp-failed.log 2>&1; then cat /tmp/dhcp-failed.log; exit 1; fi
cat /tmp/dhcp-failed.log
grep -q '^DHCP_COMMAND_RESULT=0 ERROR=0 STATUS=0$' /tmp/dhcp-failed.log || exit 1
grep -q '^DHCP_START_RESULT=-1 ERROR=5 CLEANUPS=1 RETIRED=1$' /tmp/dhcp-failed.log || exit 1
after=$(grep -c '^net_status 1$' /runconfig/dhcp-ui.log)
[ "$before" -eq "$after" ] || exit 1
grep -q '^dhcp_fail$' /runconfig/dhcp-ui.log || exit 1
# Observe the actual postcondition, including a late daemon PID publication.
sleep 1
for process in /proc/[0-9]*/comm; do
 name=$(cat "$process" 2>/dev/null)
 [ "$name" != udhcpc ] || { echo "DHCP_CLIENT_STILL_RUNNING=$process"; exit 1; }
done
echo CNC_VIRTUAL_CHECKED_DHCP_FAILURE_REJECTED

# Exercise the complete production ARM SDK manager in a fresh station netns
# and private runtime mounts. Its AP/router peer stays alive in the original
# namespace. Stop this station's old supplicant before moving its real wiphy.
/usr/sbin/wpa_cli -p /var/run/wpa_supplicant -i wlan2 terminate || exit 1
sleep 1
ifconfig wlan2 down || exit 1
/netns-station /manager-init.sh --manager || exit 1

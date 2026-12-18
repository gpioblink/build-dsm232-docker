#!/bin/sh
# Isolated Linux UML guest, three mac80211_hwsim radios. These are virtual
# associations and DHCP packets, never DSM232/AR6003 hardware validation.
exec </dev/console >/dev/console 2>&1
fail()
{
 echo CNC_VIRTUAL_WIFI_FAILED
 cat /tmp/neighbor.log /tmp/client.log 2>/dev/null
 poweroff -f
}
mount -t proc proc /proc || fail
mount -t sysfs sysfs /sys || fail
mkdir -p /runconfig /var/run /var/run/wpa_supplicant /tmp
/test-ap --seed || fail
ifconfig lo 127.0.0.1 up || fail
/usr/sbin/hostapd -t /neighbor.conf -B -P /var/run/neighbor.pid >/tmp/neighbor.log 2>&1 || fail
/usr/sbin/hostapd_cli -p /var/run/neighbor -i wlan0 status | grep -q '^state=ENABLED$' || fail
sleep 1
/test-ap --ap || fail
channel=$(sed -n 's/^channel=//p' /runconfig/softap.conf)
[ -n "$channel" ] && [ "$channel" != 6 ] || fail
/usr/sbin/hostapd_cli -p /var/run/hostapd -i wlan1 status | grep -q '^state=ENABLED$' || fail
ifconfig wlan0 192.168.9.1 up || fail
/bin/busybox udhcpd -f /manager-dhcpd.conf >/tmp/manager-peer-dhcp.log 2>&1 &
echo CNC_VIRTUAL_CHANNEL=$channel
echo CNC_VIRTUAL_AP_ENABLED
ssid=$(sed -n 's/^ssid=//p' /runconfig/softap.conf)
cat >/runconfig/client.conf <<CONFIG
ctrl_interface=/var/run/wpa_supplicant
network={
 ssid="$ssid"
 key_mgmt=NONE
}
CONFIG
cat >/manager-station.conf <<'MANAGER_CONF'
ctrl_interface=/var/run/wpa_supplicant
update_config=1
network={
 ssid="CNC-virtual-neighbor"
 psk="cnc232-virtual-test-password"
 key_mgmt=WPA-PSK
 proto=RSN
 pairwise=CCMP
}
MANAGER_CONF
/netns-station /station-init.sh || fail
# Private station mounts/PID files must leave the virtual router intact.
/usr/sbin/hostapd_cli -p /var/run/hostapd -i wlan1 status | grep -q '^state=ENABLED$' || fail
/usr/sbin/hostapd_cli -p /var/run/neighbor -i wlan0 status | grep -q '^state=ENABLED$' || fail
echo CNC_VIRTUAL_MANAGER_ROUTER_RETAINED
echo CNC_VIRTUAL_WIFI_PASS
poweroff -f

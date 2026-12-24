#!/rescue/busybox sh
# DHCP hook only for the player station. Never modify resolver/default routes.
umask 077
[ "$interface" = wlan0 ] || exit 1
case "$1" in
    bound|renew)
        case "$ip:$subnet" in :*|*:|*[!0-9.:]*) exit 1 ;; esac
        /rescue/busybox ifconfig wlan0 "$ip" netmask "$subnet" up || exit 1
        printf '%s\n' "$ip" > /run/wifi.lease.new &&
            /rescue/busybox mv /run/wifi.lease.new /run/wifi.lease ;;
    deconfig)
        /rescue/busybox rm -f /run/wifi.lease
        /rescue/busybox ifconfig wlan0 0.0.0.0 ;;
esac

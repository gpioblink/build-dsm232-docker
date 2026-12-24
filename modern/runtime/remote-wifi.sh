#!/rescue/busybox sh
# Single-interface, local remote control for the DSM-232 player.
# The SDK also has /dlink binaries with the same names. Use the new nl80211
# userspace and rescue BusyBox explicitly, including in the DHCP hook.
umask 077
unset LD_PRELOAD
export LC_ALL=C
export PATH=/usr/sbin:/usr/bin:/sbin:/bin
bb=/rescue/busybox
iw=/cavium/atheros/olca32/image/iw
ap_ip=192.168.8.1
wifi=/run/media-wifi
mode=starting
children=
lease=
persistence=untested
status()
{
    warning=$3
    if [ -z "$warning" ] && [ "$persistence" = unsaved ]; then
        warning="NAND save failed"
    fi
    printf '{"mode":"%s","ip":"%s","error":"%s","persistence":"%s"}\n' \
        "$1" "$2" "$warning" "$persistence" >/run/wifi.json.new &&
        $bb mv /run/wifi.json.new /run/wifi.json
}
screen()
{
    # The player watches for atomic replacement, even if its FIFO is not ready.
    printf '%s\n' "$@" > /run/media.screen.new && $bb mv /run/media.screen.new /run/media.screen
}
stop_radio()
{
    for p in $children; do kill "$p" 2>/dev/null; done
    for p in $children; do wait "$p" 2>/dev/null; done
    children=
    lease=
    $bb rm -f /run/wifi.lease "$wifi/sta.conf"
    $bb ifconfig wlan0 0.0.0.0 down
    "$iw" dev wlan0 set type managed
}
healthy()
{
    for p in $children; do kill -0 "$p" 2>/dev/null || return 1; done
    [ "$($bb cat /sys/class/net/wlan0/carrier 2>/dev/null)" = 1 ]
}
ap_config()
{
    # AR6003 can report AP started but stop beaconing if a broadcast
    # deauth (WMI_AP_SET_MLME) races the AP profile commit.
    cat > "$wifi/ap.conf" <<CONFIG
interface=wlan0
driver=nl80211
ctrl_interface=$wifi/hostapd
country_code=$country
ssid=$ap_name
hw_mode=g
channel=6
broadcast_deauth=0
wmm_enabled=1
ieee80211n=1
auth_algs=1
max_num_sta=5
wpa=2
wpa_key_mgmt=WPA-PSK
rsn_pairwise=CCMP
wpa_passphrase=$ap_key
CONFIG
    cat > "$wifi/dhcp.conf" <<CONFIG
interface wlan0
start 192.168.8.100
end 192.168.8.119
max_leases 20
lease_file $wifi/leases
pidfile $wifi/udhcpd.pid
option subnet 255.255.255.0
option router $ap_ip
option dns $ap_ip
option lease 1800
CONFIG
    : > "$wifi/leases"
    printf '* %s\n' "$ap_ip" > "$wifi/dns.conf"
}
start_ap()
{
    mode=ap
    status starting "" "$1"
    /usr/sbin/hostapd "$wifi/ap.conf" >/dev/null 2>&1 &
    children=$!
    i=0
    until healthy; do
        i=$((i+1))
        [ "$i" -lt 15 ] && kill -0 "$children" 2>/dev/null || return 1
        $bb sleep 1
    done
    $bb ifconfig wlan0 "$ap_ip" netmask 255.255.255.0 up || return 1
    $bb udhcpd -f -a 300 "$wifi/dhcp.conf" >/dev/null 2>&1 &
    children="$! $children"
    $bb dnsd -i "$ap_ip" -c "$wifi/dns.conf" -t 5 >/dev/null 2>&1 &
    children="$! $children"
    $bb sleep 1
    healthy || return 1
    status ap "$ap_ip" "$1"
    screen "Wi-Fi: $ap_name" "Password: $ap_key" "http://$ap_ip/" "PIN: $pin" "$1"
}
# Input is four lines, never shell code. Pass SSID as hex directly, and
# reject keys which could inject additional wpa_supplicant options.
sta_config()
{
    case "$ssid" in ''|*[!A-Fa-f0-9]*) return 1 ;; esac
    [ "${#ssid}" -le 64 ] && [ $((${#ssid} % 2)) = 0 ] || return 1
    case "$keyhex" in *[!A-Fa-f0-9]*) return 1 ;; esac
    [ "${#keyhex}" -le 128 ] || return 1
    network=$(printf '%s' "$ssid" | $bb xxd -r -p)
    [ $((${#network} * 2)) = "${#ssid}" ] || return 1
    case "$network" in *[[:cntrl:]]*) return 1 ;; esac
    key=$(printf '%s' "$keyhex" | $bb xxd -r -p)
    [ $((${#key} * 2)) = "${#keyhex}" ] || return 1
    case "$key" in *[!\ -~]*) return 1 ;; esac
    printf 'ctrl_interface=%s/wpa\nupdate_config=0\nnetwork={\nssid=%s\nscan_ssid=1\n' "$wifi" "$ssid"
    case "$security" in
        wpa2)
            printf 'key_mgmt=WPA-PSK\nproto=RSN\n'
            if [ "${#key}" = 64 ]; then
                case "$key" in *[!A-Fa-f0-9]*) return 1 ;; esac
                printf 'psk=%s\n' "$key"
            else
                [ "${#key}" -ge 8 ] || return 1
                # Feed the password on stdin only. The helper also emits a
                # commented cleartext password; keep only its derived PSK.
                psk=$(printf '%s\n' "$key" | /usr/sbin/wpa_passphrase "$network" 2>/dev/null |
                    $bb sed -n 's/^[[:space:]]psk=\([0-9a-f]*\)$/\1/p')
                [ "${#psk}" = 64 ] || return 1
                printf 'psk=%s\n' "$psk"
                unset psk
            fi ;;
        wep)
            case "${#key}" in
                5|13) key=$keyhex ;;
                10|26) case "$key" in *[!A-Fa-f0-9]*) return 1 ;; esac ;;
                *) return 1 ;;
            esac
            printf 'key_mgmt=NONE\nwep_key0=%s\nwep_tx_keyidx=0\nauth_alg=OPEN SHARED\n' "$key" ;;
        open) [ -z "$key" ] || return 1; printf 'key_mgmt=NONE\n' ;;
        *) return 1 ;;
    esac
    printf '}\n'
}
station_address()
{
    lease=$($bb cat /run/wifi.lease)
    status sta "$lease" ""
    screen "Wi-Fi connected" "http://$lease/" "PIN: $pin"
}
start_sta()
{
    mode=sta
    status connecting "" ""
    screen "Connecting to Wi-Fi..."
    $bb ifconfig wlan0 up || return 1
    /usr/sbin/wpa_supplicant -i wlan0 -D nl80211 -c "$wifi/sta.conf" >/dev/null 2>&1 &
    children=$!
    i=0
    until /usr/sbin/wpa_cli -p "$wifi/wpa" -i wlan0 status 2>/dev/null | $bb grep -q '^wpa_state=COMPLETED$'; do
        i=$((i+1))
        [ "$i" -lt 25 ] && kill -0 "$children" 2>/dev/null || return 1
        $bb sleep 1
    done
    $bb udhcpc -f -n -i wlan0 -t 4 -T 3 -s /usr/sbin/remote-wifi-dhcp.sh >/dev/null 2>&1 &
    children="$! $children"
    i=0
    until [ -s /run/wifi.lease ]; do
        i=$((i+1))
        [ "$i" -lt 15 ] && healthy || return 1
        $bb sleep 1
    done
    station_address
}
reset_ap()
{
    stop_radio
    if ! start_ap "$1"; then
        stop_radio
        mode=error
        status error "" "AP startup failed"
        screen "Wi-Fi startup failed"
    fi
}
# Treat the boot profile as untrusted data. The exact byte count rejects
# trailing rows, embedded NULs ignored by the shell and truncated lines.
read_profile()
{
    bytes=$($bb wc -c < "$1") || return 1
    [ "$bytes" -le 203 ] || return 1
    {
        IFS= read -r target && IFS= read -r ssid &&
            IFS= read -r keyhex && IFS= read -r security
    } < "$1" || return 1
    [ "$bytes" -eq $((${#target} + ${#ssid} + ${#keyhex} + ${#security} + 4)) ] || return 1
    case "$target" in
        ap) [ -z "$ssid$keyhex" ] && [ "$security" = open ] ;;
        sta) sta_config > "$wifi/next" ;;
        *) return 1 ;;
    esac
}
save_profile()
{
    persistence=pending
    status "$mode" "${lease:-$ap_ip}" ""
    $bb rm -f /run/wifi.saved /run/wifi.unsaved
    persistence=unsaved
    if $bb mv "$wifi/request" /run/wifi.save; then
        attempts=0
        while [ "$attempts" -lt 10 ]; do
            $bb sleep 1
            [ ! -f /run/wifi.unsaved ] || break
            if [ -f /run/wifi.saved ]; then
                persistence=saved
                break
            fi
            attempts=$((attempts+1))
        done
    fi
    status "$mode" "${lease:-$ap_ip}" ""
}
apply_profile()
{
    if ! read_profile "$wifi/request"; then
        if [ "$1" = boot ]; then
            reset_ap "Invalid Wi-Fi settings"
        else
            status "$mode" "${lease:-$ap_ip}" "Invalid Wi-Fi settings"
        fi
        return
    fi
    if [ "$target" = sta ]; then
        stop_radio
        if ! $bb mv "$wifi/next" "$wifi/sta.conf" || ! start_sta; then
            reset_ap "Connection failed"
            return
        fi
    else
        reset_ap ""
        [ "$mode" = ap ] || return
    fi
    if [ "$1" = user ]; then
        save_profile
    else
        persistence=loaded
        status "$mode" "${lease:-$ap_ip}" ""
    fi
}
request()
{
    apply_profile "$1"
    unset key keyhex network psk
    $bb rm -f "$wifi/request" "$wifi/next"
}
boot_profile()
{
    attempts=0
    while [ ! -f /run/boot-ready ] && [ "$attempts" -lt 8 ]; do
        $bb sleep 1
        attempts=$((attempts+1))
    done
    if [ -f /run/force-ap ]; then
        persistence=bypassed
    elif [ -f /run/boot-ready ] && [ -f /run/wifi.boot ] &&
            $bb mv /run/wifi.boot "$wifi/request"; then
        request boot
        return
    fi
    $bb rm -f /run/wifi.boot
    start_ap "" || reset_ap ""
}
main()
{
    $bb mkdir -p "$wifi" || return 1
    status starting "" ""
    . /cavium/setup-wlan.sh || return 1
    [ "$interface" = wlan0 ] || return 1
    ap_name="G-Player-$($bb cat /sys/class/net/wlan0/address | $bb tr -d : | $bb cut -c 9-12)"
    ap_key=$($bb hexdump -n8 -e '8/1 "%02x"' /dev/random)
    [ "${#ap_key}" = 16 ] || return 1
    pin=$($bb cat /run/media.pin)
    [ -n "$pin" ] || return 1
    ap_config || return 1
    trap 'stop_radio; exit 0' TERM INT
    boot_profile
    missed=0
    while $bb sleep 1; do
        if [ -s /run/wifi.request ] && $bb mv /run/wifi.request "$wifi/request"; then
            request user
            missed=0
        elif healthy && { [ "$mode" = ap ] || [ -s /run/wifi.lease ]; }; then
            missed=0
            if [ "$mode" = sta ] && [ "$lease" != "$($bb cat /run/wifi.lease)" ]; then
                station_address
            fi
        else
            missed=$((missed+1))
            if [ "$missed" -ge 30 ]; then
                reset_ap "Wi-Fi disconnected"
                missed=0
            fi
        fi
    done
}
if ! main; then
    status error "" "Wi-Fi initialization failed"
    screen "Wi-Fi initialization failed"
    exit 1
fi

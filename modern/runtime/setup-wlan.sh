#!/bin/sh
# Current-kernel driver loading; source this from the SDK startup scripts.
# Never load the SDK's old ar6000/compat modules into the new kernel.
cnc_setup_wifi()
{
    firmware=/lib/firmware/ath6k/AR6003/hw2.1.1
    mac=$(/dlink/env get wifiaddr) || return 1
    country=$(/dlink/env get country) || return 1
    case "$country" in
        US) calibration=us ;;
        GB) calibration=gb ;;
        JP) calibration=jp ;;
        *) echo "Factory country is missing or unsupported: $country" >&2; return 1 ;;
    esac
    if [ ! -d /sys/module/ath6kl_sdio ]; then
        temporary="$firmware/.bdata.$$"
        /usr/sbin/cnc1800l-wifi-boarddata "$firmware/bdata_$calibration.bin" "$mac" "$temporary" || return 1
        if ! mv -f "$temporary" "$firmware/bdata.bin"; then
            rm -f "$temporary"
            return 1
        fi
        /sbin/modprobe ath6kl_sdio || return 1
    fi
    count=0
    while [ ! -d /sys/class/net/wlan0 ] && [ ! -d /sys/class/net/wlan1 ]; do
        count=$((count + 1))
        if [ "$count" -ge 10 ]; then
            echo "ath6kl did not create a WLAN interface; see dmesg" >&2
            return 1
        fi
        sleep 1
    done
    interface=wlan0
    if [ -d /sys/class/net/wlan1 ]; then
        if [ -d /sys/class/net/wlan0 ]; then
            echo "Expected one ath6kl interface for the shipped firmware" >&2
            return 1
        fi
        interface=wlan1
    fi
    actual=$(cat "/sys/class/net/$interface/address") || return 1
    expected=$(echo "$mac" | tr 'A-F' 'a-f')
    if [ "$actual" != "$expected" ]; then
        echo "Factory MAC does not match the driver MAC: $actual" >&2
        return 1
    fi
    /cavium/atheros/olca32/image/iw reg set "$country" || return 1
    # fw-3.bin has no VIF_MAX element: ath6kl permits one interface. wlanmgr
    # renames that interface for STA/AP use; a second add would always fail.
    if [ "$interface" = wlan0 ]; then
        /cavium/atheros/olca32/image/iw dev wlan0 set power_save off || return 1
        /sbin/ifconfig wlan0 up || return 1
    fi
    echo "ath6kl initialized with factory calibration/MAC; association has not been tested."
}
cnc_setup_wifi

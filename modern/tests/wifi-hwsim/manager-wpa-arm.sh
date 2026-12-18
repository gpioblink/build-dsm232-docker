#!/bin/sh
# Exact deployed static ARM supplicant. The alias and guest basename retain
# wpa_supplicant's native process name for the unchanged owned-PID guard.
export DSM232_QEMU_NL80211=1
exec /manager-exec/wpa_supplicant -B 0x100000000 -cpu arm1176 /manager-arm-bin/wpa_supplicant "$@"

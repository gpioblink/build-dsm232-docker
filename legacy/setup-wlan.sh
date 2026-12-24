#!/rescue/busybox sh
# SDK 0.2 uses one SDIO device with separate station and AP interfaces.
export WORKAREA=/cavium/atheros/olca31
export IMAGEPATH=$WORKAREA/image
export ATH_PLATFORM=SANDGATEII_ARM-SDIO
export HOST_PLAT_SETUP_SCRIPT=$IMAGEPATH/plat_$ATH_PLATFORM.sh
export EEPROM=$IMAGEPATH/AR6000_calibration.bin
export LD_LIBRARY_PATH=/usr/lib:/lib
wifiaddr=$(/dlink/env get wifiaddr) || return 1
country=$(/dlink/env get country) || return 1
echo "$wifiaddr" | grep -Eq '^([a-fA-F0-9]{2}:){5}[a-fA-F0-9]{2}$' || return 1
case "$country" in
    US) reg=0xc348; band=us ;;
    GB) reg=0xc33a; band=gb ;;
    JP) reg=0xc188; band=jp ;;
    *) return 1 ;;
esac
if ! test -d /sys/module/ar6000; then
    cp "$IMAGEPATH/bdata_$band.bin" "$EEPROM" || return 1
    "$WORKAREA/host/support/loadAR6000.sh" --mode sta,ap --setreg "$reg" -i wlan0 --setmac "$wifiaddr" || return 1
    sleep 1
    "$IMAGEPATH/wmiconfig" -i wlan1 --setcountry "$country" || return 1
    "$IMAGEPATH/wmiconfig" -i wlan0 --scan --maxact=105 --pas=105 --bg=0xffff --scanctrlflags 1 1 1 0 0 1
    "$IMAGEPATH/wmiconfig" -i wlan0 --power maxperf
    "$IMAGEPATH/wmiconfig" -i wlan1 --power maxperf
    "$IMAGEPATH/wmiconfig" -i wlan0 --setbmissbeacons 50
fi
test -d /sys/class/net/wlan0 && test -d /sys/class/net/wlan1 || return 1
interface=wlan0

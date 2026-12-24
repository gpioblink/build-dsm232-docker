#!/bin/bash
set -eu
script=$PWD/set-viewport.sh
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
cd "$tmp"
mkfifo nethd_to_avdp_pipe
exec 3<>nethd_to_avdp_pipe
uname() { echo 2.6.32.45-SDK-0.7; }
pidof() { [ "$1" != wfd_rtsp ]; }
sleep() { :; }
devmem() {
    [ "$#" = 2 ] && [ "$2" = 32 ] || return 1
    case "$1" in
        0xb1800344) echo "$width" ;;
        0xb1800348) echo 0x02D002EE ;;
        *) return 1 ;;
    esac
}
width=0x05000672
(. "$script")
read -r -t 1 msg <&3
[ "$msg" = 'set tv_resolution 5' ]
width=0x07800898
if (. "$script"); then exit 1; fi
width=0x05000672
sleep() { width=0x07800898; }
if (. "$script"); then exit 1; fi
pidof() { return 0; }
if (. "$script"); then exit 1; fi
if read -r -t 0.2 msg <&3; then exit 1; fi

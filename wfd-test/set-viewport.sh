#!/bin/sh
# DSM-232 running the DSM-260 SDK RAM image. Run from /cavium before RTSP.
set -eu
fail() { echo "viewport: $*" >&2; exit 1; }
[ "$(uname -r)" = 2.6.32.45-SDK-0.7 ] || fail "unexpected SDK"
[ -p nethd_to_avdp_pipe ] || fail "missing control FIFO"
pidof relay >/dev/null && pidof avDataPath >/dev/null || fail "receiver not ready"
if pidof wfd_rtsp >/dev/null; then fail "stop RTSP first"; fi

# OUTIF1_X_SIZE and OUTIF1_Y_SIZE. Read only, including blanking totals.
timing() {
    x=$(devmem 0xb1800344 32) || return 1
    y=$(devmem 0xb1800348 32) || return 1
    printf '%s/%s\n' "$x" "$y"
}
first=$(timing) || fail "cannot read timing"
sleep 1
second=$(timing) || fail "cannot read timing"
[ "$first" = "$second" ] || fail "output changing"
case "$first" in
    0x05000672/0x02[Dd]002[Ee][Ee]) mode=5 ;;
    *) fail "untested HDMI timing $first" ;;
esac
printf 'set tv_resolution %s\n' "$mode" >nethd_to_avdp_pipe
echo "viewport: $first -> $mode"

#!/rescue/busybox sh
# Run as PID 1 after /init mounted the RAM-backed diagnostic environment.
# BusyBox init owns child sessions, reaping and one-shell respawn tracking.
bb=/rescue/busybox
mode=${1:-rescue}
case "$mode" in
    gui|rescue|media) ;;
    *) echo 'Unknown diagnostic start mode' >&2; exit 1 ;;
esac
$bb mkdir -p /etc /tmp/gcluster-check || exit 1
# This is the initramfs /etc only. The vendor branch never enters this helper
# and retains its original inittab/startup behavior.
{
    case "$mode" in
        gui) printf '%s\n' '::once:/usr/sbin/run-gcluster' ;;
        media) printf '%s\n' '::once:/usr/sbin/start-usb-media' ;;
    esac
    # A leading dash asks init to assign the real serial controlling tty;
    # -i makes interactivity explicit rather than inferring it from /dev/console.
    printf '%s\n' 'ttyS0::respawn:-/rescue/busybox sh -i'
    printf '%s\n' '::ctrlaltdel:/rescue/busybox reboot'
    printf '%s\n' '::shutdown:/rescue/busybox umount -a -r'
} >/etc/inittab || exit 1
exec "$bb" init

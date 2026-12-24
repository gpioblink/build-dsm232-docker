#!/rescue/busybox sh
exec </dev/null >/dev/null 2>&1
umask 077
/rescue/busybox ifconfig lo 127.0.0.1 up
/usr/sbin/remote-http &
(
    while [ ! -s /run/media.pin ]; do /rescue/busybox sleep 1; done
    exec /usr/sbin/remote-wifi.sh
) &
log_dir=/tmp/usb-media-log
# Keep the current 128 KiB log and two rotations in tmpfs.
if /rescue/busybox mkdir -p "$log_dir" &&
   printf 's131072\nn2\n' >"$log_dir/config" &&
   /rescue/busybox ln -sfn "$log_dir/current" /tmp/usb-media.log; then
    exec /usr/sbin/usb-media-player "$log_dir"
fi
exec /usr/sbin/usb-media-player

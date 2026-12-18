#!/native/busybox sh
exec </dev/console >/dev/console 2>&1
/native/busybox mount -t proc proc /proc
/native/busybox mount -t sysfs sysfs /sys
/native/busybox mount -t devtmpfs devtmpfs /dev
/native/busybox mkdir -p /proc/sys/fs/binfmt_misc
/native/busybox mount -t binfmt_misc binfmt_misc /proc/sys/fs/binfmt_misc
/usr/sbin/console-probe register || /native/busybox poweroff -f
# UML has tty0. Alias the production serial path to that real kernel tty;
# session/foreground-group ioctls are still performed by the real kernel.
/qemu-arm -B 0x100000000 -cpu arm1176 /rescue/busybox ln -s /dev/tty0 /dev/ttyS0
export PS1='DSM_TEST# '
exec /production-init

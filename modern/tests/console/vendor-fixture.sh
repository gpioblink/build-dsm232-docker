#!/rescue/busybox sh
# Check only the unchanged vendor dispatch and original inittab contents.
if /rescue/busybox cmp -s /etc/inittab /fixtures/vendor-inittab; then
    printf 'DSM_VENDOR_INITTAB_PRESERVED\n'
else
    printf 'DSM_VENDOR_INITTAB_FAILED\n'
fi
/native/busybox poweroff -f

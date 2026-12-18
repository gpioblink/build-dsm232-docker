#!/rescue/busybox sh
# One real GUI startup attempt, independent of the diagnostic serial shell.
bb=/rescue/busybox
log=/tmp/gcluster-check
$bb mkdir -p "$log" || exit 1
$bb rm -f "$log/startup.exit"
{
    "$bb" sh /usr/sbin/start-gcluster </dev/null
    result=$?
    printf '%s\n' "$result" >"$log/startup.exit"
    echo "start-gcluster helper exited with status $result; inspect $log"
} 2>&1 | "$bb" tee "$log/startup-console.log"
tee_result=$?
# A pipeline's status is tee's, not the GUI helper's. Preserve the actual
# helper result without manufacturing readiness or application success.
[ -r "$log/startup.exit" ] || exit 1
read -r result <"$log/startup.exit"
case "$result" in ''|*[!0-9]*) exit 1 ;; esac
[ "$result" -eq 0 ] || exit "$result"
exit "$tee_result"

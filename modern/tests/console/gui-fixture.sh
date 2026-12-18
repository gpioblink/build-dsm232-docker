#!/rescue/busybox sh
# Explicit blocking workload fixture, not a simulated successful GUI.
printf '%s\n' "$$" >/tmp/gui-fixture.pid
printf 'run\n' >>/tmp/gui-fixture-runs
printf 'DSM_GUI_FIXTURE_BLOCKED\n'
while [ ! -e /tmp/release-gui-fixture ]; do /rescue/busybox sleep 1; done
printf 'DSM_GUI_FIXTURE_RELEASED\n'
exit 23

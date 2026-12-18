# Diagnostic serial supervision test

`docker compose run --rm --no-deps test-serial-console` executes the production
ARM `/init`, diagnostic init generator, GUI wrapper, static BusyBox init and
interactive ash via ARM1176 QEMU in isolated Linux UML. UML's actual tty0 is
aliased to the board's ttyS0 pathname. Native observers use real controlling-tty
and foreground-process-group ioctls, terminal signals, fork/reparent/wait state
and `/proc` rather than replacing those kernel interfaces.

The GUI body is an explicit test workload which blocks until released and then
returns 23. This tests independent console availability and actual exit-status
logging without asserting that the board GUI started. The real GUI-startup
wrapper tees its output to the tty and RAM log. The test also invokes that
wrapper directly in a child and checks its actual exit status, so tee's zero
status cannot hide the producer's failure.

GUI and rescue boots exercise a responsive interactive shell, interrupting an
actually started foreground job which execs ARM BusyBox sleep60, orphan reaping
by PID1, and exactly one replacement interactive shell after exit. GUI additionally
exercises Ctrl-Z/jobs/fg/Ctrl-C while its startup helper is blocked. Rescue must
not launch the GUI body. The vendor branch dispatches a fixture in place of the
SDK init and verifies that the built SDK inittab was not changed; it does not boot
the vendor OS in UML. No physical UART, HDMI, SPI, Wi-Fi or GUI success is claimed.

Evidence and source hashes are saved to `runtime/reports/serial-console.json`;
full per-mode logs and the UML kernel/config are in `runtime/serial-console-test/`.

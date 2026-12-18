#!/bin/sh
# Execute the exact production static ARM helper in this x86 UML guest.
exec /qemu-arm -B 0x100000000 -cpu arm1176 /dhcp-event-arm "$@"

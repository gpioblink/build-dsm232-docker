#!/bin/sh
# The actual saved SDK client, translated as ARM code inside the UML guest.
exec /sdk-exec/udhcpc -B 0x100000000 -cpu arm1176 -L /sdk /sdk/sbin/udhcpc "$@"

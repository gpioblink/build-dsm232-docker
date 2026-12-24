#!/bin/bash
set -eu
cd /obj
cc -O2 -Wall -Wextra -Werror modern/tests/media/usb-player.c -o usb-player-test
./usb-player-test /obj/rootfs

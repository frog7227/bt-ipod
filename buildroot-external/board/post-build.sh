#!/bin/sh
# Runs before the root file system image is made.
set -eu
TARGET=$1

# our own rcS starts what is needed, in parallel where possible
find "$TARGET/etc/init.d" -type f ! -name rcS -delete

mkdir -p "$TARGET/boot" "$TARGET/data" "$TARGET/log" "$TARGET/var/lib/bluetooth" \
	"$TARGET/var/lib/bluealsa" "$TARGET/var/lib/ipod-bt"

# firmware for Bluetooth chips of other boards
find "$TARGET/lib/firmware" -name 'BCM4345*' -delete 2>/dev/null || true

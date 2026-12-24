#!/bin/bash
# Boots an SD card image in QEMU, which has neither the Bluetooth chip nor
# somebody on the USB port, and shows what it has logged.
#   usage: boot-image.sh <image.img or .img.xz> <zerow|zero2w>
#   needs: qemu-system-arm mtools xz-utils
set -eu
IMG=$1 BOARD=$2
T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT
case $IMG in
*.xz) xz -dc "$IMG" > "$T/sd.img" ;;
*) cp "$IMG" "$T/sd.img" ;;
esac
# QEMU wants a power of two
truncate -s 256M "$T/sd.img"
part() { # offset of partition $1
	echo "$T/sd.img@@$(($(od -An -tu4 -j$((454 + ($1 - 1) * 16)) -N4 "$T/sd.img") * 512))"
}
BOOT=$(part 1) LOG=$(part 4)
case $BOARD in
zerow) MACHINE=raspi0 DTB=bcm2708-rpi-zero-w.dtb UART=0x20201000 ;;
zero2w) MACHINE=raspi2b DTB=bcm2710-rpi-zero-2-w.dtb UART=0x3f201000 ;;
esac
mcopy -i "$BOOT" ::zImage "::$DTB" "$T/"
# The power controller is not emulated completely
timeout "${WAIT:-50}" qemu-system-arm -M $MACHINE -kernel "$T/zImage" -dtb "$T/$DTB" \
	-drive "file=$T/sd.img,if=sd,format=raw" -display none -monitor none \
	-serial "file:$T/serial" -no-reboot \
	-append "root=/dev/mmcblk0p2 rootfstype=squashfs ro rootwait earlycon=pl011,mmio32,$UART keep_bootcon panic=1 initcall_blacklist=bcm2835_power_driver_init" \
	>/dev/null 2>&1 || true
if mcopy -i "$LOG" "::ipod-bt-*.log" "$T/"; then cat "$T"/ipod-bt-*.log
else echo "FAIL no log"; tail -n 30 "$T/serial"; fi

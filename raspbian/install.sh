#!/bin/bash
# Installs ipod-bt on Raspberry Pi OS Trixie, or updates it. Everything is
# compiled already (see cross-build.sh), this only copies it.
#
#   sudo bash install.sh
#   sudo bash install.sh uninstall
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
TOP=$(dirname "$HERE")
VERSION=$(tr -d '\r\n' < "$TOP/VERSION")
ARCH=$(dpkg --print-architecture)
BIN=$HERE/prebuilt/$ARCH
CONFIG=/boot/firmware/config.txt
[ -e $CONFIG ] || CONFIG=/boot/config.txt
[ "$(id -u)" = 0 ] || { echo "run this with sudo"; exit 1; }

step() { echo; echo "=== $*"; }

remove_modules() {
	local old
	for old in /usr/src/ipod-gadget-*; do
		[ -d "$old" ] || continue
		dkms remove "ipod-gadget/${old##*/ipod-gadget-}" --all >/dev/null 2>&1 || true
		rm -rf "$old"
	done
	rm -f /lib/modules/*/updates/g_ipod_{audio,hid,gadget}.ko
}

if [ "${1:-}" = uninstall ]; then
	systemctl disable --now ipod-bt ipod-gadget 2>/dev/null || true
	remove_modules
	rm -f /etc/systemd/system/ipod-{bt,gadget}.service \
		/usr/local/bin/{ipod-bt,bluealsad,bluealsa-aplay} \
		/usr/local/sbin/ipod-gadget-load \
		/usr/share/dbus-1/system.d/org.bluealsa.conf
	sed -i '/^# ipod-bt: begin/,/^# ipod-bt: end/d' "$CONFIG"
	sed -i '/^# ipod-bt: begin/,/^# ipod-bt: end/d' /etc/bluetooth/main.conf
	depmod
	systemctl daemon-reload
	echo "Removed. /etc/ipod-bt.conf and /var/lib/ipod-bt are still there."
	exit 0
fi

[ -d "$BIN" ] || { echo "No programs for $ARCH in $HERE/prebuilt. Use the package ipod-bt-*-raspbian.tar.gz, or run cross-build.sh on a PC."; exit 1; }
(cd "$BIN" && sha256sum --quiet -c SHA256SUMS)

step "Packages"
export DEBIAN_FRONTEND=noninteractive
apt-get update -q
apt-get install -y -q --no-install-recommends dkms bluez rfkill libasound2t64 \
	libbluetooth3 libdbus-1-3 libglib2.0-0t64 libsbc1 libsamplerate0 libopenaptx0

step "Kernel modules"
systemctl stop ipod-bt ipod-gadget 2>/dev/null || true
remove_modules
for dir in "$BIN"/modules/*; do
	kernel=${dir##*/}
	[ -d "/lib/modules/$kernel" ] || continue
	echo "$kernel"
	install -d "/lib/modules/$kernel/updates"
	install -m 644 "$dir"/*.ko "/lib/modules/$kernel/updates/"
	depmod "$kernel"
done
# DKMS compiles them for the kernels of later updates, a few minutes each
dir=/usr/src/ipod-gadget-$VERSION
mkdir -p "$dir"
cp "$TOP"/ipod-gadget/gadget/{Makefile,*.c,*.h} "$dir/"
sed "s/@VERSION@/$VERSION/" "$HERE/dkms.conf" > "$dir/dkms.conf"
dkms add "ipod-gadget/$VERSION" >/dev/null
if [ ! -e "/lib/modules/$(uname -r)/updates/g_ipod_gadget.ko" ]; then
	echo "Not compiled for the kernel $(uname -r) yet, doing it here"
	[ -e "/lib/modules/$(uname -r)/build/Makefile" ] ||
		apt-get install -y -q "linux-headers-$(uname -r)"
	dkms install --force "ipod-gadget/$VERSION" -k "$(uname -r)"
fi

step "Programs"
install -m 755 "$BIN"/{ipod-bt,bluealsad,bluealsa-aplay} /usr/local/bin/
install -m 644 "$BIN/org.bluealsa.conf" /usr/share/dbus-1/system.d/
install -d -m 700 /var/lib/bluealsa
install -m 755 "$HERE/ipod-gadget-load" /usr/local/sbin/ipod-gadget-load
install -m 644 "$HERE"/ipod-{bt,gadget}.service /etc/systemd/system/
for prog in bluealsad bluealsa-aplay; do
	/usr/local/bin/$prog --version >/dev/null || {
		echo "$prog does not run on this version of Raspberry Pi OS"; exit 1; }
done
[ -e /etc/ipod-bt.conf ] || tr -d '\r' < "$TOP/ipod-bt.conf" > /etc/ipod-bt.conf
# a phone that has forgotten us may pair again, ipod-bt decides
if ! grep -q "^JustWorksRepairing" /etc/bluetooth/main.conf; then
	cp /etc/bluetooth/main.conf /etc/bluetooth/main.conf.before-ipod-bt
	sed -i 's/^\[General\]/&\n# ipod-bt: begin\nJustWorksRepairing = confirm\n# ipod-bt: end/' /etc/bluetooth/main.conf
	systemctl restart bluetooth
fi
# would grab the audio connection
systemctl disable --now bluealsa bluealsa-aplay bluealsad 2>/dev/null || true
systemctl daemon-reload
systemctl enable ipod-gadget ipod-bt

if ! grep -q '^# ipod-bt: begin' "$CONFIG"; then
	cp "$CONFIG" "$CONFIG.before-ipod-bt"
	printf '\n# ipod-bt: begin\n[all]\ndtoverlay=dwc2,dr_mode=peripheral\n# ipod-bt: end\n' >> "$CONFIG"
fi

if command -v wireplumber >/dev/null; then
	echo
	echo "NOTE: PipeWire is installed (desktop version). It also wants to play"
	echo "Bluetooth audio, better use Raspberry Pi OS Lite."
fi
step "Done. Reboot to start it: sudo reboot"

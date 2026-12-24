#!/bin/sh
# Builds the SD card images. "setup-build-host.sh images" installs
# what it needs.
#
#   ./build-image.sh [zerow] [zero2w]       default: both
#
# BUILD_DIR   where to build, default ~/ipod-bt-build. Must not be a Windows
#             share, and takes about 6 GB for each image.
set -eu
HERE=$(cd "$(dirname "$0")" && pwd)
BUILD_DIR=${BUILD_DIR:-$HOME/ipod-bt-build}
BR=buildroot-2025.02.21
BR_SHA256=9a540c5bd17ebeddcf4317bd394d04336ce127715f90925b86337fe73461406a
VERSION=$(cat "$HERE/VERSION")
[ $# -gt 0 ] || set -- zerow zero2w

mkdir -p "$BUILD_DIR" "$HERE/dist"
if [ ! -d "$BUILD_DIR/$BR" ]; then
	cd "$BUILD_DIR"
	[ -e "$BR.tar.gz" ] || wget -nv -O "$BR.tar.gz" "https://buildroot.org/downloads/$BR.tar.gz"
	echo "$BR_SHA256  $BR.tar.gz" | sha256sum -c
	tar xzf "$BR.tar.gz"
	cd "$HERE"
fi
export BR2_DL_DIR="${BR2_DL_DIR:-$BUILD_DIR/dl}"

for board in "$@"; do
	out=$BUILD_DIR/$board
	make -C "$BUILD_DIR/$BR" O="$out" BR2_EXTERNAL="$HERE/buildroot-external" \
		"ipodbt_${board}_defconfig"
	# these come from this directory, always take the current state
	for pkg in ipod-bt-local ipod-gadget-local bluealsa5-5.0.0 bluez5_utils-5.79; do
		[ ! -d "$out/build/$pkg" ] || make -C "$out" "${pkg%-*}-dirclean"
	done
	make -C "$out"
	img=ipod-bt-$VERSION-$board.img
	cp "$out/images/sdcard.img" "$BUILD_DIR/$img"
	xz -T0 -f "$BUILD_DIR/$img"
	mv "$BUILD_DIR/$img.xz" "$HERE/dist/"
	echo "=== dist/$img.xz"
done

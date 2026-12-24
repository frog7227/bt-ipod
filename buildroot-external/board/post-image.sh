#!/bin/bash
# Puts the SD card image together.
set -e
BOARD_DIR=$(dirname "$0")
PROJECT=$BOARD_DIR/../..
FW=$BINARIES_DIR/rpi-firmware

cp "$PROJECT/ipod-bt.conf" "$FW/ipod-bt.conf"
# Windows editors
sed -i 's/$/\r/' "$FW/ipod-bt.conf"

# only the overlays config.txt refers to
find "$FW/overlays" -type f ! -name dwc2.dtbo ! -name disable-wifi.dtbo \
	! -name miniuart-bt.dtbo ! -name overlay_map.dtb -delete

FILES=()
for i in "$BINARIES_DIR"/*.dtb "$FW"/*; do
	FILES+=("${i#"$BINARIES_DIR"/}")
done
FILES+=(zImage)
LIST=$(printf '\\t\\t\\t"%s",\\n' "${FILES[@]}")
sed "s|#BOOT_FILES#|$LIST|" "$BOARD_DIR/genimage.cfg.in" > "$BINARIES_DIR/genimage.cfg"

ROOTPATH_TMP=$(mktemp -d)
trap 'rm -rf "$ROOTPATH_TMP"' EXIT
rm -rf "$BUILD_DIR/genimage.tmp"
genimage --rootpath "$ROOTPATH_TMP" --tmppath "$BUILD_DIR/genimage.tmp" \
	--inputpath "$BINARIES_DIR" --outputpath "$BINARIES_DIR" \
	--config "$BINARIES_DIR/genimage.cfg"

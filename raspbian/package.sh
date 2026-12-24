#!/bin/bash
# Packs the installer for Raspberry Pi OS with everything cross-build.sh has
# compiled: dist/ipod-bt-<version>-raspbian.tar.gz
set -euo pipefail
cd "$(dirname "$0")/.."
VERSION=$(cat VERSION)
for arch in armhf arm64; do
	(cd "raspbian/prebuilt/$arch" && sha256sum --quiet -c SHA256SUMS) ||
		{ echo "raspbian/prebuilt/$arch is missing or damaged, run raspbian/cross-build.sh"; exit 1; }
	grep -qaF "$VERSION" "raspbian/prebuilt/$arch/ipod-bt" ||
		{ echo "raspbian/prebuilt/$arch is not version $VERSION, run raspbian/cross-build.sh"; exit 1; }
done
mkdir -p dist
NAME=ipod-bt-$VERSION-raspbian
tar czf "dist/$NAME.tar.gz" --owner=0 --group=0 --transform "s,^,$NAME/," \
	README.md LICENSE VERSION ipod-bt.conf ipod-gadget \
	raspbian/{install.sh,dkms.conf,ipod-bt.service,ipod-gadget.service,ipod-gadget-load,prebuilt}
echo "=== dist/$NAME.tar.gz"

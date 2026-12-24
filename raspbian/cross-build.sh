#!/bin/bash
# Compiles everything install.sh needs on a fast PC, so that the Pi does not
# have to. Result: raspbian/prebuilt/{armhf,arm64}/
#
#   ./cross-build.sh [armhf] [arm64]
#     armhf   32 bit Raspberry Pi OS: Zero W and Zero 2 W
#     arm64   64 bit Raspberry Pi OS: Zero 2 W
#
# "setup-build-host.sh raspbian" installs what it needs.
#
# WORK      where to build, default ~/ipod-bt-build/raspbian
# ARMV6_TC  compiler for the ARMv6 of the Zero W, by default the one that
#           build-image.sh has set up. That of Debian and Ubuntu makes ARMv7
#           programs, which crash on a Zero W.
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
TOP=$(dirname "$HERE")
WORK=${WORK:-$HOME/ipod-bt-build/raspbian}
ARMV6_TC=${ARMV6_TC:-$HOME/ipod-bt-build/zerow/host/bin}
SUITE=trixie
KEYS=/usr/share/keyrings
[ $# -gt 0 ] || set -- armhf arm64
case " $* " in *" armhf "*)
	[ -x "$ARMV6_TC/arm-linux-gcc.br_real" ] || {
		echo "no compiler for the Zero W in $ARMV6_TC, run build-image.sh zerow first"; exit 1; } ;;
esac
mkdir -p "$WORK"

sysroot() { # the libraries and kernel headers of Raspberry Pi OS
	[ ! -e "$R/.complete" ] || return 0
	local inc=libasound2-dev,libbluetooth-dev,libdbus-1-dev,libglib2.0-dev
	inc=$inc,libsbc-dev,libsamplerate0-dev,libopenaptx-dev,libc6-dev
	inc=$inc,libgcc-14-dev,libstdc++-14-dev
	local main
	if [ "$ARCH" = armhf ]; then
		main="deb [signed-by=$KEYS/raspbian-archive-keyring.gpg] http://raspbian.raspberrypi.com/raspbian/ $SUITE main contrib non-free rpi"
	else
		main="deb [signed-by=$KEYS/debian-archive-keyring.gpg] http://deb.debian.org/debian $SUITE main"
	fi
	for f in $FLAVOURS; do inc=$inc,linux-headers-rpi-$f; done
	rm -rf "$R"; mkdir -p "$R"
	mmdebstrap --mode=unshare --architectures="$ARCH" --variant=extract \
		--include="$inc" $SUITE - "$main" \
		"deb [signed-by=$KEYS/raspberrypi-archive-keyring.gpg] http://archive.raspberrypi.com/debian/ $SUITE main" |
		tar x -C "$R" --exclude=./dev
	[ -e "$R/lib" ] || ln -s usr/lib "$R/lib"
	# absolute paths in the kernel headers
	sed -i "s|/usr/src/|$R/usr/src/|" "$R"/usr/src/linux-headers-*-rpi-*/Makefile
	touch "$R/.complete"
}

source_code() {
	rm -rf "$W/fdk-aac" "$W/bluez-alsa"
	git clone -q --depth 1 -b v2.0.3 https://github.com/mstorsjo/fdk-aac.git "$W/fdk-aac"
	git clone -q --depth 1 -b v5.0.0 https://github.com/arkq/bluez-alsa.git "$W/bluez-alsa"
	cat "$TOP"/buildroot-external/package/bluealsa5/*.patch | patch -d "$W/bluez-alsa" -p1
}

codecs() {
	export PKG_CONFIG_LIBDIR=$R/opt/fdk/lib/pkgconfig:$R/usr/lib/$LIBDIR/pkgconfig:$R/usr/share/pkgconfig
	export PKG_CONFIG_SYSROOT_DIR=$R
	cd "$W/fdk-aac"
	autoreconf -fi
	# linked into bluealsad, so there is one file less to install
	./configure --host="$HOST" --prefix=/opt/fdk --enable-static --disable-shared --with-pic
	make -j"$(nproc)"
	make install DESTDIR="$R"
	rm -f "$R"/opt/fdk/lib/*.la
	cd "$W/bluez-alsa"
	autoreconf -fi
	./configure --host="$HOST" --prefix=/usr/local --sysconfdir=/etc \
		--localstatedir=/var --with-dbusconfdir=/usr/share/dbus-1/system.d \
		--enable-aac --enable-aptx --enable-aptx-hd --with-libopenaptx \
		--enable-aplay --with-libsamplerate --disable-ctl \
		GDBUS_CODEGEN="$(command -v gdbus-codegen)" \
		CFLAGS="$CFLAGS -I$R/opt/fdk/include" # aplay forgets it
	make -j"$(nproc)"
	make install DESTDIR="$W/inst"
	install -s --strip-program="$STRIP" -m 755 "$W"/inst/usr/local/bin/bluealsa{d,-aplay} "$OUT/"
	install -m 644 "$W"/inst/usr/share/dbus-1/system.d/*bluealsa*.conf "$OUT/"
}

modules() {
	local h kernel
	for h in "$R"/usr/src/linux-headers-*-rpi-v[678]; do
		kernel=${h##*/linux-headers-}
		rm -rf "$W/mod"; cp -r "$TOP/ipod-gadget/gadget" "$W/mod"
		# the tools in the header package are ARM programs
		QEMU_LD_PREFIX=$R make -C "$h" M="$W/mod" modules
		mkdir -p "$OUT/modules/$kernel"
		"$STRIP" --strip-debug "$W"/mod/*.ko
		cp "$W"/mod/*.ko "$OUT/modules/$kernel/"
	done
}

build() {
	ARCH=$1 W=$WORK/$1 R=$WORK/$1/root OUT=$HERE/prebuilt/$1
	local tune=
	case $ARCH in
	armhf)
		HOST=arm-linux-gnueabihf LIBDIR=arm-linux-gnueabihf FLAVOURS="v6 v7"
		tune="-march=armv6 -mfpu=vfp -mfloat-abi=hard -marm"
		CC=$ARMV6_TC/arm-linux-gcc.br_real CXX=$ARMV6_TC/arm-linux-g++.br_real
		STRIP=$ARMV6_TC/arm-linux-strip ;;
	arm64)
		HOST=aarch64-linux-gnu LIBDIR=aarch64-linux-gnu FLAVOURS=v8
		CC=aarch64-linux-gnu-gcc-14 CXX=aarch64-linux-gnu-g++-14
		STRIP=aarch64-linux-gnu-strip ;;
	*) echo "unknown architecture $ARCH"; exit 1 ;;
	esac
	local sys="--sysroot=$R -B$R/usr/lib/$LIBDIR -isystem $R/usr/include/$LIBDIR"
	CC="$CC $sys" CXX="$CXX $sys"
	export CC CXX CFLAGS="-O2 $tune" CXXFLAGS="-O2 $tune"
	export LDFLAGS="-L$R/usr/lib/$LIBDIR -Wl,-rpath-link,$R/usr/lib/$LIBDIR"
	mkdir -p "$W"
	rm -rf "$OUT" "$W/inst"; mkdir -p "$OUT"
	sysroot
	source_code
	codecs
	env -u CC -u CXX -u CFLAGS -u CXXFLAGS -u LDFLAGS bash -c \
		"$(declare -f modules); set -e; modules"
	# plain ARMv6 without libraries, runs on all of them
	cd "$TOP/ipod-bt"
	env -u CC -u CXX CGO_ENABLED=0 GOOS=linux GOARCH=arm GOARM=6 go build -trimpath \
		-ldflags "-s -w -X main.version=$(tr -d '\r\n' < "$TOP/VERSION")" -o "$OUT/ipod-bt" .
	(cd "$OUT" && find . -type f ! -name SHA256SUMS -exec sha256sum {} + > SHA256SUMS)
	echo "=== $OUT"
}

export HERE TOP R W OUT STRIP
for a in "$@"; do build "$a"; done

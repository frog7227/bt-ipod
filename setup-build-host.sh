#!/bin/bash
# Installs what the builds need, on Ubuntu 24.04 (tested) or Debian 13.
#
#   sudo ./setup-build-host.sh [images] [raspbian] [pico] [tests]    default: all
set -euo pipefail
[ "$(id -u)" = 0 ] || { echo "run this with sudo"; exit 1; }
[ $# -gt 0 ] || set -- images raspbian pico tests

pkgs="ca-certificates curl git make"
for what in "$@"; do
	case $what in
	images) # what Buildroot asks for
		pkgs="$pkgs build-essential bc bison cpio file flex gawk libelf-dev libncurses-dev libssl-dev
			perl python3 rsync unzip wget xz-utils" ;;
	raspbian)
		pkgs="$pkgs autoconf automake bc binfmt-support bison build-essential debian-archive-keyring flex
			g++-14-aarch64-linux-gnu gawk gcc-14-aarch64-linux-gnu golang-go gpg libelf-dev libglib2.0-dev-bin
			libssl-dev libtool mmdebstrap patch pkg-config qemu-user-static uidmap" ;;
	pico)
		pkgs="$pkgs build-essential cmake gcc-arm-none-eabi libnewlib-arm-none-eabi
			libstdc++-arm-none-eabi-newlib ninja-build python3" ;;
	tests) # the second line is for tests/boot-image.sh
		pkgs="$pkgs gcc golang-go libc6-dev python3
			mtools qemu-system-arm xz-utils" ;;
	*) echo "unknown: $what"; exit 1 ;;
	esac
done
export DEBIAN_FRONTEND=noninteractive
apt-get update -q
# shellcheck disable=SC2086 # it is a list
apt-get install -y -q --no-install-recommends $pkgs

# The keys that sign the packages of Raspberry Pi OS. Whatever the server
# sends, only a file with exactly this key is accepted.
key() { # <name> <fingerprint> <URL>
	local file=/usr/share/keyrings/$1-archive-keyring.gpg data found
	[ ! -s "$file" ] || return 0
	data=$(curl -fsSL "$3")
	found=$(gpg --show-keys --with-colons <<< "$data" | awk -F: '$1 == "pub" { p = 1 } $1 == "fpr" && p { print $10; p = 0 }')
	[ "$found" = "$2" ] || { echo "$3 has the key ${found:-none} instead of $2"; exit 1; }
	gpg --dearmor <<< "$data" | install -m 644 /dev/stdin "$file"
	echo "installed $file"
}
case " $* " in *" raspbian "*)
	key raspberrypi CF8A1AF502A2AA2D763BAE7E82B129927FA3303E https://archive.raspberrypi.com/debian/raspberrypi.gpg.key
	key raspbian A0DA38D0D76E8B5D638872819165938D90FDDD2E https://archive.raspbian.org/raspbian.public.key ;;
esac
echo "ready to build: $*"

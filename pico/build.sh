#!/bin/sh
# Compiles the program for the Pico W on a Linux PC: dist/ipod-bt-pico-w-*.uf2
# "setup-build-host.sh pico" installs what it needs.
# PICO_SDK_PATH: where the SDK is, or where it goes to
set -eu
cd "$(dirname "$0")"
SDK=${PICO_SDK_PATH:-$HOME/pico-sdk}
[ -d "$SDK" ] || git clone -q --depth 1 -b 2.3.1 https://github.com/raspberrypi/pico-sdk.git "$SDK"
(cd "$SDK" && git submodule update -q --init --depth 1 lib/tinyusb lib/cyw43-driver lib/btstack lib/lwip)
BUILD=${BUILD_DIR:-$HOME/ipod-bt-build/pico}
cmake -G Ninja -S . -B "$BUILD" -DPICO_SDK_PATH="$SDK"
ninja -C "$BUILD"
mkdir -p ../dist
cp "$BUILD/ipod-bt.uf2" "../dist/ipod-bt-pico-w-$(cat VERSION).uf2"

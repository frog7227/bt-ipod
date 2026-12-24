#!/bin/bash
# End to end test on a Linux PC: the real kernel modules on a virtual USB
# controller, the real daemon, a fake phone and a fake car.
#   usage: usb-loopback.sh <dir with g_ipod_*.ko> <dir with dummy_hcd.ko> <ipod-bt binary>
cd "$(dirname "$0")" || exit 1
MOD=$1 HCD=$2 BIN=$3
T=$(mktemp -d)
cleanup() {
	sudo rm -f /run/modprobe.d/ipod-test.conf
	kill $PIDS 2>/dev/null; sleep 0.5
	sudo rmmod g_ipod_gadget g_ipod_hid g_ipod_audio dummy_hcd 2>/dev/null
	lsmod | grep -q g_ipod && echo "FAIL modules are stuck"
	echo "--- daemon"; tail -n "${LOGLINES:-12}" "$T/ipod-bt.log"
	sudo rm -rf "$T"
}
trap cleanup EXIT

sudo mkdir -p /run/modprobe.d
# this driver of the PC crashes when an iPod is unplugged (seen with 6.8)
if lsmod | grep -q apple_mfi_fastcharge; then sudo rmmod apple_mfi_fastcharge; fi
printf "blacklist apple-mfi-fastcharge\ninstall apple-mfi-fastcharge /bin/true\n" | sudo tee /run/modprobe.d/ipod-test.conf >/dev/null
sudo modprobe -a libcomposite usb_f_mass_storage snd-pcm hid-generic usbhid
sudo insmod "$HCD/dummy_hcd.ko"
sudo insmod "$MOD/g_ipod_audio.ko" && sudo insmod "$MOD/g_ipod_hid.ko" && sudo insmod "$MOD/g_ipod_gadget.ko" || exit 1

cat > "$T/bus.conf" <<E
<busconfig><type>system</type><listen>unix:path=$T/bus</listen><auth>EXTERNAL</auth>
<policy context="default"><allow user="*"/><allow own="*"/><allow send_destination="*"/><allow receive_sender="*"/></policy></busconfig>
E
dbus-daemon --config-file="$T/bus.conf" --nofork & PIDS="$!"
sleep 0.3
export DBUS_SYSTEM_BUS_ADDRESS=unix:path=$T/bus
python3 fake-phone.py > "$T/phone.log" 2>&1 & PIDS="$PIDS $!"
sudo DBUS_SYSTEM_BUS_ADDRESS=$DBUS_SYSTEM_BUS_ADDRESS "$BIN" -c ../ipod-bt.conf -state "$T/state" -no-audio -no-gadget > "$T/ipod-bt.log" 2>&1 & PIDS="$PIDS $!"
sleep 1
timeout 40 sudo python3 car-sim.py --script; RC=$?

# without a host that listens the sound card has to keep the pace anyway
S=$(date +%s%N)
sudo timeout 10 aplay -q -D hw:CARD=iPodUSB -f S16_LE -r 44100 -c 2 -d 2 /dev/zero; A=$?
E=$((($(date +%s%N) - S) / 1000000))
if [ $A = 0 ] && [ $E -gt 1700 ] && [ $E -lt 2600 ]; then echo "ok   2 s of audio took $E ms"
else echo "FAIL aplay: exit $A after $E ms"; RC=1; fi
exit $RC

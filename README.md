# ipod-bt

Turns a Raspberry Pi Zero W or Zero 2 W into an iPod for the USB media port of
a car. The phone plays to it over Bluetooth, the car gets digital audio, title,
artist, album and playing time, and its next / previous / play / pause buttons
control the phone.

    phone  --Bluetooth (AAC, aptX, aptX HD, SBC)-->  Pi  --USB (iPod)-->  car

There is also a version for the **Raspberry Pi Pico W**, see [pico](pico/README.md).
Which one to take:

|              | Zero W, Zero 2 W                    | Pico W                       |
|--------------|-------------------------------------|------------------------------|
| Codecs       | AAC, aptX, aptX HD, SBC             | SBC                          |
| Needs        | an SD card                          | nothing else                 |
| Unwilling cars | tries five kinds of iPod          | iPod classic only            |

Both work in a 2020 Chevrolet Bolt EV, the Pico also in a 2012 Chevrolet Cruze. The
Zero 2 W has only been tested in an emulator so far. Other cars with an iPod input
should work, but nobody has tried.

The finished files are attached to the releases of this repository.
[docs/BUILDING.md](docs/BUILDING.md) explains how to build them yourself, and
[CHANGELOG.md](CHANGELOG.md) what has changed.

## Install

### SD card image (the car sees an iPod about 3 s after the kernel starts)

| Board        | Image                                  |
|--------------|----------------------------------------|
| Zero W       | `ipod-bt-<version>-zerow.img.xz`       |
| Zero 2 W     | `ipod-bt-<version>-zero2w.img.xz`      |

1. In Raspberry Pi Imager choose the board, then *Operating System* →
   *Use custom* and pick the file. No need to unpack it.
2. Skip the customisation of user name, WiFi and so on, it does not apply.
3. After writing, the card shows up as a drive named `IPODBT`. Edit
   `ipod-bt.conf` on it to change the name and more.
4. Connect the port labelled **USB** (not *PWR IN*) to the car, with a cable
   that carries data. The car powers the Pi through it.

The root file system is read-only, so cutting the power at any time is fine.
The image has no WiFi, network or login.

The original Zero without "W" has no Bluetooth and cannot be used.

**Use this image in the car**, not Raspberry Pi OS: that one needs over a minute
to start, and its WiFi shares the radio with Bluetooth, which makes the sound
drop out.

### Raspberry Pi OS Trixie (Lite recommended)

Copy `ipod-bt-<version>-raspbian.tar.gz` to the Pi, then

    tar xzf ipod-bt-*-raspbian.tar.gz
    cd ipod-bt-*-raspbian
    sudo bash raspbian/install.sh
    sudo reboot

This takes a few minutes: everything is compiled already, for 32 bit (Zero W,
Zero 2 W) and 64 bit (Zero 2 W) systems. Only after a kernel update does the Pi
compile the three small kernel modules itself, through DKMS.

The settings are in `/etc/ipod-bt.conf`; apply them with
`sudo systemctl restart ipod-bt`. The log is in `journalctl -u ipod-bt`.
`sudo bash raspbian/install.sh uninstall` removes everything.

## Pairing

Look for **ipod-bt** in the Bluetooth settings of the phone and select it. There
is no PIN. Afterwards the Pi connects to the last used phone on its own.

New phones can only pair while no phone is connected. As long as one is, the Pi
is invisible and refuses all others. Phones that are paired already do not need
to pair again.

This means that anyone nearby can pair while nobody is connected. If you do not
want that, set `DISCOVERABLE=never` once your phones are paired, or
`PAIRING_MODE=pin` for a PIN of your choice. A fixed PIN only exists in the
pairing scheme from before Bluetooth 2.1, whose encryption is weaker.

After changing the mode or the PIN, remove `ipod-bt` from the phone and pair
again.

## Repeat in cars that only know on and off

A phone has three modes: off, all, and one song. If the car has them too, its
button does the same. Some cars, such as a 2012 Chevrolet Cruze, only have on and
off. There, "on" repeats the song, and "off" switches between off and all, so
pressing the button goes through

    this song (on) - all (off) - this song (on) - off (off)

Such cars set a mode of their own when they connect. That is ignored, the phone
keeps the mode it had.

## Sound quality

The phone picks the best codec both sides know: iPhones use AAC, most Android
phones AAC, aptX or aptX HD. LDAC is not included, as there is no mature free
decoder for it.

An iPod sends 16 bit / 44.1 kHz over USB, so that is what the car gets, also
from aptX HD (24 bit). That is CD quality.

## If the car does not play

The Pi looks like an iPod classic. If the car does not accept that within 20
seconds, it unplugs itself and comes back as another model, five in turn, and
remembers the one that worked. So give an unwilling car **two minutes**, with
the USB source selected if it has one.

Everything is logged, a new file for each start: on the drive `IPODLOG` of the
SD card, or in `/var/log/ipod-bt` on Raspberry Pi OS. What to look for:

* no `host: bus reset`: the car does not see anything on USB. Try another cable
  (many only charge) and the other USB ports of the car.
* `host: ...` lines, but no `car: greets`: it saw the iPod and did not want it.
* `car: greets`, but no `car: accepts`: they started to talk, the `iap <<` and
  `iap >>` lines show how far they got. Some cars check a certificate that only
  a genuine Apple device has. Those cannot work.
* `car: accepts`: the car uses the iPod.

If the sound stutters, raise `BUFFER_MS`, or on a Zero W set
`RESAMPLER=linear`. `DEBUG=0` turns the log off: it contains the titles played
and the Bluetooth address of the phone.

Cover art, playlists of the phone, and jumping within a song are not available:
Bluetooth has no command for the latter. The car sees
a list of three: "Current song", "Next song" and "Previous song". Picking one
of them does what it says.

## What is where

| Directory            | Content                                              |
|----------------------|------------------------------------------------------|
| `ipod-gadget/`       | kernel modules: the iPod on USB (changed, see below) |
| `ipod-bt/`           | the daemon (Go): iAP for the car, BlueZ for the phone |
| `buildroot-external/`| Buildroot packages and board files for the image      |
| `raspbian/`          | installer and the compiled programs for Raspberry Pi OS |
| `pico/`              | the version for the Pico W                           |
| `tests/`             | the whole thing on a PC, with a fake car and a fake phone |
| `docs/BUILDING.md`  | building, testing, making a release                  |

## Where it comes from

`ipod-gadget/` is a copy of [oandrew/ipod-gadget](https://github.com/oandrew/ipod-gadget)
(commit `ece6b7b`) with these changes: it answers the requests that CarPlay cars send to Apple
devices (upstream left them hanging until USB stopped working), has the
descriptors of a genuine iPod classic including high speed, builds on
kernels up to 6.18, and logs what the car asks for. Reading and writing
`/dev/iap0` no longer block each other, audio keeps its pace while the car is not
listening, and unloading and failed starts no longer leak.

## Licenses

ipod-bt is under the MIT license, see [LICENSE](LICENSE). Parts of others:

| Part                          | License                                     |
|-------------------------------|---------------------------------------------|
| `ipod-gadget/`                | MIT, see `ipod-gadget/LICENSE`              |
| `ipod-bt/iap/`, based on [oandrew/ipod](https://github.com/oandrew/ipod) | MIT, see `ipod-bt/iap/LICENSE` |
| `ipod-bt/vendor/` (godbus, golang.org/x/sys) | BSD, see the LICENSE files there |
| the patches in `buildroot-external/` | those of BlueZ (GPL) and BlueALSA (MIT) |

The finished images and programs contain much more, like Linux, BlueZ, fdk-aac,
libopenaptx and BTstack, under their own licenses. AAC and aptX may be covered by
patents. [Making a release](docs/BUILDING.md#a-release) says what to look after
if you pass them on.

iPod and iPhone are trademarks of Apple Inc. This project has nothing to do with
Apple.

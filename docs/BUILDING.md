# Building ipod-bt

Everything is cross-compiled on a Linux PC. Nothing is compiled on the Pi.

| What                                | Command         | Result in `dist/`                                       |
|-------------------------------------|-----------------|---------------------------------------------------------|
| SD card images, Zero W and Zero 2 W | `make images`   | `ipod-bt-<version>-zerow.img.xz`, `…-zero2w.img.xz`     |
| Installer for Raspberry Pi OS       | `make raspbian` | `ipod-bt-<version>-raspbian.tar.gz`                     |
| Program for the Pico W              | `make pico`     | `ipod-bt-pico-w-<version>.uf2`                          |
| Tests that need no hardware         | `make test`     |                                                         |

`make` alone lists all of them. They only call scripts, which can be used directly
as well and explain their options in their first lines.

## The PC

Ubuntu 24.04 (x86-64) is what this is tested with, Debian 13 should do as well.
A virtual machine is fine, WSL 2 should be too (not tested).

- **Clone it inside Linux**, not to a Windows drive (`/mnt/c`): the builds need
  the rights and links of a Linux file system.
- Disk space: 6 GB for each SD card image, 1 GB for Raspberry Pi OS, 0.5 GB for
  the Pico.
- Internet access: all sources are downloaded.
- Work as a normal user. Only the setup needs root.

```sh
git clone <this repository> ipod-bt
cd ipod-bt
make setup          # or: sudo ./setup-build-host.sh pico tests
```

Everything is built in `~/ipod-bt-build`, outside of the repository. Delete that
directory to start from scratch.

## SD card images

```sh
./build-image.sh            # both
./build-image.sh zerow      # or only one of them
```

This downloads [Buildroot](https://buildroot.org) 2025.02.21, checks it against
its checksum, downloads a compiler, and builds Linux and all programs. The first
time that takes about 15 minutes for each image on 12 processor cores. Later
builds only redo what comes from this repository, in about a minute.

`BUILD_DIR` moves the build directory, `BR2_DL_DIR` the downloads.

| Path in `buildroot-external/`  | Content                                                   |
|--------------------------------|-----------------------------------------------------------|
| `configs/`                     | what each image consists of                               |
| `package/`                     | ipod-bt, the kernel modules, BlueALSA 5                   |
| `patches/`                     | changes to packages of Buildroot: BlueZ                   |
| `board/linux.fragment`         | kernel options                                            |
| `board/overlay/`               | files that go into the image as they are, like start scripts |
| `board/genimage.cfg.in`        | the partitions                                            |

To change the selection of packages or the kernel:

```sh
make -C ~/ipod-bt-build/zerow menuconfig        # or linux-menuconfig
make -C ~/ipod-bt-build/zerow savedefconfig     # writes to configs/, without comments
```

Use a new build directory after larger changes, Buildroot does not remove
packages from an existing one.

The partitions of the card: `IPODBT` (kernel and `ipod-bt.conf`), the read-only
root file system, pairings and state, `IPODLOG` (logs).

## Raspberry Pi OS

```sh
./build-image.sh zerow      # once: the Zero W needs its compiler, see below
raspbian/cross-build.sh     # programs and kernel modules, 32 and 64 bit
raspbian/package.sh         # packs them together with the installer
```

`make raspbian` does the last two, in about 2 minutes. The compilers of Ubuntu and
Debian produce ARMv7 programs, which crash on the ARMv6 of the Zero W. That is why
the one from the SD card image is needed. For 64 bit alone it is not:
`raspbian/cross-build.sh arm64`.

On the Pi:

```sh
tar xzf ipod-bt-<version>-raspbian.tar.gz
sudo bash ipod-bt-<version>-raspbian/raspbian/install.sh
sudo reboot
```

The kernel modules only fit the kernel they were compiled for, the current one of
Raspberry Pi OS at that time. To compile them for a newer one, delete
`~/ipod-bt-build/raspbian/*/root/.complete` and run `cross-build.sh` again.
Otherwise the Pi does it by itself through DKMS, which takes a few minutes.

## Pico W

```sh
pico/build.sh
```

This gets the pico-sdk 2.3.1 to `~/pico-sdk`, or uses the one `PICO_SDK_PATH`
points to. To install the result, hold BOOTSEL while connecting the Pico and copy
the `.uf2` file to the drive that appears.

[pico/README.md](../pico/README.md) explains how the program works.

## Tests

`make test` needs no hardware and takes about a minute:

- the tests of the daemon, in `ipod-bt/`;
- `pico/test/compare.sh`: the Pico has to give exactly the answers of the daemon,
  to recorded drives in two cars and to 90,000 random requests.

More, for changes to the respective parts:

| Script                   | What it does                                                   | Needs                            |
|--------------------------|----------------------------------------------------------------|----------------------------------|
| `tests/boot-image.sh`    | starts an SD card image in QEMU and shows its log              | `setup-build-host.sh tests`      |
| `tests/car-sim.py`       | plays the car, with all checks (`--script`) or interactively   | the Pi on the USB port of a Linux computer |
| `tests/real-phone.py`    | plays the phone, with real Bluetooth                           | a Linux computer with Bluetooth, python3-dbus, python3-gi |
| `tests/usb-loopback.sh`  | kernel modules, daemon and simulated car on one PC             | `dummy_hcd.ko` for its kernel, not part of Ubuntu |
| `tests/usb-probe.py`, `tests/iap-ask.py` | ask an iPod, genuine or not, for its answers   | the iPod on a Linux computer     |
| `pico/test/pico.py`      | installs programs on the Pico, shows log and sound statistics  | the Pico on a Linux computer     |
| `pico/test/tone.py`      | finds gaps and distortion in a recorded tone                   | `arecord`                        |

A Raspberry Pi 5 can play car and phone at the same time. In a VMware machine on
Windows `car-sim.py` does not work, the iPod configuration cannot be selected
there.

A complete test of the sound, with the device paired and `bluealsa` running as
`a2dp-source`:

```sh
python3 pico/test/tone.py make tone.wav 1000 60
aplay -D bluealsa:DEV=<address>,PROFILE=a2dp tone.wav &
sudo python3 tests/car-sim.py --script
arecord -D hw:<card of the iPod> -f S16_LE -r 44100 -c 2 -d 20 -t raw tone.raw
python3 pico/test/tone.py check tone.raw 1000
```

## A release

1. Set the version in `VERSION` (images and Raspberry Pi OS) or `pico/VERSION`,
   and describe the changes in `CHANGELOG.md`.
2. `make release` runs the tests, builds everything and writes
   `dist/SHA256SUMS`.
3. Try the images on real hardware, best in the car.
4. Commit, tag, and attach the files from `dist/` to the release. They are not
   part of the repository on purpose (`.gitignore`).

If you publish images or programs and not only this source code, their licenses
apply:

- The SD card images contain Linux, BlueZ, BusyBox and more under the GPL and
  LGPL. Whoever passes them on has to offer the sources too.
  This collects sources and license texts in `~/ipod-bt-build/zerow/legal-info`, to
  be published along with the image:

  ```sh
  BR2_DL_DIR=~/ipod-bt-build/dl make -C ~/ipod-bt-build/zerow legal-info
  ```

  Add `~/ipod-bt-build/buildroot-2025.02.21.tar.gz`, which it does not include.
- fdk-aac (AAC) and libopenaptx (aptX) have licenses of their own, and both
  codecs may be covered by patents.
- The Pico program contains BTstack, which is free for use on the Pico W and other
  boards of Raspberry Pi with the same radio, but nothing else, see
  `src/rp2_common/pico_btstack/LICENSE.RP` in the pico-sdk.

## When something goes wrong

- `/bin/sh^M: bad interpreter`, or patches that do not apply: the files have
  Windows line ends. Clone again inside Linux.
- `Permission denied` on a script: the same, or it was copied without its
  rights.
- Buildroot complains about `PATH`: on WSL it contains Windows directories with
  spaces. Use `PATH=/usr/sbin:/usr/bin:/sbin:/bin make images`.
- `no compiler for the Zero W`: run `./build-image.sh zerow` first.
- `mmdebstrap` fails with `unshare` or `newuidmap`: user namespaces are switched
  off, or your user has no range in `/etc/subuid`.

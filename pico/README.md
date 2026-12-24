# ipod-bt for the Raspberry Pi Pico W

The same idea as on the Pi Zero, on a microcontroller: the phone sees a
Bluetooth speaker, the car sees an iPod classic. No SD card, no operating
system, ready about a second after it gets power.

It works in a 2020 Chevrolet Bolt EV and a 2012 Chevrolet Cruze.

## Installing

1. Hold the BOOTSEL button while you connect the Pico W to a PC.
2. Copy `ipod-bt-pico-w-<version>.uf2` to the drive `RPI-RP2`.
3. Plug it into the USB port of the car, and pair the phone with `ipod-bt`.

There is no PIN. While a phone is connected the Pico is invisible and lets
nobody else in.

On a PC the Pico is a small drive `IPODBT`. `CONFIG.TXT` has the Bluetooth name:
change it, save, unplug. `LOG1.TXT` is the log of the last start, `LOG2.TXT` the
one before, up to `LOG4.TXT`. A log contains titles and the Bluetooth address of the
phone. It is written about a second after something happened, and ends when its
64 KB are full.

## Differences to the Pi Zero

|                 | Pi Zero W                   | Pico W                              |
|-----------------|-----------------------------|-------------------------------------|
| Codecs          | AAC, aptX, aptX HD, SBC     | SBC, up to 328 kbit/s               |
| Sound to the car| 44.1 kHz, 16 bit            | the same                            |
| USB             | high speed                  | full speed, the Pico has no other   |
| Appears as      | 5 kinds of iPod in turn     | iPod classic, with which a 2020 Bolt works |
| Start           | seconds                     | USB after 0.5 s, Bluetooth after 1.2 s |

SBC is lossy, as every Bluetooth codec for phones is, so the car gets the format
of a CD but not its exact data. AAC is left out: decoding it is
hard work for this processor, and takes a decoder with a license of its own.

## How it works

- `src/iap.c` is the iPod protocol, ported from `../ipod-bt/iapsrv`.
  `test/compare.sh` proves that both give the same answers, also to the
  recordings of real cars.
- `src/usb.c` is the iPod on the USB port, `src/disk.c` the drive.
- `src/audio.c` keeps half a second of compressed sound in reserve, decodes it,
  and resamples it to the clock of the car.
- `src/bt.c` is the phone, with BTstack.
- `src/log.c` writes the log to the flash, which stops both cores for a moment. It
  does so right after a packet of sound has been handed over, so the next one is
  still in time.

Core 0 does Bluetooth and the protocol, core 1 USB and sound.

[Building](../docs/BUILDING.md#pico-w): `./build.sh` on Linux. `test/pico.py` installs programs and reads log
and statistics without unplugging. After three crashes in a row the Pico waits
for a new program, like with BOOTSEL.

## Licenses

The program contains BTstack, which may be used on the Pico W under the terms in
`pico-sdk/src/rp2_common/pico_btstack/LICENSE.RP`, TinyUSB (MIT), the driver of
the radio (`cyw43-driver/LICENSE.RP`), and the pico-sdk (BSD).

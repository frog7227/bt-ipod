#!/usr/bin/env python3
"""Talks to an ipod-bt Pico on the USB port of a Linux PC, as root.

  pico.py log            what it has logged since the last call
  pico.py stats [s]      sound statistics, and how they change within s seconds
  pico.py flash <uf2>    installs a program (also with the BOOTSEL button held)
  pico.py restart

With more than one such device set PICO to the serial number of the right one.
"""
import ctypes, fcntl, glob, os, struct, subprocess, sys, time

REQUEST, MAGIC = 0xB7, 0x6970


def find(vendor, *products):
    for d in glob.glob("/sys/bus/usb/devices/*/idVendor"):
        b = os.path.dirname(d)
        rd = lambda n: open(b + "/" + n).read().strip()
        try:
            # a Pico runs at full speed, the Pi Zero and genuine ones at high speed
            if rd("idVendor") == vendor and rd("idProduct") in products and rd("speed") == "12" and (
                    vendor != "05ac" or os.environ.get("PICO", "") in rd("serial")):
                return b, "/dev/bus/usb/%03d/%03d" % (int(rd("busnum")), int(rd("devnum")))
        except OSError:
            pass
    return None, None


def control(kind, index, length=0):
    _, dev = find("05ac", "1261")
    if not dev:
        sys.exit("no Pico with ipod-bt")
    buf = ctypes.create_string_buffer(max(length, 1))
    fd = os.open(dev, os.O_RDWR)
    try:
        r = bytearray(struct.pack("=BBHHHI4xQ", kind, REQUEST, MAGIC, index, length, 1000, ctypes.addressof(buf)))
        n = fcntl.ioctl(fd, 0xC0185500, r, True)  # USBDEVFS_CONTROL
    finally:
        os.close(fd)
    return buf.raw[:n]


def log():
    out = b""
    while True:
        b = control(0xC0, 3, 192)
        out += b
        if len(b) < 192:
            return out.decode(errors="replace").replace("\r", "")


NAMES = "packets decoded bad overruns underruns starts level_ms level_min_ms ppm busy_us busy_since received lost late latest writes write_us".split()


def stats():
    return dict(zip(NAMES, struct.unpack("<8Ii8I", control(0xC0, 4, 68).ljust(68, b"\0"))))


def flash(path):
    if find("05ac", "1261")[1]:
        try: control(0x40, 1)
        except OSError: pass
    for _ in range(50):
        base, _ = find("2e8a", "0003")
        disks = glob.glob(base + "/*:1.0/host*/target*/*/block/*/*[0-9]") if base else []
        disks = [d for d in disks if os.path.exists(d + "/partition")]
        if disks: break
        time.sleep(0.2)
    else:
        sys.exit("no bootloader")
    time.sleep(0.5)
    os.makedirs("/tmp/rp2", exist_ok=True)
    subprocess.check_call(["mount", "/dev/" + os.path.basename(disks[0]), "/tmp/rp2"])
    data = open(path, "rb").read()
    try:
        with open("/tmp/rp2/f.uf2", "wb") as f:
            f.write(data); f.flush(); os.fsync(f.fileno())
    except OSError: pass  # it restarts as soon as it has everything
    subprocess.call(["umount", "/tmp/rp2"], stderr=subprocess.DEVNULL)
    for _ in range(50):
        if find("05ac", "1261")[1]: print("running"); return
        time.sleep(0.1)
    print("does not start")


if __name__ == "__main__":
    cmd = sys.argv[1]
    if cmd == "log": print(log(), end="")
    elif cmd == "flash": flash(sys.argv[2])
    elif cmd == "restart": control(0x40, 2)
    elif cmd == "stats":
        a = stats()
        print(a)
        if len(sys.argv) > 2:
            t = float(sys.argv[2]); t0 = time.time(); time.sleep(t); b = stats(); t = time.time() - t0
            print("in %.2f s: %d packets, %d frames decoded, core 1 busy %.1f %%, %d underruns, %d overruns, %d of %d radio packets lost, %d late USB packets (up to %d us); reserve %d ms, at least %d ms, %d ppm; log written %d times, up to %d us" % (
                t, b["packets"] - a["packets"], b["decoded"] - a["decoded"], (b["busy_us"] - a["busy_us"]) / t / 1e4,
                b["underruns"] - a["underruns"], b["overruns"] - a["overruns"], b["lost"] - a["lost"], b["received"] - a["received"], b["late"] - a["late"], b["latest"], b["level_ms"], b["level_min_ms"], b["ppm"], b["writes"] - a["writes"], b["write_us"]))

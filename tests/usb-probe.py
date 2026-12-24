#!/usr/bin/env python3
"""Sends the iPod gadget the USB requests that head units send to Apple
devices and shows how it answers. Everything has to be answered or refused at
once; a timeout is a bug.   usage: sudo usb-probe.py [--real] [USB device, e.g. 1-2]
"""
import ctypes, errno, fcntl, glob, os, sys, time


class Ctrl(ctypes.Structure):
    _fields_ = [("rt", ctypes.c_uint8), ("req", ctypes.c_uint8), ("val", ctypes.c_uint16),
                ("idx", ctypes.c_uint16), ("len", ctypes.c_uint16),
                ("timeout", ctypes.c_uint32), ("data", ctypes.c_void_p)]


CONTROL = 3 << 30 | ctypes.sizeof(Ctrl) << 16 | ord("U") << 8
found = [os.path.dirname(f) for f in sorted(glob.glob("/sys/bus/usb/devices/*/idVendor"))
         if open(f).read().strip() == "05ac" and open(os.path.dirname(f) + "/idProduct").read()[:2] == "12"]
real = "--real" in sys.argv  # a genuine one: only what cars do to it
names = [a for a in sys.argv[1:] if a[0] != "-"]
base = "/sys/bus/usb/devices/" + names[0] if names else found[0] if found else None
if not base:
    sys.exit("no iPod on the bus")


def attr(name):
    try:
        return open(base + "/" + name).read().strip()
    except OSError:
        return None


print("%s:%s manufacturer=%r product=%r serial=%r" % tuple(
    attr(n) for n in ("idVendor", "idProduct", "manufacturer", "product", "serial")))
fd = os.open("/dev/bus/usb/%03d/%03d" % (int(attr("busnum")), int(attr("devnum"))), os.O_RDWR)
bad = 0


def ctrl(what, rt, req, val, idx, n, must=False):
    global bad
    buf = ctypes.create_string_buffer(max(n, 1))
    t = time.time()
    try:
        r = fcntl.ioctl(fd, CONTROL, Ctrl(rt, req, val, idx, n, 1500, ctypes.addressof(buf)))
        res, ok = "answer: " + (buf.raw[:r].hex(" ") if rt & 0x80 else "accepted"), True
    except OSError as e:
        res = {errno.EPIPE: "refused", errno.ETIMEDOUT: "TIMEOUT"}.get(e.errno, e.strerror)
        ok = e.errno == errno.EPIPE and not must
    bad += not ok
    print("%s cfg %s  %-34s %s (%.0f ms)" % ("ok  " if ok else "FAIL", attr("bConfigurationValue"), what, res[:80],
                                             (time.time() - t) * 1e3), flush=True)


for cfg in ("1", "2"):
    with open(base + "/bConfigurationValue", "w") as f:
        f.write(cfg)
    time.sleep(1)
    ctrl("GET_STATUS device", 0x80, 0, 0, 0, 2, True)
    ctrl("GET_CONFIGURATION", 0x80, 8, 0, 0, 1, True)
    ctrl("string languages", 0x80, 6, 0x300, 0, 255, True)
    ctrl("BOS descriptor", 0x80, 6, 0xf00, 0, 5)
    ctrl("Microsoft OS string", 0x80, 6, 0x3ee, 0, 18)
    ctrl("Apple 0x40: charge with 1600 mA", 0x40, 0x40, 1600, 1600, 0)
    ctrl("Apple 0x51: become USB host", 0x40, 0x51, 0, 0, 0)
    ctrl("Apple 0x51: with CarPlay", 0x40, 0x51, 1, 0, 0)
    ctrl("Apple 0x53: CarPlay supported?", 0xc0, 0x53, 0, 0, 4)
    if real:
        continue
    ctrl("Android accessory: version", 0xc0, 51, 0, 0, 2)
print("ALL OK" if not bad else "%d requests went wrong" % bad)
sys.exit(bool(bad))

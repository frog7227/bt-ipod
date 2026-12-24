#!/usr/bin/env python3
"""Plays the head unit: talks iAP to an iPod gadget on this PC's USB port.

  sudo car-sim.py [--script]     interactive, or run the test sequence

Works on any Linux computer the Pi is plugged into, a Pi 5 for instance, but not
in a VMware machine on Windows: that cannot select the iPod configuration.
Needs the hidraw driver and root. For real cars see DEBUG in
ipod-bt.conf instead.
"""
import glob, os, select, struct, sys, time


def find_usb():
    for d in glob.glob("/sys/bus/usb/devices/*/idVendor"):
        base = os.path.dirname(d)
        if open(d).read().strip() == "05ac" and open(base + "/idProduct").read().startswith("12"):
            return base
    return None


def wait(what, fn, timeout=15):
    end = time.time() + timeout
    while time.time() < end:
        r = fn()
        if r:
            return r
        time.sleep(0.05)
    sys.exit("timeout: " + what)


def open_hid():
    usb = wait("no iPod on the bus", find_usb)
    # the configuration with audio and HID, as opposed to mass storage
    def select_config():
        for v in ("2", "1"):
            with open(usb + "/bConfigurationValue", "w") as f:
                f.write(v)
            time.sleep(0.3)
            if glob.glob(usb + "/*/bInterfaceClass") and any(
                    open(i).read().strip() == "03" for i in glob.glob(usb + "/*/bInterfaceClass")):
                return True
    wait("no HID interface", select_config)
    print("USB:", os.path.basename(usb), "interfaces:",
          sorted(open(i).read().strip() for i in glob.glob(usb + "/*/bInterfaceClass")))
    real = os.path.realpath(usb)
    def node():
        for h in glob.glob("/sys/class/hidraw/*"):
            if os.path.realpath(h).startswith(real + "/"):
                return "/dev/" + os.path.basename(h)
    dev = wait("no hidraw device", node)
    time.sleep(0.2)
    return os.open(dev, os.O_RDWR), out_reports("/sys/class/hidraw/" + os.path.basename(dev))


def out_reports(sysfs):
    """(id, bytes after the link control byte) of the reports we may send"""
    d = open(sysfs + "/device/report_descriptor", "rb").read()
    out, i, rid, count = [], 0, 0, 0
    while i < len(d):
        n = (0, 1, 2, 4)[d[i] & 3]
        v = int.from_bytes(d[i + 1:i + 1 + n], "little")
        if d[i] & 0xfc == 0x84: rid = v
        if d[i] & 0xfc == 0x94: count = v
        if d[i] & 0xfc == 0x90: out.append((rid, count - 1))
        if d[i] & 0xfc == 0x80: IN_REPORTS.add(rid)
        i += 1 + n
    return out


IN_REPORTS = set()


class Car:
    def __init__(self):
        self.fd, self.OUT = open_hid()
        self.buf = b""
        self.trx = None

    def send(self, lingo, cmd, data=b""):
        p = bytes([lingo]) + (struct.pack(">H", cmd) if lingo == 4 else bytes([cmd]))
        if self.trx is not None:
            p += struct.pack(">H", self.trx)
            self.trx += 1
        p += data
        assert len(p) < 253
        pkt = b"\x55" + bytes([len(p)]) + p + bytes([-(len(p) + sum(p)) & 0xff])
        first = True
        while pkt:
            rid, size = next((o for o in self.OUT if o[1] >= len(pkt)), self.OUT[-1])
            chunk, pkt = pkt[:size], pkt[size:]
            lc = (0 if first else 1) | (2 if pkt else 0)
            os.write(self.fd, bytes([rid, lc]) + chunk.ljust(size, b"\0"))
            first = False

    def recv(self, timeout=2.0):
        """next packet as (lingo, cmd, data)"""
        end = time.time() + timeout
        while True:
            i = self.buf.find(b"\x55")
            if i >= 0:
                b = self.buf[i + 1:]
                off, n = (3, struct.unpack(">H", b[1:3])[0]) if b[:1] == b"\0" and len(b) > 3 else (1, b[0] if b else 999)
                if len(b) > off + n:
                    p = b[off:off + n]
                    assert sum(b[:off + n + 1]) & 0xff == 0, "checksum"
                    self.buf = b[off + n + 1:]
                    k = 3 if p[0] == 4 else 2
                    cmd = int.from_bytes(p[1:k], "big")
                    if self.trx is not None:
                        k += 2
                    return p[0], cmd, p[k:]
            left = end - time.time()
            if left <= 0 or not select.select([self.fd], [], [], left)[0]:
                return None
            r = os.read(self.fd, 2048)
            assert r[0] in IN_REPORTS, "report %d is not for replies" % r[0]
            if not r[1] & 1:
                self.buf = b""
            self.buf += r[2:]

    def ask(self, lingo, cmd, data=b"", reply=None, timeout=2.0):
        """sends and returns the data of the reply, skipping notifications"""
        self.send(lingo, cmd, data)
        want = cmd + 1 if reply is None else reply
        end = time.time() + timeout
        while time.time() < end:
            r = self.recv(end - time.time())
            if r and r[0] == lingo and r[1] == want:
                return r[2]
        raise AssertionError("no reply to %02x %04x" % (lingo, cmd))

    def notification(self, pred, timeout=3.0):
        end = time.time() + timeout
        while time.time() < end:
            r = self.recv(end - time.time())
            if r and r[0] == 4 and r[1] == 0x27 and pred(r[2]):
                return r[2]
        raise AssertionError("no notification")

    def index(self):
        return struct.unpack(">I", self.ask(4, 0x1E))[0]

    def title(self):
        return self.ask(4, 0x20, struct.pack(">I", self.index())).rstrip(b"\0").decode()

    def track_info(self, index, mask):
        """the way a 2020 Chevrolet Bolt asks, one reply for each bit of the mask"""
        mask = bytes.fromhex(mask)
        self.send(4, 0x42, struct.pack(">II", index, 1) + mask)
        info = {}
        for _ in range(sum(bin(b).count("1") for b in mask)):
            r = self.recv()
            while r and r[1] == 0x27:
                r = self.recv()
            assert r and r[1] == 0x43 and r[2][:4] == struct.pack(">I", index), "track details: %s" % (r,)
            kind, data = r[2][4], r[2][5:]
            info[kind] = data.rstrip(b"\0").decode() if kind in (1, 2, 3, 4, 5) else int.from_bytes(data, "big")
        return info

    def track_info_raw(self, index, mask):
        """number of details, for a mask with kinds the Pi does not know"""
        self.send(4, 0x42, struct.pack(">II", index, 1) + bytes.fromhex(mask))
        n = 0
        while True:
            r = self.recv(0.5)
            if not r or r[1] == 1:
                return n
            n += r[1] == 0x43

    def status(self):
        return struct.unpack(">IIB", self.ask(4, 0x1C))

    def connect(self):
        """the way a car from about 2010 introduces itself"""
        # newer cars first ask for iAP2, which an old iPod does not know
        while self.recv(0.05):  # left over from the session before
            pass
        rid, size = next(o for o in self.OUT if o[1] >= 6)
        os.write(self.fd, bytes([rid, 0]) + bytes.fromhex("ff550200ee10").ljust(size, b"\0"))
        r = self.recv()
        assert r and r[:2] == (0, 2) and r[2][0] != 0, "answer to the iAP2 greeting: %s" % (r,)
        self.trx = 1
        self.send(0, 0x38)
        self.trx = None  # a refusal comes without transaction id
        r = self.recv()
        assert r and r[:2] == (0, 2)
        if r[2] == b"\x04\x38":
            print("knows no IDPS, identifying the old way")
            self.send(0, 0x13, struct.pack(">III", 0x41d, 2, 0x200))
            r = self.recv()
            assert r and r[1] == 2 and r[2] == b"\0\x13", r
            assert self.recv()[:2] == (0, 0x14)
            return self.authenticate({(0, 0x14)})
        self.trx = 2
        assert r[2][2] == 0
        # identify: lingoes 0, 2, 3, 4, 10
        token = bytes([0, 0, 5, 0, 2, 3, 4, 10]) + struct.pack(">II", 2, 0x200)
        assert self.ask(0, 0x39, bytes([1, len(token)]) + token, reply=0x3A)
        assert self.ask(0, 0x3B, b"\0", reply=0x3C) == b"\0"
        self.authenticate()

    def authenticate(self, seen=()):
        # the iPod asks for the certificate, then for the sample rates
        self.send(0, 0x15, bytes([2, 0, 0, 0]) + b"certificate")
        seen = set(seen)
        while not {(0, 0x14), (0, 0x16), (0, 0x17), (10, 2)} <= seen:
            r = self.recv()
            assert r, "authentication got stuck at %s" % seen
            seen.add(r[:2])
        self.send(0, 0x18, b"signature" * 10)
        self.send(10, 3, struct.pack(">III", 32000, 44100, 48000))
        while True:
            r = self.recv()
            assert r, "no audio attributes"
            if r[:2] == (10, 4):
                assert struct.unpack(">I", r[2][:4])[0] == 44100
                break
        self.send(0, 5)  # extended interface mode
        while self.recv(0.3):
            pass


def script(car):
    def check(what, ok):
        print(("ok   " if ok else "FAIL ") + what, flush=True)
        if not ok:
            sys.exit(1)

    car.connect()
    check("identification, authentication, audio setup", True)
    check("title is " + car.title(), car.title() != "")
    info = car.track_info(car.index(), "7f110800")
    odd = car.track_info_raw(0, "ff070000")
    check("track 0: %d of 11 details" % odd, odd == 11)
    counts = []
    for _ in range(3):  # 1.5.0 changed its answer after requests 5 s apart
        time.sleep(4.5)
        while car.recv(0.01):
            pass
        counts.append(car.track_info_raw(0, "ff070000"))
    check("asked again after 5 s: %s details" % counts, counts == [11, 11, 11])
    check("track details: %s by %s from %s, %d ms" % (info[1], info[2], info[3], info[6]),
          info[1] == car.title() and info[2] != "" and info[6] > 0)
    a = car.status()[1]
    time.sleep(1.1)
    length, b, state = car.status()
    check("position advances (%d -> %d of %d ms)" % (a, b, length), 900 < b - a < 1600 and state == 1)
    car.ask(4, 0x26, struct.pack(">I", 0x0f), reply=1)
    old, idx = car.title(), car.index()
    car.ask(4, 0x29, b"\x03", reply=1)
    n = car.notification(lambda d: d[0] == 1)
    check("next: told about track index %d" % struct.unpack(">I", n[1:])[0], n[1:] == struct.pack(">I", idx))
    new = car.title()
    check("next: %s -> %s" % (old, new), new != old)
    car.ask(4, 0x29, b"\x04", reply=1)
    car.notification(lambda d: d[0] == 1)
    check("previous: back to " + car.title(), car.title() == old and car.index() == idx)
    car.ask(4, 0x29, b"\x01", reply=1)
    car.notification(lambda d: d == b"\x06\x0b")
    check("play/pause: paused", car.status()[2] == 2)
    car.send(2, 0, b"\x01")
    car.send(2, 0, b"\x00")
    car.notification(lambda d: d == b"\x06\x0a")
    check("play/pause button: playing", car.status()[2] == 1)
    time.sleep(1)  # the phone may correct the position after it resumed
    while car.recv(0.01):
        pass
    t = car.notification(lambda d: d[0] == 4)
    t2 = car.notification(lambda d: d[0] == 4)
    check("position updates arrive on their own", t2 > t)
    t0 = time.time()
    n = 200
    for _ in range(n):
        car.status()
    check("%d requests in %.2f s" % (n, time.time() - t0), True)
    old = car.title()
    rows = car.ask(4, 0x18, b"\x05")
    car.send(4, 0x1a, b"\x05" + struct.pack(">II", 0, 1000))
    names = []
    while True:
        r = car.recv(0.5)
        if not r: break
        if r[1] == 0x1b: names.append(r[2][4:].rstrip(b"\0").decode())
        elif r[1] != 0x27: break
        if len(names) == struct.unpack(">I", rows)[0]: break
    check("list: %s" % names, len(names) == 3 and names[0] == "Current song")
    for row, what in ((1, "next"), (2, "previous")):
        car.ask(4, 0x29, b"\x0b", reply=1)
        car.ask(4, 0x17, b"\x05" + struct.pack(">I", row), reply=1)
        car.notification(lambda d: d[0] == 1)
        time.sleep(2)
        while car.recv(0.01):
            pass
        check("pick %s: %s, playing" % (what, car.title()), (car.title() == old) == (row == 2) and car.status()[2] == 1)
    print("ALL OK")


def interactive(car):
    car.connect()
    print("n: next, p: previous, space: play/pause, q: quit (press enter)")
    while True:
        length, pos, state = car.status()
        idx = struct.pack(">I", car.index())
        artist = car.ask(4, 0x22, idx).rstrip(b"\0").decode()
        print("\r%s %s - %s  %d:%02d/%d:%02d   " % (
            {0: "[]", 1: "> ", 2: "||"}[state], artist, car.title(),
            pos // 60000, pos // 1000 % 60, length // 60000, length // 1000 % 60), end="", flush=True)
        if select.select([sys.stdin], [], [], 0.5)[0]:
            c = sys.stdin.readline()[:1]
            if c == "q":
                return
            if c in "np \n":
                car.ask(4, 0x29, {"n": b"\x03", "p": b"\x04"}.get(c, b"\x01"), reply=1)


if __name__ == "__main__":
    c = Car()
    script(c) if "--script" in sys.argv else interactive(c)

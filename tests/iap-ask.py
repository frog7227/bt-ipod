#!/usr/bin/env python3
"""Asks an iPod, genuine or not, the questions of a head unit that change
nothing, and prints the raw answers.  usage: sudo iap-ask.py <hidraw device>
"""
import os, re, select, struct, sys, time

dev = sys.argv[1]
desc = open("/sys/class/hidraw/%s/device/report_descriptor" % os.path.basename(dev), "rb").read()
print("report descriptor", len(desc), desc.hex())
# "id, count, output" entries
OUT = []
i = rid = cnt = 0
while i < len(desc):
    n = (0, 1, 2, 4)[desc[i] & 3]
    v = int.from_bytes(desc[i + 1:i + 1 + n], "little")
    tag = desc[i] & 0xfc
    if tag == 0x84: rid = v
    if tag == 0x94: cnt = v
    if tag == 0x90: OUT.append((rid, cnt - 1))
    i += 1 + n
fd = os.open(dev, os.O_RDWR)
buf = b""


def send(p, sync=b""):
    pkt = sync + b"\x55" + bytes([len(p)]) + p + bytes([-(len(p) + sum(p)) & 0xff])
    r, size = next(o for o in OUT if o[1] >= len(pkt))
    os.write(fd, bytes([r, 0]) + pkt.ljust(size, b"\0"))


def answers(t=0.35):
    global buf
    end, out = time.time() + t, []
    while select.select([fd], [], [], max(0, end - time.time()))[0]:
        r = os.read(fd, 2048)
        buf = (b"" if not r[1] & 1 else buf) + r[2:]
        while True:
            k = buf.find(b"\x55")
            if k < 0: break
            b = buf[k + 1:]
            off, n = (3, struct.unpack(">H", b[1:3])[0]) if b[:1] == b"\0" and len(b) > 3 else (1, b[0] if b else 999)
            if len(b) <= off + n: break
            if sum(b[:off + n + 1]) & 0xff: print("  bad checksum")
            out.append(b[off:off + n].hex(" "))
            buf = b[off + n + 1:]
    return out


def ask(what, p, sync=b"\xff"):
    send(bytes(p), sync)
    a = answers()
    print("%-34s %-28s -> %s" % (what, bytes(p).hex(" "), " | ".join(a) or "NOTHING"), flush=True)


print("unasked:", answers(1.0))
ask("iAP2 greeting", [0, 0xee])
ask("start IDPS", [0, 0x38, 0, 1])
ask("version of lingo 0, not identified", [0, 0x0f, 0])
# identify: a remote control without, then a car with authentication
for what, lingoes, opt in (("remote, no authentication", 0x05, 0), ("car", 0x41d, 2)):
    ask("identify as " + what, [0, 0x13] + list(struct.pack(">III", lingoes, opt, 0x200 if opt else 0)))
    print("  then unasked:", answers(1.0))
    ask("mode", [0, 0x03])
    ask("name", [0, 0x07])
    ask("software version", [0, 0x09])
    ask("serial", [0, 0x0b])
    ask("model", [0, 0x0d])
    for l in range(0, 0x0f):
        ask("version of lingo %d" % l, [0, 0x0f, l])
    ask("max payload", [0, 0x11])
    ask("options", [0, 0x24])
    ask("options for lingo 0", [0, 0x4b, 0])
    ask("ui mode", [0, 0x35])
    ask("event notification support", [0, 0x4d])
    ask("unknown command", [0, 0x99])
    ask("extended: play status", [4, 0, 0x1c])
    ask("display remote: state", [3, 0x0c, 0])

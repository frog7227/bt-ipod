#!/usr/bin/env python3
"""Makes a script for compare.sh: what a real car sent, if there is a log of
ipod-bt, or random requests."""
import random, re, sys

def frame(p):
    h = bytes([len(p)]) if 0 < len(p) < 253 else b"\0" + len(p).to_bytes(2, "big")
    b = h + p
    return "F " + (b"\x55" + b + bytes([-sum(b) & 255])).hex()

if sys.argv[1] == "log":
    st = dict(c="0", dev="", s="0", t="", ar="", al="", d="0", sh="0", r="0")
    last = 0
    def state(): print("S|%(c)s|%(dev)s|%(s)s|%(t)s|%(ar)s|%(al)s||%(d)s|%(sh)s|%(r)s|0" % st)
    for l in open(sys.argv[2], encoding="utf-8", errors="replace"):
        m = re.match(r"(\d+):(\d+):([\d.]+) ", l)
        if m:
            now = int((int(m[1]) * 3600 + int(m[2]) * 60 + float(m[3])) * 1000)
            while now - last >= 250: print("T 250"); last += 250
        m = re.search(r"iap << .*\[([0-9a-f ]+)\]$", l)
        if m: print(frame(bytes.fromhex(m[1])))
        m = re.search(r'bt: track "(.*)" by "(.*)" from "(.*)", (?:(\d+)m)?(\d+)s', l)
        if m: st.update(c="1", dev="Phone", t=m[1], ar=m[2], al=m[3], d=str(((int(m[4] or 0)) * 60 + int(m[5])) * 1000)); state()
        m = re.search(r"bt: (playing|paused|stopped)$", l)
        if m: st.update(c="1", s={"playing": "1", "paused": "2", "stopped": "0"}[m[1]]); state()
        m = re.search(r"disconnected$", l)
        if m: st.update(c="0"); state()
else:
    R = random.Random(int(sys.argv[2]))
    size4 = {1:3,4:4,5:4,7:4,0xb:1,0xc:7,0x10:10,0x17:5,0x18:1,0x1a:9,0x20:4,0x22:4,0x24:4,0x26:4,0x28:4,0x29:1,0x2a:10,0x2e:1,0x31:1,0x37:4,0x38:6,0x3b:1}
    size3 = {0:2,3:5,6:4,8:4,0xc:1,0x11:4,0x12:7,0x1e:2,0x1f:10}
    size0 = {0xf:1,0x13:12,0x1d:21,0x29:1,0x2b:3}
    small = lambda n: b"".join(bytes([R.choice([0,0,0,0,1,2,3])]) for _ in range(n))
    index = lambda: R.choice([0,0,1,2,3,0xffffffff]).to_bytes(4, "big")
    words = ["", "Größe", "Song", "A" * 248 + "é", "ä" * 125, "x" * 250, "Mike", "日本語"]
    for i in range(6000):
        r = R.random()
        if r < .15: print("T", R.choice([10, 100, 250, 600, 1200, 5000]))
        elif r < .25:
            dur = R.choice([0, 1000, 180000, 180999, 200000])
            print("S|%d|Pixel|%d|%s|%s|%s|%s|%d|%d|%d|%d" % (R.random() < .8, R.randrange(3), R.choice(words), R.choice(words), R.choice(words), R.choice(["", "Pop"]), dur, R.randrange(2), R.randrange(3), R.choice([0, 500, 61000])))
        elif r < .255: print("R")
        else:
            l = R.choice([0, 2, 3, 3, 4, 4, 4, 4, 10, 5])
            if l == 4:
                c = R.choice(list(range(0x46)) + [0x42] * 8 + [0x26] * 4 + [0x1a] * 4)
                if c == 0x42: d = index() + index() + R.randbytes(4)
                elif c == 0x26: d = R.choice([R.randbytes(4), b"\0\0\1\xff", b"\1", b"\0"])
                elif c == 0x1a: d = bytes([R.randrange(8)]) + index() + index()
                elif c in (0x17, 0x38): d = bytes([R.randrange(7)]) + index() + small(c == 0x38)
                elif c == 0x29: d = bytes([R.randrange(16)])
                else: d = small(size4.get(c, 0))
                p = bytes([4, 0, c]) + d
            elif l == 3:
                c = R.randrange(0x24)
                if c == 0xe: d = bytes([R.randrange(19)]) + small(R.choice([1, 2, 4]))
                elif c == 8: d = R.choice([R.randbytes(4), b"\0\0\xff\xff"])
                elif c in (0xc, 0x12): d = bytes([R.randrange(18)]) + small(size3[c] - 1)
                else: d = small(size3.get(c, 0))
                # there is no clock in the Pico
                if c == 0xc and d[0] == 9: continue
                if c == 8: d = bytes([d[0], d[1], d[2] & 0xfd, d[3]])
                p = bytes([3, c]) + d
            elif l == 0:
                c = R.choice([x for x in range(0x70) if x not in (2, 0x17)] + [5, 6, 0xee, 0x15])
                d = small(size0.get(c, 0))
                if c == 0x15: d = R.choice([b"\2\0\0\1abc", b"\2\0\1\1abc", b"\1\0"])
                if c == 0x18: d = b"sig"
                p = bytes([0, c]) + d
            elif l == 2:
                b = 1 << R.randrange(27)
                p = bytes([2, R.choice([0, 0, 0, 4, 9])]) + R.choice([b.to_bytes(4, "little"), b"\0"])
            else: p = bytes([l, R.randrange(6)]) + small(12)
            f = frame(p)
            print(f if R.random() < .97 else f[:-2] + "00")

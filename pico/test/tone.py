#!/usr/bin/env python3
"""Checks a recording of a sine: gaps, clicks, distortion.
  tone.py make <file.wav> <Hz> <seconds>   |   tone.py check <file.raw> <Hz>
Needs no numpy. Stereo, 16 bit, 44100 Hz; the right channel is half as loud."""
import array, math, struct, sys, wave
R = 44100
if sys.argv[1] == "make":
    f, n = float(sys.argv[3]), int(float(sys.argv[4]) * R)
    w = wave.open(sys.argv[2], "wb"); w.setparams((2, 2, R, 0, "NONE", ""))
    a = array.array("h")
    for i in range(n):
        v = math.sin(2 * math.pi * f * i / R); a.append(round(20000 * v)); a.append(round(10000 * v))
    w.writeframes(a.tobytes()); w.close(); sys.exit()
a = array.array("h", open(sys.argv[2], "rb").read()); f = float(sys.argv[3])
for ch, name in ((0, "left"), (1, "right")):
    x = a[ch::2]; n = 441
    env = [max(map(abs, x[i:i + n])) for i in range(0, len(x) - n, n)]
    top = max(env); quiet = [i for i, e in enumerate(env) if e < top * .7]
    runs = []
    for i in quiet:
        if runs and i == runs[-1][1] + 1: runs[-1][1] = i
        else: runs.append([i, i])
    # fit a sine to blocks of 50 ms, the clocks differ a little
    worst, errs, m = 0, [], 2205
    for b in range(len(x) // m):
        s = x[b * m:b * m + m]
        if min(env[b * 5:b * 5 + 5] or [0]) < top * .7: continue
        # its frequency, from the phases of the two halves
        w = 2 * math.pi * f / R
        for _ in range(4):
            ph = []
            for o in (0, m // 2):
                ph.append(math.atan2(-sum(s[o + i] * math.sin(w * i) for i in range(m // 2)), sum(s[o + i] * math.cos(w * i) for i in range(m // 2))))
            d = (ph[1] - ph[0] - w * (m // 2) + math.pi) % (2 * math.pi) - math.pi
            w += d / (m // 2)
        c = [math.cos(w * i) for i in range(m)]; d = [math.sin(w * i) for i in range(m)]
        cc = sum(p * p for p in c); dd = sum(p * p for p in d); cd = sum(p * q for p, q in zip(c, d))
        sc = sum(p * q for p, q in zip(s, c)); sd = sum(p * q for p, q in zip(s, d)); det = cc * dd - cd * cd
        A = (sc * dd - sd * cd) / det; B = (sd * cc - sc * cd) / det
        best = sum((p - A * q - B * r) ** 2 for p, q, r in zip(s, c, d)) / m
        errs.append((best, b))
    p = top * top / 2; errs.sort()
    db = lambda e: 10 * math.log10(max(p, 1e-3) / max(e, 1e-3))
    bad = sorted(b for e, b in errs if e > 20 * errs[len(errs) // 2][0] + 1)
    print("%-5s %.1f s, peak %d, quiet: %s, signal to noise: %s" % (name, len(x) / R, top,
        (["%.2f-%.2f" % (q / 100, (r + 1) / 100) for q, r in runs[:6]] + ["... %d times" % len(runs)] * (len(runs) > 6)) or "never",
        "typical %.0f dB, worst 50 ms %.0f dB" % (db(errs[len(errs) // 2][0]), db(errs[-1][0])) if errs else "-"))
    if bad: print("      disturbed at", ["%.2f" % (b / 20) for b in bad[:12]], "s")

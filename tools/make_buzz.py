#!/usr/bin/env python3
"""Synthesise a short electric buzz (a stand-in for the electrobounce sound, which is not among
the Amiga game's samples): a harsh square wave at mains-hum pitch, chopped and decaying.

    python3 tools/make_buzz.py sounds/electro.wav [seconds] [hz]
"""
import math, random, struct, sys, wave

out = sys.argv[1]
secs = float(sys.argv[2]) if len(sys.argv) > 2 else 0.22
hz = float(sys.argv[3]) if len(sys.argv) > 3 else 100.0
rate = 8000
rnd = random.Random(1)
n = int(secs * rate)
data = []
for i in range(n):
    t = i / rate
    sq = 1.0 if math.sin(2 * math.pi * hz * t) >= 0 else -1.0          # the hum
    sq2 = 1.0 if math.sin(2 * math.pi * hz * 3.02 * t) >= 0 else -1.0  # a rasp above it
    crackle = rnd.uniform(-1, 1) if rnd.random() < 0.25 else 0.0
    chop = 1.0 if (int(t * 40) % 3) != 2 else 0.35                     # a stutter, 40 Hz
    env = min(1.0, t / 0.01) * (1.0 - t / secs) ** 0.7
    v = (0.6 * sq + 0.3 * sq2 + 0.25 * crackle) * chop * env
    data.append(max(-32767, min(32767, int(v * 26000))))
with wave.open(out, 'wb') as w:
    w.setnchannels(1); w.setsampwidth(2); w.setframerate(rate)
    w.writeframes(struct.pack('<%dh' % n, *data))
print('%s: %d samples, %.2f s at %d Hz' % (out, n, secs, rate))

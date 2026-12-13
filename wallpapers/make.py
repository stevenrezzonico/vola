#!/usr/bin/env python3
"""Draws the pictures of this directory. Python's standard library only.

usage: python3 make.py [NAME...]     without names: all of them

The pictures are made here, not taken from anywhere: flat layers and soft glows, which a PNG
holds in little space. 1920 x 1080; the desktop and the lock screen scale them to the screen.
"""
import math
import struct
import sys
import zlib

W, H = 1920, 1080


def rgb(hexa):
    return tuple(int(hexa[i:i + 2], 16) for i in (1, 3, 5))


def mix(a, b, t):
    t = 0.0 if t < 0 else 1.0 if t > 1 else t
    return (a[0] + (b[0] - a[0]) * t, a[1] + (b[1] - a[1]) * t, a[2] + (b[2] - a[2]) * t)


def ramp(stops, t):
    """A colour on a line of (place, colour) stops."""
    for (p0, c0), (p1, c1) in zip(stops, stops[1:]):
        if t <= p1:
            return mix(c0, c1, (t - p0) / (p1 - p0))
    return stops[-1][1]


def ridge(x, base, waves):
    """The height of a line of hills at x: a sum of sines, (length, height, shift)."""
    return base + sum(a * math.sin(x / l + s) for l, a, s in waves)


def layered(sky, layers, sun=None):
    """A sky and lines of hills in front of each other, each with its own colours.
    sun: (x, y, radius, colour, glow, reach of the glow[, bite])."""
    lines = [[ridge(x, base, waves) for x in range(W)] for base, waves, _, _ in layers]
    rows = []
    for y in range(H):
        back = ramp(sky, y / H)
        row = bytearray()
        for x in range(W):
            c = back
            if sun:
                d = math.hypot(x - sun[0], y - sun[1])
                c = mix(c, sun[3], sun[4] * math.exp(-max(d, sun[2]) / sun[5]))  # its glow
                disc = sun[2] - d + 0.5
                if disc > 0 and len(sun) > 6:  # a round bite: (x, y, radius) in radii of the disc
                    bx, by, br = (v * sun[2] for v in sun[6])
                    disc = min(disc, math.hypot(x - sun[0] - bx, y - sun[1] - by) - br + 0.5)
                c = mix(c, sun[3], disc)
            for line, (_, _, top, bottom) in zip(lines, layers):
                cover = y - line[x] + 0.5  # one pixel of soft edge
                if cover > 0:
                    c = mix(c, mix(top, bottom, (y - line[x]) / (H - line[x] + 1)), cover)
            row += bytes((int(c[0] + 0.5), int(c[1] + 0.5), int(c[2] + 0.5)))
        rows.append(bytes(row))
    return rows


def glows(back, lights):
    """Soft lights on a ground: (x, y, reach, colour, strength), places as parts of the picture."""
    rows = []
    for y in range(H):
        ground = ramp(back, y / H)
        row = bytearray()
        for x in range(W):
            c = ground
            for lx, ly, reach, colour, strength in lights:
                d2 = ((x - lx * W) / (reach * W)) ** 2 + ((y - ly * H) / (reach * W)) ** 2
                c = mix(c, colour, strength * math.exp(-d2))
            row += bytes((int(c[0] + 0.5), int(c[1] + 0.5), int(c[2] + 0.5)))
        rows.append(bytes(row))
    return rows


def png(path, rows):
    def chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))
    raw = bytearray()
    before = bytes(W * 3)
    for row in rows:  # the "up" filter: a row as its difference from the one above
        raw += b"\x02" + bytes((a - b) & 255 for a, b in zip(row, before))
        before = row
    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", W, H, 8, 2, 0, 0, 0)) +
                chunk(b"IDAT", zlib.compress(bytes(raw), 9)) + chunk(b"IEND", b""))


PICTURES = {
    # Blue mountains at noon.
    "Peaks": lambda: layered(
        [(0, rgb("#7fb2e8")), (0.6, rgb("#d6e8f7")), (1, rgb("#eef5fb"))],
        [(560, [(310, 70, 0.4), (97, 34, 1.9), (41, 12, 0.3)], rgb("#a9c6e4"), rgb("#bcd3ea")),
         (660, [(260, 80, 2.2), (120, 30, 0.7), (37, 10, 2.5)], rgb("#7c9fc9"), rgb("#93b1d4")),
         (770, [(350, 70, 4.0), (140, 34, 1.1), (53, 9, 0.2)], rgb("#52749f"), rgb("#6788b1")),
         (880, [(420, 60, 1.3), (170, 26, 3.3), (61, 8, 1.0)], rgb("#2f4c74"), rgb("#3f5f8a")),
         (990, [(520, 40, 5.1), (210, 18, 0.5)], rgb("#1b3050"), rgb("#243d62"))]),
    # Sand hills under an evening sun.
    "Dunes": lambda: layered(
        [(0, rgb("#f6b28a")), (0.5, rgb("#fbd3a6")), (1, rgb("#fde9c9"))],
        [(640, [(480, 60, 0.9), (190, 18, 2.4)], rgb("#f0a877"), rgb("#f4b98c")),
         (740, [(560, 70, 3.6), (230, 20, 0.2)], rgb("#e58d5f"), rgb("#eba274")),
         (850, [(640, 60, 5.4), (260, 16, 1.5)], rgb("#cf6f4c"), rgb("#da855d")),
         (960, [(720, 44, 2.0), (300, 12, 4.2)], rgb("#a9503f"), rgb("#bb644b"))],
        sun=(1380, 330, 88, rgb("#fff3d6"), 0.5, 420)),
    # Night hills and the moon of the Vola menu (moon_in() in src/vola-bar.c): the default lock screen.
    "Night": lambda: layered(
        [(0, rgb("#0b1026")), (0.65, rgb("#23284f")), (1, rgb("#3a3566"))],
        [(700, [(330, 60, 1.2), (110, 26, 0.3), (45, 9, 2.0)], rgb("#1d2247"), rgb("#232850")),
         (820, [(400, 64, 3.9), (150, 24, 1.4)], rgb("#141833"), rgb("#191e3d")),
         (950, [(520, 46, 0.6), (200, 16, 2.8)], rgb("#0a0d1f"), rgb("#0e1228"))],
        sun=(480, 260, 60, rgb("#f4f1e4"), 0.35, 260, (1.105, -0.263, 0.842))),
    # Soft lights, cool.
    "Glow": lambda: glows(
        [(0, rgb("#dfe9fb")), (1, rgb("#f3e9f7"))],
        [(0.15, 0.2, 0.34, rgb("#8fc4ff"), 0.9), (0.85, 0.15, 0.3, rgb("#c9a7ff"), 0.85),
         (0.7, 0.95, 0.36, rgb("#ffc4d8"), 0.9), (0.2, 0.9, 0.3, rgb("#a8f0e0"), 0.8)]),
    # Soft lights on a dark ground.
    "Ember": lambda: glows(
        [(0, rgb("#12121c")), (1, rgb("#1b1622"))],
        [(0.2, 0.85, 0.36, rgb("#b8324f"), 0.85), (0.8, 0.9, 0.32, rgb("#e0763a"), 0.75),
         (0.6, 0.1, 0.3, rgb("#3b2f7a"), 0.8), (0.05, 0.1, 0.24, rgb("#1f4f7a"), 0.7)]),
}

if __name__ == "__main__":
    here = __file__.rsplit("make.py", 1)[0]
    for name in sys.argv[1:] or PICTURES:
        png(here + name + ".png", PICTURES[name]())
        print(name)

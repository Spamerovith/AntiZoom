"""Рисует иконку AntiZoom (щит с перечёркнутой камерой) в assets/icon.ico и icon.png.
Без зависимостей: python assets/make_icon.py
"""
import math
import os
import struct
import zlib

SIZES = [16, 20, 24, 32, 40, 48, 64, 128, 256]


def rbox(x, y, cx, cy, hw, hh, r):
    qx, qy = abs(x - cx) - hw + r, abs(y - cy) - hh + r
    return math.hypot(max(qx, 0), max(qy, 0)) + min(max(qx, qy), 0) - r


def in_poly(x, y, pts):
    inside = False
    for (ax, ay), (bx, by) in zip(pts, pts[1:] + pts[:1]):
        if (ay > y) != (by > y) and x < (bx - ax) * (y - ay) / (by - ay) + ax:
            inside = not inside
    return inside


def segment(x, y, ax, ay, bx, by):
    dx, dy = bx - ax, by - ay
    t = max(0, min(1, ((x - ax) * dx + (y - ay) * dy) / (dx * dx + dy * dy)))
    return math.hypot(x - ax - t * dx, y - ay - t * dy)


def bezier(p0, p1, p2, p3, n=24):
    out = []
    for i in range(n + 1):
        t = i / n
        u = 1 - t
        out.append(tuple(u**3 * a + 3 * u * u * t * b + 3 * u * t * t * c + t**3 * d
                         for a, b, c, d in zip(p0, p1, p2, p3)))
    return out


SHIELD = ([(.5, .13), (.81, .25), (.81, .49)]
          + bezier((.81, .49), (.81, .69), (.68, .81), (.5, .88))
          + bezier((.5, .88), (.32, .81), (.19, .69), (.19, .49))
          + [(.19, .25)])
LENS = [(.585, .475), (.705, .385), (.705, .625), (.585, .535)]


def color(x, y, size):
    if rbox(x, y, .5, .5, .5, .5, .225) > 0:
        return None
    t = (x + y) / 2
    bg = (int(38 - 38 * t), int(145 - 57 * t), int(255 - 57 * t))
    if not in_poly(x, y, SHIELD):
        return bg
    slash = segment(x, y, .31, .30, .69, .71)
    w = .040 if size > 24 else .052
    if slash < w:
        return bg
    if slash < w + .035:
        return (255, 255, 255)
    if rbox(x, y, .43, .505, .145, .12, .04) < 0 or in_poly(x, y, LENS):
        return bg
    return (255, 255, 255)


def png(size):
    ss = 4 if size < 128 else 3
    raw = bytearray()
    for py in range(size):
        raw.append(0)
        for px in range(size):
            r = g = b = n = 0
            for sy in range(ss):
                for sx in range(ss):
                    c = color((px + (sx + .5) / ss) / size, (py + (sy + .5) / ss) / size, size)
                    if c:
                        r += c[0]; g += c[1]; b += c[2]; n += 1
            raw += bytes((r // n, g // n, b // n, n * 255 // (ss * ss))) if n else bytes(4)

    def chunk(tag, data):
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data))

    return (b"\x89PNG\r\n\x1a\n"
            + chunk(b"IHDR", struct.pack(">IIBBBBB", size, size, 8, 6, 0, 0, 0))
            + chunk(b"IDAT", zlib.compress(bytes(raw), 9)) + chunk(b"IEND", b""))


here = os.path.dirname(os.path.abspath(__file__))
images = [png(s) for s in SIZES]
head = struct.pack("<HHH", 0, 1, len(SIZES))
offset = 6 + 16 * len(SIZES)
for s, data in zip(SIZES, images):
    head += struct.pack("<BBBBHHII", s % 256, s % 256, 0, 0, 1, 32, len(data), offset)
    offset += len(data)
with open(os.path.join(here, "icon.ico"), "wb") as f:
    f.write(head + b"".join(images))
with open(os.path.join(here, "icon.png"), "wb") as f:
    f.write(images[-1])
print("ok")

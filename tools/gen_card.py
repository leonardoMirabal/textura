#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""The hub's card (docs/img/card.png, fmhub.json "image"; also the plugin manual's cover) from the splash the firmware
draws: the host's boot frame (build/fw/boot-500.ppm, made by make fw-test's tests/scripts/boot.txt), 240 x 240, its
version row (rows 210 .. 239, ui.c sp_draw) blacked out. A plain RGB PNG written byte for byte the same each time.

  python3 -I tools/gen_card.py [PPM]           write docs/img/card.png
  python3 -I tools/gen_card.py --check [PPM]   exit 1 when docs/img/card.png is not the splash (the logo moved on
                                               and the card did not: run without --check, commit the card)
"""
import os
import struct
import sys
import zlib

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT = os.path.join(ROOT, "docs", "img", "card.png")
W = H = 240
VER_Y = 210                                     # the splash's version row and below: black on the card


def read_ppm(path):
    with open(path, "rb") as f:
        d = f.read()
    parts, i = [], 0
    while len(parts) < 4:                       # P6, width, height, maxval (no comments in the host's frames)
        while d[i:i + 1].isspace():
            i += 1
        j = i
        while not d[j:j + 1].isspace():
            j += 1
        parts.append(d[i:j])
        i = j
    i += 1
    if parts[0] != b"P6" or int(parts[1]) != W or int(parts[2]) != H or int(parts[3]) != 255:
        sys.exit(f"gen_card: {path}: not a {W} x {H} P6 frame")
    return d[i:i + W * H * 3]


def png(rgb):
    rows = b"".join(b"\0" + (rgb[y * W * 3:(y + 1) * W * 3] if y < VER_Y else bytes(W * 3)) for y in range(H))

    def chunk(t, b):
        return struct.pack(">I", len(b)) + t + b + struct.pack(">I", zlib.crc32(t + b) & 0xFFFFFFFF)
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", W, H, 8, 2, 0, 0, 0))
            + chunk(b"IDAT", zlib.compress(rows, 9)) + chunk(b"IEND", b""))


def main():
    args = [a for a in sys.argv[1:] if a != "--check"]
    ppm = args[0] if args else os.path.join(ROOT, "build", "fw", "boot-500.ppm")
    data = png(read_ppm(ppm))
    if "--check" in sys.argv:
        old = open(OUT, "rb").read() if os.path.exists(OUT) else b""
        if old != data:
            print("FAIL  card: docs/img/card.png is not the firmware's splash (python3 -I tools/gen_card.py, commit it)")
            return 1
        print("ok    card")
        return 0
    with open(OUT, "wb") as f:
        f.write(data)
    print(f"{os.path.relpath(OUT, ROOT)}: {W} x {H}, {len(data)} bytes")
    return 0


if __name__ == "__main__":
    sys.exit(main())

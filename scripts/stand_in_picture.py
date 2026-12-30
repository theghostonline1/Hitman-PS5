#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 theghostonline
"""Draws the picture the menus show when the picture host doesn't have one (a reticle on dark grey, 693x517 like
the host's own) and writes it as server/peacock/components/ps5/ps5Pictures.ts. Drawn here from nothing: no game art in it.

usage: python3 -I scripts/stand_in_picture.py [out.jpg]     (macOS: sips makes the JPEG)
"""
import base64
import math
import os
import struct
import subprocess
import sys
import tempfile
import zlib

W, H = 693, 517
OUT = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "server", "peacock", "components", "ps5", "ps5Pictures.ts")


def mix(a, b, t):
    return tuple(x + (y - x) * t for x, y in zip(a, b))


def cover(d):
    """How much of a pixel a shape covers, from the distance to its edge."""
    return min(1.0, max(0.0, 0.5 - d))


def pixel(x, y):
    dx, dy = x + 0.5 - W / 2, y + 0.5 - H / 2
    r = math.hypot(dx, dy)
    edge = min(1.0, r / math.hypot(W / 2, H / 2))
    c = mix((50, 54, 60), (17, 19, 22), edge ** 1.5)
    line, red = (128, 134, 142), (196, 32, 38)
    ring = abs(r - 84) - 2.5
    a, b = (abs(dx), abs(dy)) if abs(dx) > abs(dy) else (abs(dy), abs(dx))
    tick = max(b - 2.5, abs(a - 84) - 30)
    c = mix(c, line, cover(min(ring, tick)))
    return mix(c, red, cover(r - 7))


def png(path):
    rows = b"".join(b"\0" + bytes(round(v) for x in range(W) for v in pixel(x, y)) for y in range(H))

    def part(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))
    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n" + part(b"IHDR", struct.pack(">IIBBBBB", W, H, 8, 2, 0, 0, 0)) + part(b"IDAT", zlib.compress(rows, 9)) + part(b"IEND", b""))


def bare(jpg):
    """The JPEG without the Exif and Photoshop blocks sips adds."""
    out, at = jpg[:2], 2
    while jpg[at + 1] != 0xDA:
        size = 2 + struct.unpack(">H", jpg[at + 2:at + 4])[0]
        if jpg[at + 1] not in (0xE1, 0xED):
            out += jpg[at:at + size]
        at += size
    return out + jpg[at:]


def main():
    with tempfile.TemporaryDirectory() as tmp:
        src, jpg = os.path.join(tmp, "a.png"), sys.argv[1] if len(sys.argv) > 1 else os.path.join(tmp, "a.jpg")
        png(src)
        subprocess.run(["sips", "-s", "format", "jpeg", "-s", "formatOptions", "82", src, "--out", jpg], check=True, stdout=subprocess.DEVNULL)
        data = bare(open(jpg, "rb").read())
    text = base64.b64encode(data).decode()
    head = open(OUT).read().split("export const")[0]
    with open(OUT, "w") as f:
        f.write(head + "export const STAND_IN_JPEG = Buffer.from(\n    [\n" + "".join(f'        "{text[i:i + 68]}",\n' for i in range(0, len(text), 68))
                + '    ].join(""),\n    "base64",\n)\n')
    print(f"{len(data)} bytes, {OUT}")


if __name__ == "__main__":
    main()

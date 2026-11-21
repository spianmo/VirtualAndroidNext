#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Compare two 8-bit RGB or RGBA PNG images pixel by pixel (the Android boot
test's screencap check: the guest's `screencap -p` against the renderer's
readback of the same screen).

    png-compare.py <a.png> <b.png> [--min-equal F] [--tolerance N]

A pixel is equal when no channel of R, G, B differs by more than
--tolerance (default 0); alpha is ignored. Prints the sizes, the fraction of
equal pixels, the largest channel difference and the bounding box of the
differing pixels. Exit status 0 when the sizes match and the fraction of
equal pixels is at least --min-equal (default 1.0), 1 otherwise, 2 on usage
or an unreadable file. Standard library only (zlib).
"""
from __future__ import annotations

import argparse
import struct
import sys
import zlib

PNG_MAGIC = b"\x89PNG\r\n\x1a\n"


class PngError(Exception):
    pass


def read_png(path: str) -> tuple[int, int, int, bytes]:
    """width, height, channels (3 or 4), unfiltered rows (no filter bytes)"""
    with open(path, "rb") as f:
        data = f.read()
    if not data.startswith(PNG_MAGIC):
        raise PngError(f"{path}: not a PNG file")
    pos = len(PNG_MAGIC)
    width = height = channels = 0
    idat = bytearray()
    while pos + 8 <= len(data):
        length, kind = struct.unpack(">I4s", data[pos:pos + 8])
        body = data[pos + 8:pos + 8 + length]
        pos += 12 + length
        if kind == b"IHDR":
            width, height, depth, color, _, _, interlace = struct.unpack(">IIBBBBB", body)
            if depth != 8 or color not in (2, 6) or interlace:
                raise PngError(f"{path}: only 8-bit RGB/RGBA, non-interlaced (depth {depth}, color {color})")
            channels = 4 if color == 6 else 3
        elif kind == b"IDAT":
            idat += body
        elif kind == b"IEND":
            break
    if not width or not height:
        raise PngError(f"{path}: no IHDR")
    raw = zlib.decompress(bytes(idat))
    stride = width * channels
    if len(raw) != height * (stride + 1):
        raise PngError(f"{path}: {len(raw)} bytes of image data for {width}x{height}")
    out = bytearray(height * stride)
    prev = bytearray(stride)
    for y in range(height):
        kind = raw[y * (stride + 1)]
        line = bytearray(raw[y * (stride + 1) + 1:(y + 1) * (stride + 1)])
        if kind == 1:  # Sub
            for i in range(channels, stride):
                line[i] = (line[i] + line[i - channels]) & 0xFF
        elif kind == 2:  # Up
            for i in range(stride):
                line[i] = (line[i] + prev[i]) & 0xFF
        elif kind == 3:  # Average
            for i in range(stride):
                left = line[i - channels] if i >= channels else 0
                line[i] = (line[i] + ((left + prev[i]) >> 1)) & 0xFF
        elif kind == 4:  # Paeth
            for i in range(stride):
                a = line[i - channels] if i >= channels else 0
                b = prev[i]
                c = prev[i - channels] if i >= channels else 0
                p = a + b - c
                pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                pred = a if pa <= pb and pa <= pc else (b if pb <= pc else c)
                line[i] = (line[i] + pred) & 0xFF
        elif kind != 0:
            raise PngError(f"{path}: filter {kind} in row {y}")
        out[y * stride:(y + 1) * stride] = line
        prev = line
    return width, height, channels, bytes(out)


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("a")
    ap.add_argument("b")
    ap.add_argument("--min-equal", type=float, default=1.0)
    ap.add_argument("--tolerance", type=int, default=0)
    args = ap.parse_args()
    try:
        wa, ha, ca, pa = read_png(args.a)
        wb, hb, cb, pb = read_png(args.b)
    except (OSError, PngError, zlib.error) as e:
        print(f"png-compare: {e}", file=sys.stderr)
        return 2
    print(f"png-compare: {args.a} {wa}x{ha}x{ca}, {args.b} {wb}x{hb}x{cb}")
    if (wa, ha) != (wb, hb):
        print("png-compare: the sizes differ")
        return 1
    equal = 0
    worst = 0
    box = [wa, ha, -1, -1]
    for y in range(ha):
        ra, rb = y * wa * ca, y * wb * cb
        for x in range(wa):
            ia, ib = ra + x * ca, rb + x * cb
            d = max(abs(pa[ia] - pb[ib]), abs(pa[ia + 1] - pb[ib + 1]), abs(pa[ia + 2] - pb[ib + 2]))
            if d <= args.tolerance:
                equal += 1
            else:
                box = [min(box[0], x), min(box[1], y), max(box[2], x), max(box[3], y)]
            worst = max(worst, d)
    fraction = equal / (wa * ha)
    where = f"differing pixels in x {box[0]}..{box[2]}, y {box[1]}..{box[3]}" if box[2] >= 0 else "no differing pixel"
    print(f"png-compare: {fraction:.6f} of the pixels equal (tolerance {args.tolerance}), "
          f"largest channel difference {worst}, {where}")
    return 0 if fraction >= args.min_equal else 1


if __name__ == "__main__":
    sys.exit(main())

#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Writes the stand-in text of runtime-kernel-host-darwin's kernel package.

Two 16 KiB host pages: "mov x0, #42; ret" at the start of the first and
"add x0, x0, #1; ret" at the start of the second; the rest zero.

    make_text.py <output file>
"""
import struct
import sys

PAGE = 16384


def main() -> int:
    if len(sys.argv) != 2:
        print(__doc__, file=sys.stderr)
        return 2
    text = bytearray(2 * PAGE)
    struct.pack_into("<II", text, 0, 0xD2800540, 0xD65F03C0)
    struct.pack_into("<II", text, PAGE, 0x91000400, 0xD65F03C0)
    with open(sys.argv[1], "wb") as f:
        f.write(text)
    return 0


if __name__ == "__main__":
    sys.exit(main())

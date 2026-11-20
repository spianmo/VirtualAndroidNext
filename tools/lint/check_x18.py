#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""No tracked host source names the register x18 (or w18) outside a comment.

Darwin reserves x18 and clears it when it interrupts a thread. C, C++,
Objective-C, Swift and assembly sources are scanned with their comments
removed. Generated gadget assembly is checked separately by the engine's own
bank check, and the added lines of the kernel patches by `kernel-series`
(kernel/scripts/series_common.py). Guest-register handling refers to guest x18 through the register
file, never by the host register's name.
"""
from __future__ import annotations

import argparse
import re
import subprocess
import sys
from pathlib import Path

SCANNED = {".c", ".cc", ".cpp", ".h", ".hpp", ".ipp", ".inc", ".S", ".s",
           ".m", ".mm", ".swift"}
TOKEN = re.compile(r"(?<![A-Za-z0-9_])[xw]18(?![A-Za-z0-9_])")
BLOCK = re.compile(r"/\*.*?\*/", re.S)
LINE = re.compile(r"//[^\n]*")
EXEMPT_PREFIXES = ("third_party/", "kernel/patches/")


def strip(text: str, suffix: str) -> str:
    def blank(m: re.Match) -> str:
        return re.sub(r"[^\n]", " ", m.group(0))
    text = BLOCK.sub(blank, text)
    text = LINE.sub(blank, text)
    if suffix in (".S", ".s", ".inc"):
        text = re.sub(r"(?m)(^|\s)[;@][^\n]*", blank, text)
    return text


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--root", type=Path, default=Path(__file__).resolve().parents[2])
    root = ap.parse_args().root.resolve()
    files = subprocess.run(
        ["git", "ls-files", "--cached", "--others", "--exclude-standard"],
        cwd=root, check=True, capture_output=True, text=True, stdin=subprocess.DEVNULL,
    ).stdout.splitlines()
    bad = []
    scanned = 0
    for rel in files:
        path = root / rel
        if rel.startswith(EXEMPT_PREFIXES) or path.suffix not in SCANNED or not path.is_file():
            continue
        scanned += 1
        text = strip(path.read_text(encoding="utf-8", errors="replace"), path.suffix)
        # String literals are scanned too: inline assembly lives in them.
        for m in TOKEN.finditer(text):
            line = text.count("\n", 0, m.start()) + 1
            bad.append(f"{rel}:{line}: names {m.group(0)}")
    for b in bad:
        print(b, file=sys.stderr)
    print(f"scanned {scanned} files, {len(bad)} uses of x18/w18")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())

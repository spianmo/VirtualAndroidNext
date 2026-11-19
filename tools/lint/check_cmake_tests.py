#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Tests are registered only through cmake/VanTesting.cmake.

Rejects raw add_test() anywhere else, so every test has a suite label, a
timeout and a scratch directory.
"""
from __future__ import annotations

import argparse
import re
import subprocess
import sys
from pathlib import Path

RAW = re.compile(r"^\s*add_test\s*\(", re.IGNORECASE | re.MULTILINE)
OWNER = "cmake/VanTesting.cmake"


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--root", type=Path, default=Path(__file__).resolve().parents[2])
    root = ap.parse_args().root.resolve()
    files = subprocess.run(
        ["git", "ls-files", "--cached", "--others", "--exclude-standard"],
        cwd=root, check=True, capture_output=True, text=True, stdin=subprocess.DEVNULL,
    ).stdout.splitlines()
    bad = []
    for rel in files:
        if rel == OWNER or rel.startswith(("third_party/", "kernel/")):
            continue
        if not (rel.endswith("CMakeLists.txt") or rel.endswith(".cmake")):
            continue
        text = (root / rel).read_text(encoding="utf-8", errors="replace")
        for m in RAW.finditer(text):
            bad.append(f"{rel}:{text.count(chr(10), 0, m.start()) + 1}: raw add_test(); use van_add_test()")
    for b in bad:
        print(b, file=sys.stderr)
    print(f"{len(bad)} raw add_test() calls")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())

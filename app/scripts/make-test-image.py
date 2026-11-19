#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Writes the synthetic API 37.0 image archive of the images tests
(images/tests/pylib/synthimage.py) for the app's model tests: an install and
prepare through the C API without any Google file."""
from __future__ import annotations

import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "images" / "tests" / "pylib"))

import synthimage  # noqa: E402


def main() -> int:
    if len(sys.argv) != 2:
        print("usage: make-test-image.py <out.zip>", file=sys.stderr)
        return 2
    out = Path(sys.argv[1])
    out.parent.mkdir(parents=True, exist_ok=True)
    tmp = out.with_suffix(".tmp")
    synthimage.write_api37_zip(tmp)
    tmp.replace(out)
    return 0


if __name__ == "__main__":
    sys.exit(main())

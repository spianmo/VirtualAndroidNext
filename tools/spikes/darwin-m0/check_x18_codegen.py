#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Spike M0: which compiler configurations allocate the platform register.

Compiles the register-pressure workload (kimage/work.c) to assembly with every
toolchain of this host and checks the result against the expectation: Apple
targets never use x18, ELF targets use it unless -ffixed-x18 is given. On the
Linux build server that is gcc and clang; on macOS Apple clang for Darwin,
iOS and the aarch64-linux-gnu ELF target.
"""
from __future__ import annotations

import argparse
import platform
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

USES = re.compile(r"(?<![A-Za-z0-9_])[xw]18(?![A-Za-z0-9_])")


def matrix() -> list[tuple[str, list[str], bool]]:
    """(name, compiler command, expected to use the register)"""
    base = ["-O2", "-ffreestanding", "-fno-asynchronous-unwind-tables", "-DM0_WORK_NAME=w", "-S"]
    rows: list[tuple[str, list[str], bool]] = []
    if platform.system() == "Darwin":
        cc = ["xcrun", "clang"]
        rows += [
            ("apple-clang-macos", cc + ["-target", "arm64-apple-macos13"] + base, False),
            ("apple-clang-ios", cc + ["-target", "arm64-apple-ios17.0"] + base, False),
            ("apple-clang-elf", cc + ["--target=aarch64-linux-gnu"] + base, True),
            ("apple-clang-elf-ffixed-x18", cc + ["--target=aarch64-linux-gnu", "-ffixed-x18"] + base, False),
        ]
    else:
        for name in ("gcc", "clang-18", "clang"):
            if shutil.which(name):
                rows += [
                    (name, [name] + base, True),
                    (f"{name}-ffixed-x18", [name, "-ffixed-x18"] + base, False),
                ]
    return rows


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--source", type=Path, required=True)
    args = ap.parse_args()
    failures = 0
    with tempfile.TemporaryDirectory() as tmp:
        for name, cmd, expect in matrix():
            out = Path(tmp) / f"{name}.s"
            p = subprocess.run(cmd + [str(args.source), "-o", str(out)], capture_output=True, text=True,
                               stdin=subprocess.DEVNULL, timeout=120)
            if p.returncode != 0:
                print(f"m0.codegen.{name}=compile failed: {p.stderr.strip()[:200]}")
                failures += 1
                continue
            text = out.read_text()
            body = "\n".join(l for l in text.splitlines() if not l.lstrip().startswith(("//", ";", "#", ".")))
            uses = len(USES.findall(body))
            ok = (uses > 0) == expect
            print(f"m0.codegen.{name}={uses} uses ({'expected' if ok else 'UNEXPECTED'})")
            failures += 0 if ok else 1
    print(f"m0.codegen.failures={failures}")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())

#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Tracked files carry no personal or site-specific values.

Generic rules reject home-directory and volume paths, private network
addresses (but the Android emulator's guest network 10.0.2.0/24, a fixed
address plan of the guest, not a site's), Apple Team IDs in build settings,
and coding-session trailers.
A private denylist kept outside the repository adds the site's own values
(account names, host names, addresses): one literal per line in
$VAN_PRIVATE_DENYLIST or ~/.config/virtualandroidnext/denylist.txt. The check
passes without it, and says so.
"""
from __future__ import annotations

import argparse
import os
import re
import subprocess
import sys
from pathlib import Path

GENERIC = [
    ("home path", re.compile(r"/Users/(?!<)[A-Za-z0-9._-]+|/home/(?!<)[A-Za-z0-9._-]+")),
    ("volume path", re.compile(r"/Volumes/(?!<)[A-Za-z0-9._ -]+")),
    ("private IPv4 address", re.compile(
        r"\b(?:10\.(?!0\.2\.\d)\d{1,3}|192\.168|172\.(?:1[6-9]|2\d|3[01]))\.\d{1,3}\.\d{1,3}\b")),
    ("Apple Team ID", re.compile(r"DEVELOPMENT_TEAM\s*=\s*[A-Z0-9]{10}\b")),
    ("session trailer", re.compile(r"^Claude-Session:", re.MULTILINE)),
]
# Files that legitimately describe the rules above.
EXEMPT_FILES = {"tools/lint/check_portability.py"}
EXEMPT_PREFIXES = ("LICENSE", "LICENSES/", "third_party/")
BINARY_SUFFIXES = {".png", ".jpg", ".jpeg", ".gif", ".pdf", ".zip", ".gz", ".xz",
                   ".zst", ".img", ".bin", ".o", ".a", ".dylib", ".so", ".ico"}


def tracked_files(root: Path) -> list[str]:
    out = subprocess.run(
        ["git", "ls-files", "--cached", "--others", "--exclude-standard"],
        cwd=root, check=True, capture_output=True, text=True, stdin=subprocess.DEVNULL,
    ).stdout
    return [line for line in out.splitlines() if line]


def load_denylist() -> tuple[list[str], str]:
    path = os.environ.get("VAN_PRIVATE_DENYLIST") or str(
        Path.home() / ".config" / "virtualandroidnext" / "denylist.txt")
    p = Path(path)
    if not p.is_file():
        return [], f"no private denylist at {p}; generic rules only"
    words = [w.strip() for w in p.read_text(encoding="utf-8").splitlines()]
    words = [w for w in words if w and not w.startswith("#")]
    return words, f"private denylist: {len(words)} entries"


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--root", type=Path, default=Path(__file__).resolve().parents[2])
    ap.add_argument("--list-rules", action="store_true")
    args = ap.parse_args()
    deny, deny_note = load_denylist()
    if args.list_rules:
        for name, rx in GENERIC:
            print(f"{name}: {rx.pattern}")
        print(deny_note)
        return 0
    root = args.root.resolve()
    failures = []
    for rel in tracked_files(root):
        if rel in EXEMPT_FILES or rel.startswith(EXEMPT_PREFIXES):
            continue
        path = root / rel
        if not path.is_file() or path.suffix.lower() in BINARY_SUFFIXES:
            continue
        try:
            text = path.read_text(encoding="utf-8")
        except (UnicodeDecodeError, OSError):
            continue
        for name, rx in GENERIC:
            for m in rx.finditer(text):
                line = text.count("\n", 0, m.start()) + 1
                failures.append(f"{rel}:{line}: {name}: {m.group(0)!r}")
        lowered = text.lower()
        for word in deny:
            idx = lowered.find(word.lower())
            if idx >= 0:
                line = text.count("\n", 0, idx) + 1
                failures.append(f"{rel}:{line}: private value from the denylist")
    for f in failures:
        print(f, file=sys.stderr)
    print(f"{deny_note}; {len(failures)} findings")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())

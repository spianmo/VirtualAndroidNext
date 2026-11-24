#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Every tracked first-party source file carries an SPDX header.

The identifier must be one the location allows (see LICENSES/README.md):
GPL-2.0-or-later by default, GPL-2.0-only for code derived from Linux or from
GPL-2.0-only originals, Apache-2.0 only where a component says so (the app's
host bridges ported from the user's earlier VirtualAndroid app).
"""
from __future__ import annotations

import argparse
import re
import subprocess
import sys
from pathlib import Path

SOURCE_SUFFIXES = {
    ".c", ".cc", ".cpp", ".h", ".hpp", ".ipp", ".inc", ".S", ".s", ".mm", ".m",
    ".swift", ".py", ".sh", ".cmake", ".txt", ".ld", ".lds",
    ".yml", ".yaml", ".xcconfig", ".plist", ".entitlements", ".xcprivacy",
    ".tbl", ".fragment", ".profile",
}
SHEBANG_TOOLS = re.compile(r"^#!.*\b(sh|bash|python3?)\b")
SPDX = re.compile(r"SPDX-License-Identifier:\s*([A-Za-z0-9.+\- ()]+?)\s*(\*/|-->)?$")

# Paths that are not first-party source or carry their own licence text.
EXEMPT = (
    "LICENSE", "LICENSES/", "third_party/", "kernel/patches/",
    "images/fixtures/", "tests/fixtures/",
)
ALLOWED_DEFAULT = {"GPL-2.0-or-later", "GPL-2.0-only"}
# Location rules: prefix -> allowed identifiers.
ALLOWED_BY_PREFIX = {
    "kernel/": {"GPL-2.0-only", "GPL-2.0-or-later"},
    "app/VirtualAndroidNext/Bridges/": {"Apache-2.0", "GPL-2.0-or-later"},
}


def tracked_files(root: Path) -> list[str]:
    out = subprocess.run(
        ["git", "ls-files", "--cached", "--others", "--exclude-standard"],
        cwd=root, check=True, capture_output=True, text=True, stdin=subprocess.DEVNULL,
    ).stdout
    return [line for line in out.splitlines() if line]


def needs_header(rel: str, path: Path) -> bool:
    if rel.startswith(EXEMPT) or rel in EXEMPT:
        return False
    name = path.name
    if name == "CMakeLists.txt":
        return True
    if path.suffix == ".txt":
        return False
    if path.suffix in SOURCE_SUFFIXES:
        return True
    if not path.suffix:
        try:
            first = path.open("r", encoding="utf-8", errors="replace").readline()
        except OSError:
            return False
        return bool(SHEBANG_TOOLS.match(first))
    return False


def header_identifier(path: Path) -> str | None:
    try:
        with path.open("r", encoding="utf-8", errors="replace") as f:
            for _ in range(12):
                line = f.readline()
                if not line:
                    break
                m = SPDX.search(line.strip())
                if m:
                    return m.group(1).strip()
    except OSError:
        return None
    return None


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--root", type=Path,
                    default=Path(__file__).resolve().parents[2])
    args = ap.parse_args()
    root = args.root.resolve()
    failures = []
    checked = 0
    for rel in tracked_files(root):
        path = root / rel
        if not path.is_file() or not needs_header(rel, path):
            continue
        checked += 1
        ident = header_identifier(path)
        if ident is None:
            failures.append(f"{rel}: no SPDX-License-Identifier in the first 12 lines")
            continue
        allowed = ALLOWED_DEFAULT
        for prefix, ids in ALLOWED_BY_PREFIX.items():
            if rel.startswith(prefix):
                allowed = ids
        if ident not in allowed:
            failures.append(f"{rel}: {ident} is not allowed here ({', '.join(sorted(allowed))})")
    for f in failures:
        print(f, file=sys.stderr)
    print(f"checked {checked} files, {len(failures)} failures")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())

#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Check a kernel .config against configuration fragments.

Every "CONFIG_X=v" and "# CONFIG_X is not set" line of a fragment must hold
in the final .config; when several fragments name an option, the last one
wins, as in merge_config.sh (a later fragment overrides an earlier one). A
fragment may also declare options it wants but that cannot be enabled yet:

    # pending: CONFIG_ASHMEM=y  <reason>

Pending options are not applied; they are reported as "absent upstream"
(no Kconfig symbol in the source tree) or "dependencies not met", and the
check fails if a pending option has become enabled, so the fragment is kept
current. Exit status 0 when every active line holds.
"""
from __future__ import annotations

import argparse
import re
import sys
from pathlib import Path

SET = re.compile(r"^(CONFIG_[A-Za-z0-9_]+)=(.*)$")
UNSET = re.compile(r"^# (CONFIG_[A-Za-z0-9_]+) is not set$")
PENDING = re.compile(r"^# pending: (CONFIG_[A-Za-z0-9_]+)=(\S+)\s*(.*)$")
KCONFIG_SYM = re.compile(r"^\s*(?:menu)?config\s+([A-Za-z0-9_]+)\s*$")


def read_config(path: Path) -> dict[str, str]:
    values: dict[str, str] = {}
    for line in path.read_text(encoding="utf-8").splitlines():
        m = SET.match(line)
        if m:
            values[m.group(1)] = m.group(2)
            continue
        m = UNSET.match(line)
        if m:
            values[m.group(1)] = "n"
    return values


def kconfig_symbols(src: Path) -> set[str]:
    symbols: set[str] = set()
    for path in src.rglob("Kconfig*"):
        if not path.is_file():
            continue
        try:
            text = path.read_text(encoding="utf-8", errors="replace")
        except OSError:
            continue
        for line in text.splitlines():
            m = KCONFIG_SYM.match(line)
            if m:
                symbols.add("CONFIG_" + m.group(1))
    return symbols


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--src", type=Path, required=True, help="kernel source tree")
    ap.add_argument("--config", type=Path, required=True, help="final .config")
    ap.add_argument("fragments", type=Path, nargs="+")
    args = ap.parse_args()

    final = read_config(args.config)
    symbols = kconfig_symbols(args.src)
    failures: list[str] = []
    pending_report: list[str] = []
    checked = 0

    # The active lines, the last fragment's value of each option
    wanted: dict[str, tuple[str, str]] = {}
    for frag in args.fragments:
        for n, line in enumerate(frag.read_text(encoding="utf-8").splitlines(), 1):
            where = f"{frag.name}:{n}"
            m = PENDING.match(line)
            if m:
                sym, want, reason = m.groups()
                got = final.get(sym, "n")
                exists = sym in symbols
                if exists and got == want:
                    failures.append(f"{where}: pending {sym}={want} is now enabled; "
                                    "make it an active line")
                    continue
                state = "dependencies not met" if exists else "absent upstream"
                pending_report.append(f"  {sym}={want}: {state}"
                                      + (f" ({reason})" if reason else ""))
                continue
            m = SET.match(line)
            if m:
                sym, want = m.groups()
            else:
                m = UNSET.match(line)
                if not m:
                    continue
                sym, want = m.group(1), "n"
            wanted.pop(sym, None)
            wanted[sym] = (want, where)

    for sym, (want, where) in wanted.items():
        checked += 1
        got = final.get(sym, "n")
        if got != want:
            if sym not in symbols:
                why = "no such Kconfig symbol"
            else:
                why = f"got {got}"
            failures.append(f"{where}: {sym}={want}: {why}")

    print(f"check-config: {checked} options checked, {len(failures)} mismatches, "
          f"{len(pending_report)} pending")
    if pending_report:
        print("pending options:")
        print("\n".join(pending_report))
    for f in failures:
        print(f"check-config: {f}", file=sys.stderr)
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())

#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Check engine/tests/a64_inventory.tsv against the decode table.

- every form of src/decode/a64.tbl (with the @fpsimd forms of
  gen/a64_fpsimd.py) has exactly one inventory row, in table order, and the
  inventory has no other forms;
- the row's class and status match the table;
- implemented and unimplemented forms name at least one test, and every
  named test exists: diff:<class> is a class of native_diff.cc, unit:<name>
  is a TEST(name) in the unit test sources;
- every implemented form names a differential class, or a nodiff reason
  (profile: the engine answers the CPU profile's value, not the host's;
  clock: the value changes between runs) together with a unit test.
engine-native-diff --inventory then checks that each class that ran reached
every form attributed to it.
"""
from __future__ import annotations

import argparse
import re
import sys
from pathlib import Path

STATUS = {"impl": "implemented", "unimpl": "unimplemented", "undef": "undefined"}
NODIFF = {"profile", "clock"}


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--table", type=Path, required=True)
    ap.add_argument("--inventory", type=Path, required=True)
    ap.add_argument("--gen-dir", type=Path, required=True)
    args = ap.parse_args()
    sys.path.insert(0, str(args.gen_dir))
    from gen_decode import parse_table  # noqa: E402

    forms = parse_table(args.table)
    tests_dir = args.inventory.parent
    unit = set()
    for src in tests_dir.glob("test_*.cc"):
        unit |= set(re.findall(r"^TEST\((\w+)\)", src.read_text(), re.MULTILINE))
    diff_src = (tests_dir / "native_diff.cc").read_text()
    diff = set(re.findall(r'\{"(\w+)", \[\]\(Gen& g\)', diff_src))

    rows = []
    errors = []
    for lineno, line in enumerate(args.inventory.read_text().splitlines(), 1):
        if not line or line.startswith("#"):
            continue
        cols = line.split("\t")
        if cols[0] == "form":
            continue
        if len(cols) == 4:
            cols.append("")
        if len(cols) != 5:
            errors.append(f"line {lineno}: expected 5 tab-separated columns")
            continue
        rows.append((lineno, cols))

    names = [c[0] for _, c in rows]
    if len(set(names)) != len(names):
        errors.append("inventory lists a form more than once")
    table_names = [f.name for f in forms]
    for missing in sorted(set(table_names) - set(names)):
        errors.append(f"{missing}: in the decode table but not in the inventory")
    for extra in sorted(set(names) - set(table_names)):
        errors.append(f"{extra}: in the inventory but not in the decode table")
    if not errors and names != table_names:
        errors.append("inventory rows are not in decode table order")

    by_name = {f.name: f for f in forms}
    counts = {"implemented": 0, "unimplemented": 0, "undefined": 0}
    for lineno, (name, cls, status, tests, _notes) in rows:
        f = by_name.get(name)
        if not f:
            continue
        if cls != f.cls:
            errors.append(f"line {lineno}: {name}: class {cls}, table says {f.cls}")
        if status != STATUS[f.status]:
            errors.append(f"line {lineno}: {name}: status {status}, table says {STATUS[f.status]}")
        counts[status] = counts.get(status, 0) + 1
        refs = [] if tests in ("-", "") else tests.split(",")
        if f.status in ("impl", "unimpl") and not refs:
            errors.append(f"line {lineno}: {name}: {status} but no test is named")
        kinds = {r.partition(":")[0] for r in refs}
        if f.status == "impl" and "diff" not in kinds:
            if "nodiff" not in kinds:
                errors.append(f"line {lineno}: {name}: implemented but no differential test is named")
            elif "unit" not in kinds:
                errors.append(f"line {lineno}: {name}: nodiff needs a unit test")
            else:
                counts["nodiff"] = counts.get("nodiff", 0) + 1
        for ref in refs:
            kind, _, what = ref.partition(":")
            if kind == "diff" and what not in diff:
                errors.append(f"line {lineno}: {name}: no differential class '{what}'")
            elif kind == "unit" and what not in unit:
                errors.append(f"line {lineno}: {name}: no unit test '{what}'")
            elif kind == "nodiff" and (what not in NODIFF or f.status != "impl"):
                errors.append(f"line {lineno}: {name}: bad nodiff reason '{what}'")
            elif kind not in ("diff", "unit", "nodiff"):
                errors.append(f"line {lineno}: {name}: unknown test reference '{ref}'")
    for e in errors:
        print(e, file=sys.stderr)
    print(f"{len(rows)} forms: {counts['implemented']} implemented ({counts.get('nodiff', 0)} without "
          f"a differential test by design), {counts['unimplemented']} unimplemented, "
          f"{counts['undefined']} undefined; {len(errors)} problems")
    return 1 if errors else 0


if __name__ == "__main__":
    sys.exit(main())

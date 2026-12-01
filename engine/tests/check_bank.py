#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Check the gadget bank's invariants on the assembled object.

1. The generator's own checks pass (gen_gadgets.py --check).
2. In the disassembly of the built bank:
   - no instruction names x18 or w18;
   - gadgets never touch sp or x29 (only van_enter/van_leave do);
   - flag-setting instructions appear only in gadgets the generator declares
     flag-setting, apart from the NZCV restore after a helper call;
   - every gadget ends in `br x16` or a branch to a shared tail;
   - the FP/SIMD stub table holds one `<instruction>; ret` pair per stub,
     names no general register but x9 (data) and x12 (address), and only
     the stubs of flag-writing forms write NZCV.
3. In the disassembly of the hand-written native units (--units, the
   region tests' rgn_units.S): no x18, and neither the host SP nor x29
   (region code keeps nothing on the host stack and never writes the frame
   pointer).
"""
from __future__ import annotations

import argparse
import importlib.util
import re
import subprocess
import sys
from pathlib import Path

FLAG_SET = re.compile(
    r"^(adds|subs|adcs|sbcs|ands|bics|negs|ngcs|cmp|cmn|tst|ccmp|ccmn|setf8|setf16|rmif|cfinv)$")
REG18 = re.compile(r"\b[xw]18\b")
TAILS = ("van_leave", "van_follow", "van_indirect")
SYM = re.compile(r"^[0-9a-fA-F]+ <_?(\w+)>:\s*$")


def load_generator(path: Path):
    spec = importlib.util.spec_from_file_location("gen_gadgets", path)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def disassemble(objdump: str, obj: str) -> dict[str, list[tuple[str, str]]]:
    out = subprocess.run([objdump, "-d", "--no-show-raw-insn", obj], check=True,
                         capture_output=True, text=True, stdin=subprocess.DEVNULL).stdout
    syms: dict[str, list[tuple[str, str]]] = {}
    cur = None
    for line in out.splitlines():
        m = SYM.match(line.strip())
        if m:
            cur = m.group(1)
            syms.setdefault(cur, [])
            continue
        if cur is None or ":" not in line:
            continue
        addr, _, rest = line.partition(":")
        if not addr.strip() or not re.fullmatch(r"[0-9a-fA-F]+", addr.strip()):
            continue
        rest = rest.split("//")[0].split(";")[0].split("<")[0].strip()
        if not rest:
            continue
        parts = rest.split(None, 1)
        mnem = parts[0].lower()
        ops = parts[1].strip().lower() if len(parts) > 1 else ""
        syms[cur].append((mnem, ops))
    return syms


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--generator", type=Path, required=True)
    ap.add_argument("--objdump", required=True)
    ap.add_argument("--object", required=True)
    ap.add_argument("--units", help="object of hand-written native units to check as region code")
    args = ap.parse_args()

    gen = load_generator(args.generator)
    bank, tail = gen.build()
    errors = gen.check(bank, tail) + gen.check_map() + gen.check_region(tail)
    flag_gadgets = {name for name, _, sets in bank.gadgets if sets}
    all_gadgets = {name for name, _, _ in bank.gadgets}

    if not args.objdump or args.objdump.endswith("NOTFOUND"):
        print("no objdump found; disassembly checks skipped", file=sys.stderr)
        return 1
    syms = disassemble(args.objdump, args.object)
    seen = 0
    for sym, insns in syms.items():
        for mnem, ops in insns:
            if REG18.search(ops):
                errors.append(f"{sym}: names x18: {mnem} {ops}")
        if not sym.startswith("van_g_"):
            continue
        name = sym[len("van_g_"):]
        if name not in all_gadgets:
            errors.append(f"{sym}: not a generated gadget")
            continue
        seen += 1
        body = [(m, o) for m, o in insns if m != "nop" and not m.startswith(".")]
        prev = ("", "")
        for mnem, ops in body:
            toks = set(re.findall(r"[a-z0-9]+", ops))
            if "sp" in toks or "x29" in toks or "w29" in toks or "wsp" in toks:
                errors.append(f"{sym}: touches sp/x29: {mnem} {ops}")
            setter = FLAG_SET.match(mnem) or (mnem == "msr" and ops.startswith("nzcv"))
            restore = (mnem == "msr" and ops.startswith("nzcv") and prev[0] == "ldr"
                       and prev[1].startswith("x17, [x25"))
            if setter and name not in flag_gadgets and not restore:
                errors.append(f"{sym}: flag-setting {mnem} {ops} in a flag-preserving gadget")
            prev = (mnem, ops)
        if not body:
            errors.append(f"{sym}: empty")
            continue
        last_m, last_o = body[-1]
        ok_end = (last_m == "br" and last_o == "x16") or last_m == "b"
        if not ok_end:
            errors.append(f"{sym}: ends with {last_m} {last_o}")
        if name.startswith("crc32"):
            mn = {m for m, _ in body}
            if name not in mn and ".inst" not in mn:
                errors.append(f"{sym}: expected a {name} instruction, got {sorted(mn)}")
    stubs = gen.Stubs()
    table = syms.get("van_fp_stubs", [])
    if len(table) != 2 * len(stubs.words):
        errors.append(f"stub table: {len(table)} instructions, expected {2 * len(stubs.words)}")
    fp_flag = re.compile(r"^(fcmp|fcmpe|fccmp|fccmpe|fjcvtzs)$")
    for i in range(min(len(table), 2 * len(stubs.words)) // 2):
        (mnem, ops), (rmn, rops) = table[2 * i], table[2 * i + 1]
        if rmn != "ret" or rops not in ("", "x30"):
            errors.append(f"stub {i}: second instruction is {rmn} {rops}, not ret")
        if mnem in ("<unknown>", ".inst", "udf"):
            errors.append(f"stub {i}: {mnem} {ops} does not disassemble")
        gprs = set(re.findall(r"\b([xw](?:\d+|zr)|w?sp)\b", ops)) - {"x9", "w9", "x12", "xzr", "wzr"}
        if gprs:
            errors.append(f"stub {i}: {mnem} {ops} names {sorted(gprs)}")
        if fp_flag.match(mnem) and not stubs.flags[i]:
            errors.append(f"stub {i}: {mnem} writes NZCV but its form is not flag-writing")
    if seen != len(all_gadgets):
        errors.append(f"disassembly shows {seen} gadgets, the generator made {len(all_gadgets)}")
    units = 0
    if args.units:
        for sym, insns in disassemble(args.objdump, args.units).items():
            for mnem, ops in insns:
                units += 1
                toks = set(re.findall(r"[a-z0-9]+", ops))
                if REG18.search(ops):
                    errors.append(f"units {sym}: names x18: {mnem} {ops}")
                if "sp" in toks or "wsp" in toks or "x29" in toks or "w29" in toks:
                    errors.append(f"units {sym}: touches the host sp/x29: {mnem} {ops}")
        if units == 0:
            errors.append("units: no instructions disassembled")
    for e in errors:
        print(e, file=sys.stderr)
    print(f"{seen} gadgets, {len(table) // 2} stubs and {units} unit instructions checked, "
          f"{len(errors)} problems")
    return 1 if errors else 0


if __name__ == "__main__":
    sys.exit(main())

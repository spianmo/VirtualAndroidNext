#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Check that the engine executes exactly the encodings of the CPU profile.

LLVM's disassembler, restricted to the profile's features, is the oracle: a
word must be decoded by LLVM exactly when the translator accepts it
(engine_decode_accepts). Swept, with bits 31:10 varying:
  - FP/SIMD data processing (op0 x111) and loads and stores (op0 x1x0,
    general and FP/SIMD registers), register fields 9:0 zero;
  - integer data processing (op0 100x and x101) and branches, exception
    generation and system instructions (op0 101x), register fields 9:0
    zero and all ones (register 31 is SP or the zero register by form).
In the system space LLVM also decodes what EL0 cannot execute or the profile
does not advertise (HVC, SMC, DCPS, MSR immediate, SYS/SYSL, other system
registers, unallocated ID registers, MSR/MRS with op0 = 0); there, and
only there, LLVM may decode a word the engine rejects (el0_undefined). Other disagreements are printed by
form with examples.

The feature set is the profile's (fp asimd fphp asimdhp aes pmull sha1 sha2
sha3 sha512 crc32 atomics rdm dotprod jscvt lrcpc) plus FEAT_LRCPC2's
LDAPUR/STLUR, which the engine serves though the profile does not advertise
them.
"""
from __future__ import annotations

import argparse
import collections
import os
import re
import struct
import subprocess
import sys
from pathlib import Path

FEATURES = ("+v8a,+neon,+fp-armv8,+fullfp16,+aes,+sha2,+sha3,+crc,+lse,+rdm,+dotprod,"
            "+jsconv,+rcpc,+rcpc-immo")


# Engine forms (src/decode/a64.tbl) that are Undefined at EL0 or outside the
# profile although LLVM decodes them.
EL0_UNDEFINED = {"HVC", "SMC", "DCPS", "MSR_imm", "SYS_other", "SYSL", "MRS_other",
                 "MSR_other", "MRS_ID"}


def el0_undefined(w: int, form: str) -> bool:
    # Also MSR/MRS encodings with op0 = 0 outside the hint, barrier and PSTATE
    # rows: unallocated, which LLVM prints as a generic system register move.
    return form in EL0_UNDEFINED or (form == "(no form)" and (w & 0xFFD80000) == 0xD5000000)


def words() -> list[int]:
    out = []
    for hi in range(16):
        for mid in range(1 << 15):
            base = (hi << 28) | (mid << 10)
            out.append(base | (0b111 << 25))   # FP/SIMD data processing
            out.append(base | (0b110 << 25))   # loads and stores, V = 1
            out.append(base | (0b100 << 25))   # loads and stores, V = 0
            for regs in (0, 0x3ff):
                out.append(base | (0b101 << 25) | regs)       # integer, register
                if hi & 1:
                    out.append(base | (0b000 << 25) | regs)   # integer, immediate
                    out.append(base | (0b001 << 25) | regs)
                    out.append(base | (0b010 << 25) | regs)   # branches, system
                    out.append(base | (0b011 << 25) | regs)
    return sorted(set(out))


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--accepts", required=True, help="engine_decode_accepts binary")
    ap.add_argument("--cc", required=True, help="C compiler that assembles .S files")
    ap.add_argument("--objdump", required=True, help="llvm-objdump")
    ap.add_argument("--table", type=Path, required=True)
    ap.add_argument("--gen-dir", type=Path, required=True)
    args = ap.parse_args()
    scratch = Path(os.environ.get("VAN_TEST_SCRATCH", "."))
    scratch.mkdir(parents=True, exist_ok=True)
    sys.path.insert(0, str(args.gen_dir))
    from gen_decode import parse_table  # noqa: E402
    forms = parse_table(args.table)

    ver = subprocess.run([args.objdump, "--version"], capture_output=True, text=True,
                         stdin=subprocess.DEVNULL).stdout
    if "LLVM" not in ver:
        print(f"{args.objdump} is not llvm-objdump", file=sys.stderr)
        return 1
    ws = words()
    wbin = scratch / "words.bin"
    wbin.write_bytes(b"".join(struct.pack("<I", w) for w in ws))
    asm = scratch / "words.S"
    # .inst, not .incbin: ELF assemblers mark included bytes as data ($d), and
    # llvm-objdump prints data as .word.
    lines = [".text"]
    for i in range(0, len(ws), 16):
        lines.append(".inst " + ", ".join(f"0x{w:08x}" for w in ws[i:i + 16]))
    asm.write_text("\n".join(lines) + "\n")
    obj = scratch / "words.o"
    subprocess.run([args.cc, "-c", str(asm), "-o", str(obj)], check=True, stdin=subprocess.DEVNULL)
    vbin = scratch / "verdicts.bin"
    subprocess.run([args.accepts, str(wbin), str(vbin)], check=True, stdin=subprocess.DEVNULL)
    engine = vbin.read_bytes()
    dis = subprocess.run([args.objdump, "-d", "--no-show-raw-insn", f"--mattr={FEATURES}", str(obj)],
                         capture_output=True, text=True, check=True, stdin=subprocess.DEVNULL).stdout
    llvm = {}
    line_re = re.compile(r"^\s*([0-9a-f]+):\s+(.*)$")
    for line in dis.splitlines():
        m = line_re.match(line)
        if m:
            t = m.group(2).strip()
            llvm[int(m.group(1), 16) // 4] = "" if t.startswith("<unknown>") else t

    def form_of(w):
        for f in forms:
            if (w & f.mask) == f.value:
                return f.name
        return "(no form)"

    diffs = collections.defaultdict(list)
    n_llvm = n_engine = allowed = 0
    for i, w in enumerate(ws):
        lv = bool(llvm.get(i, ""))
        ev = engine[i] == 1
        n_llvm += lv
        n_engine += ev
        if lv != ev:
            name = form_of(w)
            if lv and el0_undefined(w, name):
                allowed += 1
                continue
            diffs[(name, lv, ev)].append((w, llvm.get(i, "")))
    total = 0
    for (name, lv, ev), lst in sorted(diffs.items(), key=lambda x: -len(x[1])):
        total += len(lst)
        ex = "; ".join(f"{w:08x} {t or '<unknown>'}" for w, t in lst[:3])
        print(f"{name}: llvm {'decodes' if lv else 'rejects'}, engine {'runs' if ev else 'rejects'}: "
              f"{len(lst)} words, e.g. {ex}", file=sys.stderr)
    print(f"{len(ws)} words: llvm decodes {n_llvm}, the engine runs {n_engine}; "
          f"{allowed} EL0-undefined system words; {total} disagree")
    return 1 if total else 0


if __name__ == "__main__":
    sys.exit(main())

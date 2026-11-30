#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""codegen-llvm: generated unit code through LLVM's disassembler and assembler.

codegen_unit_dump writes the code of units generated from random pages (both
register maps, with and without merging). Every word must decode with the
profile's features (the header word is a BRK), no operand may name x18 or w18,
and every instruction that is not PC-relative must assemble back to the same
word (a round trip through llvm-objdump and the C compiler's assembler).
"""
from __future__ import annotations

import argparse
import os
import re
import struct
import subprocess
import sys
from pathlib import Path

FEATURES = ("+v8a,+neon,+fp-armv8,+fullfp16,+aes,+sha2,+sha3,+crc,+lse,+rdm,+dotprod,"
            "+jsconv,+rcpc,+rcpc-immo")
PCREL = re.compile(r"^(b|bl|b\.\w+|cbz|cbnz|tbz|tbnz|adr|adrp)\b")
X18 = re.compile(r"\b[xw]18\b")


def run(cmd: list[str]) -> str:
    return subprocess.run(cmd, check=True, capture_output=True, text=True, stdin=subprocess.DEVNULL).stdout


def disassemble(words: list[int], scratch: Path, cc: str, objdump: str, name: str) -> dict[int, str]:
    asm = scratch / f"{name}.S"
    lines = [".text"]
    for i in range(0, len(words), 16):
        lines.append(".inst " + ", ".join(f"0x{w:08x}" for w in words[i:i + 16]))
    asm.write_text("\n".join(lines) + "\n")
    obj = scratch / f"{name}.o"
    run([cc, "-c", str(asm), "-o", str(obj)])
    out = run([objdump, "-d", "--no-show-raw-insn", f"--mattr={FEATURES}", str(obj)])
    res = {}
    for line in out.splitlines():
        m = re.match(r"^\s*([0-9a-f]+):\s+(.*)$", line)
        if m:
            res[int(m.group(1), 16) // 4] = m.group(2).split("//")[0].split(";")[0].strip()
    return res


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--dump", required=True, help="codegen_unit_dump binary")
    ap.add_argument("--cc", required=True)
    ap.add_argument("--objdump", required=True, help="llvm-objdump")
    ap.add_argument("--pages", default="48")
    args = ap.parse_args()
    scratch = Path(os.environ.get("VAN_TEST_SCRATCH", "."))
    scratch.mkdir(parents=True, exist_ok=True)
    ver = run([args.objdump, "--version"])
    if "LLVM" not in ver:
        print(f"{args.objdump} is not llvm-objdump", file=sys.stderr)
        return 1
    code = scratch / "units.bin"
    print(run([args.dump, str(code), "--pages", args.pages]).strip())
    data = code.read_bytes()
    words = list(struct.unpack(f"<{len(data) // 4}I", data))
    dis = disassemble(words, scratch, args.cc, args.objdump, "units")
    bad = 0
    # every word decodes, none names x18
    for i, w in enumerate(words):
        t = dis.get(i, "")
        if not t or t.startswith("<unknown>") or t.startswith(".inst"):
            print(f"word {i}: {w:08x} does not decode: {t!r}", file=sys.stderr)
            bad += 1
        elif X18.search(t):
            print(f"word {i}: {w:08x} names x18: {t}", file=sys.stderr)
            bad += 1
        if bad > 20:
            break
    # round trip of the distinct non-PC-relative instructions
    distinct = {}
    for i, w in enumerate(words):
        t = dis.get(i, "")
        if t and not PCREL.match(t) and not t.startswith("brk"):
            distinct.setdefault(w, t)
    items = sorted(distinct.items())
    asm = scratch / "reasm.S"
    asm.write_text(".text\n" + "\n".join(t for _, t in items) + "\n")
    obj = scratch / "reasm.o"
    try:
        subprocess.run([args.cc, "-c", f"-march=armv8.2-a+crc+lse+rdm+dotprod+fp16+aes+sha2+sha3+rcpc",
                        str(asm), "-o", str(obj)], check=True, capture_output=True, text=True,
                       stdin=subprocess.DEVNULL)
    except subprocess.CalledProcessError as e:
        print(e.stderr[:2000], file=sys.stderr)
        return 1
    raw = run([args.objdump, "-d", f"--mattr={FEATURES}", str(obj)])
    got = []
    for line in raw.splitlines():
        # the raw word as four bytes (ELF: "20 7e 5f 08") or one word (Mach-O: "085f7e20")
        m = re.match(r"^\s*[0-9a-f]+:\s+((?:[0-9a-f]{2} ){4}|[0-9a-f]{8}\s)", line)
        if m:
            f = m.group(1).split()
            if len(f) == 4:
                got.append(struct.unpack("<I", bytes(int(x, 16) for x in f))[0])
            else:
                got.append(int(f[0], 16))
    if len(got) != len(items):
        print(f"reassembled {len(got)} words for {len(items)} instructions", file=sys.stderr)
        return 1
    # A word that assembles back to another encoding must be an equivalent
    # one: a guest instruction renamed (the generator keeps the guest's
    # encoding, which may be non-canonical, e.g. a logical immediate's
    # ignored immr bits) disassembles to the same text.
    other = [(w, t, g) for (w, t), g in zip(items, got) if w != g]
    again = disassemble([g for _, _, g in other], scratch, args.cc, args.objdump, "again") if other else {}
    mism = 0
    for k, (w, t, g) in enumerate(other):
        if again.get(k, "") != t:
            mism += 1
            if mism <= 20:
                print(f"round trip: {w:08x} '{t}' assembles to {g:08x} '{again.get(k, '')}'", file=sys.stderr)
    print(f"codegen-llvm: {len(words)} words, {len(items)} distinct non-PC-relative instructions round-tripped "
          f"({len(other) - mism} to an equivalent encoding), {bad} undecodable or x18, {mism} round-trip mismatches")
    return 1 if bad or mism else 0


if __name__ == "__main__":
    sys.exit(main())

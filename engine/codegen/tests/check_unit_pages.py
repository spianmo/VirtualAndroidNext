#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""codegen-unit-pages: van_unit_pages on a synthetic guest root and hot set.

A file of 8 pages of code holds three copies of 2 pages each (from 0x1000,
0x2000 apart) and a page outside them; the hot set has blocks in the second
page of the first copy and in the outside page. Without --copies the page set
holds those two pages with their block starts as hints; with --copies the
same pages of the other two copies are added after them with the same hints
(and a copy the set holds already is not added twice); a block whose words
differ from the file's is counted and gives no hint; a bad --copies value is
refused. A second file holds a page with pc-relative forms, the same code at
another offset (found by its words and added with the page's hints), the same
bytes at a third (not added: same content) and other code at a fourth;
--no-auto-copies adds no copy.
"""
from __future__ import annotations

import argparse
import os
import struct
import subprocess
import sys
import tempfile

M = (1 << 64) - 1


def rotl(x: int, r: int) -> int:
    return ((x << r) | (x >> (64 - r))) & M


def fmix(k: int) -> int:
    k ^= k >> 33
    k = (k * 0xFF51AFD7ED558CCD) & M
    k ^= k >> 33
    k = (k * 0xC4CEB9FE1A85EC53) & M
    k ^= k >> 33
    return k


def code_hash(words: list[int]) -> int:
    """van_code_hash (engine/src/codeid.cc)"""
    n = len(words)
    h = 0x56414E434F444531 ^ ((n * 0x9E3779B97F4A7C15) & M)
    for w in words:
        k = (w * 0x87C37B91114253D5) & M
        k = (rotl(k, 31) * 0x4CF5AD432745937F) & M
        h ^= k
        h = (rotl(h, 27) * 5 + 0x52DCE729) & M
    h ^= n
    return fmix(h)


def read_set(path: str) -> list[tuple[int, list[int], bytes]]:
    data = open(path, "rb").read()
    if data[:8] != b"VANPGS01":
        raise SystemExit(f"{path}: not a page set")
    (n,) = struct.unpack_from("<I", data, 8)
    at, out = 16, []
    for _ in range(n):
        index, nh = struct.unpack_from("<QI", data, at)
        hints = list(struct.unpack_from(f"<{nh}H", data, at + 16))
        hb = (nh * 2 + 7) & ~7
        page = data[at + 16 + hb:at + 16 + hb + 4096]
        at += 16 + hb + 4096
        out.append((index, hints, page))
    if at != len(data):
        raise SystemExit(f"{path}: {len(data) - at} bytes after the pages")
    return out


failures = 0


def check(ok: bool, what: str) -> None:
    global failures
    if not ok:
        print(f"check failed: {what}", file=sys.stderr)
        failures += 1


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--tool", required=True)
    a = ap.parse_args()
    with tempfile.TemporaryDirectory(dir=os.environ.get("VAN_TEST_SCRATCH")) as tmp:
        root = os.path.join(tmp, "root")
        os.makedirs(os.path.join(root, "lib"))
        # every page distinct: MOVZ x<k>, #<page:word> then RET at its end
        words = []
        for p in range(8):
            for i in range(1024):
                words.append(0xD65F03C0 if i == 1023 else 0xD2800000 | ((p * 1024 + i) & 0xFFFF) << 5 | (i % 8))
        blob = struct.pack(f"<{len(words)}I", *words)
        open(os.path.join(root, "lib", "libx.so"), "wb").write(blob)

        def block(off: int, n: int, good: bool = True) -> str:
            w = words[off // 4:off // 4 + n]
            h = code_hash(w) if good else code_hash(w) ^ 1
            return f"block 100 {h:016x} 000000000000000a {off:x} @{n}"

        hs = os.path.join(tmp, "x.hotset")
        with open(hs, "w") as f:
            f.write("van-hotset 1\nruns 1\nfile 000000000000000a /lib/libx.so\n")
            f.write(block(0x2000 + 0x40, 6) + "\n")   # copy 0, its second page, word 16
            f.write(block(0x2000 + 0x100, 4) + "\n")  # word 64
            f.write(block(0x7000 + 0x10, 3) + "\n")   # outside the copies
            f.write(block(0x2000 + 0x200, 3, good=False) + "\n")  # words differ: no hint
        def run(extra: list[str], out: str) -> subprocess.CompletedProcess:
            return subprocess.run([a.tool, "--hotset", hs, "--root", root, "--out", out, "--share", "1"] + extra,
                                  capture_output=True, text=True, stdin=subprocess.DEVNULL, timeout=60)

        def page_hash(off: int) -> int:
            return code_hash(words[off // 4:off // 4 + 1024])

        plain = os.path.join(tmp, "plain.pages")
        r = run([], plain)
        check(r.returncode == 0, f"plain run: {r.stderr}")
        check("1 blocks whose words differ" in r.stdout, f"the differing block counted: {r.stdout}")
        s = read_set(plain)
        check(sorted(x[0] for x in s) == sorted([page_hash(0x2000), page_hash(0x7000)]), "plain: the two hot pages")
        for index, hints, page in s:
            check(code_hash(list(struct.unpack("<1024I", page))) == index, "plain: index is the page's hash")
            if index == page_hash(0x2000):
                check(sorted(hints) == [16, 64], f"plain: the copy page's hints {hints}")
            else:
                check(hints == [4], f"plain: the outside page's hints {hints}")

        cp = os.path.join(tmp, "copies.pages")
        r = run(["--copies", "libx.so:1000:3:2000"], cp)
        check(r.returncode == 0, f"copies run: {r.stderr}")
        check("2 of them copies" in r.stdout, f"two copies added: {r.stdout}")
        s = read_set(cp)
        got = [x[0] for x in s]
        want = [page_hash(0x2000), page_hash(0x7000), page_hash(0x4000), page_hash(0x6000)]
        check(sorted(got[:2]) == sorted(want[:2]) and got[2:] == want[2:], "copies: the set's pages, then the copies")
        for index, hints, _ in s[2:]:
            check(sorted(hints) == [16, 64], f"copies: hints carried over {hints}")

        # a copy the set holds already is not added twice
        with open(hs, "a") as f:
            f.write(block(0x4000 + 0x20, 2) + "\n")
        r = run(["--copies", "libx.so:1000:3:2000"], cp)
        s = read_set(cp)
        check(len(s) == 4 and len({x[0] for x in s}) == 4, f"no page twice: {len(s)} pages")
        check("1 of them copies" in r.stdout, f"one copy added: {r.stdout}")

        for bad in ("libx.so:1000:1:2000", "libx.so:1001:3:2000", "libx.so:1000:3:10", ":1000:3:2000", "libx.so"):
            r = run(["--copies", bad], os.path.join(tmp, "bad.pages"))
            check(r.returncode == 2, f"--copies {bad} refused (status {r.returncode})")

        # copies found by their words: libn.so's page at 0x1000 calls a function at 0 (BL) and
        # loads a literal outside it; 0x3000 holds the same code (other pc-relative immediates),
        # 0x6000 the same bytes (shares the unit by content: not added), 0x5000 other code
        def code_page(at: int, k: int) -> list[int]:
            out = []
            for i in range(1024):
                pc = at + 4 * i
                if i == 1023:
                    out.append(0xD65F03C0)
                elif i % 8 == 7:
                    out.append(0x94000000 | (((0 - pc) // 4) & 0x3FFFFFF))  # bl 0
                elif i % 8 == 6:
                    out.append(0x58000000 | ((((0x7000 - pc) // 4) & 0x7FFFF) << 5) | 1)  # ldr x1, 0x7000
                else:
                    out.append(0xD2800000 | (((i + k) & 0xFFFF) << 5) | (i % 6))
            return out

        pages_n = {0x1000: code_page(0x1000, 0), 0x3000: code_page(0x3000, 0), 0x5000: code_page(0x5000, 1)}
        pages_n[0x6000] = list(pages_n[0x1000])
        nwords = [0] * (8 * 1024)
        for at, ws in pages_n.items():
            nwords[at // 4:at // 4 + 1024] = ws
        open(os.path.join(root, "lib", "libn.so"), "wb").write(struct.pack(f"<{len(nwords)}I", *nwords))
        hs2 = os.path.join(tmp, "n.hotset")
        with open(hs2, "w") as f:
            f.write("van-hotset 1\nruns 1\nfile 000000000000000b /lib/libn.so\n")
            w = nwords[(0x1000 + 0x40) // 4:(0x1000 + 0x40) // 4 + 6]
            f.write(f"block 100 {code_hash(w):016x} 000000000000000b {0x1040:x} @6\n")
        auto = os.path.join(tmp, "auto.pages")

        def run2(extra: list[str]) -> subprocess.CompletedProcess:
            return subprocess.run([a.tool, "--hotset", hs2, "--root", root, "--out", auto, "--share", "1"] + extra,
                                  capture_output=True, text=True, stdin=subprocess.DEVNULL, timeout=60)

        r = run2([])
        check(r.returncode == 0, f"auto run: {r.stderr}")
        check("1 of them copies, 1 found by their words" in r.stdout, f"one copy found: {r.stdout}")
        s = read_set(auto)
        check([x[0] for x in s] == [code_hash(pages_n[0x1000]), code_hash(pages_n[0x3000])],
              "auto: the set's page, then its copy at 0x3000")
        check(len(s) == 2 and s[1][1] == [16], f"auto: the copy's hints {[x[1] for x in s]}")
        r = run2(["--no-auto-copies"])
        check(r.returncode == 0 and len(read_set(auto)) == 1, "--no-auto-copies: the set's page only")
    print("codegen-unit-pages:", "ok" if not failures else f"{failures} failures")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())

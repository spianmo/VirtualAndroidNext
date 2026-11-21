#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Check engine/tools/van_hotset.py against the engine's own hot-set files.

1. code_hash() gives the values the engine's van_code_hash() gives
   (test_codeid.cc checks the same vectors on the C++ side).
2. engine_hotset_writer (the engine and the van_hotset library) writes files
   the tool parses and checks: counts, hashes, file ids and offsets of a known
   loop.
3. merge sums counts and runs; --refs and --min-count round-trip; check
   rejects a wrong hash; malformed files are refused.
4. merge and show refuse a file cut short at a word boundary (its last block
   parses but its words do not match the hash); merging a directory skips
   the writer's temporary files.
"""
from __future__ import annotations

import argparse
import importlib.util
import subprocess
import sys
import tempfile
from pathlib import Path

TIMEOUT = 120


def load_tool(path: Path):
    spec = importlib.util.spec_from_file_location("van_hotset", path)
    mod = importlib.util.module_from_spec(spec)
    sys.modules["van_hotset"] = mod
    spec.loader.exec_module(mod)
    return mod


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--tool", type=Path, required=True)
    ap.add_argument("--writer", required=True)
    args = ap.parse_args()
    vh = load_tool(args.tool)
    errors: list[str] = []

    def expect(cond: bool, what: str) -> None:
        if not cond:
            errors.append(what)

    def tool(*argv: str) -> subprocess.CompletedProcess:
        return subprocess.run([sys.executable, "-I", str(args.tool), *argv], capture_output=True,
                              text=True, stdin=subprocess.DEVNULL, timeout=TIMEOUT)

    w = [0xD503201F, 0x91000421, 0xD65F03C0]
    expect(vh.code_hash(w[:0]) == 0xB6E87BD24960FC68, "hash of no words")
    expect(vh.code_hash(w[:1]) == 0xD95FB0791DDA279F, "hash of one word")
    expect(vh.code_hash(w) == 0x25BABDDFDC54836F, "hash of three words")

    with tempfile.TemporaryDirectory() as tmp:
        d = Path(tmp)
        runs = d / "runs"
        runs.mkdir()
        for name, n in (("a.hotset", 10), ("b.hotset", 5)):
            r = subprocess.run([args.writer, str(runs / name), str(n)], capture_output=True, text=True,
                               stdin=subprocess.DEVNULL, timeout=TIMEOUT)
            expect(r.returncode == 0, f"writer {name}: {r.stderr.strip()}")
        a = vh.parse((runs / "a.hotset").read_text())
        expect(a.runs == 1, "one run per written file")
        names = {v: k for k, v in a.files.items()}
        fid = names.get("/lib/libloop.so")
        expect(fid is not None, "the file is listed")
        expect(vh.check(a) == [], f"writer output checks: {vh.check(a)}")
        by_off = {(b.file_id, b.offset): b for b in a.blocks.values()}
        # li x0, 10 is one MOVZ: A = [movz, add, bl] at 0x2000, L = [add, bl]
        # at 0x2004 (9 times), the return [subs, b.ne, svc] at 0x200c (10),
        # F = [add, ret] in anonymous memory (10).
        expect(by_off.get((fid, 0x2000)) is not None and by_off[(fid, 0x2000)].count == 1, "entry block")
        expect(by_off.get((fid, 0x2004)) is not None and by_off[(fid, 0x2004)].count == 9, "loop block")
        expect(by_off.get((fid, 0x200C)) is not None and by_off[(fid, 0x200C)].count == 10, "return block")
        anon = [b for b in a.blocks.values() if b.file_id == 0]
        expect(len(anon) == 1 and anon[0].count == 10 and anon[0].words == [0x91000442, 0xD65F03C0],
               "anonymous function block")

        merged = d / "merged.hotset"
        r = tool("merge", "-o", str(merged), str(runs))
        expect(r.returncode == 0, f"merge: {r.stderr.strip()}")
        m = vh.parse(merged.read_text())
        expect(m.runs == 2, "merged runs")
        mb = {(b.file_id, b.offset): b.count for b in m.blocks.values()}
        expect(mb.get((fid, 0x2004)) == 9 + 4 and mb.get((0, 0)) == 15, f"merged counts {mb}")
        lines = merged.read_text().splitlines()
        expect(lines[0] == "van-hotset 1" and lines[1] == "runs 2", "header")
        counts = [int(l.split()[1]) for l in lines if l.startswith("block ")]
        expect(counts == sorted(counts, reverse=True), "blocks by decreasing count")
        r = tool("check", str(merged))
        expect(r.returncode == 0, f"check: {r.stdout}{r.stderr}")
        # --root compares file-backed blocks with the file: a file holding the
        # loop's code of run a at 0x2000 passes, one with other bytes there
        # fails (so does run b, whose first word loads another count).
        # The guest path is a link with an absolute target, followed inside the root.
        lib = d / "root/real/libloop.so"
        lib.parent.mkdir(parents=True)
        (d / "root/lib").mkdir()
        (d / "root/lib/libloop.so").symlink_to("/real/libloop.so")
        code = bytearray(0x2000)
        for blk in sorted(a.blocks.values(), key=lambda b: b.offset):
            if blk.file_id and blk.offset == 0x2000:
                code += b"".join(x.to_bytes(4, "little") for x in blk.words)
        code += b"".join(x.to_bytes(4, "little") for x in by_off[(fid, 0x200C)].words)
        lib.write_bytes(bytes(code))
        r = tool("check", "--root", str(d / "root"), str(runs / "a.hotset"))
        expect(r.returncode == 0, f"check --root: {r.stdout}{r.stderr}")
        r = tool("check", "--root", str(d / "root"), str(runs / "b.hotset"))
        expect(r.returncode != 0 and r.stdout.endswith("1 problems\n"), "check --root: run b's entry block")
        lib.write_bytes(bytes(0x2100))
        r = tool("check", "--root", str(d / "root"), str(runs / "a.hotset"))
        expect(r.returncode != 0 and "differ" in r.stderr, "check --root finds other words")
        r = tool("show", "--top", "3", str(merged))
        expect(r.returncode == 0 and "/lib/libloop.so+0x2004" in r.stdout, f"show: {r.stdout}{r.stderr}")

        # References for file-backed blocks; merging them with words keeps the words.
        refs = d / "refs.hotset"
        r = tool("merge", "--refs", "--min-count", "3", "-o", str(refs), str(merged))
        expect(r.returncode == 0, f"merge --refs: {r.stderr.strip()}")
        rows = [l.split() for l in refs.read_text().splitlines() if l.startswith("block ")]
        offs = {row[4]: row[5] for row in rows}
        expect(offs.get("2004") == "@2" and offs.get("200c") == "@3", f"references written: {offs}")
        expect("2000" not in offs, "--min-count drops the entry block (count 2)")
        expect(offs.get("-") == "91000442,d65f03c0", "anonymous blocks keep their words")
        both = d / "both.hotset"
        r = tool("merge", "-o", str(both), str(refs), str(runs / "a.hotset"))
        expect(r.returncode == 0, f"merge refs+words: {r.stderr.strip()}")
        bt = vh.parse(both.read_text())
        expect(all(b.words is not None for b in bt.blocks.values()), "words recovered from a run")

        bad = d / "bad.hotset"
        h = f"{vh.code_hash([1]):016x}"
        wrong = f"{vh.code_hash([2]):016x}"
        bad.write_text(f"van-hotset 1\nruns 1\nblock 3 {wrong} {0:016x} - 00000001\n")
        r = tool("check", str(bad))
        expect(r.returncode != 0, "check finds a wrong hash")
        r = tool("merge", "-o", str(d / "out.hotset"), str(bad))
        expect(r.returncode != 0 and "do not match the hash" in r.stderr, f"merge refuses a wrong hash: {r.stderr}")

        # A file cut right after the first word of a multi-word block.
        full = (runs / "a.hotset").read_text()
        at = next(i for i, l in enumerate(full.splitlines(keepends=True)) if l.startswith("block ") and "," in l)
        lines = full.splitlines(keepends=True)
        cut_text = "".join(lines[:at]) + lines[at][:lines[at].index(",")]
        cut_dir = d / "cut"
        cut_dir.mkdir()
        (cut_dir / "1.0.hotset").write_text(cut_text)
        expect(len(vh.parse(cut_text).blocks) >= 1, "the cut file parses without hash checks")
        for cmd in (("merge", "-o", str(d / "cut.out")), ("show",)):
            r = tool(*cmd, str(cut_dir))
            expect(r.returncode != 0 and "cut-short" in r.stderr, f"{cmd[0]} refuses a cut-short file: {r.stderr}")
        r = tool("check", str(cut_dir / "1.0.hotset"))
        expect(r.returncode != 0 and "hash does not match" in r.stderr, f"check lists the cut block: {r.stderr}")
        # The writer's temporary file next to complete ones is not read.
        (cut_dir / "1.0.hotset").rename(cut_dir / "1.0.hotset.tmp")
        (cut_dir / "1.1.hotset").write_text(full)
        r = tool("merge", "-o", str(d / "cut.out"), str(cut_dir))
        expect(r.returncode == 0 and vh.parse((d / "cut.out").read_text()).runs == 1,
               f"merge skips *.hotset.tmp: {r.stderr}")
        for text in ("van-hotset 2\nruns 1\n",
                     "van-hotset 1\n",
                     f"van-hotset 1\nruns 1\nblock 3 {h} {0:016x} 10 00000001\n",
                     f"van-hotset 1\nruns 1\nblock 3 {h} {0:016x} - @1\n",
                     f"van-hotset 1\nruns 1\nblock -1 {h} {0:016x} - 00000001\n",
                     f"van-hotset 1\nruns 1\nblock 3 {h} {0:016x} - 1\n",
                     "van-hotset 1\nruns 1\nsomething else\n"):
            bad.write_text(text)
            r = tool("check", str(bad))
            expect(r.returncode != 0, f"refused: {text!r}")
        good = d / "good.hotset"
        good.write_text(f"# comment\n\nvan-hotset 1\nruns 1\nblock 3 {h} {0:016x} - 00000001\n")
        r = tool("check", str(good))
        expect(r.returncode == 0, f"comments and blank lines: {r.stderr}")

    for e in errors:
        print(f"check_hotset: {e}", file=sys.stderr)
    print(f"check_hotset: {len(errors)} problems")
    return 1 if errors else 0


if __name__ == "__main__":
    sys.exit(main())

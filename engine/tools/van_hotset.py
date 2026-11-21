#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Hot-set files: the engine's block profile, merged over runs.

  van_hotset.py merge -o OUT [--min-count N] [--refs] IN...
                                    IN: hot-set files, or directories whose
                                    *.hotset files are read; a block whose
                                    words do not match its hash (a damaged
                                    or cut-short file) is an error
  van_hotset.py show IN [--top N]   totals, coverage and the hottest blocks
                                    (the same rule)
  van_hotset.py check [--root DIR] IN...
                                    format, word counts and content hashes;
                                    with --root, the words of file-backed
                                    blocks against the files under DIR
  van_hotset.py hash WORD...        van_code_hash of hex instruction words

Format (version 1, text; engine/README.md "Hot-set files" is the contract):

  van-hotset 1
  runs <n>
  file <file id> <name>
  block <count> <hash> <file id> <offset> <words>

Lines starting with '#' and empty lines are ignored. Ids and hashes are 16
lowercase hex digits, the offset is hex ('-' for file id 0), the count is
decimal, and <words> is the block's instruction words as comma-separated
8-digit hex, or '@<n>': n words at <offset> of the file (file-backed blocks
only). A block is identified by (hash, file id, offset, word count); merging
sums the counts of equal blocks and the runs.
"""
from __future__ import annotations

import argparse
import sys
from dataclasses import dataclass, field
from pathlib import Path

MAGIC = "van-hotset 1"
M64 = (1 << 64) - 1


def _rotl(x: int, r: int) -> int:
    return ((x << r) | (x >> (64 - r))) & M64


def _fmix64(h: int) -> int:
    h ^= h >> 33
    h = (h * 0xFF51AFD7ED558CCD) & M64
    h ^= h >> 33
    h = (h * 0xC4CEB9FE1A85EC53) & M64
    h ^= h >> 33
    return h


def code_hash(words: list[int]) -> int:
    """van_code_hash(): the engine's content hash of instruction words."""
    n = len(words)
    h = 0x56414E434F444531 ^ ((n * 0x9E3779B97F4A7C15) & M64)
    for w in words:
        k = (w & 0xFFFFFFFF) * 0x87C37B91114253D5 & M64
        k = _rotl(k, 31) * 0x4CF5AD432745937F & M64
        h ^= k
        h = (_rotl(h, 27) * 5 + 0x52DCE729) & M64
    h ^= n
    return _fmix64(h)


@dataclass
class Block:
    count: int
    hash: int
    file_id: int
    offset: int
    nwords: int
    words: list[int] | None  # None: a reference into the file

    def key(self) -> tuple[int, int, int, int]:
        return (self.hash, self.file_id, self.offset, self.nwords)


@dataclass
class HotSet:
    runs: int = 0
    files: dict[int, str] = field(default_factory=dict)
    blocks: dict[tuple[int, int, int, int], Block] = field(default_factory=dict)

    def add(self, b: Block) -> None:
        cur = self.blocks.get(b.key())
        if cur is None:
            self.blocks[b.key()] = Block(b.count, b.hash, b.file_id, b.offset, b.nwords,
                                         None if b.words is None else list(b.words))
            return
        if cur.words is not None and b.words is not None and cur.words != b.words:
            raise ValueError(f"block {b.hash:016x}: equal keys, different words")
        cur.count += b.count
        if cur.words is None:
            cur.words = b.words

    def merge(self, other: "HotSet") -> None:
        self.runs += other.runs
        for fid, name in other.files.items():
            self.files.setdefault(fid, name)
        for b in other.blocks.values():
            self.add(b)

    def sorted_blocks(self) -> list[Block]:
        return sorted(self.blocks.values(), key=lambda b: (-b.count, b.hash, b.file_id, b.offset))


def _hex(tok: str, what: str, lineno: int, width: int | None = None) -> int:
    if width is not None and len(tok) != width:
        raise ValueError(f"line {lineno}: {what} must have {width} hex digits: {tok!r}")
    try:
        return int(tok, 16)
    except ValueError:
        raise ValueError(f"line {lineno}: bad {what}: {tok!r}") from None


def parse(text: str, origin: str = "<input>", verify: bool = False) -> HotSet:
    """verify: a block whose words do not match its hash is an error."""
    hs = HotSet()
    lines = text.splitlines()
    first = next((i for i, l in enumerate(lines) if l.strip() and not l.startswith("#")), None)
    if first is None or lines[first].strip() != MAGIC:
        raise ValueError(f"{origin}: not a '{MAGIC}' file")
    runs_seen = False
    for i, line in enumerate(lines[first + 1:], start=first + 2):
        if not line.strip() or line.startswith("#"):
            continue
        kind, _, rest = line.partition(" ")
        if kind == "runs":
            hs.runs = int(rest)
            runs_seen = True
        elif kind == "file":
            fid, _, name = rest.partition(" ")
            hs.files[_hex(fid, "file id", i, 16)] = name
        elif kind == "block":
            parts = rest.split(" ")
            if len(parts) != 5:
                raise ValueError(f"{origin}: line {i}: block needs 5 fields")
            count = int(parts[0])
            if count < 0:
                raise ValueError(f"{origin}: line {i}: negative count")
            h = _hex(parts[1], "hash", i, 16)
            fid = _hex(parts[2], "file id", i, 16)
            off = 0 if parts[3] == "-" else _hex(parts[3], "offset", i)
            if (fid == 0) != (parts[3] == "-"):
                raise ValueError(f"{origin}: line {i}: offset '-' goes with file id 0 only")
            if parts[4].startswith("@"):
                if fid == 0:
                    raise ValueError(f"{origin}: line {i}: a word reference needs a file")
                words = None
                n = int(parts[4][1:])
            else:
                words = [_hex(w, "word", i, 8) for w in parts[4].split(",")]
                n = len(words)
            if n < 1:
                raise ValueError(f"{origin}: line {i}: empty block")
            if verify and words is not None and code_hash(words) != h:
                raise ValueError(f"{origin}: line {i}: the words do not match the hash "
                                 "(a damaged or cut-short file)")
            hs.add(Block(count, h, fid, off, n, words))
        else:
            raise ValueError(f"{origin}: line {i}: unknown record {kind!r}")
    if not runs_seen:
        raise ValueError(f"{origin}: no 'runs' line")
    return hs


def format_hotset(hs: HotSet, refs: bool = False, min_count: int = 0) -> str:
    out = [MAGIC, f"runs {hs.runs}"]
    for fid in sorted(hs.files):
        out.append(f"file {fid:016x} {hs.files[fid]}")
    for b in hs.sorted_blocks():
        if b.count < min_count:
            continue
        off = "-" if b.file_id == 0 else f"{b.offset:x}"
        if b.words is None or (refs and b.file_id != 0):
            words = f"@{b.nwords}"
        else:
            words = ",".join(f"{w:08x}" for w in b.words)
        out.append(f"block {b.count} {b.hash:016x} {b.file_id:016x} {off} {words}")
    return "\n".join(out) + "\n"


def read_inputs(paths: list[str], verify: bool = True) -> HotSet:
    total = HotSet()
    files: list[Path] = []
    for p in map(Path, paths):
        files += sorted(p.glob("*.hotset")) if p.is_dir() else [p]
    if not files:
        raise ValueError("no hot-set files")
    for f in files:
        total.merge(parse(f.read_text(), str(f), verify))
    return total


def resolve_in_root(root: Path, guest: str) -> Path | None:
    """The host path of a guest path under root, following symbolic links
    inside root (an absolute target restarts at root, '..' stops there)."""
    parts = [p for p in guest.split("/") if p not in ("", ".")]
    done: list[str] = []
    hops = 0
    while parts:
        part = parts.pop(0)
        if part == "..":
            if done:
                done.pop()
            continue
        cand = root.joinpath(*done, part)
        if cand.is_symlink():
            hops += 1
            if hops > 40:
                return None
            target = str(cand.readlink())
            if target.startswith("/"):
                done = []
            parts = [p for p in target.split("/") if p not in ("", ".")] + parts
            continue
        done.append(part)
    return root.joinpath(*done)


def file_words(root: Path, name: str, offset: int, n: int) -> list[int] | None:
    """n instruction words at offset of the file name (a guest path) under root."""
    path = resolve_in_root(root, name)
    if path is None:
        return None
    try:
        with open(path, "rb") as f:
            f.seek(offset)
            data = f.read(4 * n)
    except OSError:
        return None
    if len(data) != 4 * n:
        return None
    return [int.from_bytes(data[4 * i:4 * i + 4], "little") for i in range(n)]


def check(hs: HotSet, root: Path | None = None) -> list[str]:
    errors = []
    for b in hs.blocks.values():
        if b.words is not None and code_hash(b.words) != b.hash:
            errors.append(f"block {b.hash:016x}: hash does not match its words")
        if b.file_id and b.file_id not in hs.files:
            errors.append(f"block {b.hash:016x}: file {b.file_id:016x} has no name")
        elif b.file_id and root is not None:
            name = hs.files[b.file_id]
            words = file_words(root, name, b.offset, b.nwords)
            if words is None:
                errors.append(f"block {b.hash:016x}: {name}+0x{b.offset:x} cannot be read")
            elif code_hash(words) != b.hash:
                errors.append(f"block {b.hash:016x}: the words at {name}+0x{b.offset:x} differ")
    return errors


def show(hs: HotSet, top: int) -> str:
    blocks = hs.sorted_blocks()
    entries = sum(b.count for b in blocks)
    insns = sum(b.count * b.nwords for b in blocks)
    out = [f"runs {hs.runs}, blocks {len(blocks)}, files {len(hs.files)}, "
           f"block entries {entries}, guest instructions at most {insns}"]
    by_insns = sorted(blocks, key=lambda b: -b.count * b.nwords)
    for frac in (0.5, 0.9, 0.99):
        acc, n = 0, 0
        for b in by_insns:
            if insns == 0 or acc >= frac * insns:
                break
            acc += b.count * b.nwords
            n += 1
        out.append(f"  {int(frac * 100)}% of the instructions in the hottest {n} blocks")
    out.append(f"{'count':>12} {'insns':>5} {'hash':16}  where")
    for b in blocks[:top]:
        where = "[anon]" if b.file_id == 0 else f"{hs.files.get(b.file_id, f'{b.file_id:016x}')}+0x{b.offset:x}"
        out.append(f"{b.count:>12} {b.nwords:>5} {b.hash:016x}  {where}")
    return "\n".join(out) + "\n"


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    sub = ap.add_subparsers(dest="cmd", required=True)
    m = sub.add_parser("merge", help="merge hot-set files")
    m.add_argument("-o", "--output", required=True)
    m.add_argument("--min-count", type=int, default=0)
    m.add_argument("--refs", action="store_true", help="file-backed blocks as references")
    m.add_argument("inputs", nargs="+")
    s = sub.add_parser("show", help="summarize a hot set")
    s.add_argument("--top", type=int, default=20)
    s.add_argument("inputs", nargs="+")
    c = sub.add_parser("check", help="validate hot-set files")
    c.add_argument("--root", type=Path, help="guest root of the files")
    c.add_argument("inputs", nargs="+")
    h = sub.add_parser("hash", help="van_code_hash of hex words")
    h.add_argument("words", nargs="+")
    args = ap.parse_args(argv)
    try:
        if args.cmd == "hash":
            print(f"{code_hash([int(w, 16) for w in args.words]):016x}")
            return 0
        hs = read_inputs(args.inputs, verify=args.cmd != "check")  # check lists them
        if args.cmd == "merge":
            Path(args.output).write_text(format_hotset(hs, args.refs, args.min_count))
        elif args.cmd == "show":
            sys.stdout.write(show(hs, args.top))
        else:
            errors = check(hs, args.root)
            for e in errors:
                print(e, file=sys.stderr)
            print(f"{len(hs.blocks)} blocks, {len(errors)} problems")
            return 1 if errors else 0
    except (OSError, ValueError) as e:
        print(f"van_hotset: {e}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())

#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Copy the programs of an Android root and what they need to run.

The root is an unpacked image with its APEX payloads extracted
(engine/harness/tools/make_android_sysroot.py). Each program (a path
relative to the root) is copied with its program interpreter and the
shared libraries it needs, recursively, found the way the image's
linker64 finds them without a linker configuration (LD_LIBRARY_PATH as
the boot test sets it, then /system/lib64). Symbolic links on the way are
copied as links, resolved inside the root (an absolute target starts at
the root), so the copy has the image's layout. Every link in a program's
directory that points at the program (toybox's applets) is copied too.
Files keep their mode and modification times.

    android-subset.py --root <android root> --out <dir> <program>...
"""
from __future__ import annotations

import argparse
import os
import shutil
import struct
import sys
from pathlib import Path

# The library search path of the boot test (LD_LIBRARY_PATH, then the
# default), relative to the root
LIB_DIRS = ("apex/com.android.runtime/lib64/bionic", "system/lib64",
            "apex/com.android.runtime/lib64")


def elf_deps(data: bytes) -> tuple[str | None, list[str]]:
    """The PT_INTERP path and the DT_NEEDED names of a 64-bit LE ELF."""
    if data[:4] != b"\x7fELF" or data[4] != 2 or data[5] != 1:
        return None, []
    phoff, = struct.unpack_from("<Q", data, 0x20)
    phentsize, phnum = struct.unpack_from("<HH", data, 0x36)
    interp = None
    dynamic = None
    loads = []
    for i in range(phnum):
        p_type, _flags, p_offset, p_vaddr, _paddr, p_filesz = struct.unpack_from(
            "<IIQQQQ", data, phoff + i * phentsize)
        if p_type == 3:
            interp = data[p_offset:p_offset + p_filesz].rstrip(b"\0").decode()
        elif p_type == 2:
            dynamic = (p_offset, p_filesz)
        elif p_type == 1:
            loads.append((p_vaddr, p_offset, p_filesz))
    if not dynamic:
        return interp, []

    def file_offset(vaddr: int) -> int | None:
        for v, o, size in loads:
            if v <= vaddr < v + size:
                return o + vaddr - v
        return None

    needed, strtab = [], None
    off, size = dynamic
    for i in range(0, size, 16):
        tag, val = struct.unpack_from("<qQ", data, off + i)
        if tag == 0:
            break
        if tag == 1:
            needed.append(val)
        elif tag == 5:
            strtab = file_offset(val)
    names = []
    if strtab is not None:
        for n in needed:
            end = data.index(b"\0", strtab + n)
            names.append(data[strtab + n:end].decode())
    return interp, names


class Copier:
    def __init__(self, root: Path, out: Path):
        self.root = root
        self.out = out
        self.done: set[str] = set()

    def resolve(self, rel: str, depth: int = 0) -> str:
        """Copy every link on the way to rel; returns the real path."""
        if depth > 40:
            raise SystemExit(f"android-subset: too many links at {rel}")
        parts = [p for p in rel.split("/") if p and p != "."]
        cur: list[str] = []
        for i, part in enumerate(parts):
            if part == "..":
                if cur:
                    cur.pop()
                continue
            cur.append(part)
            path = self.root / "/".join(cur)
            if path.is_symlink():
                self.copy_entry("/".join(cur))
                target = os.readlink(path)
                base = [] if target.startswith("/") else cur[:-1]
                rest = "/".join(base + [target.lstrip("/")] + parts[i + 1:])
                return self.resolve(rest, depth + 1)
        return "/".join(cur)

    def copy_entry(self, rel: str) -> None:
        if rel in self.done:
            return
        self.done.add(rel)
        src = self.root / rel
        dst = self.out / rel
        dst.parent.mkdir(parents=True, exist_ok=True)
        if src.is_symlink():
            if dst.is_symlink() or dst.exists():
                dst.unlink()
            os.symlink(os.readlink(src), dst)
            st = src.lstat()
            os.utime(dst, ns=(st.st_atime_ns, st.st_mtime_ns), follow_symlinks=False)
        else:
            shutil.copy2(src, dst)

    def copy_file(self, rel: str) -> str:
        real = self.resolve(rel)
        if not (self.root / real).is_file():
            raise SystemExit(f"android-subset: {rel} is not a file in the root")
        self.copy_entry(real)
        return real

    def find_lib(self, name: str) -> str | None:
        for d in LIB_DIRS:
            rel = f"{d}/{name}"
            if os.path.lexists(self.root / rel):
                return rel
        return None

    def program(self, rel: str) -> None:
        todo = [rel]
        seen: set[str] = set()
        while todo:
            item = todo.pop()
            real = self.copy_file(item)
            if real in seen:
                continue
            seen.add(real)
            interp, needed = elf_deps((self.root / real).read_bytes())
            if interp:
                todo.append(interp.lstrip("/"))
            for name in needed:
                lib = self.find_lib(name)
                if lib is None:
                    raise SystemExit(f"android-subset: {real} needs {name}, not in {LIB_DIRS}")
                todo.append(lib)

    def applet_links(self, rel: str) -> None:
        """Links in rel's directory that point at rel's file name."""
        d = (self.root / rel).parent
        name = Path(rel).name
        for entry in sorted(d.iterdir()):
            if entry.is_symlink() and os.readlink(entry) == name:
                self.copy_entry(str(entry.relative_to(self.root)))


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--root", type=Path, required=True)
    ap.add_argument("--out", type=Path, required=True)
    ap.add_argument("programs", nargs="+")
    args = ap.parse_args()
    root = args.root.resolve()
    if not (root / "system").is_dir():
        print(f"android-subset: {root} has no system/", file=sys.stderr)
        return 2
    args.out.mkdir(parents=True, exist_ok=True)
    c = Copier(root, args.out.resolve())
    for p in args.programs:
        c.program(p.lstrip("/"))
        c.applet_links(p.lstrip("/"))
    files = sum(1 for r in c.done if not (c.out / r).is_symlink())
    print(f"android-subset: {len(c.done)} entries ({files} files) in {args.out}")
    return 0


if __name__ == "__main__":
    sys.exit(main())

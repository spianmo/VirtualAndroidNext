#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Check a freestanding kernel image (CONFIG_UML_FREESTANDING) against the
image format the runtime's loader accepts (kernel/README.md, "The
freestanding image"):

- an ELF64 little-endian aarch64 PIE (ET_DYN) linked at 0, without
  PT_INTERP, whose entry point lies in its executable segment;
- no loadable segment both writable and executable; every segment that is
  not writable lies at its own address in the file (offset == address),
  has no zero-filled tail, and ends before the first writable 16 KiB page
  (the loader maps the file's [0, that page) in one piece), which the file
  reaches; the executable segment starts at file offset 0 and address 0;
  no writable segment's bytes lie in the file below that page;
- dynamic section: no DT_NEEDED, DT_TEXTREL (or DF_TEXTREL), DT_RELR or
  DT_JMPREL, and no tag but those of DT_RELA, the hash and symbol tables,
  DT_DEBUG and flags (no DT_REL, Android's packed relocations or
  initializers: the loader applies DT_RELA only); DT_RELA holds
  R_AARCH64_RELATIVE entries only (and R_AARCH64_NONE, which do nothing),
  each inside a writable segment;
- every section holding instructions (SHF_EXECINSTR) lies inside the
  executable segment, and none holds an SVC instruction (the image makes
  no host system call) or a load or store that the kernel's host-page
  emulation (arch/arm64/um/host_page_emul.c, from the series) does not
  decode: the same classes as its emulate(), plus PC-relative literal
  loads, which never reach the kernel's virtual area; of the cache and
  zeroing operations by address (SYS with op1 3 and CRn 7: DC ZVA, the
  DC cleans, IC IVAU, the MTE tag stores) only DC ZVA, which it
  emulates;
- no undefined symbol in the symbol table (the image links no library)
  and the bridge's ABI note (VAN_BRIDGE_NOTE_NAME, type 1) in a PT_NOTE
  segment, with the version of runtime/include/van/kernel_bridge.h when
  --bridge-header names it.

With --tools the binutils' view is checked too: `nm -u` lists nothing,
`readelf -d` shows no NEEDED, TEXTREL, JMPREL or RELR, `readelf -l` no
INTERP and `readelf -r` no relocation type but R_AARCH64_RELATIVE and
R_AARCH64_NONE.

Prints a summary; exit status 0 when every rule holds, 1 otherwise.
"""
from __future__ import annotations

import argparse
import re
import struct
import subprocess
import sys
from pathlib import Path

HOST_PAGE = 0x4000
PT_LOAD, PT_DYNAMIC, PT_INTERP, PT_NOTE = 1, 2, 3, 4
PF_X, PF_W, PF_R = 1, 2, 4
DT_NULL, DT_NEEDED, DT_RELA, DT_RELASZ, DT_RELAENT = 0, 1, 7, 8, 9
DT_TEXTREL, DT_JMPREL, DT_FLAGS, DT_RELR = 22, 23, 30, 36
DF_TEXTREL = 4
SHF_EXECINSTR = 4
SHT_SYMTAB, SHT_NOBITS = 2, 8
SHN_UNDEF = 0
R_AARCH64_NONE, R_AARCH64_RELATIVE = 0, 1027
NOTE_NAME = "VirtualAndroidNext"
NOTE_ABI = 1

# The dynamic tags the loader accepts (runtime/src/kernel_image.cpp) and
# names of refused ones, for the message
DT_ACCEPTED = {0, 4, 5, 6, 7, 8, 9, 10, 11, 14, 21, 24, 30, 0x6ffffef5, 0x6ffffff0, 0x6ffffff9,
               0x6ffffffb, 0x6ffffffc, 0x6ffffffd}
DT_NAMES = {2: "DT_PLTRELSZ", 3: "DT_PLTGOT", 12: "DT_INIT", 13: "DT_FINI", 17: "DT_REL",
            18: "DT_RELSZ", 19: "DT_RELENT", 20: "DT_PLTREL", 25: "DT_INIT_ARRAY",
            26: "DT_FINI_ARRAY", 27: "DT_INIT_ARRAYSZ", 28: "DT_FINI_ARRAYSZ",
            32: "DT_PREINIT_ARRAY", 33: "DT_PREINIT_ARRAYSZ", 35: "DT_RELRSZ", 37: "DT_RELRENT",
            0x6000000f: "DT_ANDROID_REL", 0x60000010: "DT_ANDROID_RELSZ",
            0x60000011: "DT_ANDROID_RELA", 0x60000012: "DT_ANDROID_RELASZ",
            0x6fffe000: "DT_ANDROID_RELR", 0x6fffe001: "DT_ANDROID_RELRSZ",
            0x6fffe003: "DT_ANDROID_RELRENT", 0x6ffffffa: "DT_RELCOUNT", 0x6ffffffe: "DT_VERNEED",
            0x6fffffff: "DT_VERNEEDNUM"}


def emulable(w: int) -> bool | None:
    """Whether the kernel's host-page emulation (host_page_emul.c emulate())
    decodes the A64 word w; None when w is not a load or store. Keep in
    step with emulate()."""
    if w & 0xfffff000 == 0xd50b7000:
        # an operation by address at EL0 (SYS, op1 3, CRn 7): DC ZVA only
        return w & 0xffffffe0 == 0xd50b7420
    if (w >> 25) & 0b101 != 0b100:
        return None
    if w & 0x3b000000 == 0x18000000:
        return True     # literal (PC-relative): text and read-only data only
    if (w & 0xbfbf0000 == 0x0c000000 or w & 0xbfa00000 == 0x0c800000 or
            w & 0xbf9f0000 == 0x0d000000 or w & 0xbf800000 == 0x0d800000):
        q, load, size = (w >> 30) & 1, (w >> 22) & 1, (w >> 10) & 3
        if not (w >> 24) & 1:
            selem = {0x0: 4, 0x2: 1, 0x4: 3, 0x6: 1, 0x7: 1, 0x8: 2, 0xa: 1}.get((w >> 12) & 0xf)
            return selem is not None and not (size == 3 and not q and selem != 1)
        scale, s = (w >> 14) & 3, (w >> 12) & 1
        if scale == 3:
            return bool(load) and not s
        if scale == 1:
            return not size & 1
        if scale == 2:
            return not size & 2 and not (size & 1 and s)
        return True
    if (w & 0x3b000000 == 0x39000000 or w & 0x3b200000 == 0x38000000 or
            w & 0x3b200c00 == 0x38200800):
        size, opc, simd = w >> 30, (w >> 22) & 3, (w >> 26) & 1
        if simd and opc & 2 and size:
            return False
        if not simd and opc == 3 and size >= 2:
            return False
        if w & 0x3b200c00 == 0x38200800 and (w >> 13) & 7 not in (2, 3, 6, 7):
            return False
        return True
    if w & 0x3a000000 == 0x28000000:
        opc, simd, load = w >> 30, (w >> 26) & 1, (w >> 22) & 1
        if simd:
            return opc != 3
        return opc in (0, 2) or (opc == 1 and bool(load))
    if w & 0x3f000000 == 0x08000000:
        return not (w >> 21) & 1
    return False


class Image:
    def __init__(self, data: bytes) -> None:
        self.d = data
        if len(data) < 64 or data[:4] != b"\x7fELF" or data[4] != 2 or data[5] != 1:
            raise ValueError("not an ELF64 little-endian file")
        (self.type, self.machine) = struct.unpack_from("<HH", data, 16)
        (self.entry, self.phoff, self.shoff) = struct.unpack_from("<QQQ", data, 24)
        (self.phentsize, self.phnum, self.shentsize, self.shnum,
         self.shstrndx) = struct.unpack_from("<HHHHH", data, 54)
        self.phdrs = [struct.unpack_from("<IIQQQQQQ", data, self.phoff + i * self.phentsize)
                      for i in range(self.phnum)]
        self.shdrs = [struct.unpack_from("<IIQQQQIIQQ", data, self.shoff + i * self.shentsize)
                      for i in range(self.shnum)] if self.shoff else []

    def loads(self):
        return [p for p in self.phdrs if p[0] == PT_LOAD]

    def section_name(self, sh) -> str:
        if not self.shdrs:
            return "?"
        strtab = self.shdrs[self.shstrndx]
        off = strtab[4] + sh[0]
        return self.d[off:self.d.index(b"\0", off)].decode()

    def vaddr_to_offset(self, vaddr: int) -> int | None:
        for p in self.loads():
            if p[3] <= vaddr < p[3] + p[5]:
                return p[2] + vaddr - p[3]
        return None


def segment_of(img: Image, vaddr: int):
    for p in img.loads():
        if p[3] <= vaddr < p[3] + p[6]:
            return p
    return None


def check(img: Image, bridge_version: int | None) -> list[str]:
    errors: list[str] = []
    if img.machine != 183:
        errors.append("not an aarch64 image")
    if img.type != 3:
        errors.append(f"ELF type {img.type}, not ET_DYN (a PIE)")
    if any(p[0] == PT_INTERP for p in img.phdrs):
        errors.append("PT_INTERP: the image asks for a dynamic linker")
    loads = img.loads()
    if not loads:
        return errors + ["no PT_LOAD segment"]
    text = [p for p in loads if p[1] & PF_X]
    if len(text) != 1:
        errors.append(f"{len(text)} executable segments, expected one")
    elif text[0][2] != 0 or text[0][3] != 0:
        errors.append("the executable segment does not start at file offset 0, address 0")
    elif not text[0][3] <= img.entry < text[0][3] + text[0][5]:
        errors.append(f"entry 0x{img.entry:x} outside the executable segment")
    writable = [p for p in loads if p[1] & PF_W]
    first_w = min((p[3] for p in writable), default=None)
    if first_w is not None and first_w % HOST_PAGE:
        errors.append(f"the first writable segment at 0x{first_w:x} is not on a 16 KiB page")
    if first_w is not None and first_w > len(img.d):
        errors.append("the file ends inside the image's read-only part")
    for p in loads:
        _, flags, off, vaddr, _, filesz, memsz, _ = p
        name = f"PT_LOAD at 0x{vaddr:x}"
        if flags & PF_W and flags & PF_X:
            errors.append(f"{name} is writable and executable")
        if flags & PF_W:
            if first_w is not None and filesz and off < first_w:
                errors.append(f"{name}: at file offset 0x{off:x}, inside the read-only part of the file")
            continue
        if off != vaddr:
            errors.append(f"{name}: at file offset 0x{off:x}, not at its address")
        if filesz != memsz:
            errors.append(f"{name}: a zero-filled tail of 0x{memsz - filesz:x} bytes")
        end = (vaddr + memsz + HOST_PAGE - 1) // HOST_PAGE * HOST_PAGE
        if first_w is not None and end > first_w:
            errors.append(f"{name} reaches into the first writable page")

    # Sections with instructions: inside the executable segment, no SVC, no
    # load or store the host-page emulation does not decode
    svc = unemulable = loads_stores = 0
    for sh in img.shdrs:
        if not (sh[2] & SHF_EXECINSTR and sh[5] and sh[1] != SHT_NOBITS):
            continue
        if text and not (text[0][3] <= sh[3] and sh[3] + sh[5] <= text[0][3] + text[0][5]):
            errors.append(f"instructions in {img.section_name(sh)} outside the executable segment")
        words = struct.unpack_from(f"<{sh[5] // 4}I", img.d, sh[4])
        hits = [i for i, w in enumerate(words) if w & 0xffe0001f == 0xd4000001]
        for i in hits[:5]:
            errors.append(f"an SVC instruction at 0x{sh[3] + 4 * i:x} ({img.section_name(sh)})")
        svc += len(hits)
        for i, w in enumerate(words):
            e = emulable(w)
            if e is None:
                continue
            loads_stores += 1
            if not e:
                if unemulable < 5:
                    errors.append(f"a load or store the host-page emulation does not decode at "
                                  f"0x{sh[3] + 4 * i:x} (0x{w:08x}, {img.section_name(sh)})")
                unemulable += 1
    if svc > 5:
        errors.append(f"... {svc - 5} more SVC instructions")
    if unemulable > 5:
        errors.append(f"... {unemulable - 5} more loads and stores the host-page emulation does not decode")

    # The dynamic section and its relocations
    relocs = {R_AARCH64_RELATIVE: 0, R_AARCH64_NONE: 0}
    dyn = [p for p in img.phdrs if p[0] == PT_DYNAMIC]
    if dyn:
        tags: dict[int, int] = {}
        for off in range(dyn[0][2], dyn[0][2] + dyn[0][5], 16):
            tag, val = struct.unpack_from("<qQ", img.d, off)
            if tag == DT_NULL:
                break
            if tag == DT_NEEDED:
                errors.append("DT_NEEDED: the image needs a shared library")
            elif tag not in DT_ACCEPTED and tag not in (DT_TEXTREL, DT_JMPREL, DT_RELR):
                errors.append(f"{DT_NAMES.get(tag, f'the dynamic tag 0x{tag:x}')}: "
                              "the loader applies DT_RELA only")
            tags[tag] = val
        if DT_TEXTREL in tags or tags.get(DT_FLAGS, 0) & DF_TEXTREL:
            errors.append("DT_TEXTREL: relocations in read-only segments")
        for tag, what in ((DT_RELR, "DT_RELR"), (DT_JMPREL, "DT_JMPREL")):
            if tag in tags:
                errors.append(f"{what}: the loader applies DT_RELA only")
        if DT_RELA in tags:
            start = img.vaddr_to_offset(tags[DT_RELA])
            size, ent = tags.get(DT_RELASZ, 0), tags.get(DT_RELAENT, 24)
            if start is None:
                errors.append("DT_RELA outside the file")
            else:
                bad = 0
                for off in range(start, start + size, ent):
                    r_offset, r_info, _ = struct.unpack_from("<QQq", img.d, off)
                    rtype = r_info & 0xffffffff
                    if rtype == R_AARCH64_NONE:
                        relocs[rtype] += 1
                        continue
                    seg = segment_of(img, r_offset)
                    if rtype != R_AARCH64_RELATIVE or not seg or not seg[1] & PF_W:
                        if bad < 10:
                            errors.append(f"relocation type {rtype} at 0x{r_offset:x}"
                                          + ("" if seg and seg[1] & PF_W else " outside a writable segment"))
                        bad += 1
                        continue
                    relocs[rtype] += 1
                if bad > 10:
                    errors.append(f"... {bad - 10} more bad relocations")

    # Undefined symbols
    undefined = []
    for sh in img.shdrs:
        if sh[1] != SHT_SYMTAB:
            continue
        strtab = img.shdrs[sh[6]]
        for off in range(sh[4] + sh[9], sh[4] + sh[5], sh[9]):
            st_name, st_info, _, st_shndx, _, _ = struct.unpack_from("<IBBHQQ", img.d, off)
            if st_shndx == SHN_UNDEF and st_info >> 4 != 0:
                o = strtab[4] + st_name
                undefined.append(img.d[o:img.d.index(b"\0", o)].decode())
    for name in sorted(set(undefined))[:20]:
        errors.append(f"undefined symbol {name}")

    # The bridge ABI note
    note_version = None
    for p in img.phdrs:
        if p[0] != PT_NOTE:
            continue
        off, end = p[2], p[2] + p[5]
        while off + 12 <= end:
            namesz, descsz, ntype = struct.unpack_from("<III", img.d, off)
            name = img.d[off + 12:off + 12 + namesz].rstrip(b"\0").decode(errors="replace")
            doff = off + 12 + (namesz + 3) // 4 * 4
            if name == NOTE_NAME and ntype == NOTE_ABI and descsz == 4:
                (note_version,) = struct.unpack_from("<I", img.d, doff)
            off = doff + (descsz + 3) // 4 * 4
    if note_version is None:
        errors.append("no bridge ABI note in a PT_NOTE segment")
    elif bridge_version is not None and note_version != bridge_version:
        errors.append(f"bridge ABI note {note_version}, the header's version is {bridge_version}")

    if not errors:
        segs = ", ".join(
            ("R" if p[1] & PF_R else "-") + ("W" if p[1] & PF_W else "-") + ("X" if p[1] & PF_X else "-")
            + f" 0x{p[3]:x}+0x{p[6]:x}" for p in loads)
        print(f"check-freestanding: ok: entry 0x{img.entry:x}; {segs}; "
              f"{relocs[R_AARCH64_RELATIVE]} RELATIVE and {relocs[R_AARCH64_NONE]} NONE relocations; "
              f"{loads_stores} loads and stores, all emulable; bridge ABI {note_version}")
    return errors


def tool_errors(path: Path) -> list[str]:
    """The binutils' view of the image (nm, readelf)."""
    errors: list[str] = []

    def run(*cmd: str) -> str:
        r = subprocess.run(cmd, capture_output=True, text=True, timeout=600,
                           stdin=subprocess.DEVNULL, env={"LC_ALL": "C", "PATH": "/usr/bin:/bin"})
        if r.returncode != 0:
            errors.append(f"{' '.join(cmd[:2])} failed: {r.stderr.strip()[:200]}")
        return r.stdout

    undefined = [line.split()[-1] for line in run("nm", "-u", str(path)).splitlines() if line.strip()]
    for name in undefined[:20]:
        errors.append(f"nm -u: {name}")
    dyn = run("readelf", "-dW", str(path))
    for tag in ("(NEEDED)", "(TEXTREL)", "(JMPREL)", "(RELR)"):
        if tag in dyn:
            errors.append(f"readelf -d: {tag}")
    if "INTERP" in run("readelf", "-lW", str(path)):
        errors.append("readelf -l: INTERP")
    types = set(re.findall(r"\b(R_AARCH64_\w+)", run("readelf", "-rW", str(path))))
    for t in sorted(types - {"R_AARCH64_RELATIVE", "R_AARCH64_NONE"}):
        errors.append(f"readelf -r: {t}")
    return errors


def header_version(path: Path) -> int:
    m = re.search(r"#define VAN_BRIDGE_ABI_VERSION\s+(\d+)ull", path.read_text(encoding="utf-8"))
    if not m:
        raise SystemExit(f"check-freestanding: no VAN_BRIDGE_ABI_VERSION in {path}")
    return int(m.group(1))


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("image", type=Path)
    ap.add_argument("--bridge-header", type=Path,
                    help="runtime/include/van/kernel_bridge.h, for the ABI version")
    ap.add_argument("--tools", action="store_true", help="also check with nm and readelf")
    args = ap.parse_args()
    try:
        img = Image(args.image.read_bytes())
    except (OSError, ValueError, struct.error) as e:
        print(f"check-freestanding: {args.image}: {e}", file=sys.stderr)
        return 1
    version = header_version(args.bridge_header) if args.bridge_header else None
    errors = check(img, version)
    if args.tools:
        errors += tool_errors(args.image)
        if not errors:
            print("check-freestanding: nm -u and readelf agree")
    for e in errors:
        print(f"check-freestanding: {args.image.name}: {e}", file=sys.stderr)
    return 1 if errors else 0


if __name__ == "__main__":
    sys.exit(main())

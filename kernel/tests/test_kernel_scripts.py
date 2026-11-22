#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Tooling test of the kernel scripts that need no kernel tree.

export-series.py and verify-series.py run against a small synthetic work
repository (with its own source.env), check-config.py against fixture
Kconfig files, fragments and .config files, check-cpu-profile.py against
the repository and a copy with one value changed, and android-subset.py
against a synthetic Android root of minimal ELF files, check-freestanding.py
against synthetic freestanding images, and the argument
checks of run-boot-test.sh and make-test-rootfs.sh that come before any
build step. Each case expects a status and, for failures, a message. Needs git and python3; works in
$VAN_TEST_SCRATCH (or a temporary directory).
"""
from __future__ import annotations

import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

KROOT = Path(__file__).resolve().parents[1]
ROOT = KROOT.parent
SCRIPTS = KROOT / "scripts"
# the bridge ABI version the synthetic freestanding images carry: the header's
BRIDGE_ABI = int(re.search(r"#define VAN_BRIDGE_ABI_VERSION\s+(\d+)ull",
                           (ROOT / "runtime/include/van/kernel_bridge.h").read_text(encoding="utf-8")).group(1))
NAME = "Test Kernel"
EMAIL = "kernel@example.invalid"
FIXED_DATE = "2026-01-01T12:00:00+0000"
failures = 0


def env_for_git(extra: dict | None = None) -> dict:
    env = {k: v for k, v in os.environ.items() if not k.startswith("GIT_")}
    env.update(LC_ALL="C", GIT_CONFIG_NOSYSTEM="1", GIT_CONFIG_GLOBAL=os.devnull,
               GIT_AUTHOR_NAME=NAME, GIT_AUTHOR_EMAIL=EMAIL,
               GIT_COMMITTER_NAME=NAME, GIT_COMMITTER_EMAIL=EMAIL,
               GIT_AUTHOR_DATE=FIXED_DATE, GIT_COMMITTER_DATE=FIXED_DATE)
    env.update(extra or {})
    return env


def git(repo: Path, *args: str, extra: dict | None = None) -> str:
    return subprocess.run(["git", "-C", str(repo), *args], check=True,
                          capture_output=True, text=True, stdin=subprocess.DEVNULL,
                          env=env_for_git(extra), timeout=120).stdout


def script(name: str, *args: str) -> subprocess.CompletedProcess:
    return subprocess.run([sys.executable, "-I", "-B", str(SCRIPTS / name), *args],
                          capture_output=True, text=True, stdin=subprocess.DEVNULL,
                          env=env_for_git(), timeout=300)


def expect(case: str, proc: subprocess.CompletedProcess, status: int,
           message: str = "") -> None:
    global failures
    out = proc.stdout + proc.stderr
    ok = proc.returncode == status and message in out
    print(f"{'ok' if ok else 'FAIL'}: {case}")
    if not ok:
        failures += 1
        print(f"  status {proc.returncode}, want {status}; want message {message!r}")
        print("  " + out.strip().replace("\n", "\n  "))


def write(path: Path, text: str) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(text, encoding="utf-8")


def make_repo(tmp: Path) -> tuple[Path, Path]:
    """A work repository at tag base plus its source.env."""
    repo = tmp / "repo"
    repo.mkdir()
    git(repo, "init", "-q")
    write(repo / "Makefile", "all:\n")
    write(repo / "lib" / "a.c", "int a;\n")
    git(repo, "add", "-A")
    git(repo, "commit", "-q", "-m", "Linux v0.0")
    git(repo, "tag", "base")
    tree = git(repo, "rev-parse", "HEAD^{tree}").strip()
    env = tmp / "source.env"
    write(env, f'KERNEL_TAG=v0.0\nKERNEL_TARBALL=linux-0.0.tar.xz\n'
               f'KERNEL_BASE_TREE={tree}\nKERNEL_PATCH_AUTHOR_NAME="{NAME}"\n'
               f'KERNEL_PATCH_AUTHOR_EMAIL={EMAIL}\n')
    return repo, env


def commit_file(repo: Path, path: str, text: str, subject: str,
                extra: dict | None = None) -> None:
    write(repo / path, text)
    git(repo, "add", "-A")
    git(repo, "commit", "-q", "-m", subject, extra=extra)


def series_cases(tmp: Path) -> None:
    repo, env = make_repo(tmp)
    out = tmp / "patches"
    commit_file(repo, "lib/b.c", "// SPDX-License-Identifier: GPL-2.0-only\nint b;\n",
                "lib: add b")
    commit_file(repo, "lib/a.c", "int a = 1;\n", "lib: initialise a")
    # files imported from Linux or the Android common kernel keep their
    # upstream identifier; the commit message names them in a "Take" paragraph
    commit_file(repo, "include/uapi/c.h",
                "/* SPDX-License-Identifier: LGPL-2.0+ WITH Linux-syscall-note */\n",
                "uapi: import c.h\n\nTake include/uapi/c.h from the Android common kernel,\n"
                "branch test, commit 0123456789abcdef0123456789abcdef01234567.")
    expect("export a clean series",
           script("export-series.py", "--src", str(repo), "--out", str(out),
                  "--source-env", str(env)), 0, "3 patches")
    expect("verify it offline",
           script("verify-series.py", "--patches", str(out), "--source-env", str(env)),
           0, "3 patches ok (offline)")
    expect("verify it by a worktree replay",
           script("verify-series.py", "--patches", str(out), "--source-env", str(env),
                  "--src", str(repo)), 0, "3 patches ok (worktree replay)")

    # Offline checks on edited copies of the export
    def edited(case: str, name: str, old: str, new: str, message: str) -> None:
        copy = tmp / f"patches-{len(list(tmp.iterdir()))}"
        shutil.copytree(out, copy)
        path = copy / name
        text = path.read_text(encoding="utf-8")
        assert old in text, (case, old)
        path.write_text(text.replace(old, new, 1), encoding="utf-8")
        expect(case, script("verify-series.py", "--patches", str(copy),
                            "--source-env", str(env)), 1, message)

    first = "lib-add-b.patch"
    edited("verify: another author", first, f"From: {NAME} <{EMAIL}>",
           "From: Somebody Else <else@example.invalid>", "author is not")
    edited("verify: a date outside +0000", first, " +0000\n", " +0800\n",
           "Date is not in +0000")
    edited("verify: a new file without SPDX", first,
           "+// SPDX-License-Identifier: GPL-2.0-only\n", "+// no licence\n", "lacks")
    edited("verify: a new file under another licence", first,
           "+// SPDX-License-Identifier: GPL-2.0-only\n",
           "+// SPDX-License-Identifier: MIT\n", "lacks")
    edited("verify: an imported identifier on a file the commit does not take", first,
           "+// SPDX-License-Identifier: GPL-2.0-only\n",
           "+// SPDX-License-Identifier: GPL-2.0\n", "no 'Take <paths> from ...' paragraph")
    edited("verify: an added line of C names x18", first, "+int b;\n",
           "+int b; void f(void) { asm volatile(\"mov x0, x18\"); }\n", "names x18")
    x18_comment = tmp / "patches-x18-comment"
    shutil.copytree(out, x18_comment)
    p = x18_comment / first
    p.write_text(p.read_text(encoding="utf-8").replace(
        "+int b;\n", "+int b; /* w18 and x18 in a comment are fine */\n", 1), encoding="utf-8")
    expect("verify: x18 in a comment",
           script("verify-series.py", "--patches", str(x18_comment), "--source-env", str(env)),
           0, "3 patches ok (offline)")
    edited("verify: a subject that differs", first, "Subject: [PATCH] lib: add b",
           "Subject: [PATCH] lib: add c", "subject differs")
    edited("verify: a patch that is not a zero-commit export", first,
           "From 0000000000000000000000000000000000000000 ",
           "From 1111111111111111111111111111111111111111 ", "not a --zero-commit export")
    stray = tmp / "patches-stray"
    shutil.copytree(out, stray)
    write(stray / "extra.patch", "")
    expect("verify: a patch missing from series.tsv",
           script("verify-series.py", "--patches", str(stray), "--source-env", str(env)),
           1, "extra.patch is not in series.tsv")

    # Export refusals, each from a fresh repository
    def refused(case: str, setup, message: str) -> None:
        sub = tmp / f"case-{len(list(tmp.iterdir()))}"
        sub.mkdir()
        r, e = make_repo(sub)
        setup(r)
        expect(case, script("export-series.py", "--src", str(r), "--out", str(sub / "out"),
                            "--source-env", str(e)), 1, message)

    refused("export: an imported identifier without a Take paragraph",
            lambda r: commit_file(r, "lib/c.c", "// SPDX-License-Identifier: GPL-2.0+\nint c;\n",
                                  "lib: add c"), "no 'Take <paths> from ...' paragraph")
    refused("export: a new file without SPDX",
            lambda r: commit_file(r, "lib/c.c", "int c;\n", "lib: add c"), "lacks")
    refused("export: another author",
            lambda r: commit_file(r, "lib/c.c", "int c;\n", "lib: change c",
                                  {"GIT_AUTHOR_NAME": "Somebody Else"}), "author Somebody Else")
    refused("export: another committer",
            lambda r: commit_file(r, "lib/a.c", "int a = 2;\n", "lib: change a",
                                  {"GIT_COMMITTER_EMAIL": "else@example.invalid"}),
            "committer")
    refused("export: an author date outside +0000",
            lambda r: commit_file(r, "lib/a.c", "int a = 3;\n", "lib: change a",
                                  {"GIT_AUTHOR_DATE": "2026-01-01T12:00:00+0800"}),
            "not +0000")
    refused("export: two commits with one name",
            lambda r: (commit_file(r, "lib/a.c", "int a = 4;\n", "lib: change a"),
                       commit_file(r, "lib/a.c", "int a = 5;\n", "lib: change a!")),
            "two commits are named lib-change-a.patch")
    refused("export: uncommitted changes",
            lambda r: (commit_file(r, "lib/a.c", "int a = 6;\n", "lib: change a"),
                       write(r / "lib" / "a.c", "int a = 7;\n")),
            "uncommitted changes")
    refused("export: nothing after base", lambda r: None, "no commits after base")


def config_cases(tmp: Path) -> None:
    src = tmp / "ksrc"
    write(src / "Kconfig", "config FOO\n\tbool\nconfig BAR\n\tbool\nconfig BAZ\n\tbool\n"
                           "menuconfig PEND\n\tbool \"pending\"\n")
    config = tmp / "config"
    write(config, "CONFIG_FOO=y\n# CONFIG_BAR is not set\nCONFIG_PEND=y\n")

    def run(case: str, frag: str, status: int, message: str) -> None:
        path = tmp / f"frag-{len(list(tmp.iterdir()))}"
        write(path, frag)
        expect(case, script("check-config.py", "--src", str(src), "--config", str(config),
                            str(path)), status, message)

    run("check-config: every line holds", "CONFIG_FOO=y\n# CONFIG_BAR is not set\n"
        "# CONFIG_BAZ is not set\n# pending: CONFIG_GONE=y  not in this tree\n",
        0, "3 options checked, 0 mismatches, 1 pending")
    run("check-config: a pending option is reported as absent",
        "# pending: CONFIG_GONE=y  not in this tree\n", 0, "CONFIG_GONE=y: absent upstream")
    run("check-config: a value that did not take", "CONFIG_BAZ=y\n", 1, "CONFIG_BAZ=y: got n")
    run("check-config: an option that is not set", "# CONFIG_FOO is not set\n", 1,
        "CONFIG_FOO=n: got y")
    run("check-config: an unknown symbol", "CONFIG_NOPE=y\n", 1, "no such Kconfig symbol")
    run("check-config: a pending option that is now enabled",
        "# pending: CONFIG_PEND=y  needs SMP\n", 1, "is now enabled")
    # A later fragment overrides an earlier one (merge_config.sh's rule)
    first, second = tmp / "frag-first", tmp / "frag-second"
    write(first, "CONFIG_BAR=y\nCONFIG_FOO=y\n")
    write(second, "# CONFIG_BAR is not set\n")
    expect("check-config: the last fragment's value of an option holds",
           script("check-config.py", "--src", str(src), "--config", str(config),
                  str(first), str(second)), 0, "2 options checked, 0 mismatches")
    expect("check-config: an earlier fragment's value does not hold alone",
           script("check-config.py", "--src", str(src), "--config", str(config),
                  str(second), str(first)), 1, "frag-first:1: CONFIG_BAR=y: got n")


def cpu_profile_cases(tmp: Path) -> None:
    expect("check-cpu-profile: the repository agrees",
           script("check-cpu-profile.py", "--root", str(ROOT)), 0, "agree in 4 places")
    copy = tmp / "root"
    for rel in ("engine/include/van/cpu_profile.h", "kernel/config/common.fragment",
                "kernel/tests/init.sh"):
        (copy / rel).parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(ROOT / rel, copy / rel)
    shutil.copytree(KROOT / "patches", copy / "kernel/patches")
    frag = copy / "kernel/config/common.fragment"
    frag.write_text(frag.read_text(encoding="utf-8").replace(
        "CONFIG_UML_ARM64_ELF_HWCAP=0x", "CONFIG_UML_ARM64_ELF_HWCAP=0x1", 1), encoding="utf-8")
    expect("check-cpu-profile: a fragment that differs",
           script("check-cpu-profile.py", "--root", str(copy)), 1,
           "kernel/config/common.fragment: HWCAP")


def tiny_elf(interp: str | None, needed: list[str]) -> bytes:
    """A 64-bit little-endian ELF with PT_INTERP and DT_NEEDED entries.

    One PT_LOAD maps the file at vaddr = offset, so DT_STRTAB is an offset.
    """
    strtab = b"\0"
    offs = []
    for n in needed:
        offs.append(len(strtab))
        strtab += n.encode() + b"\0"
    interp_b = interp.encode() + b"\0" if interp else b""
    phnum = 3 if interp else 2
    hdr_size, ph_size = 64, 56
    data_off = hdr_size + ph_size * phnum
    interp_off = data_off
    strtab_off = interp_off + len(interp_b)
    dyn_off = (strtab_off + len(strtab) + 7) & ~7
    dyn = b"".join(struct.pack("<qQ", 1, o) for o in offs)
    dyn += struct.pack("<qQ", 5, strtab_off) + struct.pack("<qQ", 0, 0)
    size = dyn_off + len(dyn)
    ident = b"\x7fELF" + bytes([2, 1, 1]) + bytes(9)
    out = ident + struct.pack("<HHIQQQIHHHHHH", 3, 183, 1, 0, hdr_size, 0, 0,
                              hdr_size, ph_size, phnum, 64, 0, 0)
    out += struct.pack("<IIQQQQQQ", 1, 5, 0, 0, 0, size, size, 4096)
    out += struct.pack("<IIQQQQQQ", 2, 6, dyn_off, dyn_off, dyn_off, len(dyn), len(dyn), 8)
    if interp:
        out += struct.pack("<IIQQQQQQ", 3, 4, interp_off, interp_off, interp_off,
                           len(interp_b), len(interp_b), 1)
    out += interp_b + strtab
    out += bytes(dyn_off - len(out)) + dyn
    return out


def android_subset_cases(tmp: Path) -> None:
    root = tmp / "root"
    rt = "apex/com.android.runtime"

    def elf(rel: str, interp: str | None = None, needed: tuple = ()) -> None:
        path = root / rel
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(tiny_elf(interp, list(needed)))
        path.chmod(0o755)

    def link(rel: str, target: str) -> None:
        path = root / rel
        path.parent.mkdir(parents=True, exist_ok=True)
        os.symlink(target, path)

    elf("system/bin/toybox", "/system/bin/linker64", ("libc.so", "libz.so"))
    link("system/bin/ls", "toybox")
    link("system/bin/cat", "toybox")
    elf("system/bin/unrelated", "/system/bin/linker64", ("libc.so",))
    link("system/bin/linker64", f"/{rt}/bin/linker64")
    elf(f"{rt}/bin/linker64")
    link("system/lib64/libc.so", f"/{rt}/lib64/bionic/libc.so")
    elf(f"{rt}/lib64/bionic/libc.so", None, ("libdl.so",))
    elf(f"{rt}/lib64/bionic/libdl.so")
    elf("system/lib64/libz.so", None, ("libc.so",))
    elf("system/lib64/libunused.so")
    out = tmp / "out"
    expect("android-subset: a program, its interpreter and libraries",
           script("android-subset.py", "--root", str(root), "--out", str(out),
                  "system/bin/toybox"), 0, "entries (5 files)")
    global failures
    # libc.so is found in bionic/ first (the boot test's search order), so
    # the system/lib64 link to it is not needed
    want_links = {"system/bin/ls": "toybox", "system/bin/cat": "toybox",
                  "system/bin/linker64": f"/{rt}/bin/linker64"}
    want_files = ["system/bin/toybox", f"{rt}/bin/linker64", f"{rt}/lib64/bionic/libc.so",
                  f"{rt}/lib64/bionic/libdl.so", "system/lib64/libz.so"]
    absent = ["system/bin/unrelated", "system/lib64/libunused.so", "system/lib64/libc.so"]
    bad = [f"link {r}" for r, t in want_links.items()
           if not (out / r).is_symlink() or os.readlink(out / r) != t]
    bad += [f"file {r}" for r in want_files
            if (out / r).is_symlink() or not (out / r).is_file() or
            (out / r).read_bytes() != (root / r).read_bytes()]
    bad += [f"extra {r}" for r in absent if os.path.lexists(out / r)]
    print(f"{'ok' if not bad else 'FAIL'}: android-subset: the copy has the image's layout")
    if bad:
        failures += 1
        print("  " + ", ".join(bad))
    elf("system/bin/broken", "/system/bin/linker64", ("libmissing.so",))
    expect("android-subset: a library that is not in the root",
           script("android-subset.py", "--root", str(root), "--out", str(tmp / "out2"),
                  "system/bin/broken"), 1, "needs libmissing.so")


def freestanding_elf(*, textrel: bool = False, abs64: bool = False, svc: bool = False,
                     note_abi: int = BRIDGE_ABI, wx: bool = False, needed: bool = False,
                     insn: int | None = None, tags: tuple = (), extra_load: tuple | None = None,
                     data_vaddr: int = 0x4000) -> bytes:
    """A freestanding image: text (R-X) at 0 with the headers, the bridge
    note and one .text section (its first word insn, or RET); data (RW-)
    at file offset 0x4000 (address data_vaddr) with the dynamic section
    (and the extra tags) and one relocation into data; extra_load is one
    more PT_LOAD (flags, offset, address, size)."""
    f = bytearray(0x8000)
    dyn_off, rela_off, note_off, text_off = 0x4000, 0x4100, 0x200, 0x1000
    name = b"VirtualAndroidNext\0"
    struct.pack_into("<III", f, note_off, len(name), 4, 1)
    f[note_off + 12:note_off + 12 + len(name)] = name
    struct.pack_into("<I", f, note_off + 12 + (len(name) + 3) // 4 * 4, note_abi)
    struct.pack_into("<I", f, text_off, insn if insn is not None else 0xd4000001 if svc else 0xd65f03c0)
    rtype = 257 if abs64 else 1027
    struct.pack_into("<QQq", f, rela_off, 0x5000, rtype, 0x1000)
    dyn = [(7, rela_off), (8, 24), (9, 24)]
    if textrel:
        dyn.append((22, 0))
    if needed:
        dyn.append((1, 0))
    dyn += list(tags)
    dyn.append((0, 0))
    for i, (tag, val) in enumerate(dyn):
        struct.pack_into("<qQ", f, dyn_off + 16 * i, tag, val)
    phdrs = [(1, 5, 0, 0, 0x2000, 0x2000), (1, 7 if wx else 6, 0x4000, data_vaddr, 0x4000, 0x8000),
             (2, 6, dyn_off, dyn_off, 16 * len(dyn), 16 * len(dyn)), (4, 4, note_off, note_off, 0x30, 0x30)]
    if extra_load:
        fl, off, va, size = extra_load
        phdrs.append((1, fl, off, va, size, size))
    for i, (t, fl, off, va, fs, ms) in enumerate(phdrs):
        struct.pack_into("<IIQQQQQQ", f, 64 + 56 * i, t, fl, off, va, va, fs, ms, 0x4000)
    # section headers: null, .text, .shstrtab
    shstr = b"\0.text\0.shstrtab\0"
    shstr_off, shoff = 0x7000, 0x7100
    f[shstr_off:shstr_off + len(shstr)] = shstr
    shdrs = [(0, 0, 0, 0, 0, 0, 0, 0, 0, 0), (1, 1, 6, text_off, text_off, 0x100, 0, 0, 4, 0),
             (7, 3, 0, 0, shstr_off, len(shstr), 0, 0, 1, 0)]
    for i, sh in enumerate(shdrs):
        struct.pack_into("<IIQQQQIIQQ", f, shoff + 64 * i, *sh)
    f[0:16] = b"\x7fELF\x02\x01\x01" + bytes(9)
    struct.pack_into("<HHIQQQIHHHHHH", f, 16, 3, 183, 1, text_off, 64, shoff, 0, 64, 56,
                     len(phdrs), 64, len(shdrs), 2)
    return bytes(f)


def freestanding_cases(tmp: Path) -> None:
    def run(case: str, status: int, message: str, **kw) -> None:
        path = tmp / f"image-{len(list(tmp.iterdir()))}"
        path.write_bytes(freestanding_elf(**kw))
        expect(case, script("check-freestanding.py", "--bridge-header",
                            str(ROOT / "runtime/include/van/kernel_bridge.h"), str(path)),
               status, message)

    run("check-freestanding: a good image", 0,
        f"1 RELATIVE and 0 NONE relocations; 0 loads and stores, all emulable; bridge ABI {BRIDGE_ABI}")
    run("check-freestanding: DT_TEXTREL", 1, "DT_TEXTREL", textrel=True)
    run("check-freestanding: an absolute relocation", 1, "relocation type 257", abs64=True)
    run("check-freestanding: a system call", 1, "an SVC instruction at 0x1000", svc=True)
    run("check-freestanding: another bridge ABI", 1, "bridge ABI note 7", note_abi=7)
    run("check-freestanding: writable code", 1, "is writable and executable", wx=True)
    run("check-freestanding: a needed library", 1, "DT_NEEDED", needed=True)
    run("check-freestanding: DT_REL relocations", 1, "DT_REL: the loader applies DT_RELA only",
        tags=((17, 0x4100), (18, 24), (19, 16)))
    run("check-freestanding: Android's packed relocations", 1, "DT_ANDROID_RELA: the loader",
        tags=((0x60000011, 0x4100), (0x60000012, 16)))
    run("check-freestanding: initializers", 1, "DT_INIT_ARRAY: the loader", tags=((25, 0x5000), (27, 8)))
    run("check-freestanding: the kernel's dynamic tags", 0, f"bridge ABI {BRIDGE_ABI}",
        tags=((4, 0x4400), (0x6ffffef5, 0x4500), (21, 0), (0x6ffffffb, 0x8000000), (0x6ffffff9, 1)))
    run("check-freestanding: a read-only segment away from its address", 1,
        "PT_LOAD at 0x2000: at file offset 0x6000, not at its address", extra_load=(4, 0x6000, 0x2000, 0x100))
    run("check-freestanding: data in the read-only part of the file", 1,
        "PT_LOAD at 0x8000: at file offset 0x4000, inside the read-only part", data_vaddr=0x8000)
    run("check-freestanding: LD1 and ST1 (multiple, single) are emulable", 0,
        "loads and stores, all emulable", insn=0x4c40a020)
    run("check-freestanding: ST1 of one lane is emulable", 0, "all emulable", insn=0x4d0090c1)
    run("check-freestanding: an LSE atomic", 1,
        "a load or store the host-page emulation does not decode at 0x1000 (0xf8200020", insn=0xf8200020)
    run("check-freestanding: an exclusive pair", 1, "does not decode at 0x1000 (0xc87f0420", insn=0xc87f0420)
    run("check-freestanding: LDAPR", 1, "does not decode at 0x1000 (0xf8bfc020", insn=0xf8bfc020)
    run("check-freestanding: DC ZVA is emulable", 0, "1 loads and stores, all emulable", insn=0xd50b7428)
    run("check-freestanding: DC CIVAC", 1, "does not decode at 0x1000 (0xd50b7e20", insn=0xd50b7e20)
    run("check-freestanding: IC IVAU", 1, "does not decode at 0x1000 (0xd50b7521", insn=0xd50b7521)


def shell(path: Path, *args: str) -> subprocess.CompletedProcess:
    return subprocess.run(["bash", str(path), *args], capture_output=True, text=True,
                          stdin=subprocess.DEVNULL, env=env_for_git(), timeout=60)


def boot_test_argument_cases(tmp: Path) -> None:
    boot = KROOT / "tests" / "run-boot-test.sh"
    rootfs = SCRIPTS / "make-test-rootfs.sh"
    work = str(tmp / "work")
    expect("run-boot-test: an unknown suite", shell(boot, "--suite", "k9"), 2,
           "--suite is common, android or board")
    expect("run-boot-test: the board suite needs no Android root",
           shell(boot, "--suite", "board", "--kernel", str(tmp / "no-linux"),
                 "--rootfs", str(tmp / "no-rootfs.img")), 2,
           f"no kernel at {tmp / 'no-linux'}")
    expect("run-boot-test: the android suite without an Android root",
           shell(boot, "--work", work, "--suite", "android"), 2,
           "--suite android needs --android-sysroot")
    expect("run-boot-test: an unknown mode", shell(boot, "--work", work, "--mode", "kvm"), 2,
           "--mode is ptrace, seccomp or engine")
    expect("run-boot-test: the freestanding kernel in another mode",
           shell(boot, "--work", work, "--freestanding", "--mode", "ptrace"), 2,
           "the freestanding kernel runs userspace on the engine only")
    expect("run-boot-test: a freestanding image without its launcher",
           shell(boot, "--freestanding", "--kernel", str(tmp / "no-linux"),
                 "--rootfs", str(tmp / "no-rootfs.img")), 2,
           "--freestanding with --kernel needs --launcher")
    expect("run-boot-test: a host page that is not a number",
           shell(boot, "--work", work, "--freestanding", "--host-page", "16k"), 2,
           "--host-page takes a number")
    expect("make-test-rootfs: the android suite without an Android root",
           shell(rootfs, "--out", str(tmp / "x.img"), "--suite", "android"), 2,
           "--suite android needs --android-sysroot")
    expect("make-test-rootfs: an unknown suite",
           shell(rootfs, "--out", str(tmp / "x.img"), "--suite", "k9"), 2,
           "--suite is common, android or board")
    global failures
    ok = not os.path.exists(work)
    print(f"{'ok' if ok else 'FAIL'}: run-boot-test: refused arguments make no work directory")
    if not ok:
        failures += 1


def main() -> int:
    if shutil.which("git") is None:
        print("test_kernel_scripts: git is required", file=sys.stderr)
        return 1
    base = os.environ.get("VAN_TEST_SCRATCH")
    if base:
        Path(base).mkdir(parents=True, exist_ok=True)
    tmp = Path(tempfile.mkdtemp(prefix="kernel-scripts-", dir=base or None))
    try:
        for cases in (series_cases, config_cases, cpu_profile_cases, android_subset_cases,
                      freestanding_cases, boot_test_argument_cases):
            sub = tmp / cases.__name__
            sub.mkdir()
            cases(sub)
    finally:
        shutil.rmtree(tmp, ignore_errors=True)
    print(f"test_kernel_scripts: {failures} failures")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())

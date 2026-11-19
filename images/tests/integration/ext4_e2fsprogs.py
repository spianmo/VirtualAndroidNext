#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""vanimg mkext4 against e2fsprogs: e2fsck -fn is clean for several sizes,
debugfs reads the file system, the feature set matches what mke2fs -t ext4
makes (minus resize_inode and newer defaults), and the file system stays
clean after debugfs writes files and tune2fs enables the features Android's
fs_mgr turns on for /data."""
from __future__ import annotations

import argparse
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

SIZES = ["64M", "2G", "8G", "20G"]
# Features we need for Android 28-37 /data.
REQUIRED = {"has_journal", "ext_attr", "dir_index", "filetype", "extent", "64bit", "flex_bg",
            "sparse_super", "large_file", "huge_file", "dir_nlink", "extra_isize", "metadata_csum"}
# mke2fs defaults we leave out on purpose (or that newer e2fsprogs add).
MKE2FS_ONLY_OK = {"resize_inode", "orphan_file", "metadata_csum_seed", "needs_recovery"}


def run(args: list[str], timeout: int = 600) -> subprocess.CompletedProcess:
    return subprocess.run(args, capture_output=True, text=True, stdin=subprocess.DEVNULL, timeout=timeout)


def features(debugfs: str, image: Path) -> set[str]:
    r = run([debugfs, "-R", "stats", str(image)])
    m = re.search(r"^Filesystem features:\s*(.*)$", r.stdout, re.MULTILINE)
    if not m:
        raise RuntimeError(f"debugfs stats failed: {r.stdout[:500]} {r.stderr[:500]}")
    return set(m.group(1).split())


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--vanimg", required=True)
    ap.add_argument("--e2fsck", required=True)
    ap.add_argument("--debugfs", required=True)
    ap.add_argument("--mke2fs", required=True)
    args = ap.parse_args()
    tune2fs = shutil.which("tune2fs", path=os.pathsep.join([str(Path(args.e2fsck).parent),
                                                             os.environ.get("PATH", "")]))
    scratch = Path(os.environ.get("VAN_TEST_SCRATCH", "/tmp/vanimg-ext4"))
    scratch.mkdir(parents=True, exist_ok=True)
    problems = []
    for size in SIZES:
        img = scratch / f"van-{size}.img"
        ref = scratch / f"mke2fs-{size}.img"
        r = run([args.vanimg, "mkext4", str(img), size, "--quiet"])
        if r.returncode != 0:
            problems.append(f"{size}: mkext4 failed: {r.stderr}")
            continue
        print(r.stdout.strip())
        fsck = run([args.e2fsck, "-fn", str(img)])
        print(f"{size}: e2fsck -fn exit {fsck.returncode}")
        if fsck.returncode != 0:
            problems.append(f"{size}: e2fsck -fn exit {fsck.returncode}:\n{fsck.stdout}{fsck.stderr}")
        ours = features(args.debugfs, img)
        missing = REQUIRED - ours
        if missing:
            problems.append(f"{size}: missing features {sorted(missing)}")
        with open(ref, "wb") as f:
            f.truncate(img.stat().st_size)
        mk = run([args.mke2fs, "-q", "-F", "-t", "ext4", "-b", "4096", "-I", "256", "-O", "64bit,metadata_csum",
                  str(ref)])
        if mk.returncode != 0:
            problems.append(f"{size}: mke2fs failed: {mk.stderr}")
        else:
            theirs = features(args.debugfs, ref)
            extra = ours - theirs
            lacking = theirs - ours - MKE2FS_ONLY_OK
            print(f"{size}: ours {' '.join(sorted(ours))}")
            print(f"{size}: mke2fs {' '.join(sorted(theirs))}")
            if extra or lacking:
                problems.append(f"{size}: feature mismatch: only ours {sorted(extra)}, only mke2fs {sorted(lacking)}")
            ref.unlink()
        if size == "2G":
            # Use the file system: write files and directories, then re-check.
            src = scratch / "payload.bin"
            src.write_bytes(os.urandom(3 << 20))
            cmds = "\n".join(["mkdir /dir", "write %s /dir/file1" % src, "write %s /file2" % src,
                              "mkdir /dir/sub", "symlink /dir/link /file2"]) + "\n"
            (scratch / "cmds").write_text(cmds)
            w = run([args.debugfs, "-w", "-f", str(scratch / "cmds"), str(img)])
            ls = run([args.debugfs, "-R", "ls -l /dir", str(img)])
            if "file1" not in ls.stdout or "sub" not in ls.stdout:
                problems.append(f"debugfs writes did not land: {w.stderr} {ls.stdout}")
            fsck = run([args.e2fsck, "-fn", str(img)])
            print(f"{size}: after debugfs writes e2fsck -fn exit {fsck.returncode}")
            if fsck.returncode != 0:
                problems.append(f"after writes: e2fsck exit {fsck.returncode}:\n{fsck.stdout}")
            if tune2fs:
                t = run([tune2fs, "-O", "quota,project,encrypt,verity", "-Q", "usrquota,grpquota,prjquota",
                         "-r", "32768", str(img)])
                fsck = run([args.e2fsck, "-fn", str(img)])
                print(f"{size}: tune2fs (fs_mgr features) exit {t.returncode}, e2fsck -fn exit {fsck.returncode}")
                if t.returncode != 0 or fsck.returncode != 0:
                    problems.append(f"after tune2fs: {t.stderr} e2fsck {fsck.returncode}:\n{fsck.stdout}")
        img.unlink()
    for p in problems:
        print("FAIL:", p, file=sys.stderr)
    print(f"ext4 vs e2fsprogs: {len(SIZES)} sizes, {len(problems)} problems")
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())

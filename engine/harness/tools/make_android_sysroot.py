#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Assemble an Android root directory for van-user --sysroot.

Input: the file systems of an unpacked stock image (a directory holding
system/ as the system-as-root tree, and vendor/, product/, system_ext/,
... beside it). Output: one directory laid out like a booted device's root:
the system tree at /, each other partition at its mount point, and every
APEX payload (an ext4 image inside the .apex zip, or inside the original
APEX of a .capex) unpacked with debugfs at /apex/<name>/. Nothing is
mounted and nothing needs root.

    make_android_sysroot.py --fs <image>/x/fs --out <dir> [--debugfs PATH]
"""
from __future__ import annotations

import argparse
import io
import shutil
import subprocess
import sys
import tempfile
import zipfile
from pathlib import Path

PARTITIONS = ("vendor", "product", "system_ext", "system_dlkm", "odm", "vendor_dlkm", "odm_dlkm")
APEX_DIRS = ("system/apex", "system_ext/apex", "product/apex", "vendor/apex")
STAMP = ".van-android-sysroot"


def apex_name(manifest: bytes, fallback: str) -> str:
    """Field 1 (name) of apex_manifest.pb."""
    i = 0
    while i < len(manifest):
        key = manifest[i]
        i += 1
        field, wire = key >> 3, key & 7
        if wire == 2:
            n = shift = 0
            while True:
                b = manifest[i]
                i += 1
                n |= (b & 0x7F) << shift
                shift += 7
                if not b & 0x80:
                    break
            if field == 1:
                return manifest[i:i + n].decode("utf-8", "replace")
            i += n
        elif wire == 0:
            while manifest[i] & 0x80:
                i += 1
            i += 1
        else:
            break
    return fallback


# Bounds on the external tools (seconds): a partition copy, one APEX payload.
COPY_TIMEOUT = 1800
DEBUGFS_TIMEOUT = 600


def open_apex(path: Path) -> zipfile.ZipFile:
    z = zipfile.ZipFile(path)
    if "original_apex" in z.namelist():  # compressed APEX (.capex)
        return zipfile.ZipFile(io.BytesIO(z.read("original_apex")))
    return z


def copy_tree(src: Path, dst: Path) -> None:
    dst.mkdir(parents=True, exist_ok=True)
    subprocess.run(["cp", "-a", f"{src}/.", str(dst)], check=True, stdin=subprocess.DEVNULL,
                   timeout=COPY_TIMEOUT)


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--fs", type=Path, required=True, help="directory with system/, vendor/, ...")
    ap.add_argument("--out", type=Path, required=True)
    ap.add_argument("--debugfs", default=shutil.which("debugfs") or "/usr/sbin/debugfs")
    ap.add_argument("--force", action="store_true", help="replace an existing sysroot")
    args = ap.parse_args()

    fs = args.fs.resolve()
    if not (fs / "system" / "system" / "build.prop").is_file():
        print(f"{fs}: no system/system/build.prop (expected the image's file systems)", file=sys.stderr)
        return 2
    out = args.out.resolve()
    if out.exists() and any(out.iterdir()):
        if not args.force or not (out / STAMP).exists():
            print(f"{out}: exists (use --force to replace a sysroot made by this script)", file=sys.stderr)
            return 2
        shutil.rmtree(out)
    out.mkdir(parents=True, exist_ok=True)

    copy_tree(fs / "system", out)
    for part in PARTITIONS:
        src = fs / part
        dst = out / part
        if not src.is_dir() or dst.is_symlink():
            continue
        if dst.exists() and any(dst.iterdir()):
            continue
        copy_tree(src, dst)
        print(f"partition {part}")

    apex_root = out / "apex"
    apex_root.mkdir(exist_ok=True)
    count = 0
    for d in APEX_DIRS:
        for apex in sorted((out / d).glob("*.*apex")):
            with open_apex(apex) as z:
                try:
                    manifest = z.read("apex_manifest.pb")
                except KeyError:
                    manifest = b""
                name = apex_name(manifest, apex.name.rsplit(".", 1)[0])
                dest = apex_root / name
                if dest.exists():
                    continue
                dest.mkdir()
                with tempfile.TemporaryDirectory(dir=out) as tmp:
                    payload = Path(tmp) / "apex_payload.img"
                    payload.write_bytes(z.read("apex_payload.img"))
                    # debugfs cannot chown without root; those messages are noise.
                    subprocess.run([args.debugfs, "-R", f"rdump / {dest}", str(payload)],
                                   check=True, stdin=subprocess.DEVNULL, timeout=DEBUGFS_TIMEOUT,
                                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
                lost = dest / "lost+found"
                if lost.is_dir():
                    lost.rmdir()
                count += 1
                print(f"apex {name}")
    (out / "linkerconfig").mkdir(exist_ok=True)
    (out / STAMP).write_text(f"fs={fs}\n", encoding="utf-8")
    print(f"{out}: {count} APEXes")
    return 0


if __name__ == "__main__":
    sys.exit(main())

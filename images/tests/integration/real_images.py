#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Install and prepare every real stock image found in the sample directories
(SDK zips, or unpacked arm64-v8a/ directories), then check the result against
the profile: e2fsck -fn on the new userdata and cache, the androidboot.*
set on the command line or in the bootconfig trailer (whose checksum is
verified independently), vbmeta values from VerifiedBootParams.textproto,
the modules.load overlay (cpio -t), the initrd prefix and the disk order;
with --bootconfig-tool also through the kernel's own bootconfig parser.
Images below API 28 must install and be refused by prepare."""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import xml.etree.ElementTree as ET
import zipfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "pylib"))
import vanprofile  # noqa: E402

SERIAL = "VANTEST01"
ROLES = [("vda", "system"), ("vdb", "cache"), ("vdc", "userdata"), ("vdd", "metadata"), ("vde", "vendor")]
# docs/architecture.md, "Virtual hardware".
DISK_MMIO = [0xa003600, 0xa003800, 0xa003a00, 0xa003c00, 0xa003e00]


def run(args, timeout=3600):
    return subprocess.run([str(a) for a in args], capture_output=True, text=True, stdin=subprocess.DEVNULL,
                          timeout=timeout)


def parse_properties(text: str) -> dict[str, str]:
    out = {}
    for line in text.splitlines():
        line = line.strip()
        if line and not line.startswith(("#", "!")) and "=" in line:
            k, v = line.split("=", 1)
            out[k.strip()] = v.strip()
    return out


def identity(source: Path) -> dict[str, str] | None:
    try:
        if source.is_file():
            with zipfile.ZipFile(source) as z:
                names = [n for n in z.namelist() if n.endswith("source.properties")]
                if not names:
                    return None
                return parse_properties(z.read(min(names, key=len)).decode("utf-8", "replace"))
        return parse_properties((source / "source.properties").read_text(encoding="utf-8", errors="replace"))
    except (OSError, zipfile.BadZipFile):
        return None


def local(tag: str) -> str:
    return tag.rsplit("}", 1)[-1]


def index_archives(cache: Path) -> dict[str, tuple[str, int]]:
    """SHA-1 of every complete archive in the cached indexes -> (package path,
    revision); read here independently of vanimg."""
    out: dict[str, tuple[str, int]] = {}
    listing = cache / "index.txt"
    if not listing.is_file():
        return out
    for rel in listing.read_text().split():
        root = ET.parse(cache / rel).getroot()
        for pkg in root:
            if local(pkg.tag) != "remotePackage":
                continue
            rev = 0
            for child in pkg:
                if local(child.tag) == "revision":
                    for r in child:
                        if local(r.tag) == "major":
                            rev = int(r.text.strip())
            for el in pkg.iter():
                if local(el.tag) == "checksum" and el.text:
                    out[el.text.strip().lower()] = (pkg.get("path", ""), rev)
    return out


def sha1_of(path: Path) -> str:
    h = hashlib.sha1()
    with open(path, "rb") as f:
        while chunk := f.read(1 << 22):
            h.update(chunk)
    return h.hexdigest()


def candidates(dirs: list[Path]) -> list[Path]:
    zips, unpacked = [], []
    for d in dirs:
        for depth_glob in ("*.zip", "*/*.zip"):
            zips += sorted(d.glob(depth_glob))
        for g in ("arm64-v8a", "*/arm64-v8a", "*/*/arm64-v8a"):
            unpacked += sorted(p for p in d.glob(g) if (p / "source.properties").is_file())
    return zips + unpacked


def bootconfig_from_initrd(data: bytes) -> dict[str, str]:
    magic = b"#BOOTCONFIG\n"
    end = len(data)
    for back in range(4):
        if data[end - len(magic) - back:end - back] == magic:
            at = end - len(magic) - back
            break
    else:
        raise ValueError("no #BOOTCONFIG trailer")
    size = int.from_bytes(data[at - 8:at - 4], "little")
    csum = int.from_bytes(data[at - 4:at], "little")
    body = data[at - 8 - size:at - 8]
    if sum(body) & 0xFFFFFFFF != csum:
        raise ValueError("bootconfig checksum mismatch")
    out = {}
    for line in body.split(b"\0", 1)[0].decode().splitlines():
        k, v = line.split("=", 1)
        out[k.strip()] = v.strip().strip('"\'')
    return out


def literal_items(section: dict[str, str]) -> dict[str, str]:
    return {k: v for k, v in section.items() if v and "${" not in v}


def check_prepared(inst: Path, out: Path, manifest: dict, profiles_dir: Path, e2fsck: str | None,
                   bootconfig_tool: str | None) -> list[str]:
    problems = []
    boot = json.loads((out / "boot.json").read_text())
    prof = vanprofile.load(profiles_dir / f"{manifest['support']['profile']}.profile")
    cmdline = boot["kernel_cmdline"]
    words = cmdline.split()
    props = vanprofile.section(prof, "props")
    delivery = prof["boot.props"]
    if delivery == "bootconfig":
        if "bootconfig" not in words:
            problems.append("cmdline lacks 'bootconfig'")
        if "androidboot." in cmdline:
            problems.append("androidboot.* on the cmdline with bootconfig delivery")
        initrd = Path(boot["initrd"]["path"]).read_bytes()
        delivered = bootconfig_from_initrd(initrd)
        if delivered != boot["androidboot"]:
            problems.append("bootconfig trailer differs from boot.json")
        if bootconfig_tool:
            # The kernel's tools/bootconfig parses the trailer with lib/bootconfig.c.
            t = run([bootconfig_tool, "-l", boot["initrd"]["path"]], timeout=60)
            listed = {}
            for line in t.stdout.splitlines():
                if " = " in line:
                    k, v = line.split(" = ", 1)
                    listed[k.strip()] = v.strip().strip('"\'')
            if t.returncode != 0 or listed != boot["androidboot"]:
                problems.append(f"kernel bootconfig tool: exit {t.returncode}, "
                                f"{len(listed)} keys: {t.stderr.strip()[:300]}")
    else:
        delivered = {}
        for w in words:
            if w.startswith("androidboot."):
                k, v = w.split("=", 1)
                delivered[k] = v
        for k, v in literal_items(vanprofile.section(prof, "cmdline_props")).items():
            if f"{k}={v}" not in words:
                problems.append(f"cmdline lacks {k}={v}")
    for k, v in literal_items(props).items():
        if delivered.get("androidboot." + k) != v:
            problems.append(f"androidboot.{k}: {delivered.get('androidboot.' + k)!r} != {v!r}")
    if delivered.get("androidboot.serialno") != SERIAL:
        problems.append("serialno")
    if prof.get("boot.selinux") == "permissive" and delivered.get("androidboot.selinux") != "permissive":
        problems.append("selinux permissive missing")
    vbp = inst / "VerifiedBootParams.textproto"
    if vbp.is_file():
        for m in re.finditer(r'param:\s*"([^=]+)=([^"]*)"', vbp.read_text()):
            if delivered.get(m.group(1)) != m.group(2):
                problems.append(f"{m.group(1)} not delivered from VerifiedBootParams")
    elif props.get("vbmeta.digest"):
        problems.append("profile needs vbmeta but the image has no VerifiedBootParams")
    if prof["boot.initrd"] == "none":
        if boot["initrd"] is not None or f"root={prof['boot.root']}" not in words:
            problems.append("no-initrd boot not set up")
    else:
        info = boot["initrd"]
        initrd = Path(info["path"]).read_bytes()
        ramdisk = (inst / "ramdisk.img").read_bytes()
        if initrd[:len(ramdisk)] != ramdisk or info["ramdisk_size"] != len(ramdisk):
            problems.append("initrd does not start with the stock ramdisk")
        if prof.get("boot.modules_overlay"):
            ov = initrd[info["overlay_offset"]:info["overlay_offset"] + info["overlay_size"]]
            if info["overlay_offset"] % 4 or any(initrd[len(ramdisk):info["overlay_offset"]]):
                problems.append("overlay not on a zero-padded 4-byte boundary")
            if shutil.which("cpio"):
                (out / "overlay.cpio").write_bytes(ov)
                with open(out / "overlay.cpio", "rb") as f:
                    t = subprocess.run(["cpio", "-t"], stdin=f, capture_output=True, text=True, timeout=60)
                listed = t.stdout.split()
                if t.returncode != 0 or "lib/modules/modules.load" not in listed:
                    problems.append(f"cpio -t: {t.returncode} {listed} {t.stderr.strip()}")
            idx = ov.find(b"lib/modules/modules.load\0")
            if idx < 0 or int(ov[idx - 110 + 54:idx - 110 + 62], 16) != 0:
                problems.append("overlay modules.load is not empty")
    disks = [(d["slot"], d["role"]) for d in boot["disks"]]
    if disks != ROLES:
        problems.append(f"disk order {disks}")
    if [d["mmio"] for d in boot["disks"]] != DISK_MMIO:
        problems.append(f"disk addresses {[hex(d['mmio']) for d in boot['disks']]}")
    if prof["boot.initrd"] != "none" and delivered.get("androidboot.boot_devices") != "a003600.virtio_mmio":
        problems.append(f"androidboot.boot_devices {delivered.get('androidboot.boot_devices')!r}")
    if boot.get("serial") != SERIAL:
        problems.append(f"boot.json serial {boot.get('serial')!r}")
    if prof.get("boot.dt_fstab") == "vendor":
        dev = boot["device_tree"]["fstab"].get("vendor.dev")
        if dev != "/dev/block/platform/a003e00.virtio_mmio/by-name/vendor":
            problems.append(f"DT fstab vendor.dev {dev!r}")
    if Path(boot["disks"][0]["path"]) != inst / "system.img":
        problems.append("vda is not system.img")
    if e2fsck:
        for name in ("userdata.img", "cache.img"):
            r = run([e2fsck, "-fn", out / name], timeout=600)
            if r.returncode != 0:
                problems.append(f"e2fsck -fn {name}: exit {r.returncode}: {r.stdout[-1500:]}")
    return problems


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--vanimg", required=True)
    ap.add_argument("--profiles", type=Path, required=True)
    ap.add_argument("--samples", type=Path, action="append", required=True)
    ap.add_argument("--e2fsck")
    ap.add_argument("--bootconfig-tool", help="the kernel's tools/bootconfig binary")
    ap.add_argument("--mirror", default=os.environ.get("VAN_IMAGES_MIRROR", ""))
    ap.add_argument("--keep", action="store_true", help="keep installed images and instances")
    args = ap.parse_args()
    scratch = Path(os.environ.get("VAN_TEST_SCRATCH", "/tmp/vanimg-real"))
    if scratch.exists():
        shutil.rmtree(scratch)
    scratch.mkdir(parents=True)
    common = ["--profiles", args.profiles, "--quiet", "--cache", scratch / "cache"]
    if args.mirror:
        common += ["--mirror", args.mirror]
    have_catalog = run([args.vanimg, "catalog"] + common, timeout=900).returncode == 0
    print(f"catalog for SHA-1 verification: {'yes' if have_catalog else 'no (offline)'}")
    archives = index_archives(scratch / "cache") if have_catalog else {}

    rows, failures, seen = [], 0, set()
    for src in candidates(args.samples):
        sp = identity(src)
        if not sp or sp.get("SystemImage.Abi") != "arm64-v8a":
            continue
        api = sp.get("AndroidVersion.ApiLevel", "?")
        tag = sp.get("SystemImage.TagId", "default").split(",")[0]
        key = (api, sp.get("SystemImage.TagId", ""))
        if key in seen:
            continue
        seen.add(key)
        major = int(api.split(".")[0])
        row = {"api": api, "tag": tag, "source": "zip" if src.is_file() else "dir", "problems": []}
        store = scratch / "store"
        cmd = [args.vanimg, "install", src, "--store", store, "--replace"] + common
        listed = archives.get(sha1_of(src)) if src.is_file() and archives else None
        if listed:
            # The index lists this exact archive: it must install verified
            # under that identity; any failure is a test failure.
            cmd += ["--package", listed[0], "--revision", str(listed[1])]
        else:
            cmd += ["--unverified"]
            if src.is_file():
                row["note"] = ("not in the index (older revision or other archive)" if have_catalog
                               else "no catalog (offline)")
        r = run(cmd)
        m = re.search(r"-> (.+)$", r.stdout, re.MULTILINE)
        if r.returncode != 0 or not m:
            row["problems"].append(f"install failed: {r.stderr.strip()[-500:]}")
            rows.append(row)
            failures += 1
            continue
        inst = Path(m.group(1).strip())
        manifest = json.loads((inst / "manifest.json").read_text())
        row["layout"] = "/".join(manifest["layout"][k] for k in ("system", "userdata", "vendor", "metadata"))
        row["tier"] = manifest["support"]["tier"]
        row["verified"] = manifest["source"]["verified"]
        if listed and not row["verified"]:
            row["problems"].append("listed in the index but not marked verified")
        out = scratch / f"vm-{api}"
        p = run([args.vanimg, "prepare", inst, "--out", out, "--userdata-size", "2", "--serial", SERIAL] + common)
        if major < 28 or row["tier"] == 0:
            if p.returncode == 0 or "not supported" not in p.stderr:
                row["problems"].append("prepare should refuse an unsupported image")
            row["prepare"] = "refused"
        elif p.returncode != 0:
            row["problems"].append(f"prepare failed: {p.stderr.strip()[-500:]}")
        else:
            row["prepare"] = "ok"
            row["problems"] += check_prepared(inst, out, manifest, args.profiles, args.e2fsck,
                                              args.bootconfig_tool)
            row["cmdline_bytes"] = len((out / "cmdline.txt").read_text().strip())
        if row["problems"]:
            failures += 1
        rows.append(row)
        if not args.keep:
            shutil.rmtree(inst, ignore_errors=True)
            shutil.rmtree(out, ignore_errors=True)

    print(f"{'API':6} {'tag':8} {'src':4} {'layout':45} {'tier':4} {'sha1':5} {'prepare':8} result")
    for r in rows:
        print(f"{r['api']:6} {r['tag']:8} {r['source']:4} {r.get('layout', '-'):45} {r.get('tier', '-')!s:4} "
              f"{'yes' if r.get('verified') else 'no':5} {r.get('prepare', '-'):8} "
              f"{'ok' if not r['problems'] else 'FAIL'}")
        for prob in r["problems"]:
            print(f"       - {prob}")
        if r.get("note"):
            print(f"       note: {r['note']}")
    apis = {r["api"] for r in rows}
    print(f"{len(rows)} images, {failures} failed; APIs {sorted(apis, key=vanprofile.api_key)}")
    return 1 if failures or not rows else 0


if __name__ == "__main__":
    sys.exit(main())

#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""vanimg end to end on the synthetic fixtures, offline: catalog and fetch
through a file:// mirror (curl), including recovery from bad partial
downloads, list, show, licence gate, install (verified and --unverified), the
store commands, prepare, mkext4, userdata and grow, and snapshots of the prepared
instance (refused while the instance is in use or a grow is pending; a grow
refused while the instance is in use)."""
from __future__ import annotations

import argparse
import fcntl
import hashlib
import json
import os
import shutil
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "pylib"))
import synthimage  # noqa: E402

GOOGLE = "https://dl.google.com/android/repository/"
failures: list[str] = []


def run(args: list[str], expect: int = 0, env: dict | None = None) -> subprocess.CompletedProcess:
    r = subprocess.run(args, capture_output=True, text=True, stdin=subprocess.DEVNULL, timeout=120,
                       env=env)
    if r.returncode != expect:
        failures.append(f"{' '.join(args[1:3])}: exit {r.returncode}, expected {expect}\n"
                        f"stdout: {r.stdout[-2000:]}\nstderr: {r.stderr[-2000:]}")
    return r


def check(cond: bool, what: str) -> None:
    if not cond:
        failures.append(what)


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--vanimg", required=True)
    ap.add_argument("--fixtures", type=Path, required=True)
    ap.add_argument("--profiles", type=Path, required=True)
    args = ap.parse_args()
    scratch = Path(os.environ.get("VAN_TEST_SCRATCH", "/tmp/vanimg-cli-smoke"))
    if scratch.exists():
        shutil.rmtree(scratch)
    scratch.mkdir(parents=True)
    env = {k: v for k, v in os.environ.items() if k not in ("VAN_IMAGES_MIRROR", "VAN_IMAGES_CACHE")}
    v = [args.vanimg]
    common = ["--profiles", str(args.profiles), "--quiet"]

    # A file:// mirror: the fixture repository plus one real (synthetic) zip
    # listed with its true SHA-1 and size.
    mirror = scratch / "mirror"
    shutil.copytree(args.fixtures / "repository", mirror)
    (mirror / "index.txt").unlink()
    zpath = mirror / "sys-img" / "android" / "arm64-v8a-37.0_r07.zip"
    synthimage.write_api37_zip(zpath)
    data = zpath.read_bytes()
    index = mirror / "sys-img" / "android" / "sys-img2-5.xml"
    text = index.read_text(encoding="utf-8")
    pkg = (f'  <remotePackage path="system-images;android-37.0;default;arm64-v8a">\n'
           f'    <type-details xsi:type="sys-img:sysImgDetailsType"><api-level>37.0</api-level>'
           f'<extension-level>22</extension-level><base-extension>true</base-extension>'
           f'<tag><id>default</id><display>Default Android System Image</display></tag>'
           f'<abi>arm64-v8a</abi></type-details>\n'
           f'    <revision><major>7</major></revision><display-name>ARM 64 v8a System Image</display-name>\n'
           f'    <uses-license ref="android-sdk-license"/><channelRef ref="channel-0"/>\n'
           f'    <archives><archive><complete><size>{len(data)}</size>'
           f'<checksum type="sha1">{hashlib.sha1(data).hexdigest()}</checksum>'
           f'<url>arm64-v8a-37.0_r07.zip</url></complete></archive></archives>\n'
           f'  </remotePackage>\n')
    index.write_text(text.replace("</sys-img:sdk-sys-img>", pkg + "</sys-img:sdk-sys-img>"), encoding="utf-8")
    base = mirror.resolve().as_uri() + "/"

    cache = scratch / "cache"
    c = ["--cache", str(cache), "--mirror", base]
    r = run(v + ["catalog"] + c + common, env=env)
    check("3 indexes" in r.stdout, f"catalog summary: {r.stdout!r}")
    check("default: system-images;android-37.0;default;arm64-v8a r7" in r.stdout, "catalog default r7")
    check((cache / "index.txt").read_text().split() == [
        "sys-img/android/sys-img2-5.xml", "sys-img/google_apis/sys-img2-5.xml",
        "sys-img/android-wear/sys-img2-5.xml"], "index.txt")

    r = run(v + ["list"] + c + common, env=env)
    check("system-images;android-37.0;default;arm64-v8a  (default)" in r.stdout, "list marks the default")
    check("ps16k" not in r.stdout and "android-wear" not in r.stdout, "list hides unsupported")
    check("android-27;" not in r.stdout, "list hides API 27")
    r = run(v + ["list", "--json", "--all"] + c + common, env=env)
    items = json.loads(r.stdout or "[]")
    by_path = {i["path"]: i for i in items}
    d = by_path.get("system-images;android-37.0;default;arm64-v8a", {})
    check(d.get("revision") == 7 and d.get("tier") == 1 and d.get("android") == "17", f"json default {d}")
    check(d.get("url", "").startswith(base), "mirror URL substitution")
    k16 = by_path.get("system-images;android-37.0;google_apis_ps16k;arm64-v8a", {})
    check(k16.get("tier") == 0 and k16.get("page_size") == 16384, f"16 KiB entry {k16}")
    check(any(i["preview"] for i in items), "--all includes previews")
    r = run(v + ["list", "--api", "33"] + c + common, env=env)
    check("android-33;default" in r.stdout and "android-37" not in r.stdout, "list --api")

    r = run(v + ["show", "37.0", "--license"] + c + common, env=env)
    check("Synthetic SDK licence text" in r.stdout, "show prints the licence")
    r = run(v + ["show", "system-images;android-37.0;google_apis;arm64-v8a", "--license"] + c + common, env=env)
    check("WARNING" in r.stdout and "4.7" in r.stdout, "arm-dbt warning")

    store = scratch / "store"
    r = run(v + ["fetch", "37.0", "--store", str(store)] + c + common, expect=3, env=env)
    check("--accept-license" in r.stdout and "Synthetic SDK licence" in r.stdout, "fetch needs acceptance")
    check(not store.exists() or not any(store.iterdir()), "nothing downloaded without acceptance")
    r = run(v + ["fetch", "37.0", "--store", str(store), "--accept-license"] + c + common, env=env)
    inst = store / "android-37.0_default_arm64-v8a-r7"
    check((inst / "manifest.json").is_file(), "fetch installed the image")
    lic = json.loads((store / "licenses.json").read_text())
    check("android-sdk-license" in lic, "licence acceptance recorded")
    m = json.loads((inst / "manifest.json").read_text())
    check(m["source"]["verified"] and m["source"]["sha1"] == hashlib.sha1(data).hexdigest(), "verified SHA-1")
    check(m["package"]["path"] == "system-images;android-37.0;default;arm64-v8a", "catalog identity")
    check(m["license"]["text_sha1"] == lic["android-sdk-license"]["text_sha1"], "licence hash")

    # Partial downloads: a corrupt complete file, a good prefix (resumed), a
    # corrupt prefix and an oversized file all end in a verified install, and
    # no .part file is left behind.
    part_name = "sys-img_android_arm64-v8a-37.0_r07.zip.part"
    bad = bytearray(data)
    bad[len(bad) // 2] ^= 0x40
    cases = {"corrupt-full": bytes(bad), "good-prefix": data[:len(data) // 3],
             "corrupt-prefix": bytes(bad[:len(bad) // 2 + 100]), "oversized": data + b"extra"}
    for name, content in cases.items():
        st = scratch / f"store-{name}"
        (st / "downloads").mkdir(parents=True)
        (st / "downloads" / part_name).write_bytes(content)
        r = run(v + ["fetch", "37.0", "--store", str(st), "--accept-license"] + c + common, env=env)
        mf = st / "android-37.0_default_arm64-v8a-r7" / "manifest.json"
        check(mf.is_file() and json.loads(mf.read_text())["source"]["verified"], f"fetch over a {name} .part")
        check(not (st / "downloads" / part_name).exists(), f"{name}: .part left behind")
        if name == "good-prefix":
            check("resuming" in r.stderr and "downloading again" not in r.stderr, f"{name}: resumed: {r.stderr!r}")
        if name.startswith("corrupt"):
            check("downloading again" in r.stderr, f"{name}: re-downloaded: {r.stderr!r}")

    # install from a zip without the catalog: refused unless --unverified.
    zip2 = scratch / "img.zip"
    shutil.copy(zpath, zip2)
    r = run(v + ["install", str(zip2), "--store", str(scratch / "store2")] + common, expect=2, env=env)
    check("--unverified" in r.stderr, f"install without verification: {r.stderr!r}")
    r = run(v + ["install", str(zip2), "--store", str(scratch / "store2"), "--sha1", "0" * 40] + common,
            expect=1, env=env)
    check("does not match" in r.stderr, f"install --sha1 mismatch: {r.stderr!r}")
    r = run(v + ["install", str(scratch / "mirror"), "--store", str(scratch / "store2"), "--sha1", "0" * 40] + common,
            expect=2, env=env)
    check("--unverified" in r.stderr, f"directory import needs --unverified: {r.stderr!r}")
    r = run(v + ["install", str(zip2), "--store", str(scratch / "store2"), "--unverified"] + common, env=env)
    check("layout: system gpt-super, userdata empty_data_disk" in r.stdout, f"install layout: {r.stdout!r}")
    inst2 = scratch / "store2" / "android-37.0_default_arm64-v8a-r6"
    m2 = json.loads((inst2 / "manifest.json").read_text()) if (inst2 / "manifest.json").is_file() else {}
    check(m2.get("source", {}).get("verified") is False, "--unverified install is marked unverified")

    # Store commands.
    (scratch / "store2" / ".partial-android-30_default_arm64-v8a-r1").mkdir()
    r = run(v + ["installed", "--store", str(scratch / "store2"), "--json"] + common, env=env)
    listed = json.loads(r.stdout or "[]")
    check([i["dir"] for i in listed] == [str(inst2)] and listed[0]["tier"] == 1 and not listed[0]["verified"],
          f"installed --json: {listed}")
    r = run(v + ["clean", "--store", str(scratch / "store2")] + common, env=env)
    check("removed 1 unfinished install" in r.stdout, f"clean: {r.stdout!r}")
    run(v + ["remove", str(scratch), "--store", str(scratch / "store2")] + common, expect=1, env=env)
    out = scratch / "vm"
    r = run(v + ["prepare", str(inst2), "--out", str(out), "--userdata-size", "0.0625",
                 "--ram", "3072", "--serial", "SMOKE1", "--prop", "qemu.vsync=30"] + common, env=env)
    boot = json.loads((out / "boot.json").read_text()) if (out / "boot.json").exists() else {}
    check(boot.get("ram_mib") == 3072, "prepare --ram")
    ab = boot.get("androidboot", {})
    check(ab.get("androidboot.serialno") == "SMOKE1" and ab.get("androidboot.qemu.vsync") == "30", "prepare props")
    check(ab.get("androidboot.vbmeta.digest", "").startswith("0011"), "vbmeta from the textproto")
    check((out / "userdata.img").stat().st_size == 64 << 20, "userdata size")
    check("bootconfig" in (out / "cmdline.txt").read_text().split(), "cmdline has bootconfig")
    check((out / "bootconfig.txt").read_text().startswith("androidboot."), "bootconfig.txt")
    run(v + ["prepare", str(inst2), "--out", str(out), "--ram", "100"] + common, expect=1, env=env)
    check(boot.get("format") == 2, f"boot.json format {boot.get('format')}")
    check(boot.get("transport", {}).get("services") == "vsock" and
          boot.get("transport", {}).get("graphics") == "goldfish_pipe", "transport per service class")
    check("androidboot.verifiedbootstate" not in ab and boot.get("boot_animation") is True, "no options by default")
    # The B1 launch options.
    r = run(v + ["prepare", str(inst2), "--out", str(out), "--serial", "SMOKE1", "--no-boot-anim",
                 "--selinux", "permissive", "--hw-timeout-multiplier", "20", "--debug-prop", "persist.smoke=1",
                 "--skin", "1080x2340", "--density", "440"] + common, env=env)
    boot = json.loads((out / "boot.json").read_text()) if (out / "boot.json").exists() else {}
    ab = boot.get("androidboot", {})
    check(ab.get("androidboot.verifiedbootstate") == "orange" and ab.get("androidboot.selinux") == "permissive" and
          ab.get("androidboot.debug.sf.nobootanimation") == "1" and ab.get("androidboot.qemu.skin") == "1080x2340",
          f"B1 options: {ab}")
    check(boot.get("debug_props") == {"persist.smoke": "1", "ro.hw_timeout_multiplier": "20"} and
          boot.get("hw_timeout_multiplier") == 20, f"debug props: {boot.get('debug_props')}")
    check(boot.get("display") == {"width": 1080, "height": 2340, "density": 440, "vsync": 60},
          f"display: {boot.get('display')}")
    check("display: 1080x2340, 440 dpi, 60 Hz; SELinux permissive; boot animation off; hw_timeout_multiplier 20"
          in r.stdout, f"prepare summary: {r.stdout!r}")
    check("pipes: graphics on goldfish_pipe (/dev/goldfish_pipe_dprctd), services on vsock, adb on vsock" in r.stdout,
          f"prepare summary: {r.stdout!r}")
    ini = boot.get("initrd") or {}
    if ini:
        blob = Path(ini["path"]).read_bytes()[ini["overlay_offset"]:ini["overlay_offset"] + ini["overlay_size"]]
        check(b"force_debuggable\0" in blob and b"ro.hw_timeout_multiplier=20\n" in blob, "debug ramdisk overlay")
    run(v + ["prepare", str(inst2), "--out", str(out), "--selinux", "off"] + common, expect=1, env=env)
    run(v + ["prepare", str(inst2), "--out", str(out), "--debug-prop", "novalue"] + common, expect=2, env=env)

    # The userdata disk's growth (--no-backup: the scratch volume may not clone)
    r = run(v + ["userdata", str(out), "--json"] + common, env=env)
    u = json.loads(r.stdout or "{}")
    check(u.get("exists") is True and u.get("size") == 64 << 20 and u.get("grow") is None, f"userdata --json: {u}")
    run(v + ["grow", str(out), "32M", "--no-backup"] + common, expect=1, env=env)
    r = run(v + ["grow", str(out), "100M", "--no-backup"] + common, env=env)
    check((out / "userdata.img").stat().st_size == 100 << 20 and "grows at the next boot" in r.stdout,
          f"grow: {r.stdout!r}")
    u = json.loads(run(v + ["userdata", str(out), "--json"] + common, env=env).stdout or "{}")
    g = u.get("grow") or {}
    check(g.get("from_bytes") == 64 << 20 and g.get("to_bytes") == 100 << 20 and g.get("attempts") == 0
          and g.get("resized") is False and g.get("cancel_size") == 64 << 20 and u.get("no_root") is False,
          f"userdata --json after the grow: {u}")
    r = run(v + ["grow", str(out), "--retry"] + common, env=env)
    run(v + ["grow", str(out), "--retry", "--cancel"] + common, expect=2, env=env)
    r = run(v + ["grow", str(out), "--cancel"] + common, env=env)
    check((out / "userdata.img").stat().st_size == 64 << 20 and not (out / "userdata-grow.json").exists(),
          "grow --cancel")
    run(v + ["grow", str(out), "--retry"] + common, expect=1, env=env)
    # snapshots of the prepared instance (its guest stopped)
    r = run(v + ["snapshot", "create", str(out), "--name", "Smoke 一", "--quiet"] + common, env=env)
    check(r.stdout.startswith("snapshot ") and "(Smoke 一): 4 files" in r.stdout, f"snapshot create: {r.stdout!r}")
    sid = r.stdout.split()[1] if r.stdout.startswith("snapshot ") else "none"
    r = run(v + ["snapshot", "list", str(out), "--json"] + common, env=env)
    snaps = json.loads(r.stdout) if r.returncode == 0 else []
    check(len(snaps) == 1 and snaps[0]["id"] == sid and snaps[0]["name"] == "Smoke 一" and
          snaps[0]["files"] == ["userdata.img", "cache.img", "metadata.img", "instance.json"] and
          snaps[0]["creator"] == "vanimg" and snaps[0]["revision"] == boot["image"]["revision"],
          f"snapshot list: {snaps}")
    manifest = json.loads((out / "snapshots" / sid / "manifest.json").read_text()) \
        if (out / "snapshots" / sid / "manifest.json").exists() else {}
    check(manifest.get("format") == 1 and manifest.get("image", {}).get("store_id") == boot["image"]["store_id"],
          f"snapshot manifest: {manifest}")
    run(v + ["snapshot", "rename", str(out), sid, "Renamed"] + common, env=env)
    r = run(v + ["snapshot", "list", str(out)] + common, env=env)
    check(sid in r.stdout and "Renamed" in r.stdout, f"snapshot list after rename: {r.stdout!r}")
    r = run(v + ["snapshot", "usage", str(out), sid] + common, env=env)
    check(r.stdout.startswith("allocated "), f"snapshot usage: {r.stdout!r}")
    with open(out / "instance.lock", "a+") as lock:
        # the instance in use (the runtime's lock): create and restore refuse
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        r = run(v + ["snapshot", "create", str(out)] + common, expect=4, env=env)
        check("in use" in r.stderr, f"snapshot create in use: {r.stderr!r}")
        run(v + ["snapshot", "restore", str(out), sid] + common, expect=4, env=env)
        run(v + ["prepare", str(inst2), "--out", str(out)] + common, expect=4, env=env)
        # ... and a grow (the disk itself not locked)
        r = run(v + ["grow", str(out), "100M", "--no-backup"] + common, expect=1, env=env)
        check("in use" in r.stderr and (out / "userdata.img").stat().st_size == 64 << 20,
              f"grow while the instance is in use: {r.stderr!r}")
    # a pending grow: create and restore refuse (exit 1) until it is cancelled
    run(v + ["grow", str(out), "100M", "--no-backup"] + common, env=env)
    r = run(v + ["snapshot", "create", str(out)] + common, expect=1, env=env)
    check("storage resize is pending" in r.stderr, f"snapshot create while a grow is pending: {r.stderr!r}")
    r = run(v + ["snapshot", "restore", str(out), sid] + common, expect=1, env=env)
    check("storage resize is pending" in r.stderr and (out / "userdata.img").stat().st_size == 100 << 20,
          f"snapshot restore while a grow is pending: {r.stderr!r}")
    run(v + ["grow", str(out), "--cancel"] + common, env=env)
    r = run(v + ["snapshot", "restore", str(out), sid, "--quiet"] + common, env=env)
    check(r.stdout.strip() == f"restored {sid}", f"snapshot restore: {r.stdout!r}")
    run(v + ["snapshot", "restore", str(out), "20990101-000000-000-0000"] + common, expect=1, env=env)
    run(v + ["snapshot", "create"] + common, expect=2, env=env)
    run(v + ["snapshot", "restore", str(out)] + common, expect=2, env=env)
    run(v + ["snapshot", "delete", str(out), sid] + common, env=env)
    check(not (out / "snapshots" / sid).exists(), "snapshot delete")

    f = scratch / "fs.img"
    r = run(v + ["mkext4", str(f), "48M", "--label", "x"] + common, env=env)
    check(f.stat().st_size == 48 << 20 and "groups" in r.stdout, "mkext4")
    run(v + ["mkext4", str(f), "1M"] + common, expect=1, env=env)
    run(v + ["profiles", "--check"] + common, env=env)
    run(v + ["bogus"], expect=2, env=env)
    run(v + ["install"], expect=2, env=env)
    run(v + ["list", "--cache", str(scratch / "empty")] + common, expect=1, env=env)
    r = run(v + ["remove", str(inst2), "--store", str(scratch / "store2")] + common, env=env)
    check(not inst2.exists(), "remove deleted the image")

    for msg in failures:
        print("FAIL:", msg, file=sys.stderr)
    print(f"cli smoke: {len(failures)} failures")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())

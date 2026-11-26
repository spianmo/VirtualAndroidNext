#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""The live SDK catalog, from Google's repository or a mirror (--mirror):
every index parses, every arm64-v8a image is listed, the default is Android 17
(API 37.0, default tag) and the support tiers follow the profiles (28-32 unsupported with a reason). Exits 77
(skipped) when the repository is not reachable; curl honours https_proxy."""
from __future__ import annotations

import argparse
import json
import os
import subprocess
import sys
from pathlib import Path

SKIP = 77
GOOGLE = "https://dl.google.com/android/repository/"


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--vanimg", required=True)
    ap.add_argument("--profiles", required=True)
    ap.add_argument("--mirror", default="", help="mirror base URL (default: Google's repository)")
    args = ap.parse_args()
    mirror = args.mirror or GOOGLE
    if not mirror.endswith("/"):
        mirror += "/"
    probe = subprocess.run(["curl", "--silent", "--show-error", "--fail", "--head", "--connect-timeout", "15",
                            "--max-time", "30", mirror + "addons_list-7.xml"],
                           capture_output=True, text=True, stdin=subprocess.DEVNULL, timeout=60)
    if probe.returncode != 0:
        print(f"SKIP: {mirror} is not reachable: {probe.stderr.strip()}")
        return SKIP
    scratch = Path(os.environ.get("VAN_TEST_SCRATCH", "/tmp/vanimg-live"))
    scratch.mkdir(parents=True, exist_ok=True)
    common = ["--cache", str(scratch / "cache"), "--profiles", args.profiles, "--quiet"]
    if mirror != GOOGLE:
        common += ["--mirror", mirror]
    r = subprocess.run([args.vanimg, "catalog"] + common, capture_output=True, text=True,
                       stdin=subprocess.DEVNULL, timeout=800)
    print(r.stdout, r.stderr, sep="")
    if r.returncode != 0:
        return 1
    skipped = [line for line in r.stderr.splitlines() if "warning: skipped" in line]
    r = subprocess.run([args.vanimg, "list", "--all", "--json"] + common, capture_output=True, text=True,
                       stdin=subprocess.DEVNULL, timeout=120)
    if r.returncode != 0:
        print(r.stderr)
        return 1
    items = json.loads(r.stdout)
    problems = []
    arm64 = [i for i in items if i["abi"] == "arm64-v8a"]
    by_path = {i["path"]: i for i in arm64}
    default = [i for i in items if i["path"] == "system-images;android-37.0;default;arm64-v8a"]
    if not default or default[0]["revision"] < 6 or default[0]["tier"] != 1:
        problems.append(f"default image missing or wrong: {default}")
    if "default: system-images;android-37.0;default;arm64-v8a" not in subprocess.run(
            [args.vanimg, "catalog"] + common, capture_output=True, text=True, stdin=subprocess.DEVNULL,
            timeout=800).stdout:
        problems.append("catalog does not name API 37.0 default as the default")
    for api in ["28", "29", "30", "31", "32", "33", "34", "35", "36", "37.0"]:
        p = by_path.get(f"system-images;android-{api};default;arm64-v8a")
        # 33-37 tier 1; 28-32 unsupported with their profile's note as the reason
        want = 1 if int(api.split(".")[0]) >= 33 else 0
        if not p:
            problems.append(f"no default arm64 image for API {api}")
        elif p["tier"] != want:
            problems.append(f"API {api}: tier {p['tier']}, expected {want}")
        elif want == 0 and not p.get("reason"):
            problems.append(f"API {api}: unsupported without a reason")
        elif not p["url"].startswith(mirror):
            problems.append(f"API {api}: URL {p['url']} is not on the mirror")
    for i in arm64:
        if i["page_size"] == 16384 and i["tier"] != 0:
            problems.append(f"{i['path']}: 16 KiB image marked supported")
        if len(i["sha1"]) != 40:
            problems.append(f"{i['path']}: bad SHA-1")
    k16 = [i for i in arm64 if i["page_size"] == 16384]
    previews = [i for i in arm64 if i["preview"]]
    if len(arm64) < 100 or not k16 or not previews:
        problems.append(f"implausible listing: {len(arm64)} arm64, {len(k16)} 16 KiB, {len(previews)} previews")
    tiers = {t: sum(1 for i in arm64 if i["tier"] == t) for t in range(4)}
    print(f"{len(items)} packages listed, {len(arm64)} arm64-v8a; tiers {tiers}; "
          f"{len(k16)} 16 KiB; {len(previews)} previews; {len(skipped)} packages skipped")
    for p in problems:
        print("FAIL:", p, file=sys.stderr)
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())

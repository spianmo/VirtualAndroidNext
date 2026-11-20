#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Checks the board against the stock images' vendor SELinux policy.

The vendor policy labels sysfs paths of the stock board (genfscon sysfs
"/devices/platform/<unit address>.<node name>/..."). For every image found
under --root (<root>/<api>-default/.../vendor/etc/selinux/vendor_sepolicy.cil,
at most three directory levels below the image directory) this runs
`van-devices-dtb --api <api> --sysfs` and checks that:
  - every labelled path at a ranchu platform address (the virtio-mmio slots,
    pl031, goldfish battery, pipe, sync, address space) belongs to a board
    device there and runs through its path (same name, same virtioN, same
    vdX); a labelled address without a board device is an error,
  - every board disk and the network device are labelled, when the policy
    labels arm64 virtio_mmio paths at all,
  - every other board virtio device (vsock, console, input, ...) lies after
    a003e00 and is virtio7 or later, so that no labelled path moves, and
  - on API 33 and later, whose vendor policies label the ranchu paths,
    at least one labelled path was checked.
"""
from __future__ import annotations

import argparse
import re
import subprocess
import sys
from pathlib import Path

GENFS = re.compile(r'genfscon\s+sysfs\s+"(/devices/platform/[^"]+)"')
PLATFORM = re.compile(r"^/devices/platform/([0-9a-f]+)\.([A-Za-z0-9_-]+)(/.*)?$")

# Platform device addresses of the ranchu board. Labelled paths at other
# addresses belong to other boards (for example 9020000.goldfish_battery).
RANCHU_ADDRESSES = {f"{0xa000000 + 0x200 * n:x}" for n in range(32)} | {
    "9010000",  # pl031
    "a040000",  # goldfish_battery
    "a060000",  # goldfish_pipe
    "a070000",  # goldfish_sync
    "a080000",  # goldfish_address_space
}
# The first API level whose vendor policy labels ranchu platform paths.
FIRST_LABELLED_API = 33
# The last stock slot (vde) and its virtio index.
LAST_STOCK_SLOT = 0xa003e00
LAST_STOCK_INDEX = 6
VIRTIO_PATH = re.compile(r"^/devices/platform/([0-9a-f]+)\.virtio_mmio/virtio(\d+)(/.*)?$")


def board_paths(tool: str, api: int) -> list[str]:
    r = subprocess.run([tool, "--api", str(api), "--sysfs"], capture_output=True, text=True,
                       timeout=60, stdin=subprocess.DEVNULL)
    if r.returncode != 0:
        raise RuntimeError(f"van-devices-dtb --api {api} --sysfs failed: {r.stderr.strip()}")
    return [line for line in r.stdout.splitlines() if line]


def check(tool: str, api: int, policy: Path) -> tuple[list[str], int]:
    errors: list[str] = []
    labelled = sorted(set(GENFS.findall(policy.read_text(encoding="utf-8", errors="replace"))))
    ours = board_paths(tool, api)
    by_addr: dict[str, str] = {}
    for p in ours:
        m = PLATFORM.match(p)
        if m:
            by_addr[m.group(1)] = p
    checked = 0
    for g in labelled:
        m = PLATFORM.match(g)
        if not m or m.group(1) not in RANCHU_ADDRESSES:
            continue  # not a ranchu platform device (ACPI names, other boards)
        if m.group(1) not in by_addr:
            errors.append(f"api {api}: policy labels {g}, the board has no device at {m.group(1)}")
            continue
        mine = by_addr[m.group(1)]
        name = f"/devices/platform/{m.group(1)}.{m.group(2)}"
        if not mine.startswith(name + "/") and mine != name:
            errors.append(f"api {api}: policy labels {g}, the board has {mine}")
            continue
        if "/virtio" in g and not (g == mine or g.startswith(mine + "/")):
            errors.append(f"api {api}: policy labels {g}, the board has {mine}")
            continue
        checked += 1
    if any(".virtio_mmio/" in g for g in labelled):
        for p in ours:
            if "/block/" in p or p.endswith("/net"):
                if not any(g == p or g.startswith(p + "/") for g in labelled):
                    errors.append(f"api {api}: the board's {p} is not labelled by the policy")
    for p in ours:
        m = VIRTIO_PATH.match(p)
        if not m or m.group(3):
            continue  # not virtio, or a disk / the network device (checked above)
        addr, index = int(m.group(1), 16), int(m.group(2))
        if addr == 0xa003200:
            continue  # virtio-rng, the stock virtio0
        if addr <= LAST_STOCK_SLOT or index <= LAST_STOCK_INDEX:
            errors.append(f"api {api}: the board's {p} is not after the stock slots (virtio7+)")
    if api >= FIRST_LABELLED_API and checked == 0:
        errors.append(f"api {api}: no labelled ranchu platform path was checked")
    return errors, checked


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--tool", required=True)
    ap.add_argument("--root", required=True, type=Path)
    args = ap.parse_args()
    errors: list[str] = []
    images = 0
    for image in sorted(args.root.glob("*-default")):
        m = re.match(r"^(\d+)(?:\.\d+)?-default$", image.name)
        if not m:
            continue
        policies: list[Path] = []
        for depth in ("", "*/", "*/*/", "*/*/*/"):
            policies += sorted(image.glob(depth + "vendor/etc/selinux/vendor_sepolicy.cil"))
        if not policies:
            continue
        api = int(m.group(1))
        errs, checked = check(args.tool, api, policies[0])
        print(f"api {api}: {checked} labelled paths of board devices checked")
        errors += errs
        images += 1
    if images == 0:
        errors.append(f"no vendor_sepolicy.cil under {args.root}")
    for e in errors:
        print(e, file=sys.stderr)
    print(f"{images} images, {len(errors)} problems")
    return 1 if errors else 0


if __name__ == "__main__":
    sys.exit(main())

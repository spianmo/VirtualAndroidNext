#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Decompiles the ranchu board's DTB with dtc and checks it.

For the tool's default device set of several API levels: dtc accepts the
blob without warnings, the node set is the stock one (names that become the
sysfs paths the vendor partition hard-codes) plus the extra virtio slots
after a003e00, and recompiling the decompiled source gives the same tree.
The optional /memory node and DT fstab entries are exercised on one API
level each.
"""
from __future__ import annotations

import argparse
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

STOCK_VIRTIO = [f"virtio_mmio@{0xa000000 + 0x200 * n:x}" for n in range(32)]


def extra_virtio(api: int) -> list[str]:
    """The tool defaults' slots after a003e00: vsock and console from 31,
    touchscreen 1 and keyboard from 29 (BoardOptions::for_api_level)."""
    count = (2 if api >= 31 else 0) + (2 if api >= 29 else 0)
    return [f"virtio_mmio@{0xa000000 + 0x200 * n:x}" for n in range(32, 32 + count)]
COMMON = {
    "goldfish_battery@a040000",
    "goldfish_sync@a070000",
    "pl031@9010000",
    "intc",
    "apb-pclk",
    "chosen",
    "firmware",
}


def run(cmd: list[str]) -> subprocess.CompletedProcess:
    return subprocess.run(cmd, capture_output=True, text=True, timeout=60, stdin=subprocess.DEVNULL)


def top_level_nodes(dts: str) -> list[str]:
    # Top-level nodes are indented by exactly one tab in dtc output.
    return re.findall(r"^\t([A-Za-z0-9_,.+-]+(?:@[0-9a-f]+)?) \{$", dts, re.MULTILINE)


# The API 28 vendor entry, as the image profile's [dt_fstab] section states it.
FSTAB_28 = [
    "vendor.compatible=android,vendor",
    "vendor.dev=/dev/block/platform/a003e00.virtio_mmio/by-name/vendor",
    "vendor.type=ext4",
    "vendor.mnt_flags=ro",
    "vendor.fsmgr_flags=wait",
]
MEMORY_37 = ("0x100000000", "0x100000000")


def check_api(tool: str, dtc: str, api: int, work: Path) -> list[str]:
    errors: list[str] = []
    dtb = work / f"ranchu-{api}.dtb"
    extra: list[str] = []
    if api == 28:
        for entry in FSTAB_28:
            extra += ["--dt-fstab", entry]
    if api == 37:
        extra += ["--memory", *MEMORY_37]
    r = run([tool, "--api", str(api), "--bootargs", "console=hvc0",
             "--initrd", "0x48000000", "0x48100000", *extra, "-o", str(dtb)])
    if r.returncode != 0:
        return [f"api {api}: van-devices-dtb failed: {r.stderr.strip()}"]
    r = run([dtc, "-I", "dtb", "-O", "dts", str(dtb)])
    if r.returncode != 0:
        return [f"api {api}: dtc rejected the blob: {r.stderr.strip()}"]
    if r.stderr.strip():
        errors.append(f"api {api}: dtc warnings:\n{r.stderr.strip()}")
    dts = r.stdout
    nodes = top_level_nodes(dts)
    virtio = [n for n in nodes if n.startswith("virtio_mmio@")]
    if virtio != STOCK_VIRTIO + extra_virtio(api):
        errors.append(f"api {api}: virtio_mmio nodes are not the stock slots then the extras, ascending: "
                      f"{len(virtio)} nodes, first {virtio[:3]}")
    want = set(COMMON)
    if api == 37:
        want.add("memory@100000000")
    if api in (28, 29, 30, 31, 32):
        want.add("goldfish_pipe@a060000")
    if api >= 29:
        want.add("goldfish_address_space@a080000")
    missing = want - set(nodes)
    if missing:
        errors.append(f"api {api}: missing nodes {sorted(missing)}")
    unexpected = set(nodes) - want - set(STOCK_VIRTIO) - set(extra_virtio(api))
    if unexpected:
        errors.append(f"api {api}: unexpected nodes {sorted(unexpected)}")
    for needle in ('compatible = "linux,ranchu";', 'compatible = "van,uml-intc";',
                   "#interrupt-cells = <0x03>;", 'hardware = "ranchu";',
                   'compatible = "android,firmware";', 'bootargs = "console=hvc0";',
                   "linux,initrd-start = <0x48000000>;"):
        if needle not in dts:
            errors.append(f"api {api}: '{needle}' not in the decompiled tree")
    if ("android,fstab" in dts) != (api == 28):
        errors.append(f"api {api}: DT fstab presence is wrong")
    if api == 28:
        for needle in ('dev = "/dev/block/platform/a003e00.virtio_mmio/by-name/vendor";',
                       'compatible = "android,vendor";', 'fsmgr_flags = "wait";'):
            if needle not in dts:
                errors.append(f"api {api}: '{needle}' not in the DT fstab")
    if api == 37 and "reg = <0x01 0x00 0x01 0x00>;" not in dts:
        errors.append(f"api {api}: /memory reg is not 4 GiB at 4 GiB")
    # Round trip through dtc: dts -> dtb -> dts is stable.
    src = work / f"ranchu-{api}.dts"
    src.write_text(dts, encoding="utf-8")
    again = work / f"ranchu-{api}-again.dtb"
    r = run([dtc, "-I", "dts", "-O", "dtb", "-o", str(again), str(src)])
    if r.returncode != 0:
        errors.append(f"api {api}: dtc could not recompile: {r.stderr.strip()}")
    else:
        r2 = run([dtc, "-I", "dtb", "-O", "dts", str(again)])
        if r2.stdout != dts:
            errors.append(f"api {api}: recompiled tree differs")
    return errors


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--tool", required=True)
    ap.add_argument("--dtc", required=True)
    args = ap.parse_args()
    scratch = os.environ.get("VAN_TEST_SCRATCH")
    errors: list[str] = []
    with tempfile.TemporaryDirectory(dir=scratch) as tmp:
        for api in (28, 29, 30, 31, 33, 36, 37):
            errors += check_api(args.tool, args.dtc, api, Path(tmp))
    for e in errors:
        print(e, file=sys.stderr)
    print(f"{len(errors)} problems")
    return 1 if errors else 0


if __name__ == "__main__":
    sys.exit(main())

#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Validates every images profile: an independent reading of the per-API
contract (reports in docs/architecture.md and images/README.md), then the
library's own validator through `vanimg profiles --check`."""
from __future__ import annotations

import argparse
import os
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "pylib"))
import vanprofile  # noqa: E402

EXPECTED_APIS = ["28", "29", "30", "31", "32", "33", "34", "35", "36", "37.0"]
DISKS = {"vda": "system", "vdb": "cache", "vdc": "userdata", "vdd": "metadata", "vde": "vendor"}
# docs/architecture.md, "Virtual hardware": disks a003600..a003e00.
DISK_MMIO = [0xa003600, 0xa003800, 0xa003a00, 0xa003c00, 0xa003e00]


def expect(problems: list[str], pid: str, cond: bool, what: str) -> None:
    if not cond:
        problems.append(f"{pid}: {what}")


def check(profiles: dict[str, dict[str, str]], directory: Path) -> list[str]:
    problems: list[str] = []
    apis = sorted((p["profile.api"] for p in profiles.values()), key=vanprofile.api_key)
    if apis != EXPECTED_APIS:
        problems.append(f"profiles cover {apis}, expected {EXPECTED_APIS}")
    for f in list(directory.glob("*.profile")) + list(directory.glob("*.inc")):
        head = f.read_text(encoding="utf-8").splitlines()[:3]
        if not any("SPDX-License-Identifier: GPL-2.0-or-later" in line for line in head):
            problems.append(f"{f.name}: no SPDX header")
    for pid, p in profiles.items():
        api = p["profile.api"]
        major, minor = vanprofile.api_key(api)
        get = p.get
        expect(problems, pid, pid == f"api{api}", f"id should be api{api}")
        tier = 1 if major >= 33 else 2 if major >= 30 else 3
        expect(problems, pid, get("profile.tier") == str(tier), f"tier {get('profile.tier')} != {tier}")
        expect(problems, pid, get("profile.abi") == "arm64-v8a", "abi")
        expect(problems, pid, get("profile.page_size") == "4096", "page size")
        expect(problems, pid, vanprofile.section(p, "disks") == DISKS, "disk order vda..vde")
        try:
            mmio = [vanprofile.disk_mmio(p, i) for i in range(5)]
        except (KeyError, ValueError):
            mmio = []
        expect(problems, pid, mmio == DISK_MMIO, f"disk virtio-mmio addresses {[hex(m) for m in mmio]}")
        ram = int(get("defaults.ram_mib", "0"))
        want_ram = {34: 2560, 35: 2560, 37: 4096}.get(major)
        if want_ram:
            expect(problems, pid, ram == want_ram, f"RAM {ram} != {want_ram} MiB")
        expect(problems, pid, ram >= 2048, "RAM below the stock emulator's 2048 MiB")
        expect(problems, pid, int(get("defaults.userdata_mib", "0")) >= 2048, "userdata default")
        expect(problems, pid, get("defaults.opengles_version") == "196608", "GLES 3.0 (196608)")
        props = vanprofile.section(p, "props")
        expect(problems, pid, props.get("hardware") == "ranchu", "androidboot.hardware=ranchu")
        expect(problems, pid, props.get("serialno") == "${serial}", "serialno")
        features = get("kernel.features", "").split()
        for f in ("ashmem", "selinux", "ext4", "goldfish_sync", "goldfish_battery"):
            expect(problems, pid, f in features, f"kernel feature {f}")
        if major == 28:
            expect(problems, pid, get("boot.initrd") == "none" and get("boot.root") == "/dev/vda1",
                   "28 boots without initrd from /dev/vda1")
            expect(problems, pid, get("boot.dt_fstab") == "vendor", "28 DT fstab")
            expect(problems, pid, vanprofile.expand_mmio(p, vanprofile.section(p, "dt_fstab").get("vendor.dev", "")) ==
                   "/dev/block/platform/a003e00.virtio_mmio/by-name/vendor", "DT fstab vendor dev")
            expect(problems, pid, get("archive.system") == "gpt-system", "28 system layout")
            expect(problems, pid, not props.get("boot_devices"), "28 has no boot_devices")
        else:
            expect(problems, pid, get("boot.initrd") == "ramdisk", "initrd")
            expect(problems, pid, vanprofile.expand_mmio(p, props.get("boot_devices", "")) == "a003600.virtio_mmio",
                   "boot_devices")
            expect(problems, pid, props.get("vbmeta.digest") == "${vbmeta.digest}", "vbmeta digest")
            expect(problems, pid, get("archive.system") == "gpt-super", "super layout")
        if major <= 29:
            expect(problems, pid, get("boot.selinux") == "permissive", "28/29 permissive")
            expect(problems, pid, get("transport.binder") == "devices", "binder devices")
            expect(problems, pid, "binder_devices" in features, "binder_devices feature")
        else:
            expect(problems, pid, get("boot.selinux") == "enforcing", "enforcing")
            expect(problems, pid, get("transport.binder") == "binderfs", "binderfs")
            expect(problems, pid, get("boot.modules_overlay") == "lib/modules/modules.load",
                   "modules.load overlay")
            expect(problems, pid, "module_sink" in features, "module_sink feature")
            expect(problems, pid, "dm_default_key" in features, "dm_default_key feature")
            expect(problems, pid, get("archive.metadata") == "gpt-metadata", "metadata GPT")
        if major <= 30:
            expect(problems, pid, get("boot.props") == "cmdline", "28-30 props on the command line")
            expect(problems, pid, get("transport.pipe") == "goldfish_pipe", "goldfish pipe")
            expect(problems, pid, get("transport.adb") == "qemud", "adb over qemud")
            cp = vanprofile.section(p, "cmdline_props")
            expect(problems, pid, cp.get("qemu") == "1", "qemu=1")
            expect(problems, pid, cp.get("qemu.gltransport") == "pipe", "qemu.gltransport")
        else:
            expect(problems, pid, get("boot.props") == "bootconfig", "31+ bootconfig")
            expect(problems, pid, get("transport.pipe") == "vsock", "vsock pipe")
            expect(problems, pid, get("transport.vsock_pipe_port") == "5000", "pipe port 5000")
            expect(problems, pid, get("transport.vsock_guest_cid") == "77", "guest CID 77")
            for k, v in {"qemu": "1", "hardware.gltransport": "pipe",
                         "opengles.version": "${opengles_version}", "veritymode": "enforcing"}.items():
                expect(problems, pid, props.get(k) == v, f"androidboot.{k}={v}")
        want_pipe = "goldfish_pipe_dprctd" if major >= 34 else "goldfish_pipe"
        expect(problems, pid, get("transport.pipe_device") == want_pipe, f"pipe device {want_pipe}")
        want_userdata = "empty_data_disk" if major >= 35 else "seed"
        expect(problems, pid, get("archive.userdata") == want_userdata, f"userdata {want_userdata}")
        if major >= 34:
            for f in ("erofs_lz4", "bpf_jit_sysctl"):
                expect(problems, pid, f in features, f"kernel feature {f}")
        if major >= 36:
            expect(problems, pid, "bpf_jited_len" in features, "kernel feature bpf_jited_len")
        if major >= 31:
            expect(problems, pid, "bootconfig" in features and "vsock" in features, "bootconfig/vsock")
    return problems


def check_comment_rule(scratch: Path, vanimg: str) -> list[str]:
    """A value followed by '# ...' is rejected by both readers."""
    problems = []
    scratch.mkdir(parents=True, exist_ok=True)
    bad = scratch / "trailing.profile"
    bad.write_text("# SPDX-License-Identifier: GPL-2.0-or-later\n[profile]\nid = x  # comment\n", encoding="utf-8")
    try:
        vanprofile.load(bad)
        problems.append("vanprofile accepts a trailing comment")
    except ValueError:
        pass
    r = subprocess.run([vanimg, "profiles", "--check", "--profiles", str(scratch)], capture_output=True,
                       text=True, stdin=subprocess.DEVNULL, timeout=60)
    if r.returncode == 0 or "own line" not in r.stderr:
        problems.append(f"vanimg accepts a trailing comment: {r.returncode} {r.stderr.strip()}")
    return problems


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--profiles", type=Path, required=True)
    ap.add_argument("--vanimg", required=True)
    args = ap.parse_args()
    profiles = vanprofile.load_dir(args.profiles)
    problems = check(profiles, args.profiles)
    r = subprocess.run([args.vanimg, "profiles", "--check", "--profiles", str(args.profiles)],
                       capture_output=True, text=True, stdin=subprocess.DEVNULL, timeout=60)
    print(r.stdout, end="")
    if r.returncode != 0 or f"{len(EXPECTED_APIS)} profiles, 0 problems" not in r.stdout:
        problems.append(f"vanimg profiles --check failed ({r.returncode}): {r.stderr.strip()}")
    scratch = Path(os.environ.get("VAN_TEST_SCRATCH", "/tmp/vanimg-profiles"))
    problems += check_comment_rule(scratch / "comment-rule", args.vanimg)
    for p in problems:
        print("error:", p, file=sys.stderr)
    print(f"{len(profiles)} profiles, {len(problems)} problems")
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())

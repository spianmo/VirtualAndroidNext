#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Check the kernel's copies of the guest CPU profile against the engine's.

engine/include/van/cpu_profile.h is the source of truth (docs/architecture.md).
The kernel repeats its values in kernel/config/common.fragment, in the
Kconfig defaults of the arm64 subarchitecture (kernel/patches/) and in the
boot test's /init (kernel/tests/init.sh: AT_HWCAP, the "Features" line, and
MIDR_EL1, ID_AA64ISAR0_EL1 and ID_AA64PFR0_EL1 as MRS reads them on the
engine); the "Features" line the kernel
prints for the profile's AT_HWCAP/AT_HWCAP2 (the name tables of cpuinfo.c in
kernel/patches/) must be the profile's. Exit status 0 when all agree.
"""
from __future__ import annotations

import argparse
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
KEYS = ("HWCAP", "HWCAP2", "MIDR")


def profile(header: Path) -> dict[str, object]:
    text = header.read_text(encoding="utf-8")
    values: dict[str, object] = {}
    for key, name in (("HWCAP", "VAN_PROFILE_HWCAP"), ("HWCAP2", "VAN_PROFILE_HWCAP2"),
                      ("MIDR", "VAN_PROFILE_MIDR_EL1")):
        m = re.search(rf"^#define\s+{name}\s+(0x[0-9A-Fa-f]+)u?l?l?\b", text, re.M | re.I)
        if m:
            values[key] = int(m.group(1), 16)
    for key, name in (("ID_AA64ISAR0", "VAN_PROFILE_ID_AA64ISAR0_EL1"),
                      ("ID_AA64PFR0", "VAN_PROFILE_ID_AA64PFR0_EL1")):
        m = re.search(rf"^#define\s+{name}\s+(0x[0-9A-Fa-f]+)u?l?l?\b", text, re.M | re.I)
        if m:
            values[key] = int(m.group(1), 16)
    m = re.search(r"^#define\s+VAN_PROFILE_CPUINFO_FEATURES\s*\\?\s*((?:\"[^\"]*\"\s*\\?\s*)+)",
                  text, re.M)
    if m:
        values["FEATURES"] = "".join(re.findall(r"\"([^\"]*)\"", m.group(1))).strip()
    return values


def fragment(path: Path) -> dict[str, object]:
    text = path.read_text(encoding="utf-8")
    values: dict[str, object] = {}
    for key, name in (("HWCAP", "CONFIG_UML_ARM64_ELF_HWCAP"),
                      ("HWCAP2", "CONFIG_UML_ARM64_ELF_HWCAP2"),
                      ("MIDR", "CONFIG_UML_ARM64_MIDR")):
        m = re.search(rf"^{name}=(0x[0-9A-Fa-f]+)$", text, re.M)
        if m:
            values[key] = int(m.group(1), 16)
    return values


def new_file(patches: Path, path: str) -> list[str]:
    """The lines of a file one of the patches creates."""
    for patch in sorted(patches.glob("*.patch")):
        lines = patch.read_text(encoding="utf-8").splitlines()
        for i, line in enumerate(lines):
            if line == f"+++ b/{path}" and lines[i - 1] == "--- /dev/null":
                out = []
                for body in lines[i + 1:]:
                    if body.startswith("diff --git "):
                        break
                    if body.startswith("+"):
                        out.append(body[1:])
                return out
    return []


def kconfig_defaults(lines: list[str]) -> dict[str, object]:
    values: dict[str, object] = {}
    names = {"UML_ARM64_ELF_HWCAP": "HWCAP", "UML_ARM64_ELF_HWCAP2": "HWCAP2",
             "UML_ARM64_MIDR": "MIDR"}
    current = None
    for line in lines:
        m = re.match(r"^config\s+(\w+)\s*$", line)
        if m:
            current = names.get(m.group(1))
            continue
        m = re.match(r"^\s+default\s+(0x[0-9A-Fa-f]+)\s*$", line)
        if m and current:
            values[current] = int(m.group(1), 16)
            current = None
    return values


def name_table(lines: list[str], array: str) -> list[str]:
    text = "\n".join(lines)
    m = re.search(rf"{array}\[\d*\]\s*=\s*\{{(.*?)\}};", text, re.S)
    return re.findall(r"\"([^\"]*)\"", m.group(1)) if m else []


def features(hwcap: int, hwcap2: int, names: list[str], names2: list[str]) -> str:
    out = [n for i, n in enumerate(names) if hwcap >> i & 1]
    out += [n for i, n in enumerate(names2) if hwcap2 >> i & 1]
    if hwcap >> len(names) or hwcap2 >> len(names2):
        out.append("<unnamed bits>")
    return " ".join(out)


def init_script(path: Path) -> dict[str, object]:
    text = path.read_text(encoding="utf-8")
    values: dict[str, object] = {}
    m = re.search(r"--expect-hwcap\s+(0x[0-9A-Fa-f]+)", text)
    if m:
        values["HWCAP"] = int(m.group(1), 16)
    m = re.search(r"\^Features\.\*: ([a-z0-9 ]+)\$", text)
    if m:
        values["FEATURES"] = m.group(1)
    for key, opt in (("MIDR", "midr"), ("ID_AA64ISAR0", "isar0"), ("ID_AA64PFR0", "pfr0")):
        m = re.search(rf"--expect-{opt}\s+(0x[0-9A-Fa-f]+)", text)
        if m:
            values[key] = int(m.group(1), 16)
    return values


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--root", type=Path, default=ROOT, help="repository root")
    args = ap.parse_args()
    root = args.root.resolve()
    header = root / "engine/include/van/cpu_profile.h"
    frag = root / "kernel/config/common.fragment"
    patches = root / "kernel/patches"
    init = root / "kernel/tests/init.sh"

    want = profile(header)
    errors = [f"{header.relative_to(root)}: no {k}"
              for k in KEYS + ("FEATURES", "ID_AA64ISAR0", "ID_AA64PFR0") if k not in want]
    if errors:
        print("\n".join(f"check-cpu-profile: {e}" for e in errors), file=sys.stderr)
        return 1
    kconfig = kconfig_defaults(new_file(patches, "arch/arm64/um/Kconfig"))
    cpuinfo = new_file(patches, "arch/arm64/um/cpuinfo.c")
    names, names2 = name_table(cpuinfo, "hwcap_str"), name_table(cpuinfo, "hwcap2_str")
    copies = {
        "kernel/config/common.fragment": fragment(frag),
        "Kconfig defaults in kernel/patches": kconfig,
        "kernel/tests/init.sh": init_script(init),
    }
    if names:
        copies["cpuinfo.c names in kernel/patches"] = {
            "FEATURES": features(int(want["HWCAP"]), int(want["HWCAP2"]), names, names2)}
    else:
        errors.append("kernel/patches: no hwcap_str[] in arch/arm64/um/cpuinfo.c")
    expect = {"kernel/config/common.fragment": KEYS,
              "Kconfig defaults in kernel/patches": KEYS,
              "kernel/tests/init.sh": ("HWCAP", "FEATURES", "MIDR", "ID_AA64ISAR0",
                                       "ID_AA64PFR0"),
              "cpuinfo.c names in kernel/patches": ("FEATURES",)}
    for where, values in copies.items():
        for key in expect[where]:
            got = values.get(key)
            if got is None:
                errors.append(f"{where}: no {key}")
            elif got != want[key]:
                show = (lambda v: f"{v:#x}" if isinstance(v, int) else repr(v))
                errors.append(f"{where}: {key} {show(got)}, the profile has {show(want[key])}")
    for e in errors:
        print(f"check-cpu-profile: {e}", file=sys.stderr)
    if errors:
        return 1
    print(f"check-cpu-profile: AT_HWCAP {want['HWCAP']:#x}, AT_HWCAP2 {want['HWCAP2']:#x}, "
          f"MIDR {want['MIDR']:#x} agree in {len(copies)} places")
    return 0


if __name__ == "__main__":
    sys.exit(main())

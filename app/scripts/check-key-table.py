#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""app-key-table: the app's list of the stock qwerty2.kl keys
(app/VirtualAndroidNext/Guest/GuestKeys.swift, GuestKeys.stock) is the
virtio keyboard's (devices/src/virtio/input.cpp, VirtioKeyboard::stock_keys()),
and every key the app's maps produce is in it.

    check-key-table.py --source <repository root>
"""
from __future__ import annotations

import argparse
import re
import sys


def numbers(block: str) -> list[int]:
    return [int(n) for n in re.findall(r"\b\d+\b", block)]


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--source", required=True)
    args = ap.parse_args()
    with open(f"{args.source}/devices/src/virtio/input.cpp", encoding="utf-8") as f:
        cpp = f.read()
    with open(f"{args.source}/app/VirtualAndroidNext/Guest/GuestKeys.swift", encoding="utf-8") as f:
        swift = f.read()
    m = re.search(r"stock_keys\(\)\s*\{.*?keys\s*=\s*\{(.*?)\};", cpp, re.S)
    if not m:
        print("check-key-table: no stock_keys() list in input.cpp", file=sys.stderr)
        return 1
    devices = numbers(m.group(1))
    m = re.search(r"static let stock: Set<UInt16> = \[(.*?)\]", swift, re.S)
    if not m:
        print("check-key-table: no GuestKeys.stock in GuestKeys.swift", file=sys.stderr)
        return 1
    app = numbers(m.group(1))
    failed = False
    if sorted(devices) != sorted(app):
        print(f"check-key-table: the lists differ: only the devices' {sorted(set(devices) - set(app))}, "
              f"only the app's {sorted(set(app) - set(devices))}", file=sys.stderr)
        failed = True
    # the values of the macOS table: "0x00: 30, ..." -> 30
    m = re.search(r"static let macTable: \[UInt16: UInt16\] = \[(.*?)\n    \]", swift, re.S)
    mac = [int(v) for v in re.findall(r"0x[0-9A-Fa-f]+:\s*(\d+)", m.group(1))] if m else []
    outside = sorted(set(mac) - set(devices))
    if not mac or outside:
        print(f"check-key-table: macOS keys outside the stock layout: {outside or 'no table'}", file=sys.stderr)
        failed = True
    if failed:
        return 1
    print(f"check-key-table: {len(devices)} stock keys, {len(set(mac))} reached from macOS keys")
    return 0


if __name__ == "__main__":
    sys.exit(main())

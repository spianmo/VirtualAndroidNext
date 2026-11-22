#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""app-key-table: the app's list of the stock qwerty2.kl keys
(app/VirtualAndroidNext/Guest/GuestKeys.swift, GuestKeys.stock) is the
virtio keyboard's (devices/src/virtio/input.cpp, VirtioKeyboard::stock_keys()),
every key the app's maps produce is in it, and the host keys named below
resolve to the Android keys qwerty2.kl gives their codes (LABELS): no host
key reaches HOME or ENDCALL but F4, the emulator's End Call key.

    check-key-table.py --source <repository root>
"""
from __future__ import annotations

import argparse
import re
import sys


# The Android key of each code in the stock /vendor/usr/keylayout/qwerty2.kl
# (API 33-37)
LABELS = {
    399: "GRAVE", 2: "1", 3: "2", 4: "3", 5: "4", 6: "5", 7: "6", 8: "7", 9: "8", 10: "9", 11: "0",
    158: "BACK", 230: "SOFT_RIGHT", 60: "SOFT_LEFT", 107: "ENDCALL", 62: "ENDCALL", 229: "MENU", 139: "MENU",
    59: "MENU", 127: "SEARCH", 217: "SEARCH", 228: "POUND", 227: "STAR", 231: "CALL", 61: "CALL",
    232: "DPAD_CENTER", 108: "DPAD_DOWN", 103: "DPAD_UP", 102: "HOME", 105: "DPAD_LEFT", 106: "DPAD_RIGHT",
    115: "VOLUME_UP", 114: "VOLUME_DOWN", 116: "POWER", 212: "CAMERA",
    16: "Q", 17: "W", 18: "E", 19: "R", 20: "T", 21: "Y", 22: "U", 23: "I", 24: "O", 25: "P",
    26: "LEFT_BRACKET", 27: "RIGHT_BRACKET", 43: "BACKSLASH",
    30: "A", 31: "S", 32: "D", 33: "F", 34: "G", 35: "H", 36: "J", 37: "K", 38: "L", 39: "SEMICOLON",
    40: "APOSTROPHE", 14: "DEL",
    44: "Z", 45: "X", 46: "C", 47: "V", 48: "B", 49: "N", 50: "M", 51: "COMMA", 52: "PERIOD", 53: "SLASH",
    28: "ENTER",
    56: "ALT_LEFT", 100: "ALT_RIGHT", 42: "SHIFT_LEFT", 54: "SHIFT_RIGHT", 29: "CTRL_LEFT", 97: "CTRL_RIGHT",
    15: "TAB", 57: "SPACE", 150: "EXPLORER", 155: "ENVELOPE", 58: "CAPS_LOCK",
    12: "MINUS", 13: "EQUALS", 215: "AT", 1: "BACK", 68: "MENU", 580: "APP_SWITCH",
    160: "MEDIA_CLOSE", 161: "MEDIA_EJECT", 163: "MEDIA_NEXT", 164: "MEDIA_PLAY_PAUSE", 165: "MEDIA_PREVIOUS",
    166: "MEDIA_STOP", 167: "MEDIA_RECORD", 168: "MEDIA_REWIND",
    142: "SLEEP", 581: "STEM_PRIMARY", 582: "STEM_1", 583: "STEM_2", 584: "STEM_3", 585: "ASSIST",
    137: "CUT", 133: "COPY", 135: "PASTE", 111: "FORWARD_DEL", 452: "MOVE_HOME", 453: "MOVE_END",
}

# Host keys that are not text -> the Android key they must reach
MAC_EXPECTED = {
    0x24: "ENTER", 0x4C: "ENTER", 0x30: "TAB", 0x31: "SPACE", 0x33: "DEL", 0x75: "FORWARD_DEL", 0x35: "BACK",
    0x7B: "DPAD_LEFT", 0x7C: "DPAD_RIGHT", 0x7D: "DPAD_DOWN", 0x7E: "DPAD_UP",
    0x73: "MOVE_HOME", 0x77: "MOVE_END",  # Home, End
    0x7A: "MENU", 0x78: "SOFT_LEFT", 0x63: "CALL", 0x76: "ENDCALL", 0x6D: "MENU",  # F1 F2 F3 F4 F10
    0x48: "VOLUME_UP", 0x49: "VOLUME_DOWN",
    0x38: "SHIFT_LEFT", 0x3C: "SHIFT_RIGHT", 0x3B: "CTRL_LEFT", 0x3E: "CTRL_RIGHT", 0x3A: "ALT_LEFT",
    0x3D: "ALT_RIGHT", 0x39: "CAPS_LOCK",
}
HID_EXPECTED = {
    0x28: "ENTER", 0x58: "ENTER", 0x2B: "TAB", 0x2C: "SPACE", 0x2A: "DEL", 0x4C: "FORWARD_DEL", 0x29: "BACK",
    0x50: "DPAD_LEFT", 0x4F: "DPAD_RIGHT", 0x51: "DPAD_DOWN", 0x52: "DPAD_UP",
    0x4A: "MOVE_HOME", 0x4D: "MOVE_END",  # Home, End
    0x3A: "MENU", 0x3B: "SOFT_LEFT", 0x3C: "CALL", 0x3D: "ENDCALL", 0x43: "MENU",  # F1 F2 F3 F4 F10
    0x80: "VOLUME_UP", 0x81: "VOLUME_DOWN", 0x76: "MENU", 0x7B: "CUT", 0x7C: "COPY", 0x7D: "PASTE",
    0xE0: "CTRL_LEFT", 0xE1: "SHIFT_LEFT", 0xE2: "ALT_LEFT", 0xE4: "CTRL_RIGHT", 0xE5: "SHIFT_RIGHT",
    0xE6: "ALT_RIGHT", 0x39: "CAPS_LOCK",
}
# Keys of the guest's system, reached only from the host keys allowed here
SYSTEM = {"HOME": set(), "ENDCALL": {0x76, 0x3D}, "POWER": set(), "SLEEP": set()}


def table(block: str) -> dict[int, int]:
    """The entries "0x00: 30, ..." of a Swift dictionary literal"""
    return {int(k, 16): int(v) for k, v in re.findall(r"(0x[0-9A-Fa-f]+):\s*(\d+)", block)}


def check_labels(name: str, mapped: dict[int, int], expected: dict[int, str]) -> list[str]:
    errors = []
    for key, label in sorted(expected.items()):
        got = LABELS.get(mapped.get(key, -1))
        if got != label:
            errors.append(f"{name} key {key:#04x}: {got or 'nothing'} (code {mapped.get(key)}), not {label}")
    for key, code in sorted(mapped.items()):
        label = LABELS.get(code)
        if label in SYSTEM and key not in SYSTEM[label]:
            errors.append(f"{name} key {key:#04x} reaches the guest's {label} (code {code})")
    return errors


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
    if sorted(LABELS) != sorted(devices):
        print(f"check-key-table: LABELS is not the stock layout: {sorted(set(LABELS) ^ set(devices))}",
              file=sys.stderr)
        failed = True
    # the macOS table: "0x00: 30, ..."
    m = re.search(r"static let macTable: \[UInt16: UInt16\] = \[(.*?)\n    \]", swift, re.S)
    mac = table(m.group(1)) if m else {}
    outside = sorted(set(mac.values()) - set(devices))
    if not mac or outside:
        print(f"check-key-table: macOS keys outside the stock layout: {outside or 'no table'}", file=sys.stderr)
        failed = True
    # the HID table's keys that are not letters or digits (its "rest")
    m = re.search(r"let rest: \[Int: UInt16\] = \[(.*?)\n        \]", swift, re.S)
    hid = table(m.group(1)) if m else {}
    outside = sorted(set(hid.values()) - set(devices))
    if not hid or outside:
        print(f"check-key-table: HID keys outside the stock layout: {outside or 'no table'}", file=sys.stderr)
        failed = True
    errors = check_labels("macOS", mac, MAC_EXPECTED) + check_labels("HID", hid, HID_EXPECTED)
    for e in errors:
        print(f"check-key-table: {e}", file=sys.stderr)
    if failed or errors:
        return 1
    print(f"check-key-table: {len(devices)} stock keys, {len(set(mac.values()))} reached from macOS keys, "
          f"{len(MAC_EXPECTED)} macOS and {len(HID_EXPECTED)} HID keys checked against the layout")
    return 0


if __name__ == "__main__":
    sys.exit(main())

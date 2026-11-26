#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""runtime-notification-helper: the notification helper's embedded APK
(runtime/android/helpers/notification_helper_apk.inc, guest_notifications.h).

The .inc is the generator's output of the current sources (their digest),
its size and base64 agree, the APK holds the manifest, classes.dex and the
resource table, each stored (the generator's rule) and the table 4-byte
aligned, its APK Signature Scheme v2 block verifies with one certificate,
AOSP's test key "testkey" (the verifier of test_haptics_overlay.py), the
source manifest requests no permission and has no activity with an
intent filter (so neither a launcher icon nor the "app details" one
Android makes for an app that requests a permission without one), the APK's
manifest names no uses-permission either, its table has both labels
("VirtualAndroid notifications" and the zh-rCN "VirtualAndroid 通知同步"), and the
sources and guest_notifications.h name the same package, listener, activity,
socket, version and protocol.
"""
from __future__ import annotations

import base64
import hashlib
import importlib.util
import io
import re
import struct
import sys
import xml.etree.ElementTree as ET
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
HELPERS = ROOT / "runtime/android/helpers"
INC = HELPERS / "notification_helper_apk.inc"
HEADER = ROOT / "runtime/android/guest_notifications.h"
JAVA = HELPERS / "notifications/java/org/virtualandroidnext/notifications"
ANDROID = "{http://schemas.android.com/apk/res/android}"

failures: list[str] = []


def check(ok: bool, what: str) -> None:
    print(("ok   " if ok else "FAIL ") + what)
    if not ok:
        failures.append(what)


def load(name: str, path: Path):
    spec = importlib.util.spec_from_file_location(name, path)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def main() -> int:
    gen = load("build_helper", HELPERS / "build-helper.py")
    verifier = load("test_haptics_overlay", ROOT / "runtime/tests/test_haptics_overlay.py")
    inc = INC.read_text(encoding="ascii")
    size = int(re.search(r"kNotificationHelperApkSize = (\d+);", inc).group(1))
    apk = base64.b64decode("".join(re.findall(r'^\s+"([A-Za-z0-9+/=]+)"', inc, re.M)))
    recorded = re.search(r"sources SHA-256\n// ([0-9a-f]{64})\.", inc)
    check(bool(recorded) and recorded.group(1) == gen.sources_digest(),
          "the .inc is the generator's output of the current sources (build-helper.py)")
    check(len(apk) == size, f"the APK's {len(apk)} bytes are kNotificationHelperApkSize ({size})")
    digest = hashlib.sha256(apk).hexdigest()
    check(f"APK SHA-256 {digest[:32]}\n// {digest[32:]}" in inc, "the .inc names the APK's SHA-256")

    z = zipfile.ZipFile(io.BytesIO(apk))
    names = sorted(z.namelist())
    check(names == ["AndroidManifest.xml", "classes.dex", "resources.arsc"],
          f"the entries are the manifest, the code and the table: {names}")
    for info in z.infolist():
        check(info.compress_type == zipfile.ZIP_STORED, f"{info.filename} stored")
    arsc = z.getinfo("resources.arsc")
    name_len, extra_len = struct.unpack_from("<HH", apk, arsc.header_offset + 26)
    check((arsc.header_offset + 30 + name_len + extra_len) % 4 == 0, "resources.arsc 4-byte aligned")
    check(z.read("classes.dex")[:4] == b"dex\n", "classes.dex is a dex file")

    ok, certs, why = verifier.verify_v2(apk)
    got = [hashlib.sha256(c).hexdigest() for c in certs]
    check(ok and got == [gen.CERT_SHA256],
          f"v2 signature verifies with one certificate, AOSP's test key testkey ({gen.CERT_SHA256[:16]}...) {why}")
    # the verifier fails a changed byte of the contents
    changed = bytearray(apk)
    changed[arsc.header_offset + 40] ^= 1
    check(not verifier.verify_v2(bytes(changed))[0], "a changed byte of the contents fails the verifier")

    # no permission, no launcher activity (no activity with an intent filter)
    manifest = ET.parse(gen.SOURCES / "AndroidManifest.xml").getroot()
    check(not manifest.findall(".//uses-permission") and not manifest.findall(".//uses-permission-sdk-23"),
          "the manifest requests no permission")
    activities = manifest.findall("./application/activity")
    check(all(not a.findall("intent-filter") for a in activities), "no activity has an intent filter (no launcher)")
    check(all(a.get(ANDROID + "permission") == "android.permission.DUMP" for a in activities),
          "its activity takes only callers holding DUMP (the shell)")
    binary = z.read("AndroidManifest.xml")
    check("uses-permission".encode("utf-16-le") not in binary and b"uses-permission" not in binary,
          "the APK's manifest names no uses-permission")
    table = z.read("resources.arsc")
    for label in ("VirtualAndroid notifications", "VirtualAndroid 通知同步"):
        check(label.encode("utf-8") in table or label.encode("utf-16-le") in table, f"the table has the label {label}")

    # the names the runtime uses
    header = HEADER.read_text(encoding="utf-8")
    listener = (JAVA / "NotificationsListener.java").read_text(encoding="utf-8")
    channel = (JAVA / "Channel.java").read_text(encoding="utf-8")
    text = (gen.SOURCES / "AndroidManifest.xml").read_text(encoding="utf-8")

    def const(name: str) -> str:
        return re.search(name + r'\s*=\s*"([^"]+)"', header).group(1)

    pkg = const("kNotificationHelper")
    check(f'package="{pkg}"' in text, f"the manifest's package is kNotificationHelper ({pkg})")
    check(const("kNotificationListener") == f"{pkg}/.NotificationsListener" and
          const("kNotificationListenerFull") == f"{pkg}/{pkg}.NotificationsListener" and
          'android:name=".NotificationsListener"' in text, "the listener's component")
    check(const("kNotificationOpenActivity") == f"{pkg}/.OpenActivity" and 'android:name=".OpenActivity"' in text,
          "the tap's activity")
    check(f'SOCKET = "{const("kNotificationSocket")}"' in channel, "the socket's name")
    version = re.search(r"kNotificationHelperVersion = (\d+);", header).group(1)
    check(f'android:versionCode="{version}"' in text and f"VERSION = {version};" in listener,
          f"the versionCode is kNotificationHelperVersion ({version})")
    check(f'PROTOCOL = "{const("kNotificationProtocol")}"' in listener, "the protocol's version")
    frame = re.search(r"kMaxFrame = (\d+);", header).group(1)
    check(f"MAX_FRAME = {frame};" in (JAVA / "Wire.java").read_text(encoding="utf-8"), "the frame's limit")

    print(f"{len(failures)} failures")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())

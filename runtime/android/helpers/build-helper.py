#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""The notification helper's APK (runtime/README.md, Guest settings).

    build-helper.py [--sdk DIR] [--keys DIR] [--out FILE]

Builds notifications/ (its manifest, its two labels and its Java sources)
with a JDK's javac (--release 11, against the SDK's platforms/android-36 or
later) and the Android SDK's build-tools (d8, aapt2, zipalign, apksigner; the
newest that has all four): javac's classes to classes.dex (d8 --release,
--min-api 28), the resources and the manifest linked by aapt2, every entry
stored (no compression, so no zlib's output in the APK), aligned, signed with
APK Signature Scheme v2 alone with AOSP's public test key "testkey"
(platform/build, target/product/security: one key every build machine has;
any key would do for an app that is not an overlay), checked with apksigner,
and written as notification_helper_apk.inc (its size and base64), which
android/guest_notifications.cpp includes. The key's two files come from AOSP
(or --keys DIR with testkey.pk8 and testkey.x509.pem), each checked against
its pinned SHA-256 (curl, the environment's proxy). The same sources, JDK and
build-tools give the same APK. Generated output: change this script or the
sources, never the .inc. Every tool runs under a timeout; nothing reads
stdin.
"""
from __future__ import annotations

import argparse
import base64
import hashlib
import os
import re
import shutil
import subprocess
import sys
import tempfile
import zipfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
SOURCES = HERE / "notifications"
OUT = HERE / "notification_helper_apk.inc"
MIN_SDK = 28
TARGET_SDK = 36
JAVA_RELEASE = 11
KEY_URL = "https://android.googlesource.com/platform/build/+/refs/heads/main/target/product/security/{}?format=TEXT"
# AOSP's test key "testkey": the files' SHA-256, and its certificate's
KEY_FILES = {
    "testkey.pk8": "495675d32e89a149d5abe191f4e9c0e218b9068714e9b53a7c91e164a0741a23",
    "testkey.x509.pem": "a4384ba815b9499a5ce349b4e33c1755278873fe2eac150a068823f526e6dbde",
}
CERT_SHA256 = "a40da80a59d170caa950cf15c18c454d47a39b26989d8b640ecd745ba71bf5dc"
# every entry's time (the zip format's earliest is 1980-01-01)
ENTRY_TIME = (1981, 1, 1, 1, 1, 2)
TIMEOUT = 300
LINE = 76
TOKEN = re.compile(r"(?<![A-Za-z0-9_])[xw]18(?![A-Za-z0-9_])")


class Failure(Exception):
    pass


def run(cmd: list[str], cwd: Path | None = None) -> str:
    try:
        r = subprocess.run(cmd, cwd=cwd, stdin=subprocess.DEVNULL, capture_output=True, text=True,
                           timeout=TIMEOUT)
    except subprocess.TimeoutExpired as e:
        raise Failure(f"{Path(cmd[0]).name} did not finish within {TIMEOUT} s") from e
    if r.returncode != 0:
        raise Failure(f"{Path(cmd[0]).name} failed ({r.returncode}): {(r.stderr or r.stdout).strip()}")
    return r.stdout + r.stderr


def version_key(name: str) -> tuple[int, ...]:
    return tuple(int(x) for x in re.findall(r"\d+", name))


def find_sdk(given: str | None) -> Path:
    for c in (given, os.environ.get("ANDROID_HOME"), os.environ.get("ANDROID_SDK_ROOT"),
              str(Path.home() / "Library/Android/sdk"), str(Path.home() / "Android/Sdk")):
        if c and (Path(c) / "build-tools").is_dir():
            return Path(c)
    raise Failure("no Android SDK (--sdk, ANDROID_HOME or ANDROID_SDK_ROOT)")


def find_tools(sdk: Path) -> Path:
    for d in sorted((sdk / "build-tools").iterdir(), key=lambda p: version_key(p.name), reverse=True):
        if all((d / t).is_file() for t in ("aapt2", "zipalign", "apksigner", "d8")):
            return d
    raise Failure(f"no build-tools with aapt2, zipalign, apksigner and d8 in {sdk}")


def find_platform(sdk: Path) -> Path:
    best = None
    for d in (sdk / "platforms").glob("android-*"):
        m = re.fullmatch(r"android-(\d+)", d.name)
        if m and int(m.group(1)) >= TARGET_SDK and (d / "android.jar").is_file():
            if best is None or int(m.group(1)) > best[0]:
                best = (int(m.group(1)), d / "android.jar")
    if not best:
        raise Failure(f"no platforms/android-{TARGET_SDK} or later in {sdk}")
    return best[1]


def find_javac() -> Path:
    home = os.environ.get("JAVA_HOME")
    for c in ([Path(home) / "bin/javac"] if home else []) + [Path(p) for p in [shutil.which("javac")] if p]:
        if c.is_file():
            return c
    raise Failure("no javac (JAVA_HOME or PATH): a JDK 11 or later")


def get_keys(keys: str | None, into: Path) -> None:
    for name, want in KEY_FILES.items():
        if keys:
            data = (Path(keys) / name).read_bytes()
        else:
            # curl: it takes the environment's proxy as the developer's tools do
            data = base64.b64decode(run(["curl", "-sS", "--fail", "--max-time", "60", KEY_URL.format(name)]))
        got = hashlib.sha256(data).hexdigest()
        if got != want:
            raise Failure(f"{name}: SHA-256 {got}, not AOSP's {want}")
        (into / name).write_bytes(data)


def sources_digest(root: Path = SOURCES) -> str:
    """SHA-256 over the sources' relative paths and contents, in path order
    (test_notification_helper.py checks the .inc against it)."""
    h = hashlib.sha256()
    for f in sorted(p for p in root.rglob("*") if p.is_file()):
        rel = f.relative_to(root).as_posix().encode()
        data = f.read_bytes()
        h.update(len(rel).to_bytes(4, "little") + rel + len(data).to_bytes(4, "little") + data)
    return h.hexdigest()


def stored_apk(linked: Path, dex: Path, out: Path) -> None:
    """aapt2's APK with classes.dex, every entry stored at one fixed time,
    in name order"""
    entries = {}
    with zipfile.ZipFile(linked) as z:
        for info in z.infolist():
            entries[info.filename] = z.read(info)
    entries["classes.dex"] = dex.read_bytes()
    with zipfile.ZipFile(out, "w") as z:
        for name in sorted(entries):
            info = zipfile.ZipInfo(name, date_time=ENTRY_TIME)
            info.compress_type = zipfile.ZIP_STORED
            info.create_system = 0
            info.external_attr = 0
            z.writestr(info, entries[name])


def write_inc(apk: bytes, out: Path) -> None:
    text = base64.b64encode(apk).decode("ascii")
    lines = [text[i:i + LINE] for i in range(0, len(text), LINE)]
    body = "\n".join(f'    "{x}"' for x in lines)
    digest = hashlib.sha256(apk).hexdigest()
    inc = f"""// SPDX-License-Identifier: GPL-2.0-or-later
//
// Generated by runtime/android/helpers/build-helper.py from
// notifications/: do not edit. The notification helper's APK
// (guest_notifications.h), signed (APK Signature Scheme v2) with AOSP's
// public test key "testkey", certificate SHA-256 {CERT_SHA256[:32]}
// {CERT_SHA256[32:]}; APK SHA-256 {digest[:32]}
// {digest[32:]}; sources SHA-256
// {sources_digest()}.
inline constexpr size_t kNotificationHelperApkSize = {len(apk)};
inline constexpr char kNotificationHelperApkBase64[] =
{body};
"""
    # the x18 lint scans string literals
    if TOKEN.search(inc):
        raise Failure("the base64 names x18 or w18 (tools/lint/check_x18.py): change the sources")
    out.write_text(inc, encoding="ascii")


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--sdk")
    ap.add_argument("--keys")
    ap.add_argument("--out", type=Path, default=OUT)
    a = ap.parse_args()
    try:
        sdk = find_sdk(a.sdk)
        tools = find_tools(sdk)
        jar = find_platform(sdk)
        javac = find_javac()
        java_version = run([str(javac), "-version"]).strip()
        with tempfile.TemporaryDirectory(prefix="van-helper-") as t:
            w = Path(t)
            get_keys(a.keys, w)
            classes = w / "classes"
            classes.mkdir()
            java = sorted(str(p) for p in (SOURCES / "java").rglob("*.java"))
            run([str(javac), "--release", str(JAVA_RELEASE), "-encoding", "UTF-8", "-Xlint:all,-options", "-Werror",
                 "-classpath", str(jar), "-d", str(classes)] + java)
            dexdir = w / "dex"
            dexdir.mkdir()
            run([str(tools / "d8"), "--release", "--min-api", str(MIN_SDK), "--lib", str(jar), "--output",
                 str(dexdir)] + sorted(str(p) for p in classes.rglob("*.class")))
            run([str(tools / "aapt2"), "compile", "--dir", str(SOURCES / "res"), "-o", str(w / "res.zip")])
            run([str(tools / "aapt2"), "link", "-o", str(w / "linked.apk"), "--manifest",
                 str(SOURCES / "AndroidManifest.xml"), "-I", str(jar), "--min-sdk-version", str(MIN_SDK),
                 "--target-sdk-version", str(TARGET_SDK), str(w / "res.zip")])
            stored_apk(w / "linked.apk", dexdir / "classes.dex", w / "unsigned.apk")
            run([str(tools / "zipalign"), "-f", "4", str(w / "unsigned.apk"), str(w / "aligned.apk")])
            run([str(tools / "apksigner"), "sign", "--v1-signing-enabled", "false", "--v2-signing-enabled", "true",
                 "--v3-signing-enabled", "false", "--v4-signing-enabled", "false", "--key", str(w / "testkey.pk8"),
                 "--cert", str(w / "testkey.x509.pem"), "--out", str(w / "helper.apk"), str(w / "aligned.apk")])
            verified = run([str(tools / "apksigner"), "verify", "--min-sdk-version", str(MIN_SDK), "--verbose",
                            "--print-certs", str(w / "helper.apk")])
            if f"SHA-256 digest: {CERT_SHA256}" not in verified or \
                    "Verified using v2 scheme (APK Signature Scheme v2): true" not in verified:
                raise Failure(f"apksigner verify:\n{verified}")
            apk = (w / "helper.apk").read_bytes()
        write_inc(apk, a.out)
    except (Failure, OSError, ValueError, zipfile.BadZipFile) as e:
        print(f"build-helper: {e}", file=sys.stderr)
        return 1
    print(f"build-helper: {a.out.name}: {len(apk)} bytes (build-tools {tools.name}, {jar.parent.name}, "
          f"{java_version})")
    return 0


if __name__ == "__main__":
    sys.exit(main())

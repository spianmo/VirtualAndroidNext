#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""The bridges boot test's conversation poster APK (Poster.java; runtime/README.md,
Host bridges: notifications).

    build-poster.py [--sdk DIR] [--keys DIR] [--out FILE]

Builds src/ and AndroidManifest.xml with the notification helper's pinned
toolchain (runtime/android/helpers/build-helper.py: a JDK 21's javac,
--release 11 against the SDK's platforms/android-36, and build-tools 36.0.0's
d8, aapt2, zipalign and apksigner; without them it fails), every entry
stored at a fixed time, signed (APK Signature Scheme v2) with AOSP's public
test key "testkey" (build-helper.py's pinned files), checked with apksigner,
and writes poster.apk.b64 (the APK in base64, 76 characters a line), which
android-bridges-test.sh installs on its fresh instance, and poster.apk.sha256
(the sources' SHA-256 and the APK's, which test_poster.py checks): the same
sources give the same APK. Generated output: change this script or the
sources, never the .b64. Every tool runs under a timeout; nothing reads stdin.
"""
from __future__ import annotations

import argparse
import base64
import hashlib
import importlib.util
import sys
import tempfile
import zipfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
SOURCES = HERE / "src"
MANIFEST = HERE / "AndroidManifest.xml"
OUT = HERE / "poster.apk.b64"
HELPER = HERE.parents[2] / "android/helpers/build-helper.py"
MIN_SDK = 33
LINE = 76


def helper():
    """build-helper.py as a module: its toolchain, keys and stored APK"""
    spec = importlib.util.spec_from_file_location("van_build_helper", HELPER)
    if spec is None or spec.loader is None:
        raise OSError(f"cannot load {HELPER}")
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def sources_digest() -> str:
    """SHA-256 over the sources' relative paths and contents (AndroidManifest.xml
    and src/), in path order"""
    h = hashlib.sha256()
    files = [MANIFEST] + sorted(p for p in SOURCES.rglob("*") if p.is_file())
    for f in files:
        rel = f.relative_to(HERE).as_posix().encode()
        data = f.read_bytes()
        h.update(len(rel).to_bytes(4, "little") + rel + len(data).to_bytes(4, "little") + data)
    return h.hexdigest()


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--sdk")
    ap.add_argument("--keys")
    ap.add_argument("--out", type=Path, default=OUT)
    a = ap.parse_args()
    bh = helper()
    try:
        sdk = bh.find_sdk(a.sdk)
        tools = bh.find_tools(sdk)
        jar = bh.find_platform(sdk)
        javac, java_version = bh.find_javac()
        java = sorted(str(p) for p in SOURCES.rglob("*.java"))
        if not java:
            raise bh.Failure(f"no sources in {SOURCES}")
        with tempfile.TemporaryDirectory(prefix="van-poster-") as t:
            w = Path(t)
            bh.get_keys(a.keys, w)
            (w / "classes").mkdir()
            (w / "dex").mkdir()
            bh.run([str(javac), "--release", str(bh.JAVA_RELEASE), "-encoding", "UTF-8", "-Xlint:all,-options",
                    "-Werror", "-classpath", str(jar), "-d", str(w / "classes")] + java)
            classes = sorted(str(p) for p in (w / "classes").rglob("*.class"))
            bh.run([str(tools / "d8"), "--release", "--min-api", str(MIN_SDK), "--lib", str(jar), "--output",
                    str(w / "dex")] + classes)
            bh.run([str(tools / "aapt2"), "link", "-o", str(w / "linked.apk"), "--manifest", str(MANIFEST), "-I",
                    str(jar), "--min-sdk-version", str(MIN_SDK), "--target-sdk-version", str(bh.TARGET_SDK)])
            bh.stored_apk(w / "linked.apk", w / "dex" / "classes.dex", w / "unsigned.apk")
            bh.run([str(tools / "zipalign"), "-f", "4", str(w / "unsigned.apk"), str(w / "aligned.apk")])
            bh.run([str(tools / "apksigner"), "sign", "--v1-signing-enabled", "false", "--v2-signing-enabled",
                    "true", "--v3-signing-enabled", "false", "--v4-signing-enabled", "false", "--key",
                    str(w / "testkey.pk8"), "--cert", str(w / "testkey.x509.pem"), "--out", str(w / "poster.apk"),
                    str(w / "aligned.apk")])
            verified = bh.run([str(tools / "apksigner"), "verify", "--min-sdk-version", str(MIN_SDK), "--verbose",
                               "--print-certs", str(w / "poster.apk")])
            if f"SHA-256 digest: {bh.CERT_SHA256}" not in verified or \
                    "Verified using v2 scheme (APK Signature Scheme v2): true" not in verified:
                raise bh.Failure(f"apksigner verify:\n{verified}")
            apk = (w / "poster.apk").read_bytes()
        text = base64.b64encode(apk).decode("ascii")
        a.out.write_text("\n".join(text[i:i + LINE] for i in range(0, len(text), LINE)) + "\n", encoding="ascii")
        a.out.with_suffix(".sha256").write_text(f"sources {sources_digest()}\napk {hashlib.sha256(apk).hexdigest()}\n",
                                                encoding="ascii")
    except (bh.Failure, OSError, ValueError, zipfile.BadZipFile) as e:
        print(f"build-poster: {e}", file=sys.stderr)
        return 1
    print(f"build-poster: {a.out.name}: {len(apk)} bytes, SHA-256 {hashlib.sha256(apk).hexdigest()} "
          f"(javac {java_version}, build-tools {tools.name}, {jar.parent.name})")
    return 0


if __name__ == "__main__":
    sys.exit(main())

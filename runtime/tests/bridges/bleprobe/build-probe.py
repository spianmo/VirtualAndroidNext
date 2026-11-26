#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""The bridges boot test's Bluetooth LE probe APK (Probe.java; runtime/README.md,
Host bridges: bluetooth-le).

    build-probe.py [--sdk DIR] [--keys DIR] [--out FILE]

Compiles src/ with the JDK's javac against the Android SDK's
platforms/android-36 (or later) android.jar, dexes it with build-tools' d8,
links AndroidManifest.xml with aapt2, aligns and signs it (APK Signature Scheme
v2) with AOSP's public test key "testkey" (platform/build,
target/product/security; or --keys DIR with testkey.pk8 and testkey.x509.pem,
each checked against its pinned SHA-256), checks it with apksigner and writes
bleprobe.apk.b64 (the APK in base64, 76 characters a line), which
android-bridges-test.sh installs on its fresh instance, and bleprobe.apk.sha256
(the sources' SHA-256 and the APK's, which test_bleprobe.py checks). Generated output: change
this script or the sources, never the .b64. Every tool runs under a timeout;
nothing reads stdin.
"""
from __future__ import annotations

import argparse
import base64
import hashlib
import os
import re
import subprocess
import sys
import tempfile
import zipfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
SOURCES = HERE / "src"
MANIFEST = HERE / "AndroidManifest.xml"
OUT = HERE / "bleprobe.apk.b64"
DIGESTS = HERE / "bleprobe.apk.sha256"
MIN_SDK = 31
TARGET_SDK = 36
KEY_URL = "https://android.googlesource.com/platform/build/+/refs/heads/main/target/product/security/{}?format=TEXT"
KEY_FILES = {
    "testkey.pk8": "495675d32e89a149d5abe191f4e9c0e218b9068714e9b53a7c91e164a0741a23",
    "testkey.x509.pem": "a4384ba815b9499a5ce349b4e33c1755278873fe2eac150a068823f526e6dbde",
}
CERT_SHA256 = "a40da80a59d170caa950cf15c18c454d47a39b26989d8b640ecd745ba71bf5dc"
TIMEOUT = 300
LINE = 76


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
    return r.stdout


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
        if all((d / t).is_file() for t in ("aapt2", "d8", "zipalign", "apksigner")):
            return d
    raise Failure(f"no build-tools with aapt2, d8, zipalign and apksigner in {sdk}")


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


def get_keys(keys: str | None, into: Path) -> None:
    for name, want in KEY_FILES.items():
        if keys:
            data = (Path(keys) / name).read_bytes()
        else:
            data = base64.b64decode(run(["curl", "-sS", "--fail", "--max-time", "60", KEY_URL.format(name)]))
        got = hashlib.sha256(data).hexdigest()
        if got != want:
            raise Failure(f"{name}: SHA-256 {got}, not AOSP's {want}")
        (into / name).write_bytes(data)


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
    try:
        sdk = find_sdk(a.sdk)
        tools = find_tools(sdk)
        jar = find_platform(sdk)
        java = sorted(str(p) for p in SOURCES.rglob("*.java"))
        if not java:
            raise Failure(f"no sources in {SOURCES}")
        with tempfile.TemporaryDirectory(prefix="van-bleprobe-") as t:
            w = Path(t)
            get_keys(a.keys, w)
            (w / "classes").mkdir()
            (w / "dex").mkdir()
            run(["javac", "-source", "8", "-target", "8", "-Xlint:-options", "-encoding", "UTF-8",
                 "-bootclasspath", str(jar), "-d", str(w / "classes")] + java)
            classes = sorted(str(p) for p in (w / "classes").rglob("*.class"))
            run([str(tools / "d8"), "--release", "--min-api", str(MIN_SDK), "--lib", str(jar), "--output",
                 str(w / "dex")] + classes)
            run([str(tools / "aapt2"), "link", "-o", str(w / "unsigned.apk"), "--manifest", str(MANIFEST), "-I",
                 str(jar), "--min-sdk-version", str(MIN_SDK), "--target-sdk-version", str(TARGET_SDK)])
            with zipfile.ZipFile(w / "unsigned.apk", "a", zipfile.ZIP_DEFLATED) as z:
                info = zipfile.ZipInfo("classes.dex", date_time=(1981, 1, 1, 1, 1, 2))
                info.compress_type = zipfile.ZIP_DEFLATED
                z.writestr(info, (w / "dex" / "classes.dex").read_bytes())
            run([str(tools / "zipalign"), "-f", "-p", "4", str(w / "unsigned.apk"), str(w / "aligned.apk")])
            run([str(tools / "apksigner"), "sign", "--v1-signing-enabled", "false", "--v2-signing-enabled", "true",
                 "--v3-signing-enabled", "false", "--v4-signing-enabled", "false", "--key", str(w / "testkey.pk8"),
                 "--cert", str(w / "testkey.x509.pem"), "--out", str(w / "probe.apk"), str(w / "aligned.apk")])
            verified = run([str(tools / "apksigner"), "verify", "--min-sdk-version", str(MIN_SDK), "--verbose",
                            "--print-certs", str(w / "probe.apk")])
            if f"SHA-256 digest: {CERT_SHA256}" not in verified or \
                    "Verified using v2 scheme (APK Signature Scheme v2): true" not in verified:
                raise Failure(f"apksigner verify:\n{verified}")
            apk = (w / "probe.apk").read_bytes()
        text = base64.b64encode(apk).decode("ascii")
        a.out.write_text("\n".join(text[i:i + LINE] for i in range(0, len(text), LINE)) + "\n", encoding="ascii")
        a.out.with_suffix(".sha256").write_text(f"sources {sources_digest()}\napk {hashlib.sha256(apk).hexdigest()}\n",
                                                encoding="ascii")
    except (Failure, OSError, ValueError) as e:
        print(f"build-probe: {e}", file=sys.stderr)
        return 1
    print(f"build-probe: {a.out.name}: {len(apk)} bytes, SHA-256 {hashlib.sha256(apk).hexdigest()} "
          f"(build-tools {tools.name}, {jar.parent.name})")
    return 0


if __name__ == "__main__":
    sys.exit(main())

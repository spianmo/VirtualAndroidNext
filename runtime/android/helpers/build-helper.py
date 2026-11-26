#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""The notification helper's APK (runtime/README.md, Guest settings).

    build-helper.py [--sdk DIR] [--keys DIR] [--out FILE] [--any-toolchain]

Builds notifications/ (its manifest, its two labels and its Java sources)
with the pinned toolchain: a JDK 21's javac (--release 11, against the SDK's
platforms/android-36) and the Android SDK's build-tools 36.0.0 (d8, aapt2,
zipalign, apksigner): javac's classes checked against the platform's
data/api-versions.xml (api_problems(): every reference to an API of a level
above the minimum, 28, sits in a method that compares Build.VERSION.SDK_INT
with that level or a higher one; a lambda's also counts the methods that
make it; a removed API or one the file lacks is refused), then to
classes.dex (d8 --release, --min-api 28), the resources and the manifest
linked by aapt2, every entry
stored (no compression, so no zlib's output in the APK), aligned, signed with
APK Signature Scheme v2 alone with AOSP's public test key "testkey"
(platform/build, target/product/security: one key every build machine has;
any key would do for an app that is not an overlay), checked with apksigner,
and written as notification_helper_apk.inc (its size and base64), which
android/guest_notifications.cpp includes. The key's two files come from AOSP
(or --keys DIR with testkey.pk8 and testkey.x509.pem), each checked against
its pinned SHA-256 (curl, the environment's proxy). The same sources and
toolchain give the same APK (another JDK's javac, e.g. 17, or other
build-tools give other bytes: the toolchain is a build input, named in the
.inc; --any-toolchain takes the newest found instead, with a warning). The
.inc records the digest of the sources and of this script
(test_notification_helper.py checks it). Generated output: change this
script or the sources, never the .inc. Every tool runs under a timeout;
nothing reads stdin.
"""
from __future__ import annotations

import argparse
import base64
import hashlib
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import xml.etree.ElementTree as ET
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
# The toolchain the .inc is made with: javac of this JDK (its feature
# release), these build-tools, this platform
JAVAC_MAJOR = 21
BUILD_TOOLS = "36.0.0"
PLATFORM = f"android-{TARGET_SDK}"
TOOLS = ("aapt2", "zipalign", "apksigner", "d8")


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


def warn(what: str) -> None:
    print(f"build-helper: warning: {what}", file=sys.stderr)


def find_tools(sdk: Path, any_toolchain: bool = False) -> Path:
    pinned = sdk / "build-tools" / BUILD_TOOLS
    if all((pinned / t).is_file() for t in TOOLS):
        return pinned
    if any_toolchain:
        for d in sorted((sdk / "build-tools").iterdir(), key=lambda p: version_key(p.name), reverse=True):
            if all((d / t).is_file() for t in TOOLS):
                warn(f"build-tools {d.name}, not {BUILD_TOOLS}: the APK differs from the pinned toolchain's")
                return d
    raise Failure(f"no build-tools {BUILD_TOOLS} with {', '.join(TOOLS)} in {sdk} (the pinned toolchain; "
                  "--any-toolchain takes the newest, whose APK differs)")


def find_platform(sdk: Path, any_toolchain: bool = False) -> Path:
    pinned = sdk / "platforms" / PLATFORM / "android.jar"
    if pinned.is_file():
        return pinned
    if any_toolchain:
        best = None
        for d in (sdk / "platforms").glob("android-*"):
            m = re.fullmatch(r"android-(\d+)", d.name)
            if m and int(m.group(1)) >= TARGET_SDK and (d / "android.jar").is_file():
                if best is None or int(m.group(1)) > best[0]:
                    best = (int(m.group(1)), d / "android.jar")
        if best:
            warn(f"{best[1].parent.name}, not {PLATFORM}: the APK may differ from the pinned toolchain's")
            return best[1]
    raise Failure(f"no platforms/{PLATFORM} in {sdk} (the pinned toolchain)")


def javac_version(javac: Path) -> tuple[int, str]:
    """javac's feature release and its whole version ("javac 21.0.11": 21, "21.0.11")"""
    out = run([str(javac), "-version"]).strip()
    m = re.search(r"javac (\d+)(\S*)", out)
    if not m:
        raise Failure(f"{javac} -version gave '{out[:80]}'")
    return int(m.group(1)), m.group(1) + m.group(2)


def find_javac(any_toolchain: bool = False) -> tuple[Path, str]:
    """A JDK 21's javac (JAVA_HOME, PATH, then macOS's java_home -v 21) and its version"""
    home = os.environ.get("JAVA_HOME")
    found: list[tuple[Path, int, str]] = []
    candidates = ([Path(home) / "bin/javac"] if home else []) + [Path(p) for p in [shutil.which("javac")] if p]
    for c in candidates:
        if c.is_file():
            try:
                major, version = javac_version(c)
            except Failure:
                continue  # macOS's stub without a JDK
            if major == JAVAC_MAJOR:
                return c, version
            found.append((c, major, version))
    if Path("/usr/libexec/java_home").is_file():
        try:
            jdk = run(["/usr/libexec/java_home", "-v", str(JAVAC_MAJOR)]).strip().splitlines()[-1]
            c = Path(jdk) / "bin/javac"
            if c.is_file() and javac_version(c)[0] == JAVAC_MAJOR:
                return c, javac_version(c)[1]
        except (Failure, IndexError):
            pass
    if any_toolchain and found:
        c, major, version = found[0]
        warn(f"javac {version}, not a JDK {JAVAC_MAJOR}'s: the APK differs from the pinned toolchain's")
        return c, version
    raise Failure(f"no JDK {JAVAC_MAJOR}'s javac (JAVA_HOME or PATH; found: "
                  f"{', '.join(sorted({v for _, _, v in found})) or 'none'}): the pinned toolchain; --any-toolchain "
                  "takes another, whose APK differs")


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


# ---- the API levels (api_problems) ----

SDK_INT = ("android/os/Build$VERSION", "SDK_INT")
# d8 desugars these (lambdas, string concatenation): never called at run time
DESUGARED = ("java/lang/invoke/",)


# (plain classes: the tests load this file without registering it as a module)
class Member:
    def __init__(self, since: int, removed: int | None) -> None:
        self.since = since
        self.removed = removed


class ApiClass:
    def __init__(self, since: int, removed: int | None) -> None:
        self.since = since
        self.removed = removed
        self.supers: list[tuple[str, int, int | None]] = []
        self.members: dict[str, Member] = {}


def read_api(path: Path) -> dict[str, ApiClass]:
    """api-versions.xml: each class's level, removal, supertypes and members
    (a method's key its name and descriptor, a field's "." and its name; a
    member without a level has its class's)"""
    def level(e: ET.Element, attr: str, default: int | None) -> int | None:
        v = e.get(attr)
        return int(v) if v is not None and v.isdigit() else default

    api: dict[str, ApiClass] = {}
    for c in ET.parse(path).getroot().iter("class"):
        since = level(c, "since", 1)
        ac = ApiClass(since, level(c, "removed", None))
        for e in c:
            if e.tag in ("extends", "implements"):
                ac.supers.append((e.get("name", ""), level(e, "since", since), level(e, "removed", None)))
            elif e.tag in ("method", "field"):
                key = e.get("name", "") if e.tag == "method" else "." + e.get("name", "")
                ac.members[key] = Member(level(e, "since", since), level(e, "removed", None))
        api[c.get("name", "")] = ac
    return api


class Method:
    def __init__(self, owner: str, name: str, desc: str) -> None:
        self.owner = owner
        self.name = name
        self.desc = desc
        # the levels SDK_INT is compared with
        self.guards: set[int] = set()
        # (kind, class, member key: a method's name and descriptor, a field's "." and name, "" for the class)
        self.refs: list[tuple[str, str, str]] = []
        # the lambda methods (the class's own) this one makes
        self.makes: list[tuple[str, str]] = []


class OwnClass:
    def __init__(self, name: str, sup: str | None, interfaces: list[str]) -> None:
        self.name = name
        self.super = sup
        self.interfaces = interfaces
        self.members: set[str] = set()
        self.methods: list[Method] = []


# an instruction's length past its opcode (-1: a switch, -2: wide)
_LEN = [0] * 256
for _op, _n in ((0x10, 1), (0x11, 2), (0x12, 1), (0x13, 2), (0x14, 2), (0x84, 2), (0xa9, 1), (0xb9, 4), (0xba, 4),
                (0xbc, 1), (0xc5, 3), (0xc8, 4), (0xc9, 4)):
    _LEN[_op] = _n
for _op in list(range(0x15, 0x1a)) + list(range(0x36, 0x3b)):
    _LEN[_op] = 1
for _op in list(range(0x99, 0xa9)) + list(range(0xb2, 0xb9)) + [0xbb, 0xbd, 0xc0, 0xc1, 0xc6, 0xc7]:
    _LEN[_op] = 2
_LEN[0xaa] = _LEN[0xab] = -1
_LEN[0xc4] = -2


def read_class(data: bytes) -> OwnClass:
    """A class file's hierarchy, members and each method's references,
    SDK_INT comparisons and lambdas"""
    if data[:4] != b"\xca\xfe\xba\xbe":
        raise Failure("not a class file")
    at = 10
    count = struct.unpack_from(">H", data, 8)[0]
    cp: list[tuple] = [()] * count
    i = 1
    while i < count:
        tag = data[at]
        if tag == 1:
            n = struct.unpack_from(">H", data, at + 1)[0]
            cp[i] = (1, data[at + 3:at + 3 + n].decode("utf-8", "replace"))
            at += 3 + n
        elif tag in (3, 4):
            cp[i] = (tag, struct.unpack_from(">i", data, at + 1)[0])
            at += 5
        elif tag in (5, 6):
            cp[i] = (tag,)
            at += 9
            i += 1
        elif tag in (7, 8, 16, 19, 20):
            cp[i] = (tag, struct.unpack_from(">H", data, at + 1)[0])
            at += 3
        elif tag in (9, 10, 11, 12, 17, 18):
            cp[i] = (tag,) + struct.unpack_from(">HH", data, at + 1)
            at += 5
        elif tag == 15:
            cp[i] = (15, data[at + 1], struct.unpack_from(">H", data, at + 2)[0])
            at += 4
        else:
            raise Failure(f"constant pool tag {tag}")
        i += 1

    def utf(k: int) -> str:
        return cp[k][1]

    def cls(k: int) -> str:
        return utf(cp[k][1])

    def ref(k: int) -> tuple[str, str, str]:
        tag, c, nt = cp[k]
        name, desc = utf(cp[nt][1]), utf(cp[nt][2])
        return ("field", cls(c), "." + name) if tag == 9 else ("method", cls(c), name + desc)

    _, this, sup, n_if = struct.unpack_from(">HHHH", data, at)
    at += 8
    interfaces = [cls(struct.unpack_from(">H", data, at + 2 * j)[0]) for j in range(n_if)]
    at += 2 * n_if
    me = OwnClass(cls(this), cls(sup) if sup else None, interfaces)

    def attributes(at: int) -> tuple[int, list[tuple[str, bytes]]]:
        n = struct.unpack_from(">H", data, at)[0]
        at += 2
        out = []
        for _ in range(n):
            name, size = struct.unpack_from(">HI", data, at)
            out.append((utf(name), data[at + 6:at + 6 + size]))
            at += 6 + size
        return at, out

    pending: list[tuple[Method, bytes]] = []
    for kind in ("field", "method"):
        n = struct.unpack_from(">H", data, at)[0]
        at += 2
        for _ in range(n):
            _flags, name, desc = struct.unpack_from(">HHH", data, at)
            at, attrs = attributes(at + 6)
            if kind == "field":
                me.members.add("." + utf(name))
                continue
            me.members.add(utf(name) + utf(desc))
            m = Method(me.name, utf(name), utf(desc))
            me.methods.append(m)
            for a, body in attrs:
                if a == "Code":
                    pending.append((m, body))
    _, attrs = attributes(at)
    bootstrap: list[list[int]] = []
    for a, body in attrs:
        if a == "BootstrapMethods":
            b = 2
            for _ in range(struct.unpack_from(">H", body, 0)[0]):
                _, nargs = struct.unpack_from(">HH", body, b)
                bootstrap.append(list(struct.unpack_from(f">{nargs}H", body, b + 4)))
                b += 4 + 2 * nargs

    for m, body in pending:
        code_len = struct.unpack_from(">I", body, 4)[0]
        code = body[8:8 + code_len]
        pc = 0
        consts: list[tuple[int, int | None]] = []  # (pc, an int constant pushed or None for another instruction)
        sdk_at: list[int] = []
        while pc < code_len:
            op = code[pc]
            size = _LEN[op]
            if 0x02 <= op <= 0x08:
                consts.append((pc, op - 0x03))
            elif op == 0x10:
                consts.append((pc, struct.unpack_from(">b", code, pc + 1)[0]))
            elif op == 0x11:
                consts.append((pc, struct.unpack_from(">h", code, pc + 1)[0]))
            elif op in (0x12, 0x13):
                k = code[pc + 1] if op == 0x12 else struct.unpack_from(">H", code, pc + 1)[0]
                if cp[k][0] == 3:
                    consts.append((pc, cp[k][1]))
                elif cp[k][0] == 7:
                    m.refs.append(("class", cls(k), ""))
                    consts.append((pc, None))
                else:
                    consts.append((pc, None))
            else:
                consts.append((pc, None))
            if 0xb2 <= op <= 0xb9:
                r = ref(struct.unpack_from(">H", code, pc + 1)[0])
                if (r[1], r[2][1:]) == SDK_INT:
                    sdk_at.append(len(consts) - 1)
                else:
                    m.refs.append(r)
            elif op in (0xbb, 0xbd, 0xc0, 0xc1, 0xc5):
                m.refs.append(("class", cls(struct.unpack_from(">H", code, pc + 1)[0]), ""))
            elif op == 0xba:
                _, bsm, _nt = cp[struct.unpack_from(">H", code, pc + 1)[0]]
                for arg in bootstrap[bsm]:
                    if cp[arg][0] != 15:
                        continue
                    r = ref(cp[arg][2])
                    if r[1] == me.name and r[2].startswith("lambda$"):
                        m.makes.append((r[1], r[2]))
                    else:
                        m.refs.append(r)
            if size == -1:
                pad = (4 - (pc + 1) % 4) % 4
                if op == 0xaa:
                    low, high = struct.unpack_from(">ii", code, pc + 1 + pad + 4)
                    size = pad + 12 + 4 * (high - low + 1)
                else:
                    npairs = struct.unpack_from(">i", code, pc + 1 + pad + 4)[0]
                    size = pad + 8 + 8 * npairs
            elif size == -2:
                size = 5 if code[pc + 1] == 0x84 else 3
            pc += 1 + size
        # SDK_INT compared: the constant pushed right before or after its read
        for j in sdk_at:
            for k in (j - 1, j + 1):
                if 0 <= k < len(consts) and consts[k][1] is not None:
                    m.guards.add(consts[k][1])
        table = 8 + code_len
        for e in range(struct.unpack_from(">H", body, table)[0]):
            catch = struct.unpack_from(">H", body, table + 2 + 8 * e + 6)[0]
            if catch:
                m.refs.append(("class", cls(catch), ""))
    return me


def api_level(api: dict[str, ApiClass], own: dict[str, OwnClass], owner: str, key: str,
              seen: set[str] | None = None) -> tuple[int | None, str]:
    """The level from which owner's member (key; "" for the class itself)
    can be used, and why not (removed, not in api-versions.xml); None for the
    helper's own code"""
    seen = set() if seen is None else seen
    if owner in seen:
        return None, "not found"
    seen.add(owner)
    if owner.startswith("["):
        return 1, ""
    if owner in own:
        o = own[owner]
        if not key or key in o.members:
            return None, ""
        best: tuple[int | None, str] = (None, "not found")
        for s in ([o.super] if o.super else []) + o.interfaces:
            lv, why = api_level(api, own, s, key, seen)
            if not why:
                return lv, ""
            best = (lv, why)
        return best
    c = api.get(owner)
    if c is None:
        return None, f"{owner.replace('/', '.')} is not in api-versions.xml"
    if c.removed is not None:
        return None, f"{owner.replace('/', '.')} removed in API {c.removed}"
    if not key:
        return c.since, ""
    m = c.members.get(key)
    if m is not None and m.removed is None:
        return max(c.since, m.since), ""
    found: list[int] = []
    why = f"removed in API {m.removed}" if m is not None else "not in api-versions.xml"
    for name, since, removed in c.supers + ([("java/lang/Object", 1, None)] if owner != "java/lang/Object" else []):
        if removed is not None:
            continue
        lv, w = api_level(api, own, name, key, seen)
        if not w and lv is not None:
            found.append(max(c.since, since, lv))
    if found:
        return min(found), ""
    return None, why


def api_problems(classes: Path, api_versions: Path, min_sdk: int = MIN_SDK) -> list[str]:
    """Each reference of the compiled classes (javac's, below classes) to an
    API from a level above min_sdk that its method does not guard: the
    method compares Build.VERSION.SDK_INT with that level or a higher one
    (the constant next to its read), a lambda's method also by the methods
    that make it; and each reference to a removed API or one
    api-versions.xml lacks (none but public APIs)"""
    api = read_api(api_versions)
    own = {}
    for f in sorted(classes.rglob("*.class")):
        c = read_class(f.read_bytes())
        own[c.name] = c
    methods = {(m.owner, m.name + m.desc): m for c in own.values() for m in c.methods}
    # a lambda's guards: also those of the methods that make it
    guards = {k: set(m.guards) for k, m in methods.items()}
    changed = True
    while changed:
        changed = False
        for k, m in methods.items():
            for made in m.makes:
                if made in guards and not guards[k] <= guards[made]:
                    guards[made] |= guards[k]
                    changed = True
    problems = []
    for (owner, mkey), m in sorted(methods.items()):
        where = f"{owner.replace('/', '.')}.{m.name}"
        for kind, cls_name, key in m.refs:
            if cls_name.startswith(DESUGARED):
                continue
            lv, why = api_level(api, own, cls_name, key)
            what = cls_name.replace("/", ".") + (("." + key.lstrip(".")) if key else "")
            if why:
                problems.append(f"{where}: {what}: {why}")
            elif lv is not None and lv > min_sdk and max(guards[(owner, mkey)], default=0) < lv:
                problems.append(f"{where}: {what} is API {lv} (the minimum {min_sdk}) and the method "
                                f"compares SDK_INT with no level of {lv} or above")
    return sorted(set(problems))


def sources_digest(root: Path = SOURCES, generator: Path = Path(__file__)) -> str:
    """SHA-256 over this script (as "../build-helper.py") and the sources'
    relative paths and contents, in path order (test_notification_helper.py
    checks the .inc against it)"""
    h = hashlib.sha256()
    files = [("../build-helper.py", Path(generator))]
    files += [(f.relative_to(root).as_posix(), f) for f in sorted(p for p in root.rglob("*") if p.is_file())]
    for name, f in files:
        rel = name.encode()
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


def write_inc(apk: bytes, out: Path, javac: str = f"{JAVAC_MAJOR}", tools: str = BUILD_TOOLS,
              platform: str = PLATFORM) -> None:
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
// Made with javac {javac}, build-tools {tools} and platforms/{platform}.
inline constexpr size_t kNotificationHelperApkSize = {len(apk)};
// The APK's SHA-256: the guest's helper is this one when its file's is
inline constexpr char kNotificationHelperApkSha256[] = "{digest}";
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
    ap.add_argument("--any-toolchain", action="store_true",
                    help="build with the JDK and build-tools found when the pinned ones are not there")
    a = ap.parse_args()
    try:
        sdk = find_sdk(a.sdk)
        tools = find_tools(sdk, a.any_toolchain)
        jar = find_platform(sdk, a.any_toolchain)
        javac, java_version = find_javac(a.any_toolchain)
        with tempfile.TemporaryDirectory(prefix="van-helper-") as t:
            w = Path(t)
            get_keys(a.keys, w)
            classes = w / "classes"
            classes.mkdir()
            java = sorted(str(p) for p in (SOURCES / "java").rglob("*.java"))
            run([str(javac), "--release", str(JAVA_RELEASE), "-encoding", "UTF-8", "-Xlint:all,-options", "-Werror",
                 "-classpath", str(jar), "-d", str(classes)] + java)
            levels = jar.parent / "data/api-versions.xml"
            if not levels.is_file():
                raise Failure(f"no {levels.relative_to(sdk)} (the API levels)")
            problems = api_problems(classes, levels)
            if problems:
                raise Failure("API levels (minimum " + str(MIN_SDK) + "):\n  " + "\n  ".join(problems))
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
        write_inc(apk, a.out, java_version, tools.name, jar.parent.name)
    except (Failure, OSError, ValueError, zipfile.BadZipFile) as e:
        print(f"build-helper: {e}", file=sys.stderr)
        return 1
    print(f"build-helper: {a.out.name}: {len(apk)} bytes (javac {java_version}, build-tools {tools.name}, "
          f"{jar.parent.name})")
    return 0


if __name__ == "__main__":
    sys.exit(main())

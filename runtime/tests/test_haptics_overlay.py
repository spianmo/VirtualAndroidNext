#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""runtime-haptics-overlay: the keyboard haptics overlay's embedded APK
(runtime/android/overlays/latinime_haptics_apk.inc, guest_adb.h).

The .inc is the generator's output of the current sources (their digest),
its size and base64 agree, the APK holds the manifest and LatinIME's array
in a stored, 4-byte aligned resource table (Android 11's rule for an APK
of target SDK 30 or later), its APK Signature Scheme v2 block verifies
(the contents' chunked SHA-256, the signer's RSA PKCS#1 v1.5 signature
over its signed data) with one certificate, AOSP's test key "shared" (the
one pm accepts for an overlay of LatinIME on the test-keys images), and
the sources name what guest_adb.h names (the package, its target, the
version). The verifier also fails a changed byte of the contents, of the
signature and another certificate.
"""
from __future__ import annotations

import base64
import hashlib
import importlib.util
import io
import re
import struct
import sys
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
OVERLAYS = ROOT / "runtime/android/overlays"
INC = OVERLAYS / "latinime_haptics_apk.inc"
HEADER = ROOT / "runtime/android/guest_adb.h"
V2_ID = 0x7109871A
RSA_SHA256 = 0x0103
SHA256_PREFIX = bytes.fromhex("3031300d060960864801650304020105000420")
CHUNK = 1 << 20

failures: list[str] = []


def check(ok: bool, what: str) -> None:
    print(("ok   " if ok else "FAIL ") + what)
    if not ok:
        failures.append(what)


def load_generator():
    spec = importlib.util.spec_from_file_location("build_overlay", OVERLAYS / "build-overlay.py")
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


# ---- DER, enough for an X.509 certificate's public key ----

def der(data: bytes, at: int) -> tuple[int, int, int]:
    """(tag, start of contents, end) of the element at."""
    tag = data[at]
    n = data[at + 1]
    at += 2
    if n & 0x80:
        k = n & 0x7F
        n = int.from_bytes(data[at:at + k], "big")
        at += k
    return tag, at, at + n


def children(data: bytes, start: int, end: int) -> list[tuple[int, int, int]]:
    out = []
    while start < end:
        tag, s, e = der(data, start)
        out.append((tag, s, e))
        start = e
    return out


def spki_of(cert: bytes) -> bytes:
    """The certificate's SubjectPublicKeyInfo, as DER."""
    _, s, e = der(cert, 0)
    tbs = children(cert, s, e)[0]
    fields = children(cert, tbs[1], tbs[2])
    if fields[0][0] == 0xA0:  # [0] version
        fields = fields[1:]
    _, s, e = fields[5]
    # the element with its header
    hdr = s
    while hdr > 0 and der(cert, hdr)[2] != e:
        hdr -= 1
    return cert[hdr:e]


def rsa_key(spki: bytes) -> tuple[int, int]:
    _, s, e = der(spki, 0)
    alg, bits = children(spki, s, e)[:2]
    if b"\x2a\x86\x48\x86\xf7\x0d\x01\x01\x01" not in spki[alg[1]:alg[2]]:
        raise ValueError("not an RSA key")
    key = spki[bits[1] + 1:bits[2]]  # BIT STRING: unused bits, then RSAPublicKey
    _, s, e = der(key, 0)
    n, ex = children(key, s, e)[:2]
    return int.from_bytes(key[n[1]:n[2]], "big"), int.from_bytes(key[ex[1]:ex[2]], "big")


def rsa_pkcs1_sha256_ok(n: int, e: int, message: bytes, signature: bytes) -> bool:
    k = (n.bit_length() + 7) // 8
    if len(signature) != k:
        return False
    em = pow(int.from_bytes(signature, "big"), e, n).to_bytes(k, "big")
    t = SHA256_PREFIX + hashlib.sha256(message).digest()
    return em == b"\x00\x01" + b"\xff" * (k - len(t) - 3) + b"\x00" + t


# ---- APK Signature Scheme v2 ----

def lp(buf: bytes, at: int) -> tuple[bytes, int]:
    n = struct.unpack_from("<I", buf, at)[0]
    at += 4
    if at + n > len(buf):
        raise ValueError("a length past its block")
    return buf[at:at + n], at + n


def seq(buf: bytes) -> list[bytes]:
    out, at = [], 0
    while at < len(buf):
        item, at = lp(buf, at)
        out.append(item)
    return out


def verify_v2(apk: bytes) -> tuple[bool, list[bytes], str]:
    """(verified, the signer's certificates, why not)."""
    eocd = apk.rfind(b"PK\x05\x06")
    if eocd < 0:
        return False, [], "no end of central directory"
    cd_size, cd_off = struct.unpack_from("<II", apk, eocd + 12)
    if apk[cd_off - 16:cd_off] != b"APK Sig Block 42":
        return False, [], "no APK Signing Block"
    size = struct.unpack_from("<Q", apk, cd_off - 24)[0]
    block_off = cd_off - size - 8
    if struct.unpack_from("<Q", apk, block_off)[0] != size:
        return False, [], "the signing block's two sizes differ"
    pairs, at, v2 = apk[block_off + 8:cd_off - 24], 0, None
    while at < len(pairs):
        n, pid = struct.unpack_from("<QI", pairs, at)
        if pid == V2_ID:
            v2 = pairs[at + 12:at + 8 + n]
        at += 8 + n
    if v2 is None:
        return False, [], "no v2 block"
    signers = seq(lp(v2, 0)[0])
    if len(signers) != 1:
        return False, [], f"{len(signers)} signers"
    signed, at = lp(signers[0], 0)
    sigs, at = lp(signers[0], at)
    pubkey, _ = lp(signers[0], at)
    digests_raw, at = lp(signed, 0)
    certs_raw, _ = lp(signed, at)
    certs = seq(certs_raw)
    if not certs or spki_of(certs[0]) != pubkey:
        return False, certs, "the public key is not the first certificate's"
    n, e = rsa_key(pubkey)
    algos = {}
    for s in seq(sigs):
        algos[struct.unpack_from("<I", s, 0)[0]] = lp(s, 4)[0]
    if RSA_SHA256 not in algos or not rsa_pkcs1_sha256_ok(n, e, signed, algos[RSA_SHA256]):
        return False, certs, "the signature over the signed data does not verify"
    want = None
    for d in seq(digests_raw):
        if struct.unpack_from("<I", d, 0)[0] == RSA_SHA256:
            want = lp(d, 4)[0]
    # the contents: the entries, the central directory, and the end record
    # with the central directory's offset as the signing block's
    end = bytearray(apk[eocd:])
    struct.pack_into("<I", end, 16, block_off)
    chunks = []
    for part in (apk[:block_off], apk[cd_off:cd_off + cd_size], bytes(end)):
        for i in range(0, len(part), CHUNK):
            c = part[i:i + CHUNK]
            chunks.append(hashlib.sha256(b"\xa5" + struct.pack("<I", len(c)) + c).digest())
    top = hashlib.sha256(b"\x5a" + struct.pack("<I", len(chunks)) + b"".join(chunks)).digest()
    if top != want:
        return False, certs, "the contents' digest is not the signed one"
    return True, certs, ""


def signature_at(apk: bytes) -> int:
    """The offset in the APK of the v2 signer's first signature's bytes."""
    eocd = apk.rfind(b"PK\x05\x06")
    cd_off = struct.unpack_from("<I", apk, eocd + 16)[0]
    size = struct.unpack_from("<Q", apk, cd_off - 24)[0]
    at = cd_off - size
    while at < cd_off - 24:
        n, pid = struct.unpack_from("<QI", apk, at)
        if pid == V2_ID:
            # signers (length), signer (length), signed data, signatures
            signer = at + 12 + 4 + 4
            signed_len = struct.unpack_from("<I", apk, signer)[0]
            sigs = signer + 4 + signed_len + 4
            # a signature: its length, algorithm, the signature's length, bytes
            return sigs + 4 + 4 + 4
        at += 8 + n
    raise ValueError("no v2 block")


def cert_ok(apk: bytes, want: str) -> tuple[bool, str]:
    ok, certs, why = verify_v2(apk)
    if not ok:
        return False, why
    got = [hashlib.sha256(c).hexdigest() for c in certs]
    if got != [want]:
        return False, f"certificates {got}"
    return True, ""


def main() -> int:
    gen = load_generator()
    inc = INC.read_text(encoding="ascii")
    size = int(re.search(r"kHapticsOverlayApkSize = (\d+);", inc).group(1))
    apk = base64.b64decode("".join(re.findall(r'^\s+"([A-Za-z0-9+/=]+)"', inc, re.M)))
    recorded = re.search(r"sources SHA-256\n// ([0-9a-f]{64})\.", inc)
    check(bool(recorded) and recorded.group(1) == gen.sources_digest(),
          "the .inc is the generator's output of the current sources (build-overlay.py)")
    check(len(apk) == size, f"the APK's {len(apk)} bytes are kHapticsOverlayApkSize ({size})")
    digest = hashlib.sha256(apk).hexdigest()
    check(f"APK SHA-256 {digest[:32]}\n// {digest[32:]}" in inc, "the .inc names the APK's SHA-256")

    z = zipfile.ZipFile(io.BytesIO(apk))
    names = sorted(z.namelist())
    check(names == ["AndroidManifest.xml", "resources.arsc"], f"the entries are the manifest and the table: {names}")
    arsc = z.getinfo("resources.arsc")
    name_len, extra_len = struct.unpack_from("<HH", apk, arsc.header_offset + 26)
    data_at = arsc.header_offset + 30 + name_len + extra_len
    check(arsc.compress_type == zipfile.ZIP_STORED and data_at % 4 == 0,
          f"resources.arsc stored and 4-byte aligned (at {data_at})")
    check(b"HARDWARE=.*,12" in z.read("resources.arsc"), "the table has LatinIME's array item HARDWARE=.*,12")

    ok, why = cert_ok(apk, gen.CERT_SHA256)
    check(ok, f"v2 signature verifies with one certificate, AOSP's test key shared ({gen.CERT_SHA256[:16]}...) {why}")

    # the sources name what guest_adb.h names
    header = HEADER.read_text(encoding="utf-8")
    manifest = (gen.SOURCES / "AndroidManifest.xml").read_text(encoding="utf-8")
    pkg = re.search(r'kHapticsOverlay = "([^"]+)"', header).group(1)
    target = re.search(r'kLatinIme = "([^"]+)"', header).group(1)
    version = re.search(r"kHapticsOverlayVersion = (\d+);", header).group(1)
    check(f'package="{pkg}"' in manifest, f"the manifest's package is kHapticsOverlay ({pkg})")
    check(f'android:targetPackage="{target}"' in manifest, f"its target is kLatinIme ({target})")
    check(f'android:versionCode="{version}"' in manifest, f"its versionCode is kHapticsOverlayVersion ({version})")
    for text in (pkg, target):
        check(text.encode("utf-16-le") in z.read("AndroidManifest.xml") or text.encode() in z.read("AndroidManifest.xml"),
              f"the APK's manifest has {text}")

    # the verifier fails what it must
    contents = bytearray(apk)
    contents[arsc.header_offset + 40] ^= 1
    check(not verify_v2(bytes(contents))[0], "a changed byte of the contents fails the verifier")
    signed = bytearray(apk)
    signed[signature_at(apk) + 100] ^= 1
    check(not verify_v2(bytes(signed))[0], "a changed byte of the signature fails the verifier")
    check(not cert_ok(apk, "00" * 32)[0], "another certificate than the pinned one fails")

    print(f"{len(failures)} failures")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())

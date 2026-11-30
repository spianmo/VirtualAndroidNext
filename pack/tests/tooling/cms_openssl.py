#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""pack-cms-openssl: an identity signature's CMS, made with a throwaway CA and
leaf generated now (the key signs through van-pack's --sign-command, so it
never enters pack/), verifies with `openssl cms -verify` against the
CodeDirectory as detached content; a changed CodeDirectory does not; the
signed attributes are the ones codesign writes. Exit 77 without an OpenSSL
that has cms."""
from __future__ import annotations

import argparse
import json
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import packtest  # noqa: E402


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--van-pack", required=True)
    ap.add_argument("--openssl", required=True)
    args = ap.parse_args()
    flavour = packtest.openssl_flavour(args.openssl)
    if not flavour.startswith("OpenSSL") or packtest.run([args.openssl, "cms", "-help"], check=False).returncode not in (0, 1):
        print(f"SKIP: {args.openssl} is {flavour or 'unusable'}, not an OpenSSL with cms")
        return 77
    d = packtest.scratch("cms-openssl")
    ident = packtest.make_identity(args.openssl, d)
    vp = args.van_pack
    u, signed = d / "unsigned.dylib", d / "signed.dylib"
    packtest.run([vp, "probe", "--platform", "ios", "--seed", "21", "--text-size", "65536",
                  "--install-name", "@rpath/libprobe.dylib", "--out", str(u)])
    packtest.run([vp, "sign", "--in", str(u), "--out", str(signed), "--identifier", "org.example.probe",
                  "--time", "1796000000", "--certificate", str(ident["leaf_der"]), "--chain", str(ident["ca_der"]),
                  "--sign-command", packtest.sign_command(args.openssl, ident["leaf_key"])])
    info = json.loads(packtest.run([vp, "inspect", str(signed)]).stdout)
    if not info["hashes_ok"] or info["flags"] != 0 or info["team_id"] != "TESTTEAM01" or info["cms_size"] == 0:
        packtest.fail(f"inspect: {info}")
    cd, cms = d / "cd.bin", d / "cms.der"
    packtest.run([vp, "extract", str(signed), str(cd), str(cms)])
    verify = [args.openssl, "cms", "-verify", "-binary", "-inform", "DER", "-in", str(cms), "-content", str(cd),
              "-CAfile", str(ident["ca_pem"]), "-purpose", "any", "-out", str(d / "verified.bin")]
    r = packtest.run(verify, check=False)
    if r.returncode != 0:
        packtest.fail(f"openssl cms -verify: {r.stderr.strip()}")
    if (d / "verified.bin").read_bytes() != cd.read_bytes():
        packtest.fail("openssl's verified content is not the CodeDirectory")
    print(f"ok   openssl cms -verify: {r.stderr.strip()}")
    bad = bytearray(cd.read_bytes())
    bad[-1] ^= 0x01
    (d / "cd-bad.bin").write_bytes(bytes(bad))
    r = packtest.run(verify[:9] + [str(d / "cd-bad.bin")] + verify[10:], check=False)
    if r.returncode == 0:
        packtest.fail("openssl cms -verify accepted a changed CodeDirectory")
    print("ok   a changed CodeDirectory fails openssl cms -verify")
    printed = packtest.run([args.openssl, "cms", "-cmsout", "-print", "-inform", "DER", "-in", str(cms)]).stdout
    for want in ("contentType", "signingTime", "messageDigest", "1.2.840.113635.100.9.1", "1.2.840.113635.100.9.2",
                 "sha256WithRSAEncryption", "Pack Test CA"):
        if want not in printed:
            packtest.fail(f"openssl cms -print lacks {want!r}")
    if "eContent: <ABSENT>" not in printed:
        packtest.fail("the CMS is not detached")
    print("ok   signed attributes: content type, signing time, message digest, Apple's CDHashes (plist and DER)")
    return 0


if __name__ == "__main__":
    sys.exit(main())

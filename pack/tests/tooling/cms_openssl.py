#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""pack-cms-openssl: an identity signature's CMS, made with a throwaway CA and
leaf generated now (the key signs through van-pack's --sign-command, so it
never enters pack/), verifies with `openssl cms -verify` against the
CodeDirectory as detached content; a changed CodeDirectory does not; the
signed attributes are the ones codesign writes, the signing time the one
given; a changed byte of code fails `van-pack inspect`'s page hashes. Exit 77
without an OpenSSL that has cms."""
from __future__ import annotations

import argparse
import calendar
import json
import re
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import packtest  # noqa: E402


SIGNING_TIME = 1796000000   # 2026-11-30T00:53:20Z


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--van-pack", required=True)
    ap.add_argument("--openssl", default="")
    args = ap.parse_args()
    if not args.openssl:
        print("SKIP: no OpenSSL found at configure time (LibreSSL is not enough)")
        return 77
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
                  "--time", str(SIGNING_TIME), "--certificate", str(ident["leaf_der"]), "--chain", str(ident["ca_der"]),
                  "--sign-command", packtest.sign_command(args.openssl, ident["leaf_key"])])
    info = json.loads(packtest.run([vp, "inspect", str(signed)]).stdout)
    if not info["hashes_ok"] or info["flags"] != 0 or info["team_id"] != "TESTTEAM01" or info["cms_size"] == 0:
        packtest.fail(f"inspect: {info}")
    # a changed byte of code on the last 16 KiB page: inspect checks the page hashes
    tampered = d / "tampered.dylib"
    data = bytearray(signed.read_bytes())
    data[info["code_limit"] - 1] ^= 0x01
    tampered.write_bytes(bytes(data))
    r = packtest.run([vp, "inspect", str(tampered)], check=False)
    bad_info = json.loads(r.stdout)
    if r.returncode == 0 or bad_info["hashes_ok"] or "does not match its hash" not in bad_info.get("error", ""):
        packtest.fail(f"inspect of a changed dylib: exit {r.returncode}, {bad_info}")
    print(f"ok   a changed byte of code: inspect reports {bad_info['error']!r}")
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
    m = re.search(r"object: signingTime \(1\.2\.840\.113549\.1\.9\.5\)\s+set:\s+UTCTIME:([^\n]+)", printed)
    if not m:
        packtest.fail("openssl cms -print shows no UTCTime signingTime")
    shown = calendar.timegm(time.strptime(" ".join(m.group(1).split()), "%b %d %H:%M:%S %Y GMT"))
    if shown != SIGNING_TIME:
        packtest.fail(f"signingTime {m.group(1)!r} ({shown}) is not the --time given ({SIGNING_TIME})")
    print("ok   signed attributes: content type, signing time (the one given), message digest, "
          "Apple's CDHashes (plist and DER)")
    return 0


if __name__ == "__main__":
    sys.exit(main())

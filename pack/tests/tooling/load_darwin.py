#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""pack-load-darwin and pack-load-darwin-identity (macOS): probe dylibs
signed by pack are what codesign -dvvv and -v say they are, and macOS's
code-signing policy treats them as it treats codesign's own (in a test
process, van-pack load: dlopen, dlsym, call, compare).

--cases adhoc (pack-load-darwin):
- ad hoc, 4 KiB and 4 MiB of code (the call runs code on each page): load;
- a changed byte of code: codesign -v fails (macOS checks the pages of a
  hardened process only, so the test process is not asked to run it).

--cases identity (pack-load-darwin-identity; exit 77, skipped, without an
OpenSSL: LibreSSL is not enough):
- a throwaway identity made now (a CA and its leaf) without a Team ID: the
  chain shown, codesign -v valid, loads (AMFI: an unknown chain, no team);
- the same identity with a Team ID: codesign -v valid, dlopen refused with
  "code signature invalid" and the process lives on (AMFI: "The code contains
  a Team ID, but validating its signature failed"), as iOS refuses a pack
  signed by an identity outside the profile."""
from __future__ import annotations

import argparse
import shutil
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import packtest  # noqa: E402

IDENT = "org.virtualandroidnext.pack.probe"


def load(vp: str, path: Path, seed: int, size: int) -> tuple[int, str]:
    r = packtest.run([vp, "load", str(path), str(seed), str(size)], check=False)
    return r.returncode, (r.stdout + r.stderr).strip()


def identity_case(vp: str, openssl: str, d: Path, unsigned: Path, team: str | None) -> None:
    tag = f"identity-{team or 'noteam'}"
    ident = packtest.make_identity(openssl, d / tag, team)
    s = d / f"{tag}.dylib"
    packtest.run([vp, "sign", "--in", str(unsigned), "--out", str(s), "--identifier", IDENT,
                  "--certificate", str(ident["leaf_der"]), "--chain", str(ident["ca_der"]),
                  "--sign-command", packtest.sign_command(openssl, ident["leaf_key"])])
    info = packtest.run(["codesign", "-d", "-vvv", str(s)], check=False).stderr
    wants = ["Authority=Pack Test CA", "CodeDirectory v=20400", "flags=0x0(none)", f"Identifier={IDENT}",
             "Signed Time=", f"TeamIdentifier={team or 'not set'}"]
    for want in wants:
        if want not in info:
            packtest.fail(f"{tag}: codesign -dvvv lacks {want!r}:\n{info}")
    v = packtest.run(["codesign", "-v", str(s)], check=False)
    if v.returncode != 0:
        packtest.fail(f"{tag}: codesign -v: {v.stderr.strip()}")
    rc, out = load(vp, s, 33, 4096)
    if team is None:
        if rc != 0:
            packtest.fail(f"{tag}: {out}")
        print(f"ok   {tag}: codesign -v valid, the chain shown, loads: {out}")
    else:
        if rc != 1 or "code signature invalid" not in out:
            packtest.fail(f"{tag}: expected dlopen to refuse it (exit 1, code signature invalid), got exit {rc}: {out}")
        print(f"ok   {tag}: codesign -v valid; dlopen refuses it (code signature invalid), the process lives on")


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--van-pack", required=True)
    ap.add_argument("--cases", choices=("adhoc", "identity"), required=True)
    ap.add_argument("--openssl", default="")
    args = ap.parse_args()
    vp = args.van_pack
    if args.cases == "identity":
        flavour = packtest.openssl_flavour(args.openssl) if args.openssl else ""
        if not flavour.startswith("OpenSSL"):
            print(f"SKIP: no OpenSSL ({flavour or 'none found at configure time'}): the identity cases need one")
            return 77
        d = packtest.scratch("load-darwin-identity")
        u = d / "unsigned-4096.dylib"
        packtest.run([vp, "probe", "--platform", "macos", "--seed", "33", "--text-size", "4096",
                      "--install-name", "@rpath/libprobe.dylib", "--out", str(u)])
        for team in (None, "TESTTEAM01"):
            identity_case(vp, args.openssl, d, u, team)
        return 0

    d = packtest.scratch("load-darwin")
    for size in (4096, 4 << 20):
        u, s = d / f"unsigned-{size}.dylib", d / f"adhoc-{size}.dylib"
        packtest.run([vp, "probe", "--platform", "macos", "--seed", "33", "--text-size", str(size),
                      "--install-name", "@rpath/libprobe.dylib", "--out", str(u)])
        packtest.run([vp, "sign", "--in", str(u), "--out", str(s), "--identifier", IDENT])
        if packtest.run(["codesign", "-v", str(s)], check=False).returncode != 0:
            packtest.fail(f"codesign -v of the ad hoc {size}-byte probe")
        rc, out = load(vp, s, 33, size)
        if rc != 0:
            packtest.fail(f"ad hoc {size}: {out}")
        print(f"ok   ad hoc, {size} bytes of code: {out}")

    # a changed byte of code: codesign -v refuses it (macOS checks the pages
    # of a hardened process only, TN3126, so the test process would run it)
    bad = d / "tampered.dylib"
    data = bytearray((d / "adhoc-4096.dylib").read_bytes())
    data[packtest.text_offset(d / "adhoc-4096.dylib") + 8] ^= 0x01
    bad.write_bytes(bytes(data))
    v = packtest.run(["codesign", "-v", str(bad)], check=False)
    if v.returncode == 0:
        packtest.fail("codesign -v accepted a changed dylib")
    print("ok   tampered: codesign -v refuses it")
    return 0


if __name__ == "__main__":
    if not shutil.which("codesign"):
        print("SKIP: no codesign")
        sys.exit(77)
    sys.exit(main())

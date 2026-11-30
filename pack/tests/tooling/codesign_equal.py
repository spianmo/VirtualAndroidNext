#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""pack-codesign-equal (macOS): pack's ad hoc signature of an unsigned probe
dylib is byte for byte the file `codesign -s - -i <id>` makes of it, for iOS
and macOS dylibs of 4 KiB, 20000 bytes and 4 MiB of code (given codesign's
reservation for the signature, the one number codesign estimates); pack's own
exact reservation passes `codesign -v`; a changed byte of code fails it.
The designated requirement pack gives an Apple Development signature
decompiles (`csreq -t`) to the text Xcode's signatures show."""
from __future__ import annotations

import argparse
import shutil
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import packtest  # noqa: E402

IDENT = "org.virtualandroidnext.pack.probe"


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--van-pack", required=True)
    args = ap.parse_args()
    if not shutil.which("codesign"):
        print("SKIP: no codesign")
        return 77
    d = packtest.scratch("codesign-equal")
    vp = args.van_pack
    for platform in ("ios", "macos"):
        for size in (4096, 20000, 4 << 20):
            tag = f"{platform}-{size}"
            u, cs, ours, exact = (d / f"{n}-{tag}.dylib" for n in ("unsigned", "codesign", "pack", "exact"))
            packtest.run([vp, "probe", "--platform", platform, "--seed", "7", "--text-size", str(size),
                          "--install-name", "@rpath/libprobe.dylib", "--out", str(u)])
            shutil.copyfile(u, cs)
            packtest.run(["codesign", "-s", "-", "-i", IDENT, str(cs)])
            _, datasize = packtest.signature_command(cs)
            packtest.run([vp, "sign", "--in", str(u), "--out", str(ours), "--identifier", IDENT,
                          "--reserve", str(datasize)])
            if ours.read_bytes() != cs.read_bytes():
                packtest.fail(f"{tag}: pack's signed dylib differs from codesign's")
            cd_a, cd_b = d / f"cd-{tag}-a", d / f"cd-{tag}-b"
            packtest.run([vp, "extract", str(cs), str(cd_a), str(d / "cms-a")])
            packtest.run([vp, "extract", str(ours), str(cd_b), str(d / "cms-b")])
            if cd_a.read_bytes() != cd_b.read_bytes():
                packtest.fail(f"{tag}: CodeDirectory differs")
            packtest.run([vp, "sign", "--in", str(u), "--out", str(exact), "--identifier", IDENT])
            v = packtest.run(["codesign", "-v", "-v", str(exact)], check=False)
            if v.returncode != 0:
                packtest.fail(f"{tag}: codesign -v of pack's exact signature: {v.stderr.strip()}")
            info = packtest.run(["codesign", "-d", "-vvvvvv", str(exact)], check=False).stderr
            for want in ("CodeDirectory v=20400", "flags=0x2(adhoc)", "Page size=16384", f"Identifier={IDENT}",
                         "Hash type=sha256"):
                if want not in info:
                    packtest.fail(f"{tag}: codesign -dvvvvvv lacks {want!r}:\n{info}")
            print(f"ok   {tag}: equal to codesign's ({u.stat().st_size} bytes unsigned, signature {datasize})")
    # a changed byte of code
    exact = d / "exact-ios-20000.dylib"
    data = bytearray(exact.read_bytes())
    data[packtest.text_offset(exact) + 4] ^= 0x01
    bad = d / "tampered.dylib"
    bad.write_bytes(bytes(data))
    v = packtest.run(["codesign", "-v", str(bad)], check=False)
    if v.returncode == 0:
        packtest.fail("codesign -v accepted a dylib whose code changed after signing")
    print(f"ok   tampered: codesign -v refuses it ({v.stderr.strip().splitlines()[-1]})")
    # the designated requirement, read back by Apple's decompiler (it shows
    # the meaning; the right nesting is checked byte for byte by pack-unit-sign)
    cn = "Apple Development: Probe Test (ABCDE12345)"
    req = d / "requirement.bin"
    packtest.run([vp, "requirement", "--identifier", IDENT, "--common-name", cn, "--out", str(req)])
    text = packtest.run(["csreq", "-r", str(req), "-t"]).stdout.strip()
    want = (f'designated => identifier "{IDENT}" and anchor apple generic and certificate leaf[subject.CN] = "{cn}" '
            'and certificate 1[field.1.2.840.113635.100.6.2.1] /* exists */')
    if text != want:
        packtest.fail(f"csreq -t of pack's designated requirement:\n  got  {text}\n  want {want}")
    print("ok   designated requirement: csreq -t shows Xcode's text")
    return 0


if __name__ == "__main__":
    sys.exit(main())

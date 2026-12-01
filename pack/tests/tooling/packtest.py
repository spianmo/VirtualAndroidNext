# SPDX-License-Identifier: GPL-2.0-or-later
"""Helpers of pack/'s tooling tests: bounded commands, a scratch directory,
throwaway RSA identities made with openssl at test time, Mach-O reading."""
from __future__ import annotations

import os
import shutil
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

TIMEOUT = 120
LC_CODE_SIGNATURE = 0x1D


def run(cmd: list[str], check: bool = True, **kw) -> subprocess.CompletedProcess:
    """A command with a deadline; its output captured as text."""
    return subprocess.run(cmd, check=check, stdin=subprocess.DEVNULL, capture_output=True, text=True,
                          timeout=TIMEOUT, **kw)


def scratch(name: str) -> Path:
    base = os.environ.get("VAN_TEST_SCRATCH")
    root = Path(base) if base else Path(tempfile.mkdtemp(prefix="pack-test-"))
    d = root / name
    shutil.rmtree(d, ignore_errors=True)
    d.mkdir(parents=True)
    return d


def fail(msg: str) -> None:
    print(f"FAIL: {msg}")
    sys.exit(1)


def signature_command(path: Path) -> tuple[int, int]:
    """(dataoff, datasize) of a thin 64-bit Mach-O's LC_CODE_SIGNATURE, or (0, 0)."""
    data = path.read_bytes()
    magic, _, _, _, ncmds, _, _, _ = struct.unpack_from("<8I", data, 0)
    if magic != 0xFEEDFACF:
        raise ValueError(f"{path}: not a 64-bit Mach-O")
    off = 32
    for _ in range(ncmds):
        cmd, size = struct.unpack_from("<2I", data, off)
        if cmd == LC_CODE_SIGNATURE:
            return struct.unpack_from("<2I", data, off + 8)
        off += size
    return 0, 0


def text_offset(path: Path) -> int:
    """The file offset of __TEXT,__text."""
    data = path.read_bytes()
    ncmds = struct.unpack_from("<I", data, 16)[0]
    off = 32
    for _ in range(ncmds):
        cmd, size = struct.unpack_from("<2I", data, off)
        if cmd == 0x19:
            nsects = struct.unpack_from("<I", data, off + 64)[0]
            for k in range(nsects):
                sec = off + 72 + 80 * k
                if data[sec:sec + 16].rstrip(b"\0") == b"__text":
                    return struct.unpack_from("<I", data, sec + 48)[0]
        off += size
    raise ValueError(f"{path}: no __text")


def openssl_flavour(openssl: str) -> str:
    try:
        out = run([openssl, "version"], check=False).stdout
    except (OSError, subprocess.TimeoutExpired):
        return ""
    return out.strip()


def make_identity(openssl: str, d: Path, team: str | None = "TESTTEAM01") -> dict[str, Path]:
    """A throwaway CA and a code-signing leaf it issued (RSA 2048, 30 days);
    team None: a leaf without an OU (a signature without a Team ID)."""
    d.mkdir(parents=True, exist_ok=True)
    (d / "ca.cnf").write_text(
        "[req]\ndistinguished_name = dn\nprompt = no\nx509_extensions = ext\n"
        "[dn]\nCN = Pack Test CA\nO = Pack Test\nC = US\n"
        "[ext]\nbasicConstraints = critical,CA:true\nkeyUsage = critical,keyCertSign\n"
        "subjectKeyIdentifier = hash\n")
    (d / "leaf.cnf").write_text(
        "[req]\ndistinguished_name = dn\nprompt = no\n"
        + (f"[dn]\nCN = Pack Test Development ({team})\nOU = {team}\n" if team else "[dn]\nCN = Pack Test Development\n")
        + "O = Pack Test\nC = US\n"
        "[ext]\nbasicConstraints = critical,CA:false\nkeyUsage = critical,digitalSignature\n"
        "extendedKeyUsage = critical,codeSigning\nsubjectKeyIdentifier = hash\n"
        "authorityKeyIdentifier = keyid\n")
    run([openssl, "req", "-x509", "-newkey", "rsa:2048", "-nodes", "-keyout", str(d / "ca.key"),
         "-out", str(d / "ca.pem"), "-days", "30", "-config", str(d / "ca.cnf")])
    run([openssl, "req", "-new", "-newkey", "rsa:2048", "-nodes", "-keyout", str(d / "leaf.key"),
         "-out", str(d / "leaf.csr"), "-config", str(d / "leaf.cnf")])
    run([openssl, "x509", "-req", "-in", str(d / "leaf.csr"), "-CA", str(d / "ca.pem"), "-CAkey",
         str(d / "ca.key"), "-CAcreateserial", "-out", str(d / "leaf.pem"), "-days", "30",
         "-extfile", str(d / "leaf.cnf"), "-extensions", "ext"])
    for name in ("ca", "leaf"):
        run([openssl, "x509", "-in", str(d / f"{name}.pem"), "-outform", "der", "-out", str(d / f"{name}.der")])
    return {"ca_pem": d / "ca.pem", "ca_der": d / "ca.der", "leaf_der": d / "leaf.der", "leaf_key": d / "leaf.key"}


def sign_command(openssl: str, key: Path) -> str:
    """The van-pack --sign-command that signs its standard input with `key`."""
    return f"'{openssl}' dgst -sha256 -sign '{key}'"

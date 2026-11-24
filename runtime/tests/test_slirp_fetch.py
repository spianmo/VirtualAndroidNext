# SPDX-License-Identifier: GPL-2.0-or-later
"""runtime-slirp-fetch: third_party/libslirp/fetch.sh without the network.

curl is a stub that logs and fails. Checked: --check-pin accepts the pin;
an archive whose SHA-256 is not the pin's is refused with both digests
named and nothing extracted; a tree already extracted for the pin is kept
without a download; a tree of another pin is fetched again (the stub's
failure: "download failed", the old tree untouched); an unknown argument is
refused.
"""
import os
import stat
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(os.environ.get("VAN_SOURCE_DIR", Path(__file__).resolve().parents[2]))
SCRIPT = ROOT / "third_party" / "libslirp" / "fetch.sh"


def pin():
    values = {}
    for line in (SCRIPT.parent / "source.env").read_text().splitlines():
        if "=" in line and not line.startswith("#"):
            k, v = line.split("=", 1)
            values[k] = v.strip('"')
    return values


def run(args, env):
    return subprocess.run(["sh", str(SCRIPT), *args], env=env, capture_output=True, text=True,
                          stdin=subprocess.DEVNULL, timeout=60)


def main() -> int:
    failures = []

    def check(cond, what):
        if not cond:
            failures.append(what)
            print(f"FAIL: {what}", file=sys.stderr)

    p = pin()
    scratch = Path(os.environ.get("VAN_TEST_SCRATCH") or tempfile.mkdtemp())
    work = Path(tempfile.mkdtemp(dir=scratch))
    stubs = work / "bin"
    stubs.mkdir()
    log = work / "curl.log"
    curl = stubs / "curl"
    curl.write_text(f'#!/bin/sh\necho "curl $*" >>"{log}"\nexit 22\n')
    curl.chmod(curl.stat().st_mode | stat.S_IXUSR)
    env = dict(os.environ, PATH=f"{stubs}:{os.environ.get('PATH', '/usr/bin:/bin')}")

    r = run(["--check-pin"], env)
    check(r.returncode == 0 and p["LIBSLIRP_ARCHIVE_SHA256"] in r.stdout, f"--check-pin: {r.stderr}")

    dest = work / "dest"
    junk = work / "junk.tar.gz"
    junk.write_bytes(b"not libslirp\n")
    r = run(["--dest", str(dest), "--archive", str(junk)], env)
    check(r.returncode != 0, "a wrong archive is refused")
    check(p["LIBSLIRP_ARCHIVE_SHA256"] in r.stderr and "SHA-256 is " in r.stderr,
          f"the refusal names both digests: {r.stderr}")
    check(not (dest / p["LIBSLIRP_TOP"]).exists(), "nothing extracted from a wrong archive")
    check(not list((dest / "dl").glob("*")), f"no archive kept: {list((dest / 'dl').glob('*'))}")

    tree = dest / p["LIBSLIRP_TOP"]
    tree.mkdir(parents=True)
    (tree / ".van-pin").write_text(
        f"LIBSLIRP_VERSION={p['LIBSLIRP_VERSION']}\nLIBSLIRP_ARCHIVE_SHA256={p['LIBSLIRP_ARCHIVE_SHA256']}\n")
    r = run(["--dest", str(dest)], env)
    check(r.returncode == 0 and r.stdout.strip().splitlines()[-1] == f"libslirp: {tree}",
          f"a tree of the pin is kept: {r.returncode} {r.stdout} {r.stderr}")
    check(not log.exists(), "no download for a tree of the pin")

    (tree / ".van-pin").write_text("LIBSLIRP_VERSION=0.0.0\n")
    r = run(["--dest", str(dest)], env)
    check(r.returncode != 0 and "download failed" in r.stderr, f"another pin's tree is fetched again: {r.stderr}")
    check(log.exists() and p["LIBSLIRP_ARCHIVE_URL"] in log.read_text(), "the pin's URL was asked for")
    check((tree / ".van-pin").read_text() == "LIBSLIRP_VERSION=0.0.0\n", "the old tree stays after a failure")

    r = run(["--bogus"], env)
    check(r.returncode != 0 and "unknown argument" in r.stderr, "an unknown argument is refused")

    print(f"{len(failures)} failures")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())

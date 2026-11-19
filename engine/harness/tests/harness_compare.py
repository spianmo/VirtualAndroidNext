#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Runs programs natively and under van-user and compares the results.

Native execution of the same binary is the oracle: stdout, the exit status
(or terminating signal) and, where the case says so, stderr must be equal.

Suites:
  static   the guest programs built with this tree (--guest-dir)
  busybox  applets of a static busybox (--busybox) on generated data, and
           ls of an Android tree when --sysroot is given
  android  the image's dynamically linked toybox through its linker64
           (--sysroot from make_android_sysroot.py). Natively it runs as
           `linker64 <toybox>` with LD_LIBRARY_PATH; under van-user the
           sysroot is the guest's root and the linker comes from PT_INTERP.
  bench    native and engine time of the benchmark program (perf label)
"""
from __future__ import annotations

import argparse
import difflib
import os
import random
import shutil
import subprocess
import sys
import threading
import time
import zipfile
from dataclasses import dataclass
from pathlib import Path

TIMEOUT = 600


@dataclass
class Run:
    argv: list[str]
    cwd: Path
    env: dict[str, str]


@dataclass
class Case:
    name: str
    native: list[Run]          # a pipeline: each stage's stdout feeds the next
    engine: list[Run]
    stdin: bytes | Path | None = None  # bytes through a pipe, or a file (seekable)
    stderr: bool = True        # compare stderr too
    expect_ok: bool = True     # natively every stage exits 0 and prints something
    expected: bytes | None = None  # oracle text when there is no native run (native is empty)
    native_noise: bytes | None = None  # a native stderr line to drop before comparing


def run_pipeline(stages: list[Run], stdin: bytes | Path | None) -> tuple[list[int], bytes, bytes]:
    """Runs the stages connected by pipes; returns statuses, stdout of the last, joined stderr."""
    procs = []
    prev = None
    errs = []
    first_in = subprocess.DEVNULL
    if isinstance(stdin, Path):
        first_in = open(stdin, "rb")
    elif stdin is not None:
        first_in = subprocess.PIPE
    for i, st in enumerate(stages):
        p = subprocess.Popen(
            st.argv, cwd=st.cwd, env=st.env,
            stdin=prev.stdout if prev else first_in,
            stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        if prev:
            prev.stdout.close()
        procs.append(p)
        prev = p
    if isinstance(stdin, Path):
        first_in.close()
    elif stdin is not None:
        # A writer thread, so a large input cannot deadlock against the output.
        def feed(f=procs[0].stdin):
            try:
                f.write(stdin)
            except BrokenPipeError:
                pass
            finally:
                f.close()
        threading.Thread(target=feed, daemon=True).start()
    deadline = time.monotonic() + TIMEOUT
    out = b""
    # Drain the last stage (and every stderr) without deadlocking.
    import selectors
    sel = selectors.DefaultSelector()
    bufs = {}
    for p in procs:
        sel.register(p.stderr, selectors.EVENT_READ)
        bufs[p.stderr] = []
    sel.register(procs[-1].stdout, selectors.EVENT_READ)
    bufs[procs[-1].stdout] = []
    open_files = len(bufs)
    while open_files:
        left = deadline - time.monotonic()
        if left <= 0:
            for p in procs:
                p.kill()
            raise TimeoutError(" | ".join(" ".join(s.argv) for s in stages))
        for key, _ in sel.select(timeout=min(left, 5)):
            chunk = os.read(key.fd, 1 << 16)
            if chunk:
                bufs[key.fileobj].append(chunk)
            else:
                sel.unregister(key.fileobj)
                open_files -= 1
    statuses = []
    for p in procs:
        statuses.append(p.wait(timeout=max(1, deadline - time.monotonic())))
        errs.append(b"".join(bufs[p.stderr]))
    out = b"".join(bufs[procs[-1].stdout])
    return statuses, out, b"".join(errs)


def show_diff(what: str, a: bytes, b: bytes) -> None:
    al = a.decode("utf-8", "replace").splitlines()
    bl = b.decode("utf-8", "replace").splitlines()
    diff = list(difflib.unified_diff(al, bl, "native", "van-user", lineterm="", n=1))
    print(f"    {what} differs:")
    for line in diff[:40]:
        print("      " + line)


def compare(case: Case) -> bool:
    if case.expected is not None:
        try:
            es, eout, eerr = run_pipeline(case.engine, case.stdin)
        except TimeoutError as e:
            print(f"FAIL {case.name}: timeout in {e}")
            return False
        ok = not any(es) and eout == case.expected
        print(f"{'ok  ' if ok else 'FAIL'} {case.name}: status {es}, {len(eout)} bytes of stdout (expected text)",
              flush=True)
        if not ok:
            show_diff("stdout", case.expected, eout)
            print("    van-user stderr: " + eerr.decode("utf-8", "replace")[-2000:])
        return ok
    try:
        ns, nout, nerr = run_pipeline(case.native, case.stdin)
        t0 = time.monotonic()
        es, eout, eerr = run_pipeline(case.engine, case.stdin)
        dt = time.monotonic() - t0
    except TimeoutError as e:
        print(f"FAIL {case.name}: timeout in {e}")
        return False
    if case.native_noise:
        nerr = b"".join(line for line in nerr.splitlines(keepends=True) if case.native_noise not in line)
    ok = ns == es and nout == eout and (not case.stderr or nerr == eerr)
    if case.expect_ok and (any(ns) or not nout):
        print(f"FAIL {case.name}: the native run itself failed (status {ns}): {nerr[-500:]!r}")
        return False
    print(f"{'ok  ' if ok else 'FAIL'} {case.name}: status {ns}, {len(nout)} bytes of stdout, {dt:.2f} s",
          flush=True)
    if not ok:
        if ns != es:
            print(f"    status native {ns} van-user {es}")
        if nout != eout:
            show_diff("stdout", nout, eout)
        if case.stderr and nerr != eerr:
            show_diff("stderr", nerr, eerr)
        if eerr and not case.stderr:
            print("    van-user stderr: " + eerr.decode("utf-8", "replace")[-2000:])
    return ok


def base_env(scratch: Path) -> dict[str, str]:
    return {"PATH": "/usr/bin:/bin", "LC_ALL": "C", "TZ": "UTC", "HOME": str(scratch)}


# ---- suites -------------------------------------------------------------------------------

def static_cases(args, scratch: Path) -> list[Case]:
    g = args.guest_dir
    env = base_env(scratch)
    cases = []

    def both(name, prog, *argv, cwd=scratch, expect_ok=True):
        cases.append(Case(name,
                          [Run([str(g / prog), *argv], cwd, env)],
                          [Run([args.van_user, *args.van_user_arg, str(g / prog), *argv], cwd, env)], expect_ok=expect_ok))

    for prog in sorted(p.name for p in g.iterdir() if p.name.startswith("harness_guest_")):
        if prog in ("harness_guest_sysprobe", "harness_guest_bench"):
            continue
        both(prog.removeprefix("harness_guest_"), prog)
    both("bench", "harness_guest_bench", "30")
    for which in ("native", "engine"):
        (scratch / which).mkdir(exist_ok=True)
    probe = "harness_guest_sysprobe"
    cases.append(Case("sysprobe",
                      [Run([str(g / probe), str(scratch / "native")], scratch, env)],
                      [Run([args.van_user, *args.van_user_arg, str(g / probe), str(scratch / "engine")], scratch, env)]))
    # Death by signal (abort): the same terminating signal.
    both("sysprobe-abort", probe, "abort", expect_ok=False)
    cases.append(Case("pipe-seq", [Run([str(g / "harness_guest_arith")], scratch, env),
                                   Run(["/usr/bin/wc", "-c"], scratch, env)],
                      [Run([args.van_user, *args.van_user_arg, str(g / "harness_guest_arith")], scratch, env),
                       Run(["/usr/bin/wc", "-c"], scratch, env)]))
    return cases


def make_data(scratch: Path) -> None:
    rng = random.Random(1234)
    words = ["".join(rng.choice("abcdefghijklmnopqrstuvwxyz") for _ in range(rng.randint(1, 12)))
             for _ in range(20000)]
    (scratch / "words.txt").write_text("\n".join(words) + "\n")
    (scratch / "nums.txt").write_text("\n".join(f"{rng.randint(-10**6, 10**6)} {rng.random():.6f}"
                                                for _ in range(20000)) + "\n")
    (scratch / "data.bin").write_bytes(bytes(rng.getrandbits(8) for _ in range(1 << 20)))
    tree = scratch / "tree"
    if tree.exists():
        shutil.rmtree(tree)
    for i in range(30):
        d = tree / f"d{i % 5}" / f"e{i % 3}"
        d.mkdir(parents=True, exist_ok=True)
        (d / f"f{i}.txt").write_text(f"file {i}\n" * (i + 1))


def busybox_cases(args, scratch: Path) -> list[Case]:
    make_data(scratch)
    env = base_env(scratch)
    bb = args.busybox
    cases = []

    def applet(name, *argv, stdin=None, stderr=True):
        cases.append(Case(name, [Run([bb, *argv], scratch, env)],
                          [Run([args.van_user, *args.van_user_arg, bb, *argv], scratch, env)], stdin=stdin, stderr=stderr))

    applet("echo", "echo", "hello", "from", "busybox")
    applet("sha256sum", "sha256sum", "data.bin", "words.txt")
    applet("md5sum", "md5sum", "data.bin", "nums.txt")
    applet("sha1sum", "sha1sum", "data.bin")
    applet("sha512sum", "sha512sum", "data.bin")
    applet("sort", "sort", "words.txt")
    applet("sort-n", "sort", "-n", "-r", "nums.txt")
    applet("sort-u-k2", "sort", "-u", "-k2,2", "nums.txt")
    applet("awk-sum", "awk", "{s+=$1; t+=$2} END {printf \"%d %.6f %d\\n\", s, t, NR}", "nums.txt")
    applet("awk-fmt", "awk", "BEGIN {for (i=1;i<=50;i++) printf \"%5.2f %e %x %s\\n\", i/7, i*1e10/3, i*i, i%3}")
    applet("awk-words", "awk", "{n[length($0)]++} END {for (k in n) print k, n[k]}", "words.txt")
    applet("sed", "sed", "-e", "s/a/A/g", "-e", "/^z/d", "-e", "s/\\(b\\)\\(c\\)/\\2\\1/", "words.txt")
    applet("tr-wc", "tr", "a-m", "n-z", stdin=(scratch / "words.txt").read_bytes())
    applet("wc", "wc", "words.txt", "nums.txt", "data.bin")
    applet("uniq-c", "uniq", "-c", stdin=b"a\na\nb\nc\nc\nc\n")
    applet("od", "od", "-A", "x", "-t", "x1", "-N", "4096", "data.bin")
    applet("cut", "cut", "-d", " ", "-f", "2", "nums.txt")
    applet("seq", "seq", "1", "3", "100000")
    applet("factor", "factor", "600851475143", "9999999967", "99999999999973")
    applet("expr", "expr", "123456789", "*", "987")
    applet("ls-l-tree", "ls", "-lR", "--full-time", "tree")
    applet("find", "find", "tree", "-name", "*.txt", "-size", "-1k")
    applet("du", "du", "-a", "tree")
    applet("dc", "dc", "-e", "2 64 ^ 1 - p 7 k 2 v p")
    applet("gzip-roundtrip", "sh", "-c", "gzip -9 -c data.bin | sha256sum; gzip -c words.txt | gzip -d | md5sum")
    applet("bzip2", "sh", "-c", "bzip2 -c words.txt | sha256sum")
    applet("sh-pipeline", "sh", "-c",
           "for i in 1 2 3 4 5; do echo line $i; done | sort -r | head -3; echo $((6*7)); "
           "x=$(seq 10 | tail -1); echo got $x; cat words.txt | wc -l")
    applet("xargs", "sh", "-c", "seq 1 20 | xargs -n 4 echo")
    if args.sysroot:
        root = Path(args.sysroot)
        for sub in ("system", "system/etc", "apex/com.android.runtime/lib64"):
            if (root / sub).is_dir():
                applet(f"ls-sysroot-{sub.replace('/', '-')}", "ls", "-l", str(root / sub))
        applet("find-sysroot-etc", "sh", "-c", f"find {root / 'system/etc'} -type f | sort | head -200")
    return cases


def android_cases(args, scratch: Path) -> list[Case]:
    root = Path(args.sysroot).resolve()
    linker = root / "apex/com.android.runtime/bin/linker64"
    toybox = root / "system/bin/toybox"
    libpath = ":".join(str(root / p) for p in ("apex/com.android.runtime/lib64/bionic", "system/lib64",
                                                 "apex/com.android.runtime/lib64"))
    # The environment of Android's init.environ.rc: guest paths under van-user,
    # the same directories through host paths natively.
    android_env = {"ANDROID_ROOT": "/system", "ANDROID_DATA": "/data", "ANDROID_ART_ROOT": "/apex/com.android.art",
                   "ANDROID_I18N_ROOT": "/apex/com.android.i18n", "ANDROID_TZDATA_ROOT": "/apex/com.android.tzdata"}
    libpath += ":" + ":".join(str(root / p) for p in ("apex/com.android.art/lib64", "apex/com.android.i18n/lib64"))
    nenv = {"PATH": "/system/bin", "TZ": "UTC", "LD_LIBRARY_PATH": libpath,
            **{k: str(root / v.lstrip("/")) if v != "/data" else v for k, v in android_env.items()}}
    # linkerconfig output is absent (no init), so the default namespace needs the APEX library paths.
    eenv = {"PATH": "/system/bin", "TZ": "UTC", "LD_LIBRARY_PATH": "/apex/com.android.art/lib64:/apex/com.android.i18n/lib64",
            **android_env}
    # bionic opens tzdata at fixed /apex and /system paths, which only the
    # van-user run can see; natively it warns once and falls back to UTC.
    tz_noise = b"__bionic_open_tzdata: couldn't find any tzdata"
    cases = []

    def stage_n(argv, prog=None):
        return Run([str(linker), str(root / (prog or "/system/bin/toybox").lstrip("/")), *argv], root, nenv)

    def stage_e(argv, prog="/system/bin/toybox"):
        return Run([args.van_user, *args.van_user_arg, "--sysroot", str(root), "--cwd", "/", prog, *argv], root, eenv)

    def toy(name, *argv, stdin=None):
        cases.append(Case(name, [stage_n(argv)], [stage_e(argv)], stdin=stdin, native_noise=tz_noise))

    def pipe(name, *cmds):
        cases.append(Case(name, [stage_n(c) for c in cmds], [stage_e(c) for c in cmds], native_noise=tz_noise))

    # Paths are relative to the root, so both runs print the same names.
    toy("toybox-uname-a", "uname", "-a")
    toy("toybox-ls-l-system", "ls", "-l", "system")
    toy("toybox-sha256sum", "sha256sum", "system/build.prop")
    pipe("toybox-seq-wc", ("seq", "1", "100000"), ("wc",))
    toy("toybox-md5sum", "md5sum", "system/build.prop", "system/bin/toybox")
    toy("toybox-sha1sum-lib", "sha1sum", "system/lib64/libc++.so")
    toy("toybox-sha512sum", "sha512sum", "system/lib64/libc++.so")
    toy("toybox-ls-lR-etc", "ls", "-lR", "system/etc/init")
    toy("toybox-sort", "sort", "system/build.prop")
    toy("toybox-sed", "sed", "-n", "s/^ro\\.\\([a-z.]*\\)=.*/\\1/p", "system/build.prop")
    toy("toybox-grep", "grep", "-c", "ro.", "system/build.prop")
    toy("toybox-xxd", "xxd", "-l", "512", "system/bin/toybox")
    toy("toybox-od", "od", "-A", "x", "-t", "x4", "-N", "1024", "system/lib64/libc++.so")
    toy("toybox-find", "find", "system/etc", "-name", "*.xml")
    toy("toybox-wc", "wc", "system/build.prop", "system/etc/init/hw/init.rc")
    toy("toybox-cksum", "cksum", "system/bin/toybox")
    toy("toybox-readelf", "readelf", "-hld", "system/bin/toybox")
    toy("toybox-file", "file", "system/bin/toybox", "system/build.prop", "system/lib64/libc++.so")
    toy("toybox-date", "date", "-u", "-d", "@1234567890")
    toy("toybox-cal", "cal", "2", "2024")
    toy("toybox-stat", "stat", "-c", "%n %s %F %a", "system/build.prop", "system/bin")
    toy("toybox-expr-printf", "printf", "%d %x %s %5.2f\\n", "42", "255", "str", "3.14159")
    toy("toybox-gzip", "gzip", "-c", "system/build.prop")
    toy("toybox-base64", "base64", "system/build.prop")
    pipe("toybox-cat-sha256", ("cat", "system/bin/toybox"), ("sha256sum",))
    pipe("toybox-tar-sha256", ("tar", "-cf", "-", "system/etc/init"), ("sha256sum",))
    pipe("toybox-gzip-roundtrip", ("gzip", "-c", "system/lib64/libc++.so"), ("gunzip", "-c"), ("md5sum",))
    # Other single-threaded programs of the image: bzip2, sqlite3 (with ICU
    # and libc++), unzip (libziparchive), e2fsck (e2fsprogs) on an APEX
    # payload given as /proc/self/fd/0, and ART's dexdump disassembling a jar.
    def prog(name, path, *argv, stdin=None, stderr=True):
        cases.append(Case(name, [stage_n(list(argv), path)], [stage_e(list(argv), path)], stdin=stdin,
                          stderr=stderr, native_noise=tz_noise))

    cases.append(Case("bzip2", [stage_n(["-c", "system/build.prop"], "/system/bin/bzip2"),
                                stage_n(["sha256sum"])],
                      [stage_e(["-c", "system/build.prop"], "/system/bin/bzip2"), stage_e(["sha256sum"])],
                      native_noise=tz_noise))
    prog("sqlite3", "/system/bin/sqlite3", ":memory:",
         "create table t(a, b, c); "
         "with recursive n(x) as (select 1 union all select x + 1 from n where x < 20000) "
         "insert into t select x, x * x % 1009, printf('row %08d', x) from n; "
         "create index tb on t(b); "
         "select count(*), sum(b), avg(a), max(c), total(a * 0.5) from t where b between 100 and 700; "
         "select b, count(*) from t group by b order by count(*) desc, b limit 5; "
         "select upper('straße'), lower('ÄÖÜ'), length('日本語'), printf('%.6e', 1.0 / 3), hex(zeroblob(4));")
    prog("unzip-l", "/system/bin/unzip", "-l", "system/apex/com.android.tzdata.apex")
    payload = scratch / "art_payload.img"
    with zipfile.ZipFile(root / "system/apex/com.android.art.apex") as z:
        payload.write_bytes(z.read("apex_payload.img"))
    prog("e2fsck-apex-payload", "/system/bin/e2fsck", "-fn", "/proc/self/fd/0", stdin=payload)
    # stderr carries a timestamped cutils-trace message; stdout is compared.
    prog("dexdump-ext-jar", "/apex/com.android.art/bin/dexdump", "-d", "system/framework/ext.jar", stderr=False)
    # mksh (the image's /system/bin/sh) forks and execs toybox applets under
    # van-user; natively it cannot run without the root, so the text is the oracle.
    cases.append(Case("mksh-pipeline", [], [stage_e(
        ["-c", "seq 1 2000 | sort -rn | head -3; echo $((6 * 7)); x=$(seq 10 | tail -1); echo got $x; "
               "ls /system/bin/toybox"], prog="/system/bin/sh")],
        expected=b"2000\n1999\n1998\n42\ngot 10\n/system/bin/toybox\n"))
    return cases


def bench(args, scratch: Path) -> int:
    prog = str(args.guest_dir / "harness_guest_bench")
    iters = str(args.bench_iters)
    env = base_env(scratch)

    def best(argv) -> tuple[float, bytes]:
        times = []
        out = b""
        for _ in range(args.repeat):
            t0 = time.monotonic()
            r = subprocess.run(argv, env=env, cwd=scratch, capture_output=True, timeout=TIMEOUT,
                               stdin=subprocess.DEVNULL)
            times.append(time.monotonic() - t0)
            if r.returncode != 0:
                print(f"FAIL {' '.join(argv)}: status {r.returncode}\n{r.stderr.decode(errors='replace')}")
                sys.exit(1)
            out = r.stdout
        return min(times), out

    tn, on = best([prog, iters])
    te, oe = best([args.van_user, *args.van_user_arg, prog, iters])
    ok = on == oe
    print(f"{'ok  ' if ok else 'FAIL'} bench {iters} iterations: native {tn:.3f} s, van-user {te:.3f} s, "
          f"ratio {te / tn:.1f}x ({on.decode().strip()})")
    return 0 if ok else 1


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--van-user", required=True)
    ap.add_argument("--suite", choices=("static", "busybox", "android", "bench"), required=True)
    ap.add_argument("--guest-dir", type=Path)
    ap.add_argument("--busybox")
    ap.add_argument("--sysroot")
    ap.add_argument("--case", action="append", help="run only these cases")
    ap.add_argument("--van-user-arg", action="append", default=[],
                    help="extra van-user option for every engine run (e.g. --max-block=1)")
    ap.add_argument("--bench-iters", type=int, default=3000)
    ap.add_argument("--repeat", type=int, default=3)
    args = ap.parse_args()
    scratch = Path(os.environ.get("VAN_TEST_SCRATCH") or "/tmp/van-user-compare")
    scratch.mkdir(parents=True, exist_ok=True)
    args.van_user = str(Path(args.van_user).resolve())
    if args.guest_dir:
        args.guest_dir = args.guest_dir.resolve()
    if args.busybox:
        args.busybox = str(Path(args.busybox).resolve())
    if args.sysroot:
        args.sysroot = str(Path(args.sysroot).resolve())

    if args.suite == "bench":
        return bench(args, scratch)
    if args.suite == "static":
        cases = static_cases(args, scratch)
    elif args.suite == "busybox":
        cases = busybox_cases(args, scratch)
    else:
        cases = android_cases(args, scratch)
    if args.case:
        cases = [c for c in cases if c.name in args.case]
    failed = [c.name for c in cases if not compare(c)]
    print(f"{len(cases)} cases, {len(failed)} failed{': ' + ' '.join(failed) if failed else ''}")
    return 1 if failed or not cases else 0


if __name__ == "__main__":
    sys.exit(main())

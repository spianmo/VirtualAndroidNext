#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Tooling test of the kernel scripts that need no kernel tree.

export-series.py and verify-series.py run against a small synthetic work
repository (with its own source.env), check-config.py against fixture
Kconfig files, fragments and .config files, and check-cpu-profile.py
against the repository and a copy with one value changed. Each case
expects a status and, for failures, a message. Needs git and python3;
works in $VAN_TEST_SCRATCH (or a temporary directory).
"""
from __future__ import annotations

import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

KROOT = Path(__file__).resolve().parents[1]
ROOT = KROOT.parent
SCRIPTS = KROOT / "scripts"
NAME = "Test Kernel"
EMAIL = "kernel@example.invalid"
FIXED_DATE = "2026-01-01T12:00:00+0000"
failures = 0


def env_for_git(extra: dict | None = None) -> dict:
    env = {k: v for k, v in os.environ.items() if not k.startswith("GIT_")}
    env.update(LC_ALL="C", GIT_CONFIG_NOSYSTEM="1", GIT_CONFIG_GLOBAL=os.devnull,
               GIT_AUTHOR_NAME=NAME, GIT_AUTHOR_EMAIL=EMAIL,
               GIT_COMMITTER_NAME=NAME, GIT_COMMITTER_EMAIL=EMAIL,
               GIT_AUTHOR_DATE=FIXED_DATE, GIT_COMMITTER_DATE=FIXED_DATE)
    env.update(extra or {})
    return env


def git(repo: Path, *args: str, extra: dict | None = None) -> str:
    return subprocess.run(["git", "-C", str(repo), *args], check=True,
                          capture_output=True, text=True, stdin=subprocess.DEVNULL,
                          env=env_for_git(extra), timeout=120).stdout


def script(name: str, *args: str) -> subprocess.CompletedProcess:
    return subprocess.run([sys.executable, "-I", "-B", str(SCRIPTS / name), *args],
                          capture_output=True, text=True, stdin=subprocess.DEVNULL,
                          env=env_for_git(), timeout=300)


def expect(case: str, proc: subprocess.CompletedProcess, status: int,
           message: str = "") -> None:
    global failures
    out = proc.stdout + proc.stderr
    ok = proc.returncode == status and message in out
    print(f"{'ok' if ok else 'FAIL'}: {case}")
    if not ok:
        failures += 1
        print(f"  status {proc.returncode}, want {status}; want message {message!r}")
        print("  " + out.strip().replace("\n", "\n  "))


def write(path: Path, text: str) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(text, encoding="utf-8")


def make_repo(tmp: Path) -> tuple[Path, Path]:
    """A work repository at tag base plus its source.env."""
    repo = tmp / "repo"
    repo.mkdir()
    git(repo, "init", "-q")
    write(repo / "Makefile", "all:\n")
    write(repo / "lib" / "a.c", "int a;\n")
    git(repo, "add", "-A")
    git(repo, "commit", "-q", "-m", "Linux v0.0")
    git(repo, "tag", "base")
    tree = git(repo, "rev-parse", "HEAD^{tree}").strip()
    env = tmp / "source.env"
    write(env, f'KERNEL_TAG=v0.0\nKERNEL_TARBALL=linux-0.0.tar.xz\n'
               f'KERNEL_BASE_TREE={tree}\nKERNEL_PATCH_AUTHOR_NAME="{NAME}"\n'
               f'KERNEL_PATCH_AUTHOR_EMAIL={EMAIL}\n')
    return repo, env


def commit_file(repo: Path, path: str, text: str, subject: str,
                extra: dict | None = None) -> None:
    write(repo / path, text)
    git(repo, "add", "-A")
    git(repo, "commit", "-q", "-m", subject, extra=extra)


def series_cases(tmp: Path) -> None:
    repo, env = make_repo(tmp)
    out = tmp / "patches"
    commit_file(repo, "lib/b.c", "// SPDX-License-Identifier: GPL-2.0-only\nint b;\n",
                "lib: add b")
    commit_file(repo, "lib/a.c", "int a = 1;\n", "lib: initialise a")
    expect("export a clean series",
           script("export-series.py", "--src", str(repo), "--out", str(out),
                  "--source-env", str(env)), 0, "2 patches")
    expect("verify it offline",
           script("verify-series.py", "--patches", str(out), "--source-env", str(env)),
           0, "2 patches ok (offline)")
    expect("verify it by a worktree replay",
           script("verify-series.py", "--patches", str(out), "--source-env", str(env),
                  "--src", str(repo)), 0, "2 patches ok (worktree replay)")

    # Offline checks on edited copies of the export
    def edited(case: str, name: str, old: str, new: str, message: str) -> None:
        copy = tmp / f"patches-{len(list(tmp.iterdir()))}"
        shutil.copytree(out, copy)
        path = copy / name
        text = path.read_text(encoding="utf-8")
        assert old in text, (case, old)
        path.write_text(text.replace(old, new, 1), encoding="utf-8")
        expect(case, script("verify-series.py", "--patches", str(copy),
                            "--source-env", str(env)), 1, message)

    first = "lib-add-b.patch"
    edited("verify: another author", first, f"From: {NAME} <{EMAIL}>",
           "From: Somebody Else <else@example.invalid>", "author is not")
    edited("verify: a date outside +0000", first, " +0000\n", " +0800\n",
           "Date is not in +0000")
    edited("verify: a new file without SPDX", first,
           "+// SPDX-License-Identifier: GPL-2.0-only\n", "+// no licence\n", "lacks")
    edited("verify: a subject that differs", first, "Subject: [PATCH] lib: add b",
           "Subject: [PATCH] lib: add c", "subject differs")
    edited("verify: a patch that is not a zero-commit export", first,
           "From 0000000000000000000000000000000000000000 ",
           "From 1111111111111111111111111111111111111111 ", "not a --zero-commit export")
    stray = tmp / "patches-stray"
    shutil.copytree(out, stray)
    write(stray / "extra.patch", "")
    expect("verify: a patch missing from series.tsv",
           script("verify-series.py", "--patches", str(stray), "--source-env", str(env)),
           1, "extra.patch is not in series.tsv")

    # Export refusals, each from a fresh repository
    def refused(case: str, setup, message: str) -> None:
        sub = tmp / f"case-{len(list(tmp.iterdir()))}"
        sub.mkdir()
        r, e = make_repo(sub)
        setup(r)
        expect(case, script("export-series.py", "--src", str(r), "--out", str(sub / "out"),
                            "--source-env", str(e)), 1, message)

    refused("export: a new file without SPDX",
            lambda r: commit_file(r, "lib/c.c", "int c;\n", "lib: add c"), "lacks")
    refused("export: another author",
            lambda r: commit_file(r, "lib/c.c", "int c;\n", "lib: change c",
                                  {"GIT_AUTHOR_NAME": "Somebody Else"}), "author Somebody Else")
    refused("export: another committer",
            lambda r: commit_file(r, "lib/a.c", "int a = 2;\n", "lib: change a",
                                  {"GIT_COMMITTER_EMAIL": "else@example.invalid"}),
            "committer")
    refused("export: an author date outside +0000",
            lambda r: commit_file(r, "lib/a.c", "int a = 3;\n", "lib: change a",
                                  {"GIT_AUTHOR_DATE": "2026-01-01T12:00:00+0800"}),
            "not +0000")
    refused("export: two commits with one name",
            lambda r: (commit_file(r, "lib/a.c", "int a = 4;\n", "lib: change a"),
                       commit_file(r, "lib/a.c", "int a = 5;\n", "lib: change a!")),
            "two commits are named lib-change-a.patch")
    refused("export: uncommitted changes",
            lambda r: (commit_file(r, "lib/a.c", "int a = 6;\n", "lib: change a"),
                       write(r / "lib" / "a.c", "int a = 7;\n")),
            "uncommitted changes")
    refused("export: nothing after base", lambda r: None, "no commits after base")


def config_cases(tmp: Path) -> None:
    src = tmp / "ksrc"
    write(src / "Kconfig", "config FOO\n\tbool\nconfig BAR\n\tbool\nconfig BAZ\n\tbool\n"
                           "menuconfig PEND\n\tbool \"pending\"\n")
    config = tmp / "config"
    write(config, "CONFIG_FOO=y\n# CONFIG_BAR is not set\nCONFIG_PEND=y\n")

    def run(case: str, frag: str, status: int, message: str) -> None:
        path = tmp / f"frag-{len(list(tmp.iterdir()))}"
        write(path, frag)
        expect(case, script("check-config.py", "--src", str(src), "--config", str(config),
                            str(path)), status, message)

    run("check-config: every line holds", "CONFIG_FOO=y\n# CONFIG_BAR is not set\n"
        "# CONFIG_BAZ is not set\n# pending: CONFIG_GONE=y  not in this tree\n",
        0, "3 options checked, 0 mismatches, 1 pending")
    run("check-config: a pending option is reported as absent",
        "# pending: CONFIG_GONE=y  not in this tree\n", 0, "CONFIG_GONE=y: absent upstream")
    run("check-config: a value that did not take", "CONFIG_BAZ=y\n", 1, "CONFIG_BAZ=y: got n")
    run("check-config: an option that is not set", "# CONFIG_FOO is not set\n", 1,
        "CONFIG_FOO=n: got y")
    run("check-config: an unknown symbol", "CONFIG_NOPE=y\n", 1, "no such Kconfig symbol")
    run("check-config: a pending option that is now enabled",
        "# pending: CONFIG_PEND=y  needs SMP\n", 1, "is now enabled")


def cpu_profile_cases(tmp: Path) -> None:
    expect("check-cpu-profile: the repository agrees",
           script("check-cpu-profile.py", "--root", str(ROOT)), 0, "agree in 4 places")
    copy = tmp / "root"
    for rel in ("engine/include/van/cpu_profile.h", "kernel/config/common.fragment",
                "kernel/tests/init.sh"):
        (copy / rel).parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(ROOT / rel, copy / rel)
    shutil.copytree(KROOT / "patches", copy / "kernel/patches")
    frag = copy / "kernel/config/common.fragment"
    frag.write_text(frag.read_text(encoding="utf-8").replace(
        "CONFIG_UML_ARM64_ELF_HWCAP=0x", "CONFIG_UML_ARM64_ELF_HWCAP=0x1", 1), encoding="utf-8")
    expect("check-cpu-profile: a fragment that differs",
           script("check-cpu-profile.py", "--root", str(copy)), 1,
           "kernel/config/common.fragment: HWCAP")


def main() -> int:
    if shutil.which("git") is None:
        print("test_kernel_scripts: git is required", file=sys.stderr)
        return 1
    base = os.environ.get("VAN_TEST_SCRATCH")
    if base:
        Path(base).mkdir(parents=True, exist_ok=True)
    tmp = Path(tempfile.mkdtemp(prefix="kernel-scripts-", dir=base or None))
    try:
        for cases in (series_cases, config_cases, cpu_profile_cases):
            sub = tmp / cases.__name__
            sub.mkdir()
            cases(sub)
    finally:
        shutil.rmtree(tmp, ignore_errors=True)
    print(f"test_kernel_scripts: {failures} failures")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())

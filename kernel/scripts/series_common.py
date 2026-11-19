# SPDX-License-Identifier: GPL-2.0-or-later
"""Rules of the kernel patch series, shared by export-series.py and
verify-series.py (loaded by path, so both run under python3 -I).

A patch of the series is a `git format-patch --zero-commit` export of one
topic commit: its file name derives from the subject, its author is the
neutral identity of kernel/source.env with a +0000 date, and every file it
adds carries SPDX_NEW_FILE in its first three lines.
"""
from __future__ import annotations

import os
import re
import subprocess
from pathlib import Path

KROOT = Path(__file__).resolve().parents[1]
SPDX_NEW_FILE = "SPDX-License-Identifier: GPL-2.0-only"
ZERO_FROM = "From 0000000000000000000000000000000000000000 "
# Long enough for a kernel-sized git operation on a loaded server.
GIT_TIMEOUT = 900


def run(*cmd: str, cwd: Path | None = None, env: dict | None = None,
        timeout: int = GIT_TIMEOUT) -> str:
    full_env = dict(os.environ, LC_ALL="C", GIT_CONFIG_NOSYSTEM="1")
    if env:
        full_env.update(env)
    return subprocess.run(list(cmd), cwd=cwd, check=True, capture_output=True,
                          text=True, stdin=subprocess.DEVNULL, env=full_env,
                          timeout=timeout).stdout


def source_env(path: Path | None = None) -> dict[str, str]:
    values = {}
    path = path or KROOT / "source.env"
    for line in path.read_text(encoding="utf-8").splitlines():
        m = re.match(r'^([A-Z0-9_]+)=(.*)$', line)
        if m:
            values[m.group(1)] = m.group(2).strip('"')
    return values


def identity(env: dict[str, str]) -> str:
    """The neutral "Name <email>" of the series."""
    return f"{env.get('KERNEL_PATCH_AUTHOR_NAME')} <{env.get('KERNEL_PATCH_AUTHOR_EMAIL')}>"


def slug(subject: str) -> str:
    s = re.sub(r"[^a-z0-9]+", "-", subject.lower()).strip("-")
    return s[:64].rstrip("-")


def read_series(patches: Path) -> tuple[str, list[tuple[str, str, str]]]:
    base_tree = ""
    rows = []
    for line in (patches / "series.tsv").read_text(encoding="utf-8").splitlines():
        if not line or line.startswith("#") or line.startswith("patch\t"):
            continue
        name, tree, subject = line.split("\t", 2)
        if name == "-":
            base_tree = tree
        else:
            rows.append((name, tree, subject))
    return base_tree, rows


def _headers(text: str) -> list[str]:
    """The mail header lines of a patch, continuation lines joined."""
    out: list[str] = []
    for line in text.splitlines()[1:]:
        if not line:
            break
        if line.startswith((" ", "\t")) and out:
            out[-1] += line
        else:
            out.append(line)
    return out


def patch_subject(text: str) -> str:
    for line in _headers(text):
        if line.startswith("Subject: "):
            return re.sub(r"^\[PATCH[^\]]*\]\s*", "", line[len("Subject: "):])
    return ""


def new_files_without_spdx(text: str) -> list[str]:
    bad = []
    lines = text.splitlines()
    for i, line in enumerate(lines):
        if not line.startswith("diff --git "):
            continue
        if i + 1 >= len(lines) or not lines[i + 1].startswith("new file mode"):
            continue
        path = line.split(" b/", 1)[1]
        added = []
        for body in lines[i + 2:]:
            if body.startswith("diff --git "):
                break
            if body.startswith("+") and not body.startswith("+++"):
                added.append(body[1:])
                if len(added) == 3:
                    break
        if not any(SPDX_NEW_FILE in a for a in added):
            bad.append(path)
    return bad


def patch_problems(name: str, text: str, subject: str,
                   env: dict[str, str]) -> list[str]:
    """Everything wrong with one exported patch."""
    errors = []
    headers = _headers(text)
    if not text.startswith(ZERO_FROM):
        errors.append(f"{name}: not a --zero-commit export")
    if f"From: {identity(env)}" not in headers:
        errors.append(f"{name}: author is not {identity(env)}")
    dates = [h for h in headers if h.startswith("Date: ")]
    if len(dates) != 1 or not dates[0].endswith(" +0000"):
        errors.append(f"{name}: Date is not in +0000")
    if patch_subject(text) != subject:
        errors.append(f"{name}: subject differs from series.tsv")
    if slug(subject) + ".patch" != name:
        errors.append(f"{name}: file name does not derive from the subject")
    for bad in new_files_without_spdx(text):
        errors.append(f"{name}: new file {bad} lacks '{SPDX_NEW_FILE}'")
    return errors

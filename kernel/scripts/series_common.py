# SPDX-License-Identifier: GPL-2.0-or-later
"""Rules of the kernel patch series, shared by export-series.py and
verify-series.py (loaded by path, so both run under python3 -I).

A patch of the series is a `git format-patch --zero-commit` export of one
topic commit: its file name derives from the subject, its author is the
neutral identity of kernel/source.env with a +0000 date, and every file it
adds carries an SPDX identifier in its first three lines: SPDX_NEW_FILE, or
for a file imported from Linux or the Android common kernel its upstream
identifier, one of SPDX_IMPORTED, which only a file that a "Take <paths>
from ..." paragraph of the commit message names may carry. No added line of
a C or assembly file names x18 or w18 outside a comment (AGENTS.md: Darwin
reserves x18; the flag -ffixed-x18 in a Makefile is not code).
"""
from __future__ import annotations

import os
import re
import subprocess
from pathlib import Path

KROOT = Path(__file__).resolve().parents[1]
SPDX_TAG = "SPDX-License-Identifier:"
SPDX_NEW_FILE = f"{SPDX_TAG} GPL-2.0-only"
# Upstream identifiers that files imported from Linux or the Android common
# kernel keep (the licence of the series' own new files is GPL-2.0-only)
SPDX_IMPORTED = ("GPL-2.0", "GPL-2.0+", "GPL-2.0 OR Apache-2.0",
                 "LGPL-2.0+ WITH Linux-syscall-note")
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


def spdx_expr(line: str) -> str | None:
    """The SPDX expression of a line, or None."""
    if SPDX_TAG not in line:
        return None
    expr = line.split(SPDX_TAG, 1)[1].strip()
    if expr.endswith("*/"):
        expr = expr[:-2].strip()
    return expr


def spdx_ok(line: str) -> bool:
    """A line holding SPDX_NEW_FILE or an identifier of SPDX_IMPORTED."""
    expr = spdx_expr(line)
    return expr == "GPL-2.0-only" or expr in SPDX_IMPORTED


def message_body(text: str) -> str:
    """The commit message of a patch, without its subject."""
    lines = text.splitlines()
    try:
        start = lines.index("", 1) + 1
    except ValueError:
        return ""
    end = lines.index("---", start) if "---" in lines[start:] else len(lines)
    return "\n".join(lines[start:end])


def taken_paths(text: str) -> set[str]:
    """The paths that the "Take <paths> from ..." paragraphs of a patch's
    commit message name (a {a,b} group stands for each of its names)."""
    paths: set[str] = set()
    for para in re.split(r"\n\s*\n", message_body(text)):
        if not para.lstrip().startswith("Take "):
            continue
        for tok in para.split():
            tok = tok.strip("(),.:;")
            if "/" not in tok:
                continue
            m = re.fullmatch(r"(.*?)\{([^}]*)\}(.*)", tok)
            names = [m.group(1) + alt + m.group(3) for alt in m.group(2).split(",")] \
                if m else [tok]
            paths.update(n.strip("(),.:;") for n in names)
    return paths


def new_file_spdx_problems(text: str) -> list[str]:
    """New files without an accepted SPDX identifier, and new files with an
    imported identifier that the commit message does not take."""
    bad = []
    taken = None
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
        exprs = [spdx_expr(a) for a in added if spdx_ok(a)]
        if not exprs:
            bad.append(f"new file {path} lacks '{SPDX_NEW_FILE}' (or the upstream "
                       f"identifier of an imported file: {', '.join(SPDX_IMPORTED)})")
            continue
        if exprs[0] != "GPL-2.0-only":
            if taken is None:
                taken = taken_paths(text)
            if path not in taken:
                bad.append(f"new file {path} has the imported identifier {exprs[0]}, but "
                           f"no 'Take <paths> from ...' paragraph of the commit message "
                           f"names it")
    return bad


# x18 (AGENTS.md): C and assembly files, comments removed
X18_SUFFIXES = (".c", ".h", ".S", ".s")
X18_TOKEN = re.compile(r"(?<![A-Za-z0-9_])[xw]18(?![A-Za-z0-9_])")


def _strip_comments(text: str) -> str:
    """C comments; AArch64 assembly has the same ones ("//" and "/* */")."""
    def blank(m: re.Match) -> str:
        return re.sub(r"[^\n]", " ", m.group(0))
    text = re.sub(r"/\*.*?\*/", blank, text, flags=re.S)
    return re.sub(r"//[^\n]*", blank, text)


def x18_uses(text: str) -> list[str]:
    """Added lines of C and assembly files that name x18 or w18 outside a
    comment. Each hunk is read as its new text (context and added lines),
    so a comment that spans lines is recognised within the hunk."""
    bad: list[str] = []
    path = ""
    hunk: list[tuple[str, bool]] = []
    in_header = False

    def flush() -> None:
        if path.endswith(X18_SUFFIXES) and any(added for _, added in hunk):
            code = _strip_comments("\n".join(t for t, _ in hunk))
            for (orig, added), line in zip(hunk, code.split("\n")):
                m = X18_TOKEN.search(line)
                if added and m:
                    bad.append(f"{path}: an added line names {m.group(0)}: {orig.strip()}")
        hunk.clear()

    for line in text.splitlines():
        if line.startswith("diff --git "):
            flush()
            path = line.split(" b/", 1)[1]
            in_header = True
        elif line.startswith("@@") and path:
            flush()
            in_header = False
        elif path and not in_header:
            if line.startswith("+"):
                hunk.append((line[1:], True))
            elif line.startswith(" "):
                hunk.append((line[1:], False))
            elif not line.startswith(("-", "\\")):
                flush()
                path = ""
    flush()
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
    for bad in new_file_spdx_problems(text):
        errors.append(f"{name}: {bad}")
    for bad in x18_uses(text):
        errors.append(f"{name}: {bad}")
    return errors

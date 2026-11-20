#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Export the topic commits of the kernel work repository as the patch series.

Every commit in base..HEAD becomes one git-format-patch file (--zero-commit
--no-numbered --full-index, no signature, no rename detection), named after
its subject, in kernel/patches/. kernel/patches/series.tsv lists the patches
in order with the tree hash after each one; its last tree is the expected
final tree. Patches that are no longer in the series are removed.

The work repository must be clean, linear on top of the tag "base", and
base must have the tree recorded in kernel/source.env. Every commit must
have the neutral identity of source.env as author and committer, with an
author date in +0000, and every file it adds must carry
"SPDX-License-Identifier: GPL-2.0-only", or its upstream identifier when it
is imported from Linux or the Android common kernel (the rules of
series_common.py, which verify-series.py applies to the result).
"""
from __future__ import annotations

import argparse
import importlib.util
import sys
from pathlib import Path


def _load_common():
    path = Path(__file__).resolve().with_name("series_common.py")
    spec = importlib.util.spec_from_file_location("series_common", path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


common = _load_common()

# git settings that change format-patch output
GIT_FIXED = [
    "-c", "diff.noprefix=false", "-c", "diff.mnemonicPrefix=false",
    "-c", "diff.relative=false", "-c", "diff.suppressBlankEmpty=false",
    "-c", "diff.algorithm=myers", "-c", "diff.indentHeuristic=true",
    "-c", "core.quotePath=true", "-c", "format.signature=",
    "-c", "format.headers=", "-c", "color.ui=false",
]


def git(repo: Path, *args: str) -> str:
    return common.run("git", "-C", str(repo), *GIT_FIXED, *args)


def identity_problems(repo: Path, commit: str, env: dict[str, str]) -> list[str]:
    who = git(repo, "log", "-1", "--format=%an <%ae>%n%cn <%ce>%n%ad",
              "--date=format:%z", commit).splitlines()
    want = common.identity(env)
    errors = []
    if who[0] != want:
        errors.append(f"author {who[0]} is not {want}")
    if who[1] != want:
        errors.append(f"committer {who[1]} is not {want}")
    if who[2] != "+0000":
        errors.append(f"author date is in {who[2]}, not +0000")
    return errors


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--src", type=Path, required=True, help="kernel work repository")
    ap.add_argument("--base", default="base", help="base commit (default: tag base)")
    ap.add_argument("--out", type=Path, default=common.KROOT / "patches")
    ap.add_argument("--source-env", type=Path, default=common.KROOT / "source.env",
                    help="pinned base and identity (default: kernel/source.env)")
    args = ap.parse_args()
    repo = args.src.resolve()
    env = common.source_env(args.source_env)

    dirty = git(repo, "status", "--porcelain")
    if dirty:
        print("export-series: the work repository has uncommitted changes:\n" + dirty,
              file=sys.stderr)
        return 1
    base_tree = git(repo, "rev-parse", f"{args.base}^{{tree}}").strip()
    if base_tree != env.get("KERNEL_BASE_TREE"):
        print(f"export-series: base tree {base_tree} is not KERNEL_BASE_TREE "
              f"{env.get('KERNEL_BASE_TREE')}", file=sys.stderr)
        return 1
    if git(repo, "rev-list", "--merges", f"{args.base}..HEAD").strip():
        print("export-series: merges in base..HEAD; the series must be linear",
              file=sys.stderr)
        return 1
    commits = git(repo, "rev-list", "--reverse", f"{args.base}..HEAD").split()
    if not commits:
        print("export-series: no commits after base", file=sys.stderr)
        return 1

    rows = []
    names = set()
    errors = []
    for commit in commits:
        subject = git(repo, "log", "-1", "--format=%s", commit).strip()
        name = common.slug(subject) + ".patch"
        if name in names:
            errors.append(f"two commits are named {name}")
            continue
        names.add(name)
        errors += [f"{subject}: {e}" for e in identity_problems(repo, commit, env)]
        patch = git(repo, "format-patch", "-1", "--stdout", "--zero-commit",
                    "--no-numbered", "--full-index", "--no-signature",
                    "--no-renames", "--encoding=UTF-8", commit)
        errors += common.patch_problems(name, patch, subject, env)
        tree = git(repo, "rev-parse", f"{commit}^{{tree}}").strip()
        rows.append((name, tree, subject, patch))
    if errors:
        for e in errors:
            print(f"export-series: {e}", file=sys.stderr)
        return 1

    args.out.mkdir(parents=True, exist_ok=True)
    for old in args.out.glob("*.patch"):
        if old.name not in names:
            old.unlink()
    for name, _, _, patch in rows:
        (args.out / name).write_text(patch, encoding="utf-8")

    lines = [
        "# Generated by kernel/scripts/export-series.py; do not edit.",
        f"# Base: {env.get('KERNEL_TAG')} ({env.get('KERNEL_TARBALL')}).",
        f"# Final tree: {rows[-1][1]}",
        "patch\ttree\tsubject",
        f"-\t{base_tree}\tLinux {env.get('KERNEL_TAG')}",
    ]
    lines += [f"{name}\t{tree}\t{subject}" for name, tree, subject, _ in rows]
    (args.out / "series.tsv").write_text("\n".join(lines) + "\n", encoding="utf-8")

    for (name, _, _, _), commit in zip(rows, commits):
        plus = minus = files = 0
        for line in git(repo, "show", "--numstat", "--format=", commit).splitlines():
            added, removed, _ = line.split("\t", 2)
            plus += int(added)
            minus += int(removed)
            files += 1
        print(f"{name}: {files} files, +{plus} -{minus}")
    print(f"export-series: {len(rows)} patches, final tree {rows[-1][1]}")
    return 0


if __name__ == "__main__":
    sys.exit(main())

#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Verify kernel/patches against kernel/patches/series.tsv.

Always (needs no kernel tree): series.tsv and the *.patch files agree one to
one, the base row has the tree of kernel/source.env, and every patch follows
the rules of series_common.py: a --zero-commit export whose file name
derives from its subject, whose author is the neutral identity of
source.env with a +0000 date, and whose new files carry
"SPDX-License-Identifier: GPL-2.0-only" (files imported from Linux or the
Android common kernel: their upstream identifier).

--src <repo>: replay the series in a temporary worktree of a work repository
at tag "base" and check the tree after every patch (fast; shares objects).
--work <dir>: replay from the pinned tarball through prepare-source.sh into a
temporary directory below <dir> (slow; fetches and verifies the tarball if
<dir>/dl lacks it), then remove it.
"""
from __future__ import annotations

import argparse
import importlib.util
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path


def _load_common():
    path = Path(__file__).resolve().with_name("series_common.py")
    spec = importlib.util.spec_from_file_location("series_common", path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


common = _load_common()
run = common.run
# Extracting and committing the tarball, then applying the series.
REPLAY_TIMEOUT = 3600


def check_offline(patches: Path, env: dict[str, str]) -> list[str]:
    errors = []
    base_tree, rows = common.read_series(patches)
    if base_tree != env.get("KERNEL_BASE_TREE"):
        errors.append(f"series.tsv base tree {base_tree} is not KERNEL_BASE_TREE "
                      f"{env.get('KERNEL_BASE_TREE')}")
    listed = [r[0] for r in rows]
    if len(set(listed)) != len(listed):
        errors.append("series.tsv lists a patch twice")
    present = sorted(p.name for p in patches.glob("*.patch"))
    for name in sorted(set(present) - set(listed)):
        errors.append(f"{name} is not in series.tsv")
    for name, _, subject in rows:
        path = patches / name
        if not path.is_file():
            errors.append(f"{name} is listed but missing")
            continue
        errors += common.patch_problems(name, path.read_text(encoding="utf-8"),
                                        subject, env)
    return errors


def replay_worktree(repo: Path, patches: Path) -> list[str]:
    errors = []
    base_tree, rows = common.read_series(patches)
    got = run("git", "-C", str(repo), "rev-parse", "base^{tree}").strip()
    if got != base_tree:
        return [f"{repo}: tag base has tree {got}, series.tsv says {base_tree}"]
    ident = {"GIT_AUTHOR_NAME": "verify", "GIT_AUTHOR_EMAIL": "verify@invalid",
             "GIT_COMMITTER_NAME": "verify", "GIT_COMMITTER_EMAIL": "verify@invalid"}
    tmp = Path(tempfile.mkdtemp(prefix="verify-series-", dir=repo.parent))
    wt = tmp / "wt"
    try:
        run("git", "-C", str(repo), "worktree", "add", "-q", "--detach", str(wt), "base")
        for name, tree, _ in rows:
            try:
                run("git", "-C", str(wt), "am", "-q", "--keep-cr",
                    str((patches / name).resolve()), env=ident)
            except subprocess.CalledProcessError as e:
                errors.append(f"{name} does not apply: {e.stderr.strip()}")
                break
            got = run("git", "-C", str(wt), "rev-parse", "HEAD^{tree}").strip()
            if got != tree:
                errors.append(f"{name}: tree {got}, series.tsv says {tree}")
                break
    finally:
        subprocess.run(["git", "-C", str(repo), "worktree", "remove", "--force", str(wt)],
                       capture_output=True, stdin=subprocess.DEVNULL,
                       timeout=common.GIT_TIMEOUT)
        subprocess.run(["git", "-C", str(repo), "worktree", "prune"],
                       capture_output=True, stdin=subprocess.DEVNULL,
                       timeout=common.GIT_TIMEOUT)
        shutil.rmtree(tmp, ignore_errors=True)
    return errors


def replay_tarball(work: Path, patches: Path) -> list[str]:
    tmp = Path(tempfile.mkdtemp(prefix="verify-series-", dir=work))
    try:
        subprocess.run(["bash", str(common.KROOT / "scripts" / "prepare-source.sh"),
                        "--work", str(work), "--src", str(tmp / "src")],
                       check=True, stdin=subprocess.DEVNULL, timeout=REPLAY_TIMEOUT)
        _, rows = common.read_series(patches)
        got = run("git", "-C", str(tmp / "src"), "rev-parse", "HEAD^{tree}").strip()
        if rows and got != rows[-1][1]:
            return [f"final tree {got}, series.tsv says {rows[-1][1]}"]
        return []
    except subprocess.CalledProcessError as e:
        return [f"prepare-source.sh failed with status {e.returncode}"]
    except subprocess.TimeoutExpired:
        return [f"prepare-source.sh did not finish in {REPLAY_TIMEOUT} s"]
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--patches", type=Path, default=common.KROOT / "patches")
    ap.add_argument("--source-env", type=Path, default=common.KROOT / "source.env",
                    help="pinned base and identity (default: kernel/source.env)")
    ap.add_argument("--src", type=Path, help="work repository with tag base")
    ap.add_argument("--work", type=Path, help="work directory for a tarball replay")
    args = ap.parse_args()
    patches = args.patches.resolve()
    env = common.source_env(args.source_env)

    errors = check_offline(patches, env)
    _, rows = common.read_series(patches)
    mode = "offline"
    if not errors and args.src:
        errors = replay_worktree(args.src.resolve(), patches)
        mode = "worktree replay"
    if not errors and args.work:
        args.work.mkdir(parents=True, exist_ok=True)
        errors = replay_tarball(args.work.resolve(), patches)
        mode = "tarball replay"

    for e in errors:
        print(f"verify-series: {e}", file=sys.stderr)
    if errors:
        return 1
    final = rows[-1][1] if rows else env.get("KERNEL_BASE_TREE")
    print(f"verify-series: {len(rows)} patches ok ({mode}), final tree {final}")
    return 0


if __name__ == "__main__":
    sys.exit(main())

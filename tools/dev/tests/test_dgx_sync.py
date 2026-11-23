# SPDX-License-Identifier: GPL-2.0-or-later
"""tools-dgx-sync: what tools/dev/dgx --sync copies to the server's mirror.

A made-up checkout (a git repository with tools/dev/dgx, the script under
test, and a dgx.local.env naming a local "server") holds: tracked files, a
tracked file deleted from the working tree, an untracked file git would
track, ignored files (a build tree, *.local.env files, among them names
with a wildcard and a space, the checkout's own .build/), .claude/ with a
git worktree of the checkout and a file, a .claude/ deeper in the tree,
one that holds a tracked file, an untracked one and a worktree, a worktree
elsewhere in the tree, a nested clone, nested clones whose names hold a
wildcard and a space, a directory whose .git file points nowhere (a
worktree copied away from its repository), and a clone made in a
directory that holds tracked files and an untracked one. A stub ssh runs
the "server's" commands here, so the sync's rsync runs for real, into a
mirror an older sync filled: its .claude/ with a Python cache, .DS_Store
and xcuserdata/ in it, a .claude/ in a directory the checkout no longer
has, a nested clone with a cache, the .git of the clone among tracked
files, the deleted file and an ignored settings file are there, and so
are the server's own .build/, .local/, images/cache/ and a Python cache.
Checked: the mirror holds the tracked files, the untracked ones and .git,
and git there lists no untracked file but those; it holds none of the
ignored files, no .claude/ but the one with a tracked file (its tracked
and untracked files; not its worktree), no nested repository or worktree
(of the clone among tracked files, not its .git), with what an older sync
left in them, caches included, nor the deleted file; the server's own
trees and caches are kept. A second sync, after ignored files whose names
git quotes (a backslash, a double quote, a tab; a line break) were added,
exits 0 and carries a change; the mirror holds none of them but the one
with a line break, which the sync names in a warning.

usage: test_dgx_sync.py --script <tools/dev/dgx>
Skipped (77) without git or rsync.
"""
import argparse
import os
import shutil
import stat
import subprocess
import sys
import tempfile

# ssh <options> <destination> <command...>: the command, here, in a shell
# (as the remote login shell would run it); -l <user> as rsync may pass it
SSH = r'''#!/bin/sh
while [ $# -gt 0 ]; do
	case $1 in
	-i|-o|-l|-p) shift 2 ;;
	-*) shift ;;
	*) break ;;
	esac
done
shift
exec sh -c "$*"
'''

failures = 0


def check(what, ok, detail=""):
    global failures
    print(("ok: " if ok else "FAIL: ") + what)
    if not ok:
        failures += 1
        if detail:
            print("  " + detail.replace("\n", "\n  "))


def write(path, text):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w") as f:
        f.write(text)


def git(*args, cwd):
    return subprocess.run(["git", "-c", "user.name=Test", "-c", "user.email=test@example.invalid",
                           "-c", "init.defaultBranch=main", *args], cwd=cwd, check=True,
                          stdin=subprocess.DEVNULL, capture_output=True, text=True, timeout=60).stdout


def listing(top):
    out = set()
    for d, dirs, files in os.walk(top):
        rel = os.path.relpath(d, top)
        if rel == ".git" or rel.startswith(".git" + os.sep):
            dirs[:] = []
            continue
        for name in dirs + files:
            out.add(os.path.normpath(os.path.join(rel, name)))
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--script", required=True)
    script = os.path.abspath(ap.parse_args().script)
    if shutil.which("git") is None or shutil.which("rsync") is None:
        print("skipped: needs git and rsync")
        return 77
    scratch = os.environ.get("VAN_TEST_SCRATCH") or ""
    # rsync's remote path travels through a shell: no whitespace in it
    if not scratch or any(c.isspace() for c in scratch):
        scratch = tempfile.mkdtemp()
    work = os.path.join(scratch, "dgx-sync")
    shutil.rmtree(work, ignore_errors=True)
    co = os.path.join(work, "checkout")
    server = os.path.join(work, "server")
    mirror = os.path.join(server, "mirror")
    stub = os.path.join(work, "bin")
    os.makedirs(stub)
    os.makedirs(co)
    write(os.path.join(stub, "ssh"), SSH)
    os.chmod(os.path.join(stub, "ssh"), 0o755)

    # the checkout
    write(os.path.join(co, ".gitignore"), "/.build/\n/.local/\n/build/\n*.local.env\n/images/cache/\n__pycache__/\n")
    write(os.path.join(co, "README"), "tracked\n")
    write(os.path.join(co, "src", "a.c"), "int a;\n")
    write(os.path.join(co, "src", "gone.c"), "int gone;\n")
    write(os.path.join(co, "vend", "a.c"), "int vend;\n")
    write(os.path.join(co, "kept", ".claude", "tracked.json"), "{}\n")
    os.makedirs(os.path.join(co, "tools", "dev"))
    shutil.copy(script, os.path.join(co, "tools", "dev", "dgx"))
    os.chmod(os.path.join(co, "tools", "dev", "dgx"), 0o755)
    git("init", "-q", cwd=co)
    git("add", "-A", cwd=co)
    git("commit", "-q", "-m", "checkout", cwd=co)
    os.remove(os.path.join(co, "src", "gone.c"))
    write(os.path.join(co, "src", "new.c"), "int added_later;\n")
    write(os.path.join(co, "tools", "dev", "dgx.local.env"),
          "VAN_DGX_HOST=server.invalid\nVAN_DGX_USER=test\nVAN_DGX_KEY=/nonexistent/key\n"
          f"VAN_DGX_WORKDIR={server}\n")
    write(os.path.join(co, "build", "out.o"), "object\n")
    write(os.path.join(co, "src", "site.local.env"), "SECRET=1\n")
    # ignored names an rsync rule must name literally
    wild_ignored = ["x[1].local.env", "star*.local.env", "sp ace.local.env"]
    for name in wild_ignored:
        write(os.path.join(co, "src", name), "SECRET=1\n")
    write(os.path.join(co, ".build", "host", "CMakeCache.txt"), "checkout's build tree\n")
    git("worktree", "add", "-q", "-b", "agent", os.path.join(co, ".claude", "worktrees", "agent"), cwd=co)
    write(os.path.join(co, ".claude", "settings.local.json"), "{}\n")
    git("worktree", "add", "-q", "-b", "side", os.path.join(co, "side", "wt"), cwd=co)
    os.makedirs(os.path.join(co, "nested"))
    git("init", "-q", cwd=os.path.join(co, "nested"))
    write(os.path.join(co, "nested", "file"), "a clone's file\n")
    write(os.path.join(co, "copied", ".git"), "gitdir: /nonexistent/.git/worktrees/copied\n")
    write(os.path.join(co, "copied", "file"), "a copied worktree's file\n")
    for name in ("odd [dir]", "star*dir"):
        os.makedirs(os.path.join(co, name))
        git("init", "-q", cwd=os.path.join(co, name))
        write(os.path.join(co, name, "file"), "a clone's file\n")
    write(os.path.join(co, "deep", ".claude", "notes"), "an agent's notes\n")
    write(os.path.join(co, "kept", ".claude", "local.json"), "{}\n")
    git("worktree", "add", "-q", "-b", "kept", os.path.join(co, "kept", ".claude", "worktrees", "wt"), cwd=co)
    git("init", "-q", cwd=os.path.join(co, "vend"))
    write(os.path.join(co, "vend", "secret"), "untracked among tracked files\n")

    # the mirror as an older sync left it, and the server's own trees
    for path in (".claude/worktrees/old/file", ".claude/worktrees/old/kernel/__pycache__/x.pyc",
                 ".claude/worktrees/old/.DS_Store", ".claude/xcuserdata/user.xcuserstate",
                 "gone/.claude/__pycache__/x.pyc", "nested/file", "nested/__pycache__/x.pyc", "vend/.git/HEAD",
                 "vend/.git/.DS_Store", "src/gone.c", "tools/dev/dgx.local.env"):
        write(os.path.join(mirror, path), "left by an older sync\n")
    server_own = (".build/server/CMakeCache.txt", ".local/note", "images/cache/img", "tools/dev/__pycache__/x.pyc")
    for path in server_own:
        write(os.path.join(mirror, path), "the server's\n")

    env = dict(os.environ, PATH=stub + os.pathsep + os.environ["PATH"], VAN_DGX_SRC="mirror")

    def sync():
        p = subprocess.run([os.path.join(co, "tools", "dev", "dgx"), "--sync"], env=env,
                           stdin=subprocess.DEVNULL, capture_output=True, text=True, timeout=120)
        return p.returncode, p.stdout + p.stderr

    rc, out = sync()
    check("dgx --sync exits 0", rc == 0, out)
    have = listing(mirror)
    for path in ("README", ".gitignore", "src/a.c", "src/new.c", "tools/dev/dgx", ".git/HEAD", "vend/a.c",
                 "vend/secret", "kept/.claude/tracked.json", "kept/.claude/local.json"):
        check(f"the mirror holds {path}", os.path.exists(os.path.join(mirror, path)))
    check("tools/dev/dgx stays executable",
          os.path.exists(os.path.join(mirror, "tools/dev/dgx")) and
          os.stat(os.path.join(mirror, "tools/dev/dgx")).st_mode & stat.S_IXUSR != 0)
    for path, what in ((".claude", ".claude/"), ("side/wt", "a nested worktree"), ("nested", "a nested clone"),
                       ("copied", "a directory with a .git of its own"), ("build", "an ignored build tree"),
                       ("src/site.local.env", "an ignored settings file"),
                       ("tools/dev/dgx.local.env", "the ignored dgx.local.env"),
                       (".build/host", "the checkout's .build/"), ("src/gone.c", "a deleted file"),
                       ("odd [dir]", "a nested clone whose name holds a wildcard and a space"),
                       ("star*dir", "a nested clone whose name holds a wildcard"),
                       ("deep/.claude", "a .claude/ below the top"), ("gone", "a .claude/ the checkout no longer has"),
                       ("kept/.claude/worktrees/wt", "a worktree in a .claude/ with a tracked file"),
                       ("vend/.git", "the .git of a clone among tracked files"),
                       *((f"src/{name}", "an ignored name with a wildcard or a space") for name in wild_ignored)):
        found = sorted(p for p in have if p == path or p.startswith(path + "/"))
        check(f"not in the mirror: {what} ({path!r})", not found, "\n".join(found[:10]))
    for path in server_own:
        check(f"the server's own {path} is kept", os.path.exists(os.path.join(mirror, path)))
    if os.path.isdir(os.path.join(mirror, ".git")):
        others = git("ls-files", "--others", "--exclude-standard", cwd=mirror).split("\n")
        want = ["kept/.claude/local.json", "src/new.c", "vend/secret"]
        check("git in the mirror lists " + ", ".join(want) + " as its untracked files",
              sorted(p for p in others if p) == want, " ".join(others[:20]))

    # then ignored names git quotes: one with a backslash, a double quote,
    # a tab; one with a line break, which no rule can name
    write(os.path.join(co, "src", "a.c"), "int a_changed;\n")
    quoted_ignored = ["back\\slash.local.env", 'quo"te.local.env', "tab\there.local.env"]
    for name in quoted_ignored:
        write(os.path.join(co, "src", name), "SECRET=1\n")
    line_break = "src/line\nbreak.local.env"
    write(os.path.join(co, line_break), "no rule can name it\n")
    rc, out = sync()
    changed = False
    if os.path.exists(os.path.join(mirror, "src", "a.c")):
        with open(os.path.join(mirror, "src", "a.c")) as f:
            changed = f.read() == "int a_changed;\n"
    check("a second sync, with ignored names git quotes, exits 0 and carries a change", rc == 0 and changed, out)
    for name in quoted_ignored:
        check(f"not in the mirror: an ignored name git quotes ({name!r})",
              not os.path.lexists(os.path.join(mirror, "src", name)))
    check("the ignored file with a line break in its name is sent, with a warning",
          os.path.exists(os.path.join(mirror, line_break)) and "dgx: an ignored path no rule can name" in out, out)
    print(f"{failures} failure(s)")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())

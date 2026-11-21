# SPDX-License-Identifier: GPL-2.0-or-later
"""gfx-angle-script: build-angle.sh's source check and notices, with stubs.

The script runs from a copy of gfx/ in a temporary directory whose angle.env
pins a made-up WebKit tree (its commit and tree digest), with uname (Darwin),
timeout and xcodebuild replaced by stubs; the xcodebuild stub leaves the two
libraries and logs a "CompileC" line for each file it is told of, as
xcodebuild logs every source it compiles. Checked: a --source tree that is
not a git checkout builds when its files are the pinned ones and is refused,
before anything is built, when one file differs or Tools/ccache is missing;
a git checkout at another commit is refused; the prefix gets ANGLE's LICENSE
and every notice of ANGLE_NOTICES (a file of the tree, one of gfx/, the
leading comment of a source) under share/angle/third_party/<name>/, and
build.env the tree digest and where the source came from; a compiled source
in a third_party/ directory outside ANGLE_THIRD_PARTY_DIRS fails the build,
and so does a log that names no compiled source.

usage: test_angle_script.py --gfx <gfx directory>
"""
import argparse
import hashlib
import os
import shutil
import stat
import subprocess
import sys
import tempfile

COMMIT = "0123456789abcdef0123456789abcdef01234567"

TREE = {
    "Source/ThirdParty/ANGLE/LICENSE": "ANGLE licence (stand-in)\n",
    "Source/ThirdParty/ANGLE/include/EGL/egl.h": "/* stand-in */\n",
    "Source/ThirdParty/ANGLE/src/libANGLE/Context.cpp": "// stand-in\n",
    "Source/ThirdParty/ANGLE/src/common/third_party/xxhash/LICENSE": "xxHash licence (stand-in)\n",
    "Source/ThirdParty/ANGLE/src/common/third_party/xxhash/xxhash.c": "/* stand-in */\n",
    "Source/ThirdParty/ANGLE/src/libANGLE/overlay/LICENSE.txt": "Apache licence (stand-in)\n",
    "Source/ThirdParty/ANGLE/third_party/zlib/google/compression_utils_portable.cc": "// stand-in\n",
    "Source/ThirdParty/ANGLE/src/third_party/other/other.c": "/* stand-in */\n",
    "Source/ThirdParty/ANGLE/WebKit/SourcesGL.cpp":
        "/*\n * Copyright (C) 2023 Stand-in Inc. All rights reserved.\n *\n * terms\n */\n\n#include \"x.cpp\"\n",
    "Configurations/Base.xcconfig": "// stand-in\n",
    "Tools/ccache/README.md": "stand-in\n",
}

ANGLE_ENV = """ANGLE_REPO=https://invalid.example/WebKit.git
ANGLE_COMMIT=%s
ANGLE_TREE_SHA256=%s
ANGLE_LICENSE=BSD-3-Clause
ANGLE_NOTICES="xxhash=src/common/third_party/xxhash/LICENSE zlib-google=gfx/third_party/chromium/LICENSE roboto-mono=src/libANGLE/overlay/LICENSE.txt webkit=header:WebKit/SourcesGL.cpp"
ANGLE_THIRD_PARTY_DIRS="src/common/third_party/xxhash third_party/zlib/google"
"""

XCODEBUILD = r'''#!/bin/sh
# xcodebuild archive -archivePath <path> ...: the libraries, and a CompileC
# line per file of STUB_COMPILED (paths in the ANGLE directory, the cwd);
# the script runs it in a clean environment, so its settings are a file
# beside it (STUB_LOG, STUB_COMPILED)
. "$(dirname "$0")/stub.conf"
echo run >>"$STUB_LOG"
archive=
while [ $# -gt 0 ]; do
	case $1 in -archivePath) archive=$2; shift 2 ;; *) shift ;; esac
done
lib="$archive.xcarchive/Products/usr/local/lib"
mkdir -p "$lib"
: >"$lib/libEGL.dylib"
: >"$lib/libGLESv2.dylib"
for f in $STUB_COMPILED; do
	echo "CompileC /stub/obj/EGL\ (dynamic).build/x.o $(pwd)/$f normal arm64 c++ com.apple.compilers.llvm.clang.1_0.compiler (in target 'GLESv2' from project 'ANGLE')"
done
'''

STUBS = {
    "uname": "#!/bin/sh\necho Darwin\n",
    "timeout": "#!/bin/sh\nshift\nexec \"$@\"\n",
    "xcodebuild": XCODEBUILD,
}

DEFAULT_COMPILED = ("src/libANGLE/Context.cpp src/common/third_party/xxhash/xxhash.c "
                    "third_party/zlib/google/compression_utils_portable.cc WebKit/SourcesGL.cpp")


def tree_digest(files):
    lines = "".join("%s  %s\n" % (hashlib.sha256(files[p].encode()).hexdigest(), p)
                    for p in sorted(files, key=lambda p: p.encode()))
    return hashlib.sha256(lines.encode()).hexdigest()


def write_tree(root, files):
    for rel, text in files.items():
        path = os.path.join(root, rel)
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "w") as f:
            f.write(text)


class Rig:
    def __init__(self, root, gfx_src):
        self.root = root
        self.gfx = os.path.join(root, "gfx")
        os.makedirs(os.path.join(self.gfx, "scripts"))
        os.makedirs(os.path.join(self.gfx, "patches", "angle"))
        shutil.copy(os.path.join(gfx_src, "scripts", "build-angle.sh"), os.path.join(self.gfx, "scripts"))
        os.makedirs(os.path.join(self.gfx, "third_party", "chromium"))
        shutil.copy(os.path.join(gfx_src, "third_party", "chromium", "LICENSE"),
                    os.path.join(self.gfx, "third_party", "chromium"))
        with open(os.path.join(self.gfx, "angle.env"), "w") as f:
            f.write(ANGLE_ENV % (COMMIT, tree_digest(TREE)))
        self.bin = os.path.join(root, "bin")
        os.makedirs(self.bin)
        for name, text in STUBS.items():
            path = os.path.join(self.bin, name)
            with open(path, "w") as f:
                f.write(text)
            os.chmod(path, os.stat(path).st_mode | stat.S_IXUSR | stat.S_IXGRP | stat.S_IXOTH)
        self.log = os.path.join(root, "stub.log")
        self.runs = 0

    def tree(self, files, name):
        path = os.path.join(self.root, name)
        write_tree(path, files)
        return path

    def run(self, source, compiled=DEFAULT_COMPILED):
        self.runs += 1
        work = os.path.join(self.root, "work%d" % self.runs)
        if os.path.exists(self.log):
            os.remove(self.log)
        with open(os.path.join(self.bin, "stub.conf"), "w") as f:
            f.write("STUB_LOG='%s'\nSTUB_COMPILED='%s'\n" % (self.log, compiled))
        env = dict(os.environ)
        env["PATH"] = self.bin + os.pathsep + env.get("PATH", "/usr/bin:/bin")
        p = subprocess.run(["sh", os.path.join(self.gfx, "scripts", "build-angle.sh"), "--work", work,
                            "--source", source], env=env, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                           stderr=subprocess.STDOUT, text=True, timeout=120)
        built = os.path.exists(self.log)
        return p.returncode, p.stdout, built, os.path.join(work, "prefix-macosx")


def read(path):
    try:
        with open(path) as f:
            return f.read()
    except OSError:
        return None


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--gfx", required=True)
    opt = ap.parse_args()
    failures = []

    def check(cond, what, output=""):
        print("%s: %s" % ("ok" if cond else "FAIL", what))
        if not cond:
            failures.append(what)
            if output:
                print(output)

    with tempfile.TemporaryDirectory(dir=os.environ.get("VAN_TEST_SCRATCH")) as root:
        rig = Rig(root, os.path.abspath(opt.gfx))

        # the pinned files, not a git checkout: built, with every notice
        good = rig.tree(TREE, "webkit")
        rc, out, built, prefix = rig.run(good)
        check(rc == 0 and built, "a --source tree with the pinned files builds", out)
        share = os.path.join(prefix, "share", "angle")
        check(read(os.path.join(share, "LICENSE")) == TREE["Source/ThirdParty/ANGLE/LICENSE"],
              "ANGLE's LICENSE is installed")
        check(read(os.path.join(share, "third_party", "xxhash", "LICENSE")) ==
              TREE["Source/ThirdParty/ANGLE/src/common/third_party/xxhash/LICENSE"],
              "the xxHash notice is installed")
        check(read(os.path.join(share, "third_party", "roboto-mono", "LICENSE.txt")) ==
              TREE["Source/ThirdParty/ANGLE/src/libANGLE/overlay/LICENSE.txt"],
              "the overlay font's notice is installed")
        chromium = read(os.path.join(share, "third_party", "zlib-google", "LICENSE")) or ""
        check("The Chromium Authors" in chromium and "Redistribution and use" in chromium,
              "Chromium's LICENSE is installed for the zlib wrapper")
        notice = read(os.path.join(share, "third_party", "webkit", "NOTICE")) or ""
        check(notice.startswith("/*") and "Copyright (C) 2023 Stand-in Inc." in notice and
              notice.rstrip().endswith("*/") and "#include" not in notice,
              "a source's leading comment is installed as its notice", notice)
        env = read(os.path.join(share, "build.env")) or ""
        check("ANGLE_TREE_SHA256=%s\n" % tree_digest(TREE) in env and "ANGLE_SOURCE=given\n" in env and
              "ANGLE_COMMIT=%s\n" % COMMIT in env, "build.env records the tree digest and the source", env)

        # one file differs: refused before the build
        changed = dict(TREE)
        changed["Configurations/Base.xcconfig"] = "// changed\n"
        rc, out, built, _ = rig.run(rig.tree(changed, "webkit-changed"))
        check(rc != 0 and not built and "differs from WebKit" in out,
              "a tree with a changed file is refused before anything is built", out)

        # Tools/ccache missing: refused
        partial = {k: v for k, v in TREE.items() if not k.startswith("Tools/")}
        rc, out, built, _ = rig.run(rig.tree(partial, "webkit-partial"))
        check(rc != 0 and not built, "a tree without Tools/ccache is refused", out)

        # a git checkout at another commit: refused
        repo = rig.tree(TREE, "webkit-git")
        git = ["git", "-C", repo, "-c", "user.name=Test Identity", "-c", "user.email=stand-in@invalid"]
        subprocess.run(git + ["init", "-q"], check=True, stdin=subprocess.DEVNULL)
        subprocess.run(git + ["add", "-A"], check=True, stdin=subprocess.DEVNULL)
        subprocess.run(git + ["commit", "-q", "-m", "stand-in"], check=True, stdin=subprocess.DEVNULL)
        rc, out, built, _ = rig.run(repo)
        check(rc != 0 and not built and "expected %s" % COMMIT in out,
              "a git checkout at another commit is refused", out)

        # a compiled source of a third_party/ directory without a notice
        rc, out, built, _ = rig.run(good, DEFAULT_COMPILED + " src/third_party/other/other.c")
        check(rc != 0 and built and "src/third_party/other/other.c" in out and "without a notice" in out,
              "a compiled third-party source without a notice fails the build", out)

        # a log without CompileC lines
        rc, out, built, _ = rig.run(good, "")
        check(rc != 0 and "names no compiled source" in out, "a log that names no compiled source fails", out)

    if failures:
        print("%d check(s) failed" % len(failures))
        return 1
    print("build-angle.sh source check and notices ok")
    return 0


if __name__ == "__main__":
    sys.exit(main())

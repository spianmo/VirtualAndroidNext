# SPDX-License-Identifier: GPL-2.0-or-later
"""gfx-moltenvk-script: build-moltenvk.sh's checks, notices and settings, with stubs.

The script runs from a copy of gfx/ in a temporary directory whose
moltenvk.env pins a made-up MoltenVK tree: a git repository already checked
out where the script keeps its checkout (so nothing is fetched), whose
fetchDependencies is a stub that makes the dependencies' clones and the
static libraries' xcframeworks, and whose Makefile makes the package
(make runs in a clean environment, as the script runs it); uname (Darwin),
timeout, lipo, install_name_tool, codesign and xcodebuild are stubs that
log. Checked: --check-pin, and a pin without Metal's private API refused;
the settings reach make; the prefix gets the library (lipo's arm64 slice of
a universal one, its install name, signed), MoltenVK's LICENSE, every notice
of MOLTENVK_NOTICES and build.env (commit, version, settings, SDK); a second
SDK reuses the first's clones (<work>/external-<commit>) and takes the
iOS framework's binary; a checkout at another commit, a build that links
another static library and a library without Metal's private API are
refused; a fetchDependencies that fails is tried again, 3 times at most.

usage: test_moltenvk_script.py --gfx <gfx directory>
"""
import argparse
import os
import shutil
import stat
import subprocess
import sys
import tempfile

SETTINGS = "MVK_USE_METAL_PRIVATE_API=1 MVK_CONFIG_LOG_LEVEL=1"
NOTICES = "spirv-cross=External/SPIRV-Cross/LICENSE cereal=External/cereal/LICENSE"

ENV = """MOLTENVK_REPO=https://invalid.example/MoltenVK.git
MOLTENVK_COMMIT=%s
MOLTENVK_VERSION=9.9.9
MOLTENVK_LICENSE=Apache-2.0
MOLTENVK_SETTINGS="%s"
MOLTENVK_NOTICES="%s"
MOLTENVK_EXTERNAL_LIBS="SPIRVCross SPIRVTools"
"""

# fetchDependencies: the clones (kept: a clone found is reused), the
# libraries' xcframeworks; STUB_FAILS of the conf file runs fail first
FETCH = r'''#!/bin/sh
. "%(conf)s"
echo "fetch $*" >>"$STUB_LOG"
n=$(cat "$STUB_COUNT" 2>/dev/null || echo 0)
n=$((n + 1))
echo "$n" >"$STUB_COUNT"
[ "$n" -gt "$STUB_FAILS" ] || { echo "network down" >&2; exit 1; }
for d in SPIRV-Cross SPIRV-Tools cereal; do
	if [ -f "External/$d/.cloned" ]; then echo "reused $d" >>"$STUB_LOG"; else
		mkdir -p "External/$d"; echo cloned >"External/$d/.cloned"; fi
done
echo "SPIRV-Cross licence" >External/SPIRV-Cross/LICENSE
echo "cereal licence" >External/cereal/LICENSE
for l in $STUB_LIBS; do mkdir -p "External/build/Release/$l.xcframework"; done
'''

MAKEFILE = '''pkg = Package/Release/MoltenVK/dynamic
macos:
\techo "make macos $(MVK_USE_METAL_PRIVATE_API) $(MVK_CONFIG_LOG_LEVEL)" >>"%(log)s"
\tmkdir -p $(pkg)/dylib/macOS
\tcat "%(lib)s" >$(pkg)/dylib/macOS/libMoltenVK.dylib
ios:
\techo "make ios $(MVK_USE_METAL_PRIVATE_API)" >>"%(log)s"
\tmkdir -p $(pkg)/MoltenVK.xcframework/ios-arm64/MoltenVK.framework
\tcat "%(lib)s" >$(pkg)/MoltenVK.xcframework/ios-arm64/MoltenVK.framework/MoltenVK
'''

STUBS = {
    "uname": "#!/bin/sh\necho Darwin\n",
    "timeout": "#!/bin/sh\nshift\nexec \"$@\"\n",
    "xcodebuild": "#!/bin/sh\nexit 0\n",
    # lipo <file> -verify_arch <archs...> | <file> -thin arm64 -output <out>:
    # a file whose first line has "universal" holds both
    "lipo": r'''#!/bin/sh
. "$(dirname "$0")/stub.conf"
f=$1; shift
echo "lipo $*" >>"$STUB_LOG"
case $1 in
-verify_arch)
	shift
	[ $# -eq 1 ] && exit 0
	head -n 1 "$f" | grep -q universal ;;
-thin) { echo "arm64 slice"; tail -n +2 "$f"; } >"$4" ;;
esac
''',
    "install_name_tool": "#!/bin/sh\n. \"$(dirname \"$0\")/stub.conf\"\necho \"install_name_tool $*\" >>\"$STUB_LOG\"\n",
    "codesign": "#!/bin/sh\n. \"$(dirname \"$0\")/stub.conf\"\necho \"codesign $*\" >>\"$STUB_LOG\"\n",
}


def git(repo, *args):
    return subprocess.run(["git", "-C", repo, "-c", "user.name=stand-in", "-c", "user.email=stand-in@invalid",
                           *args], check=True, stdin=subprocess.DEVNULL, capture_output=True,
                          text=True).stdout.strip()


class Rig:
    def __init__(self, root, gfx_src):
        self.root = root
        self.gfx = os.path.join(root, "gfx")
        os.makedirs(os.path.join(self.gfx, "scripts"))
        shutil.copy(os.path.join(gfx_src, "scripts", "build-moltenvk.sh"), os.path.join(self.gfx, "scripts"))
        os.makedirs(os.path.join(root, "tools", "dev"))
        self.bin = os.path.join(root, "bin")
        os.makedirs(self.bin)
        self.log = os.path.join(root, "stub.log")
        self.conf = os.path.join(self.bin, "stub.conf")
        self.lib = os.path.join(root, "lib.bin")
        for name, text in STUBS.items():
            path = os.path.join(self.bin, name)
            with open(path, "w") as f:
                f.write(text)
            os.chmod(path, os.stat(path).st_mode | stat.S_IXUSR | stat.S_IXGRP | stat.S_IXOTH)
        # the made-up MoltenVK tree, a git repository
        self.tree = os.path.join(root, "tree")
        os.makedirs(self.tree)
        with open(os.path.join(self.tree, "LICENSE"), "w") as f:
            f.write("MoltenVK licence (stand-in)\n")
        fetch = os.path.join(self.tree, "fetchDependencies")
        with open(fetch, "w") as f:
            f.write(FETCH % {"conf": self.conf})
        os.chmod(fetch, 0o755)
        with open(os.path.join(self.tree, "Makefile"), "w") as f:
            f.write(MAKEFILE % {"log": self.log, "lib": self.lib})
        git(self.tree, "init", "-q")
        git(self.tree, "add", "-A")
        git(self.tree, "commit", "-q", "-m", "stand-in")
        self.commit = git(self.tree, "rev-parse", "HEAD")
        self.pin()
        self.runs = 0

    def pin(self, commit=None, settings=SETTINGS):
        with open(os.path.join(self.gfx, "moltenvk.env"), "w") as f:
            f.write(ENV % (commit or self.commit, settings, NOTICES))

    def run(self, args, work=None, fails=0, libs="SPIRVCross SPIRVTools", lib="universal\nsetProvokingVertexMode:\n"):
        self.runs += 1
        if work is None:
            work = os.path.join(self.root, "work%d" % self.runs)
            # the checkout where the script keeps it: nothing fetched
            checkout = os.path.join(work, "moltenvk-" + self.commit[:12])
            if not os.path.exists(checkout):
                shutil.copytree(self.tree, checkout, symlinks=True)
        for f in (self.log, os.path.join(self.root, "count")):
            if os.path.exists(f):
                os.remove(f)
        with open(self.lib, "w") as f:
            f.write(lib)
        with open(self.conf, "w") as f:
            f.write("STUB_LOG='%s'\nSTUB_COUNT='%s'\nSTUB_FAILS=%d\nSTUB_LIBS='%s'\n"
                    % (self.log, os.path.join(self.root, "count"), fails, libs))
        env = dict(os.environ)
        env["PATH"] = self.bin + os.pathsep + env.get("PATH", "/usr/bin:/bin")
        p = subprocess.run(["sh", os.path.join(self.gfx, "scripts", "build-moltenvk.sh"), "--work", work, *args],
                           env=env, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                           text=True, timeout=120)
        log = read(self.log) or ""
        return p.returncode, p.stdout, log, work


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

        rc, out, _, _ = rig.run(["--check-pin"])
        check(rc == 0 and "pin ok: MoltenVK 9.9.9" in out, "--check-pin accepts the pin", out)
        rig.pin(settings="MVK_CONFIG_LOG_LEVEL=1")
        rc, out, _, _ = rig.run(["--check-pin"])
        check(rc != 0 and "MVK_USE_METAL_PRIVATE_API" in out, "a pin without Metal's private API is refused", out)
        rig.pin()

        # macOS: built with the settings, installed with every notice
        rc, out, log, work = rig.run([])
        prefix = os.path.join(work, "prefix-macosx")
        share = os.path.join(prefix, "share", "moltenvk")
        check(rc == 0, "a build for macOS succeeds", out + log)
        check("make macos 1 1" in log, "make gets the pin's settings", log)
        check(read(os.path.join(prefix, "lib", "libMoltenVK.dylib")) == "arm64 slice\nsetProvokingVertexMode:\n",
              "the prefix's library is the arm64 slice of the universal one", log)
        check("install_name_tool -id @rpath/libMoltenVK.dylib" in log and "codesign --force --sign -" in log,
              "the library gets its install name and is signed again", log)
        check(read(os.path.join(share, "LICENSE")) == "MoltenVK licence (stand-in)\n", "MoltenVK's LICENSE is installed")
        check(read(os.path.join(share, "third_party", "spirv-cross", "LICENSE")) == "SPIRV-Cross licence\n" and
              read(os.path.join(share, "third_party", "cereal", "LICENSE")) == "cereal licence\n",
              "every notice of MOLTENVK_NOTICES is installed")
        env = read(os.path.join(share, "build.env")) or ""
        check("MOLTENVK_COMMIT=%s\n" % rig.commit in env and "MOLTENVK_SDK=macosx\n" in env and
              'MOLTENVK_SETTINGS="%s"\n' % SETTINGS in env and "MOLTENVK_VERSION=9.9.9\n" in env,
              "build.env records the commit, version, settings and SDK", env)
        check(os.path.isfile(os.path.join(share, "moltenvk.env")), "moltenvk.env is installed")

        # iOS in the same work directory: the clones of the macOS build reused
        rc, out, log, _ = rig.run(["--sdk", "iphoneos"], work=work, lib="setProvokingVertexMode:\n")
        check(rc == 0 and "make ios 1" in log and "fetch --ios" in log, "a build for iphoneos succeeds", out + log)
        check("reused SPIRV-Cross" in log and "reused cereal" in log, "the macOS build's clones are reused", log)
        ios = os.path.join(work, "prefix-iphoneos")
        check(read(os.path.join(ios, "lib", "libMoltenVK.dylib")) == "setProvokingVertexMode:\n" and
              "MOLTENVK_SDK=iphoneos\n" in (read(os.path.join(ios, "share", "moltenvk", "build.env")) or ""),
              "the iOS framework's binary is installed for iphoneos", log)

        # a fetchDependencies that fails twice: built at the third run
        rc, out, log, _ = rig.run([], fails=2)
        check(rc == 0 and out.count("fetchDependencies failed, attempt") == 2,
              "a failed fetchDependencies is tried again", out)
        rc, out, log, _ = rig.run([], fails=3)
        check(rc != 0 and "fetchDependencies failed (" in out and "make macos" not in log,
              "fetchDependencies failing 3 times fails before the build", out + log)

        # another static library linked
        rc, out, log, _ = rig.run([], libs="SPIRVCross SPIRVTools Other")
        check(rc != 0 and "MOLTENVK_EXTERNAL_LIBS" in out, "a build that links another static library fails", out)
        # no private API in the library
        rc, out, log, _ = rig.run([], lib="universal\nno selector\n")
        check(rc != 0 and "private API" in out, "a library without Metal's private API fails", out)

        # a checkout at another commit: refused before anything is built
        rig.pin(commit="0123456789abcdef0123456789abcdef01234567")
        work = os.path.join(root, "other-commit")
        checkout = os.path.join(work, "moltenvk-0123456789ab")
        shutil.copytree(rig.tree, checkout, symlinks=True)
        rc, out, log, _ = rig.run([], work=work)
        check(rc != 0 and "expected 0123456789abcdef" in out and "make" not in log and "fetch" not in log,
              "a checkout at another commit is refused before anything runs", out + log)

    if failures:
        print("%d check(s) failed" % len(failures))
        return 1
    print("build-moltenvk.sh checks and notices ok")
    return 0


if __name__ == "__main__":
    sys.exit(main())

# SPDX-License-Identifier: GPL-2.0-or-later
"""gfx-build-script: build-gfxstream.sh's limits, with stub tools.

The script runs against a small archive (only what it checks and installs)
with uname, nproc, sha256sum, clang, cmake, ninja and timeout replaced by
stubs that log their arguments; curl is a stub that fails, and patch is a
stub that logs the first line of the patch it reads (the stub archive has
no source to patch). Checked: every gfx/patches/*.patch is applied once, in
name order, before the configure; the configure and the build run under
`timeout` with the VAN_GFX_*_TIMEOUT values; ninja gets -j min(jobs, 16)
for an explicit --jobs and for the CPU count; a --jobs that is not a
positive integer is refused before anything runs. As a macOS host (uname
Darwin), --angle installs ANGLE's library, LICENSE, build.env and the
notices of the code it compiles in (share/angle/third_party/) beside the
renderer, and an ANGLE prefix without those notices is refused, as are
--sdk iphoneos with ANGLE that was not built for it and an unknown --sdk;
--moltenvk installs MoltenVK's library, LICENSE, build.env and notices
beside the renderer, and refuses a MoltenVK prefix without its notices or
built for another SDK, before anything runs.

usage: test_build_script.py --script <build-gfxstream.sh> --source-env <file>
"""
import argparse
import io
import os
import re
import shutil
import stat
import subprocess
import sys
import tarfile
import tempfile

STUB_LOG = r'''#!/bin/sh
printf '%s' "$(basename "$0")" >>"$STUB_LOG"
for a in "$@"; do printf ' %s' "$a" >>"$STUB_LOG"; done
printf '\n' >>"$STUB_LOG"
'''

STUBS = {
    "uname": "#!/bin/sh\necho \"${STUB_UNAME:-Linux}\"\n",
    "nproc": "#!/bin/sh\necho \"$STUB_NPROC\"\n",
    "curl": STUB_LOG + "exit 1\n",
    "clang": "#!/bin/sh\necho 'stub clang version 0'\n",
    "clang++": "#!/bin/sh\necho 'stub clang++ version 0'\n",
    "cmake": STUB_LOG,
    # ninja -C <build> ...: leave the library the script installs.
    "ninja": STUB_LOG + 'mkdir -p "$2" && : >"$2/libgfxstream_backend.so" && : >"$2/libgfxstream_backend.dylib"\n',
    # timeout <seconds> <cmd...>: log, then run the command.
    "timeout": STUB_LOG + 'shift\nexec "$@"\n',
    # patch <options> < file: log "patch-in <first line of the file>".
    "patch": '#!/bin/sh\nprintf "patch-in %s\\n" "$(head -n 1)" >>"$STUB_LOG"\n',
}


def make_archive(path):
    files = {
        "LICENSE": b"stub licence\n",
        "host/include/render-utils/RenderLib.h": b"// stub\n",
        "host/features/include/gfxstream/host/features.h": b"// stub\n",
        "third_party/stub/LICENSE": b"stub licence\n",
    }
    with tarfile.open(path, "w:gz") as tar:
        for name, data in files.items():
            info = tarfile.TarInfo("gfxstream-stub/" + name)
            info.size = len(data)
            tar.addfile(info, io.BytesIO(data))


class Rig:
    def __init__(self, root, script, digest):
        self.root = root
        self.script = script
        self.bin = os.path.join(root, "bin")
        self.archive = os.path.join(root, "stub.tar.gz")
        self.log = os.path.join(root, "stub.log")
        os.makedirs(self.bin)
        stubs = dict(STUBS)
        stubs["sha256sum"] = "#!/bin/sh\necho '%s  '\"$1\"\n" % digest
        for name, text in stubs.items():
            path = os.path.join(self.bin, name)
            with open(path, "w") as f:
                f.write(text)
            os.chmod(path, os.stat(path).st_mode | stat.S_IXUSR | stat.S_IXGRP | stat.S_IXOTH)
        make_archive(self.archive)
        self.runs = 0

    def run(self, args, nproc="4", env=None):
        self.runs += 1
        work = os.path.join(self.root, "work%d" % self.runs)
        if os.path.exists(self.log):
            os.remove(self.log)
        e = dict(os.environ)
        e.update({"PATH": self.bin + os.pathsep + e.get("PATH", "/usr/bin:/bin"),
                  "STUB_LOG": self.log, "STUB_NPROC": nproc})
        for k in ("VAN_GFX_FETCH_TIMEOUT", "VAN_GFX_CONFIGURE_TIMEOUT", "VAN_GFX_BUILD_TIMEOUT"):
            e.pop(k, None)
        e.update(env or {})
        p = subprocess.run(["sh", self.script, "--work", work, "--archive", self.archive] + args,
                           env=e, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                           stderr=subprocess.STDOUT, text=True, timeout=120)
        lines = []
        if os.path.exists(self.log):
            with open(self.log) as f:
                lines = [line.split() for line in f]
        return p.returncode, p.stdout, lines

    def work(self):
        return os.path.join(self.root, "work%d" % self.runs)


def ninja_jobs(lines):
    for words in lines:
        if words[0] == "ninja":
            return int(words[words.index("-j") + 1])
    return None


def tool_lines(lines):
    """The logged commands without the patch stub's lines."""
    return [w for w in lines if w[0] != "patch-in"]


def first_lines_of_patches(script):
    patches = os.path.join(os.path.dirname(os.path.dirname(script)), "patches")
    names = sorted(n for n in os.listdir(patches) if n.endswith(".patch")) if os.path.isdir(patches) else []
    firsts = []
    for n in names:
        with open(os.path.join(patches, n)) as f:
            firsts.append(f.readline().split())
    return firsts


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--script", required=True)
    ap.add_argument("--source-env", required=True)
    opt = ap.parse_args()
    with open(opt.source_env) as f:
        digest = re.search(r"^GFXSTREAM_ARCHIVE_SHA256=([0-9a-f]{64})$", f.read(), re.M).group(1)

    failures = []

    def check(cond, what, output=""):
        if not cond:
            failures.append(what)
            print("FAIL", what)
            if output:
                print(output)

    with tempfile.TemporaryDirectory(dir=os.environ.get("VAN_TEST_SCRATCH")) as root:
        rig = Rig(root, os.path.abspath(opt.script), digest)

        rc, out, lines = rig.run(["--jobs", "20"], env={
            "VAN_GFX_CONFIGURE_TIMEOUT": "123", "VAN_GFX_BUILD_TIMEOUT": "456"})
        check(rc == 0, "a stub build succeeds", out)
        patched = [w[1:] for w in lines if w[0] == "patch-in"]
        expected = first_lines_of_patches(opt.script)
        check(patched == expected, "every patch is applied once, in name order",
              "applied %s, expected %s" % (patched, expected))
        check(not expected or [w[0] for w in lines[:len(expected)]] == ["patch-in"] * len(expected),
              "the patches are applied before the configure", str(lines))
        lines = tool_lines(lines)
        check(not any(w[0] == "curl" for w in lines), "--archive: nothing is downloaded")
        # timeout's own log line comes right before the command it runs.
        names = [w[0] for w in lines]
        check(["timeout", "cmake"] == names[0:2] and lines[0][1] == "123",
              "the configure runs under timeout VAN_GFX_CONFIGURE_TIMEOUT", str(lines))
        check(["timeout", "ninja"] == names[2:4] and lines[2][1] == "456",
              "the build runs under timeout VAN_GFX_BUILD_TIMEOUT", str(lines))
        check(ninja_jobs(lines) == 16, "--jobs 20 builds with -j 16", str(lines))

        rc, out, lines = rig.run([])
        lines = tool_lines(lines)
        check(rc == 0 and lines and lines[0][:2] == ["timeout", "600"],
              "the configure timeout defaults to 600 s", str(lines))
        check(ninja_jobs(lines) == 4, "4 CPUs build with -j 4", str(lines))

        rc, out, lines = rig.run([], nproc="20")
        check(rc == 0 and ninja_jobs(tool_lines(lines)) == 16, "20 CPUs build with -j 16", str(lines))

        rc, out, lines = rig.run(["--jobs", "8"])
        check(rc == 0 and ninja_jobs(tool_lines(lines)) == 8, "--jobs 8 builds with -j 8", str(lines))

        for bad in ("0", "08", "abc", "-4", "16x"):
            rc, out, lines = rig.run(["--jobs", bad])
            check(rc != 0 and "--jobs must be a positive integer" in out and not lines,
                  "--jobs '%s' is refused before anything runs" % bad, out + str(lines))

        # macOS with ANGLE: its notices go beside the renderer
        angle = os.path.join(root, "angle-prefix")
        for rel, text in (("lib/libGLESv2.dylib", ""), ("share/angle/LICENSE", "ANGLE licence\n"),
                          ("share/angle/build.env", "ANGLE_PATCHES=none\n"),
                          ("share/angle/third_party/xxhash/LICENSE", "xxHash licence\n")):
            os.makedirs(os.path.dirname(os.path.join(angle, rel)), exist_ok=True)
            with open(os.path.join(angle, rel), "w") as f:
                f.write(text)
        rc, out, lines = rig.run(["--angle", angle], env={"STUB_UNAME": "Darwin"})
        prefix = os.path.join(rig.work(), "prefix")
        notice = os.path.join(prefix, "share", "angle", "third_party", "xxhash", "LICENSE")
        check(rc == 0 and os.path.exists(os.path.join(prefix, "lib", "libGLESv2.dylib")) and
              os.path.exists(os.path.join(prefix, "share", "angle", "LICENSE")) and
              os.path.exists(os.path.join(prefix, "share", "angle", "build.env")) and os.path.exists(notice),
              "--angle installs ANGLE with its LICENSE, build.env and third-party notices", out)
        # an iOS SDK needs ANGLE built for it (ANGLE_SDK in its build.env)
        for env_line in ("ANGLE_PATCHES=none\n", "ANGLE_PATCHES=none\nANGLE_SDK=macosx\n"):
            with open(os.path.join(angle, "share", "angle", "build.env"), "w") as f:
                f.write(env_line)
            rc, out, lines = rig.run(["--angle", angle, "--sdk", "iphoneos"], env={"STUB_UNAME": "Darwin"})
            check(rc != 0 and "not iphoneos" in out and not lines,
                  "--sdk iphoneos refuses ANGLE for macOS before anything runs (%s)" % env_line.strip(),
                  out + str(lines))
        rc, out, lines = rig.run(["--sdk", "tvos"], env={"STUB_UNAME": "Darwin"})
        check(rc != 0 and "bad --sdk" in out and not lines, "an unknown --sdk is refused", out + str(lines))
        # MoltenVK beside the renderer, with its notices, for the same SDK
        mvk = os.path.join(root, "moltenvk-prefix")
        for rel, text in (("lib/libMoltenVK.dylib", ""), ("share/moltenvk/LICENSE", "MoltenVK licence\n"),
                          ("share/moltenvk/build.env", "MOLTENVK_SDK=macosx\n"),
                          ("share/moltenvk/third_party/spirv-cross/LICENSE", "SPIRV-Cross licence\n")):
            os.makedirs(os.path.dirname(os.path.join(mvk, rel)), exist_ok=True)
            with open(os.path.join(mvk, rel), "w") as f:
                f.write(text)
        with open(os.path.join(angle, "share", "angle", "build.env"), "w") as f:
            f.write("ANGLE_PATCHES=none\n")
        rc, out, lines = rig.run(["--angle", angle, "--moltenvk", mvk], env={"STUB_UNAME": "Darwin"})
        prefix = os.path.join(rig.work(), "prefix")
        check(rc == 0 and os.path.exists(os.path.join(prefix, "lib", "libMoltenVK.dylib")) and
              os.path.exists(os.path.join(prefix, "share", "moltenvk", "LICENSE")) and
              os.path.exists(os.path.join(prefix, "share", "moltenvk", "build.env")) and
              os.path.exists(os.path.join(prefix, "share", "moltenvk", "third_party", "spirv-cross", "LICENSE")),
              "--moltenvk installs MoltenVK with its LICENSE, build.env and third-party notices", out)
        rc, out, lines = rig.run(["--angle", angle, "--moltenvk", mvk, "--sdk", "iphoneos"],
                                 env={"STUB_UNAME": "Darwin"})
        check(rc != 0 and "not iphoneos" in out and not lines,
              "--sdk iphoneos refuses ANGLE and MoltenVK for macOS before anything runs", out + str(lines))
        shutil.rmtree(os.path.join(mvk, "share", "moltenvk", "third_party"))
        rc, out, lines = rig.run(["--angle", angle, "--moltenvk", mvk], env={"STUB_UNAME": "Darwin"})
        check(rc != 0 and "share/moltenvk/third_party" in out and not lines,
              "a MoltenVK prefix without its notices is refused before anything runs", out + str(lines))
        shutil.rmtree(os.path.join(angle, "share", "angle", "third_party"))
        rc, out, lines = rig.run(["--angle", angle], env={"STUB_UNAME": "Darwin"})
        check(rc != 0 and "share/angle/third_party" in out and not lines,
              "an ANGLE prefix without its notices is refused before anything runs", out + str(lines))

    if failures:
        print("%d check(s) failed" % len(failures))
        return 1
    print("build-gfxstream.sh limits ok")
    return 0


if __name__ == "__main__":
    sys.exit(main())

# SPDX-License-Identifier: GPL-2.0-or-later
"""app-notices: scripts/notices.py on a made-up gfxstream prefix, kernel
image and app bundle.

stage writes README.txt, the project's licence (and the Apache-2.0 text of
the app's ported bridges) and source revision, the
kernel's NOTICE (the pinned tarball and digest of kernel/source.env, the
series' patch count and last tree, the fragments, the image's SHA-256 and
banner) and the prefix's gfxstream and ANGLE notices with the names of
gfx/angle.env's ANGLE_NOTICES, and a made-up libslirp tree's licences with
the notice of each MIT file; it refuses a prefix without ANGLE's LICENSE or
one of those notices. A prefix with MoltenVK gets its notices staged with
the names of gfx/moltenvk.env's MOLTENVK_NOTICES, and is refused without
one of them. check passes a bundle whose Acknowledgements are that
directory, fails one without them (as the device build was before the
embed phase copied them) and one that lacks the kernel's NOTICE, one ANGLE
notice, one MoltenVK notice (a bundle that embeds MoltenVK) or, for a
VanVM with libslirp in it, libslirp's notices, and passes a bundle that
embeds none of the frameworks.

usage: test_notices.py --source <checkout>
"""
import argparse
import hashlib
import os
import re
import shutil
import subprocess
import sys
import tempfile

failures = 0


def check(what, ok):
    global failures
    print(("ok: " if ok else "FAIL: ") + what)
    if not ok:
        failures += 1


def write(path, text):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w", encoding="utf-8") as f:
        f.write(text)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--source", required=True)
    source = os.path.abspath(ap.parse_args().source)
    script = os.path.join(source, "app", "scripts", "notices.py")
    scratch = os.environ.get("VAN_TEST_SCRATCH") or tempfile.mkdtemp()
    work = os.path.join(scratch, "notices")
    shutil.rmtree(work, ignore_errors=True)

    def run(*args):
        p = subprocess.run([sys.executable, "-I", "-B", script, *args], stdin=subprocess.DEVNULL,
                           capture_output=True, text=True, timeout=120)
        return p.returncode, p.stdout + p.stderr

    names = []
    for line in open(os.path.join(source, "gfx", "angle.env"), encoding="utf-8"):
        if line.startswith("ANGLE_NOTICES="):
            names = [i.split("=", 1)[0] for i in line.split("=", 1)[1].strip().strip('"').split()]
    check("gfx/angle.env names ANGLE's notices", len(names) > 0)
    mvk_names = []
    for line in open(os.path.join(source, "gfx", "moltenvk.env"), encoding="utf-8"):
        if line.startswith("MOLTENVK_NOTICES="):
            mvk_names = [i.split("=", 1)[0] for i in line.split("=", 1)[1].strip().strip('"').split()]
    check("gfx/moltenvk.env names MoltenVK's notices", len(mvk_names) > 0)

    prefix = os.path.join(work, "prefix")
    write(os.path.join(prefix, "share", "gfxstream", "LICENSE"), "gfxstream licence\n")
    write(os.path.join(prefix, "share", "gfxstream", "third_party", "stb", "LICENSE"), "stb licence\n")
    write(os.path.join(prefix, "share", "gfxstream", "patches", "0001-x.patch"), "patch\n")
    write(os.path.join(prefix, "share", "angle", "LICENSE"), "ANGLE licence\n")
    for n in names:
        write(os.path.join(prefix, "share", "angle", "third_party", n, "LICENSE"), n + " licence\n")
    write(os.path.join(prefix, "lib", "libMoltenVK.dylib"), "binary\n")
    write(os.path.join(prefix, "share", "moltenvk", "LICENSE"), "MoltenVK licence\n")
    for n in mvk_names:
        write(os.path.join(prefix, "share", "moltenvk", "third_party", n, "LICENSE"), n + " licence\n")
    kernel = os.path.join(work, "kernel.elf")
    with open(kernel, "wb") as f:
        f.write(b"\x7fELF" + b"\0" * 60 + b"Linux version 6.18.64 (kernel@virtualandroidnext) #1 SMP\n\0tail")
    digest = hashlib.sha256(open(kernel, "rb").read()).hexdigest()

    slirp = os.path.join(work, "libslirp-v1.0.0")
    write(os.path.join(slirp, "LICENSE"), "libslirp BSD-3-Clause licence\n")
    write(os.path.join(slirp, "COPYRIGHT"), "Slirp copyright\n")
    write(os.path.join(slirp, "src", "slirp.c"),
          "/* SPDX-License-Identifier: MIT */\n/*\n * libslirp glue\n * Copyright (c) Someone\n */\nint x;\n")
    write(os.path.join(slirp, "src", "ip_input.c"),
          "/* SPDX-License-Identifier: BSD-3-Clause */\n/*\n * BSD file\n */\n")

    out = os.path.join(work, "ios-device-notices")
    rc, text = run("stage", "--root", source, "--out", out, "--kernel", kernel, "--gfx-prefix", prefix,
                   "--slirp", slirp)
    check("stage exits 0", rc == 0)
    mit = open(os.path.join(out, "libslirp", "MIT-NOTICES"), encoding="utf-8").read() if rc == 0 else ""
    check("libslirp's licences and its MIT files' notices are staged",
          rc == 0 and os.path.isfile(os.path.join(out, "libslirp", "LICENSE"))
          and os.path.isfile(os.path.join(out, "libslirp", "COPYRIGHT"))
          and "src/slirp.c" in mit and "Copyright (c) Someone" in mit and "ip_input.c" not in mit
          and "libslirp" in open(os.path.join(out, "README.txt"), encoding="utf-8").read())
    notice = open(os.path.join(out, "linux", "NOTICE"), encoding="utf-8").read() if rc == 0 else ""
    env = {}
    for line in open(os.path.join(source, "kernel", "source.env"), encoding="utf-8"):
        m = re.match(r"^([A-Z0-9_]+)=(.*)$", line.strip())
        if m:
            env[m.group(1)] = m.group(2).strip('"')
    series = open(os.path.join(source, "kernel", "patches", "series.tsv"), encoding="utf-8").read()
    patches = len([f for f in os.listdir(os.path.join(source, "kernel", "patches")) if f.endswith(".patch")])
    tree = re.search(r"^# Final tree: ([0-9a-f]+)", series, re.M).group(1)
    check("the kernel's NOTICE names the tarball and its digest",
          env["KERNEL_TARBALL"] in notice and env["KERNEL_SHA256"] in notice)
    check("the kernel's NOTICE names the series and the fragments",
          f"{patches} patches" in notice and tree in notice and "freestanding}.fragment" in notice)
    check("the kernel's NOTICE has the image's digest and banner",
          digest in notice and "Linux version 6.18.64 (kernel@virtualandroidnext) #1 SMP" in notice)
    check("the project's licence is the checkout's",
          rc == 0 and open(os.path.join(out, "VirtualAndroidNext", "LICENSE"), "rb").read()
          == open(os.path.join(source, "LICENSE"), "rb").read())
    check("the Apache-2.0 text of the app's ported bridges is the checkout's",
          rc == 0 and open(os.path.join(out, "VirtualAndroidNext", "Apache-2.0.txt"), "rb").read()
          == open(os.path.join(source, "LICENSES", "Apache-2.0.txt"), "rb").read())
    check("gfxstream's and ANGLE's notices are copied",
          all(os.path.isfile(os.path.join(out, *p)) for p in
              [("gfxstream", "LICENSE"), ("gfxstream", "third_party", "stb", "LICENSE"),
               ("gfxstream", "patches", "0001-x.patch"), ("angle", "LICENSE")]
              + [("angle", "third_party", n, "LICENSE") for n in names]))
    check("ANGLE's notice names are recorded",
          rc == 0 and open(os.path.join(out, "angle", "angle-notices.txt")).read().split() == names)
    check("MoltenVK's notices and their names are staged",
          rc == 0 and os.path.isfile(os.path.join(out, "moltenvk", "LICENSE"))
          and all(os.path.isfile(os.path.join(out, "moltenvk", "third_party", n, "LICENSE")) for n in mvk_names)
          and open(os.path.join(out, "moltenvk", "moltenvk-notices.txt")).read().split() == mvk_names
          and "libMoltenVK.dylib" in open(os.path.join(out, "README.txt"), encoding="utf-8").read())

    def bundle(name, notices=True):
        app = os.path.join(work, name, "VirtualAndroidNext.app")
        shutil.rmtree(os.path.dirname(app), ignore_errors=True)
        for item in ("VanVM.framework/VanVM", "VanKernel.framework/VanKernel", "libvan_gfx.dylib",
                     "libgfxstream_backend.dylib", "libGLESv2.dylib", "libMoltenVK.dylib"):
            write(os.path.join(app, "Frameworks", item),
                  "binary net: slirp (libslirp 4.9.7)\n" if item.startswith("VanVM") else "binary\n")
        if notices:
            shutil.copytree(out, os.path.join(app, "Acknowledgements"))
        return app

    rc, text = run("check", bundle("complete"))
    check("check: a bundle with the notices passes", rc == 0)
    rc, text = run("check", bundle("bare", notices=False))
    check("check: a bundle without Acknowledgements fails",
          rc == 1 and "lacks Acknowledgements/linux/NOTICE" in text and "lacks Acknowledgements/angle/LICENSE" in text)
    app = bundle("no-kernel-notice")
    os.remove(os.path.join(app, "Acknowledgements", "linux", "NOTICE"))
    rc, text = run("check", app)
    check("check: no kernel NOTICE fails", rc == 1 and "linux/NOTICE" in text)
    app = bundle("no-angle-notice")
    shutil.rmtree(os.path.join(app, "Acknowledgements", "angle", "third_party", names[-1]))
    rc, text = run("check", app)
    check(f"check: no {names[-1]} notice fails", rc == 1 and f"angle/third_party/{names[-1]}" in text)
    app = bundle("no-moltenvk-notice")
    shutil.rmtree(os.path.join(app, "Acknowledgements", "moltenvk", "third_party", mvk_names[0]))
    rc, text = run("check", app)
    check(f"check: no MoltenVK {mvk_names[0]} notice fails",
          rc == 1 and f"moltenvk/third_party/{mvk_names[0]}" in text)
    app = bundle("no-slirp-notice")
    shutil.rmtree(os.path.join(app, "Acknowledgements", "libslirp"))
    rc, text = run("check", app)
    check("check: a VanVM with libslirp and no libslirp notices fails",
          rc == 1 and "libslirp/LICENSE" in text and "libslirp/MIT-NOTICES" in text)
    app = os.path.join(work, "simulator", "VirtualAndroidNext.app")
    os.makedirs(app)
    rc, text = run("check", app)
    check("check: a bundle without the frameworks passes", rc == 0)

    shutil.rmtree(os.path.join(prefix, "share", "moltenvk", "third_party", mvk_names[-1]))
    rc, text = run("stage", "--root", source, "--out", os.path.join(work, "refused"), "--kernel", kernel,
                   "--gfx-prefix", prefix)
    check(f"stage: a prefix with MoltenVK without its {mvk_names[-1]} notice is refused",
          rc == 1 and mvk_names[-1] in text and not os.path.exists(os.path.join(work, "refused")))
    os.remove(os.path.join(prefix, "lib", "libMoltenVK.dylib"))
    rc, text = run("stage", "--root", source, "--out", os.path.join(work, "no-mvk"), "--kernel", kernel,
                   "--gfx-prefix", prefix)
    check("stage: a prefix without MoltenVK stages no MoltenVK notices",
          rc == 0 and not os.path.exists(os.path.join(work, "no-mvk", "moltenvk")))
    shutil.rmtree(os.path.join(prefix, "share", "angle", "third_party", names[0]))
    rc, text = run("stage", "--root", source, "--out", os.path.join(work, "refused"), "--kernel", kernel,
                   "--gfx-prefix", prefix)
    check(f"stage: a prefix without the {names[0]} notice is refused",
          rc == 1 and names[0] in text and not os.path.exists(os.path.join(work, "refused")))
    os.remove(os.path.join(prefix, "share", "angle", "LICENSE"))
    rc, text = run("stage", "--root", source, "--out", os.path.join(work, "refused"), "--kernel", kernel,
                   "--gfx-prefix", prefix)
    check("stage: a prefix without ANGLE's LICENSE is refused", rc == 1)
    print(f"{failures} failure(s)")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())

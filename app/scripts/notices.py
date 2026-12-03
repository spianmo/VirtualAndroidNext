# SPDX-License-Identifier: GPL-2.0-or-later
"""The notices of the software the device build embeds (README.md, The
guest's frameworks).

  notices.py stage --out <dir> --kernel <kernel ELF> --gfx-prefix <prefix> [--slirp <tree>] [--root <checkout>]
  notices.py check <app bundle>

stage writes the notices directory that the app's embed phase copies to
<app>/Acknowledgements:

  README.txt              which notice covers which embedded binary
  VirtualAndroidNext/     LICENSE (GPL-2.0), LICENSES.md, SOURCE (revision),
                          Apache-2.0.txt (the app's host bridges ported from
                          the user's earlier VirtualAndroid app)
  linux/NOTICE            the kernel: version, upstream tarball and digest,
                          the patch series, the configuration fragments, the
                          image's SHA-256 and banner; GPL-2.0 (the text in
                          VirtualAndroidNext/LICENSE)
  gfxstream/              <prefix>/share/gfxstream (LICENSE, third_party/,
                          source.env, build.env, patches/)
  angle/                  <prefix>/share/angle (LICENSE, third_party/<name>/
                          for each of gfx/angle.env's ANGLE_NOTICES, build.env)
  moltenvk/               <prefix>/share/moltenvk, where the prefix has MoltenVK
                          (LICENSE, third_party/<name>/ for each of
                          gfx/moltenvk.env's MOLTENVK_NOTICES, build.env)
  libslirp/               with --slirp (the tree third_party/libslirp/
                          fetch.sh extracted, which VanVM.framework links):
                          LICENSE, COPYRIGHT, MIT-NOTICES (the notice of
                          each MIT-licensed source file), SOURCE (the pin)

It refuses a prefix without gfxstream's LICENSE, ANGLE's LICENSE or one of
the ANGLE_NOTICES, one with MoltenVK (lib/libMoltenVK.dylib) without its
LICENSE or one of the MOLTENVK_NOTICES, and a libslirp tree without its
LICENSE. check fails
(exit 1, naming what is missing) unless the bundle's Acknowledgements has
every notice the binaries in its Frameworks need: VanVM.framework and
libvan_gfx.dylib the project's (with the Apache-2.0 text of the app's
ported bridges), and VanVM.framework with libslirp in it (its "(libslirp "
string) libslirp's LICENSE and MIT-NOTICES, VanKernel.framework
linux/NOTICE, libgfxstream_backend.dylib gfxstream's LICENSE and at least
one third-party licence, libGLESv2.dylib ANGLE's LICENSE and each
ANGLE_NOTICES directory (the names recorded in angle/angle-notices.txt),
libMoltenVK.dylib MoltenVK's LICENSE and each MOLTENVK_NOTICES directory
(moltenvk/moltenvk-notices.txt).
"""
import argparse
import hashlib
import os
import re
import shutil
import subprocess
import sys

DIR = "Acknowledgements"
FRAGMENTS = ["common", "android", "board", "freestanding"]


def env_file(path):
    values = {}
    with open(path, encoding="utf-8") as f:
        for line in f:
            m = re.match(r"^([A-Z0-9_]+)=(.*)$", line.strip())
            if m:
                values[m.group(1)] = m.group(2).strip('"')
    return values


def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for block in iter(lambda: f.read(1 << 20), b""):
            h.update(block)
    return h.hexdigest()


def kernel_banner(path):
    with open(path, "rb") as f:
        data = f.read()
    m = re.search(rb"Linux version [\x20-\x7e]+", data)
    return m.group(0).decode("ascii").strip() if m else "(no banner found)"


def revision(root):
    try:
        rev = subprocess.run(["git", "-C", root, "rev-parse", "HEAD"], capture_output=True, text=True,
                             stdin=subprocess.DEVNULL, timeout=60, check=True).stdout.strip()
        dirty = subprocess.run(["git", "-C", root, "status", "--porcelain", "--untracked-files=no"],
                               capture_output=True, text=True, stdin=subprocess.DEVNULL, timeout=60,
                               check=True).stdout.strip()
        return rev + (" (with uncommitted changes)" if dirty else "")
    except (OSError, subprocess.SubprocessError):
        return "unknown (not a git checkout)"


def moltenvk_notice_names(root):
    notices = env_file(os.path.join(root, "gfx", "moltenvk.env")).get("MOLTENVK_NOTICES", "")
    return [n.split("=", 1)[0] for n in notices.split() if "=" in n]


def angle_notice_names(root):
    notices = env_file(os.path.join(root, "gfx", "angle.env")).get("ANGLE_NOTICES", "")
    return [item.split("=", 1)[0] for item in notices.split()]


def slirp_notices(tree, root, out):
    """libslirp's LICENSE, COPYRIGHT, the notice of each MIT file and the pin."""
    dest = os.path.join(out, "libslirp")
    os.makedirs(dest)
    for name in ("LICENSE", "COPYRIGHT"):
        shutil.copyfile(os.path.join(tree, name), os.path.join(dest, name))
    parts = []
    src = os.path.join(tree, "src")
    for name in sorted(os.listdir(src)):
        if not name.endswith((".c", ".h")):
            continue
        text = open(os.path.join(src, name), encoding="utf-8", errors="replace").read()
        if not re.match(r"/\* SPDX-License-Identifier: MIT \*/", text):
            continue
        m = re.search(r"/\*(?!\s*SPDX).*?\*/", text, re.S)
        if m:
            parts.append(f"src/{name}:\n{m.group(0)}\n")
    with open(os.path.join(dest, "MIT-NOTICES"), "w", encoding="utf-8") as f:
        f.write("libslirp's files under the MIT licence, each with its notice:\n\n" + "\n".join(parts))
    pin = env_file(os.path.join(root, "third_party", "libslirp", "source.env"))
    with open(os.path.join(dest, "SOURCE"), "w", encoding="utf-8") as f:
        f.write(f"libslirp {pin.get('LIBSLIRP_VERSION', '?')}: {pin.get('LIBSLIRP_ARCHIVE_URL', '?')}\n"
                f"  SHA-256 {pin.get('LIBSLIRP_ARCHIVE_SHA256', '?')}\n"
                f"  licence: {pin.get('LIBSLIRP_LICENSE', '?')} (LICENSE, COPYRIGHT, MIT-NOTICES)\n"
                "  built against VirtualAndroidNext's GLib shim (runtime/src/slirp_glib/), no GLib\n")
    return len(parts)


def stage(args):
    root = os.path.abspath(args.root)
    out = os.path.abspath(args.out)
    prefix = os.path.abspath(args.gfx_prefix)
    gfx = os.path.join(prefix, "share", "gfxstream")
    angle = os.path.join(prefix, "share", "angle")
    names = angle_notice_names(root)
    missing = [p for p in (os.path.join(gfx, "LICENSE"), os.path.join(angle, "LICENSE")) if not os.path.isfile(p)]
    missing += [os.path.join(angle, "third_party", n) for n in names
                if not os.path.isdir(os.path.join(angle, "third_party", n))
                or not os.listdir(os.path.join(angle, "third_party", n))]
    mvk = os.path.join(prefix, "share", "moltenvk")
    has_mvk = os.path.isfile(os.path.join(prefix, "lib", "libMoltenVK.dylib"))
    mvk_names = moltenvk_notice_names(root)
    if has_mvk:
        if not os.path.isfile(os.path.join(mvk, "LICENSE")):
            missing.append(os.path.join(mvk, "LICENSE"))
        missing += [os.path.join(mvk, "third_party", n) for n in mvk_names
                    if not os.path.isdir(os.path.join(mvk, "third_party", n))
                    or not os.listdir(os.path.join(mvk, "third_party", n))]
    if missing:
        print("notices: the prefix lacks " + ", ".join(missing), file=sys.stderr)
        return 1
    if args.slirp and not os.path.isfile(os.path.join(args.slirp, "LICENSE")):
        print(f"notices: {args.slirp} is not a libslirp tree (no LICENSE)", file=sys.stderr)
        return 1
    shutil.rmtree(out, ignore_errors=True)
    os.makedirs(out)

    own = os.path.join(out, "VirtualAndroidNext")
    os.makedirs(own)
    shutil.copyfile(os.path.join(root, "LICENSE"), os.path.join(own, "LICENSE"))
    shutil.copyfile(os.path.join(root, "LICENSES", "README.md"), os.path.join(own, "LICENSES.md"))
    shutil.copyfile(os.path.join(root, "LICENSES", "Apache-2.0.txt"), os.path.join(own, "Apache-2.0.txt"))
    rev = revision(root)
    with open(os.path.join(own, "SOURCE"), "w", encoding="utf-8") as f:
        f.write("VirtualAndroidNext, the source of the application, VanVM.framework and\n"
                "libvan_gfx.dylib, and of the kernel's patch series and configuration\n"
                f"revision: {rev}\n")

    src = env_file(os.path.join(root, "kernel", "source.env"))
    series = os.path.join(root, "kernel", "patches", "series.tsv")
    final_tree = "unknown"
    patches = 0
    with open(series, encoding="utf-8") as f:
        for line in f:
            m = re.match(r"^# Final tree: ([0-9a-f]+)", line)
            if m:
                final_tree = m.group(1)
            elif line.split("\t", 1)[0].endswith(".patch"):
                patches += 1
    os.makedirs(os.path.join(out, "linux"))
    with open(os.path.join(out, "linux", "NOTICE"), "w", encoding="utf-8") as f:
        f.write(
            "VanKernel.framework contains the Linux kernel, as User-Mode Linux with an\n"
            "arm64 subarchitecture built as a freestanding image.\n\n"
            "Licence: GPL-2.0 (Linux's COPYING: GPL-2.0 WITH Linux-syscall-note; some\n"
            "files are under other licences their SPDX lines name). The GPL-2.0 text:\n"
            "../VirtualAndroidNext/LICENSE.\n\n"
            "Source:\n"
            f"  upstream: {src.get('KERNEL_TARBALL', '?')} (Linux {src.get('KERNEL_VERSION', '?')}),\n"
            f"            {src.get('KERNEL_MIRROR_DEFAULT', '?')}/{src.get('KERNEL_TARBALL', '?')}\n"
            f"            SHA-256 {src.get('KERNEL_SHA256', '?')}\n"
            f"  patches:  kernel/patches of VirtualAndroidNext, {patches} patches\n"
            f"            (series.tsv; tree after the last: {final_tree})\n"
            "  configuration: kernel/config/{" + ",".join(FRAGMENTS) + "}.fragment\n"
            f"  VirtualAndroidNext revision of this build: {rev}\n"
            "  how it is built: kernel/README.md (The freestanding image)\n\n"
            f"The image: SHA-256 {sha256(args.kernel)}\n"
            f"  {kernel_banner(args.kernel)}\n")

    shutil.copytree(gfx, os.path.join(out, "gfxstream"))
    shutil.copytree(angle, os.path.join(out, "angle"))
    with open(os.path.join(out, "angle", "angle-notices.txt"), "w", encoding="utf-8") as f:
        f.write("".join(n + "\n" for n in names))
    if has_mvk:
        shutil.copytree(mvk, os.path.join(out, "moltenvk"))
        with open(os.path.join(out, "moltenvk", "moltenvk-notices.txt"), "w", encoding="utf-8") as f:
            f.write("".join(n + "\n" for n in mvk_names))
    if args.slirp:
        slirp_notices(os.path.abspath(args.slirp), root, out)

    with open(os.path.join(out, "README.txt"), "w", encoding="utf-8") as f:
        f.write(
            "Notices of the software in this application\n\n"
            "The application, VanVM.framework (the in-process guest: runtime, A64\n"
            "engine, devices) and libvan_gfx.dylib (the renderer's glue):\n"
            "  VirtualAndroidNext, GPL-2.0-or-later except where a file says otherwise\n"
            "  (VirtualAndroidNext/LICENSE, LICENSES.md, SOURCE); the application's host\n"
            "  bridges ported from VirtualAndroid are Apache-2.0, Copyright 2026 The\n"
            "  VirtualAndroid Authors (VirtualAndroidNext/Apache-2.0.txt)\n"
            "VanKernel.framework: the Linux kernel, GPL-2.0 (linux/NOTICE)\n"
            "libgfxstream_backend.dylib: gfxstream, Apache-2.0, with the code of others\n"
            "  its build includes (gfxstream/LICENSE, gfxstream/third_party/; the\n"
            "  changes made to it: gfxstream/patches/)\n"
            "libGLESv2.dylib: ANGLE (WebKit's subset), BSD-3-Clause, with the code of\n"
            "  others it compiles in (angle/LICENSE, angle/third_party/)\n"
            + ("libMoltenVK.dylib: MoltenVK (Vulkan on Metal), Apache-2.0, with the code\n"
               "  of others it contains (moltenvk/LICENSE, moltenvk/third_party/)\n" if has_mvk else "")
            + ("VanVM.framework also contains libslirp, the guest's network, BSD-3-Clause\n"
               "  and MIT (libslirp/LICENSE, COPYRIGHT, MIT-NOTICES, SOURCE)\n" if args.slirp else ""))
    print(f"notices: {out}")
    return 0


def check(args):
    app = args.bundle
    notices = os.path.join(app, DIR)
    frameworks = os.path.join(app, "Frameworks")
    missing = []

    def need(rel, directory=False):
        path = os.path.join(notices, rel)
        ok = os.path.isdir(path) and os.listdir(path) if directory else os.path.isfile(path) and os.path.getsize(path)
        if not ok:
            missing.append(f"{DIR}/{rel}")

    def embedded(name):
        return os.path.exists(os.path.join(frameworks, name))

    embedded_any = False
    if embedded("VanVM.framework") or embedded("libvan_gfx.dylib"):
        embedded_any = True
        need("README.txt")
        need("VirtualAndroidNext/LICENSE")
        need("VirtualAndroidNext/SOURCE")
        need("VirtualAndroidNext/Apache-2.0.txt")
    vm = os.path.join(frameworks, "VanVM.framework", "VanVM")
    if os.path.isfile(vm) and b"(libslirp " in open(vm, "rb").read():
        need("libslirp/LICENSE")
        need("libslirp/MIT-NOTICES")
    if embedded("VanKernel.framework"):
        embedded_any = True
        need("linux/NOTICE")
        need("VirtualAndroidNext/LICENSE")
    if embedded("libgfxstream_backend.dylib"):
        embedded_any = True
        need("gfxstream/LICENSE")
        need("gfxstream/third_party", directory=True)
    if embedded("libGLESv2.dylib"):
        embedded_any = True
        need("angle/LICENSE")
        names_file = os.path.join(notices, "angle", "angle-notices.txt")
        if os.path.isfile(names_file):
            for name in open(names_file, encoding="utf-8").read().split():
                need(f"angle/third_party/{name}", directory=True)
        else:
            missing.append(f"{DIR}/angle/angle-notices.txt")
    if embedded("libMoltenVK.dylib"):
        embedded_any = True
        need("moltenvk/LICENSE")
        names_file = os.path.join(notices, "moltenvk", "moltenvk-notices.txt")
        if os.path.isfile(names_file):
            for name in open(names_file, encoding="utf-8").read().split():
                need(f"moltenvk/third_party/{name}", directory=True)
        else:
            missing.append(f"{DIR}/moltenvk/moltenvk-notices.txt")
    if not embedded_any:
        print(f"notices: {app} embeds none of the guest's frameworks")
        return 0
    for m in sorted(set(missing)):
        print(f"notices: {app} lacks {m}", file=sys.stderr)
    if missing:
        return 1
    print(f"notices: every embedded binary's notice is in {DIR}/")
    return 0


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    s = sub.add_parser("stage")
    s.add_argument("--out", required=True)
    s.add_argument("--kernel", required=True)
    s.add_argument("--gfx-prefix", required=True)
    s.add_argument("--slirp", help="the libslirp tree VanVM.framework links")
    s.add_argument("--root", default=os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
    c = sub.add_parser("check")
    c.add_argument("bundle")
    args = ap.parse_args()
    return stage(args) if args.cmd == "stage" else check(args)


if __name__ == "__main__":
    sys.exit(main())

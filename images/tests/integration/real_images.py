#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Install and prepare every real stock image found in the sample directories
(SDK zips, or unpacked arm64-v8a/ directories), then check the result against
the profile: e2fsck -fn on the new userdata and cache, the androidboot.*
set on the command line or in the bootconfig trailer (whose checksum is
verified independently), vbmeta values from VerifiedBootParams.textproto,
the overlay (cpio -t), the initrd as the kernel's initramfs unpacker reads it
(stock ramdisk, then modules.load and the debug ramdisk files), the disk
order, devices, display and pipe transport in boot.json; with
--bootconfig-tool also through the kernel's own bootconfig parser. Each image
is prepared twice: with the profile defaults and with the B1 launch options
(no boot animation, permissive SELinux, ro.hw_timeout_multiplier through the
debug ramdisk). The API 37.0 result must be exactly the B1 boot inputs, and
its differences from the stock emulator's (STOCK_37) exactly the documented
ones. Images below API 28 must install and be refused by prepare."""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import xml.etree.ElementTree as ET
import zipfile
import zlib
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "pylib"))
import vanprofile  # noqa: E402

SERIAL = "VANTEST01"
ROLES = [("vda", "system"), ("vdb", "cache"), ("vdc", "userdata"), ("vdd", "metadata"), ("vde", "vendor")]
# docs/architecture.md, "Virtual hardware".
DISK_MMIO = [0xa003600, 0xa003800, 0xa003a00, 0xa003c00, 0xa003e00]
B1_OPTIONS = ["--no-boot-anim", "--selinux", "permissive", "--hw-timeout-multiplier", "20"]
DEVICE_SWITCHES = ["rng", "net", "battery", "sync", "rtc", "pipe", "address_space", "vsock", "console",
                   "keyboard", "goldfish_events"]

# The stock emulator 37.2.13 with system-images;android-37.0;default;arm64-v8a
# r6 (-gpu auto, 4 GB): /proc/bootconfig without the per-instance serialno,
# avd_name and adb key, and /proc/cmdline (GKI built-in words, the -append
# string, the emulator's additions).
STOCK_37 = {
    "androidboot.boot_devices": "a003600.virtio_mmio",
    "androidboot.dalvik.vm.heapsize": "576m",
    "androidboot.debug.hwui.renderer": "skiagl",
    "androidboot.hardware": "ranchu",
    "androidboot.hardware.gltransport": "pipe",
    "androidboot.hardware.vulkan": "ranchu",
    "androidboot.logcat": "*:V",
    "androidboot.opengles.version": "196609",
    "androidboot.qemu": "1",
    "androidboot.qemu.camera_hq_edge_processing": "0",
    "androidboot.qemu.camera_protocol_ver": "1",
    "androidboot.qemu.cpuvulkan.version": "4210688",
    "androidboot.qemu.gltransport.drawFlushInterval": "800",
    "androidboot.qemu.gltransport.name": "pipe",
    "androidboot.qemu.hwcodec.avcdec": "2",
    "androidboot.qemu.hwcodec.hevcdec": "2",
    "androidboot.qemu.hwcodec.vpxdec": "2",
    "androidboot.qemu.settings.system.screen_off_timeout": "2147483647",
    "androidboot.qemu.skin": "1080x2340",
    "androidboot.qemu.virtiowifi": "1",
    "androidboot.qemu.vsync": "60",
    "androidboot.vbmeta.digest": "3f7c1a0da110857be30997f221bcefb8f0f687866fd41cfa56f0604357d4ca84",
    "androidboot.vbmeta.hash_alg": "sha256",
    "androidboot.vbmeta.size": "6784",
    "androidboot.veritymode": "enforcing",
}
STOCK_37_CMDLINE = ("console=ttynull stack_depot_disable=on cgroup_disable=pressure kasan.stacktrace=off "
                    "kvm-arm.mode=protected bootconfig 8250.nr_uarts=1 no_timer_check console=ttyAMA0,38400 "
                    "keep_bootcon earlyprintk=ttyAMA0 ndns=2 loop.max_part=7 printk.devkmsg=on bootconfig ndns=2 "
                    "mac80211_hwsim.radios=0").split()
# Our API 37.0 B1 bootconfig against STOCK_37: key -> (ours, stock), None
# where absent; images/README.md gives the reason of each.
B1_37_DIFF = {
    "androidboot.debug.sf.nobootanimation": ("1", None),
    "androidboot.hardware.vulkan": (None, "ranchu"),
    "androidboot.logcat": ("*:I", "*:V"),
    "androidboot.opengles.version": ("196608", "196609"),
    "androidboot.qemu.camera_hq_edge_processing": (None, "0"),
    "androidboot.qemu.cpuvulkan.version": (None, "4210688"),
    "androidboot.qemu.hwcodec.avcdec": (None, "2"),
    "androidboot.qemu.hwcodec.hevcdec": (None, "2"),
    "androidboot.qemu.hwcodec.vpxdec": (None, "2"),
    "androidboot.qemu.skin": ("720x1280", "1080x2340"),
    "androidboot.qemu.virtiowifi": (None, "1"),
    "androidboot.selinux": ("permissive", None),
    "androidboot.verifiedbootstate": ("orange", None),
}
B1_37_CMDLINE = ("cgroup_disable=pressure 8250.nr_uarts=1 loop.max_part=7 printk.devkmsg=on "
                 "mac80211_hwsim.radios=0 bootconfig")
# Stock command-line words we do not generate (the runtime adds its own
# console and memory words).
STOCK_37_CMDLINE_DROPPED = {"console=ttynull", "stack_depot_disable=on", "kasan.stacktrace=off",
                            "kvm-arm.mode=protected", "no_timer_check", "console=ttyAMA0,38400", "keep_bootcon",
                            "earlyprintk=ttyAMA0", "ndns=2"}


def run(args, timeout=3600):
    return subprocess.run([str(a) for a in args], capture_output=True, text=True, stdin=subprocess.DEVNULL,
                          timeout=timeout)


def parse_properties(text: str) -> dict[str, str]:
    out = {}
    for line in text.splitlines():
        line = line.strip()
        if line and not line.startswith(("#", "!")) and "=" in line:
            k, v = line.split("=", 1)
            out[k.strip()] = v.strip()
    return out


def identity(source: Path) -> dict[str, str] | None:
    try:
        if source.is_file():
            with zipfile.ZipFile(source) as z:
                names = [n for n in z.namelist() if n.endswith("source.properties")]
                if not names:
                    return None
                return parse_properties(z.read(min(names, key=len)).decode("utf-8", "replace"))
        return parse_properties((source / "source.properties").read_text(encoding="utf-8", errors="replace"))
    except (OSError, zipfile.BadZipFile):
        return None


def local(tag: str) -> str:
    return tag.rsplit("}", 1)[-1]


def index_archives(cache: Path) -> dict[str, tuple[str, int]]:
    """SHA-1 of every complete archive in the cached indexes -> (package path,
    revision); read here independently of vanimg."""
    out: dict[str, tuple[str, int]] = {}
    listing = cache / "index.txt"
    if not listing.is_file():
        return out
    for rel in listing.read_text().split():
        root = ET.parse(cache / rel).getroot()
        for pkg in root:
            if local(pkg.tag) != "remotePackage":
                continue
            rev = 0
            for child in pkg:
                if local(child.tag) == "revision":
                    for r in child:
                        if local(r.tag) == "major":
                            rev = int(r.text.strip())
            for el in pkg.iter():
                if local(el.tag) == "checksum" and el.text:
                    out[el.text.strip().lower()] = (pkg.get("path", ""), rev)
    return out


def sha1_of(path: Path) -> str:
    h = hashlib.sha1()
    with open(path, "rb") as f:
        while chunk := f.read(1 << 22):
            h.update(chunk)
    return h.hexdigest()


def candidates(dirs: list[Path]) -> list[Path]:
    zips, unpacked = [], []
    for d in dirs:
        for depth_glob in ("*.zip", "*/*.zip"):
            zips += sorted(d.glob(depth_glob))
        for g in ("arm64-v8a", "*/arm64-v8a", "*/*/arm64-v8a"):
            unpacked += sorted(p for p in d.glob(g) if (p / "source.properties").is_file())
    return zips + unpacked


def bootconfig_from_initrd(data: bytes) -> dict[str, str]:
    magic = b"#BOOTCONFIG\n"
    end = len(data)
    for back in range(4):
        if data[end - len(magic) - back:end - back] == magic:
            at = end - len(magic) - back
            break
    else:
        raise ValueError("no #BOOTCONFIG trailer")
    size = int.from_bytes(data[at - 8:at - 4], "little")
    csum = int.from_bytes(data[at - 4:at], "little")
    body = data[at - 8 - size:at - 8]
    if sum(body) & 0xFFFFFFFF != csum:
        raise ValueError("bootconfig checksum mismatch")
    out = {}
    for line in body.split(b"\0", 1)[0].decode().splitlines():
        k, v = line.split("=", 1)
        out[k.strip()] = v.strip().strip('"\'')
    return out


def bootconfig_start(data: bytes) -> int:
    """Where the kernel cuts the initrd (init/main.c): the bootconfig data,
    or the end when there is no trailer."""
    magic = b"#BOOTCONFIG\n"
    for back in range(4):
        end = len(data) - back
        if data[end - len(magic):end] == magic:
            size = int.from_bytes(data[end - len(magic) - 8:end - len(magic) - 4], "little")
            return end - len(magic) - 8 - size
    return len(data)


def lz4_block(src: bytes) -> bytes:
    """One LZ4 block (the legacy frame's chunks)."""
    out = bytearray()
    i, n = 0, len(src)
    while i < n:
        token = src[i]
        i += 1
        lit = token >> 4
        if lit == 15:
            while True:
                b = src[i]
                i += 1
                lit += b
                if b != 255:
                    break
        out += src[i:i + lit]
        i += lit
        if i >= n:
            break
        off = src[i] | (src[i + 1] << 8)
        i += 2
        ml = token & 15
        if ml == 15:
            while True:
                b = src[i]
                i += 1
                ml += b
                if b != 255:
                    break
        ml += 4
        if off == 0 or off > len(out):
            raise ValueError("lz4: bad match offset")
        start = len(out) - off
        if off >= ml:
            out += out[start:start + ml]
        else:
            pattern = bytes(out[start:])
            out += (pattern * (ml // off + 1))[:ml]
    return bytes(out)


def unlz4_legacy(data: bytes) -> tuple[bytes, int]:
    """lib/decompress_unlz4.c on a buffer: legacy frames, stops at a zero
    chunk size or the end; returns the output and the bytes consumed."""
    magic = 0x184C2102
    if int.from_bytes(data[:4], "little") != magic:
        raise ValueError("lz4: invalid header")
    pos, out = 4, bytearray()
    while len(data) - pos >= 4:
        chunk = int.from_bytes(data[pos:pos + 4], "little")
        if chunk == magic:
            pos += 4
            continue
        if chunk == 0:
            break
        pos += 4
        if chunk > len(data) - pos:
            raise ValueError("lz4: data corrupted")
        out += lz4_block(data[pos:pos + chunk])
        pos += chunk
    return bytes(out), pos


def newc_archives(buf: bytes, base: int, files: dict) -> int:
    """init/initramfs.c's cpio state machine over buf (this_header = base at
    its start): archives, each ending in TRAILER!!!, with zero padding between
    them. Returns the bytes consumed; files maps name -> (mode, data)."""
    pos = 0
    while pos < len(buf):
        if buf[pos] == 0:
            pos += 1
            continue
        if (base + pos) & 3:
            raise ValueError(f"cpio header at {base + pos:#x} is not 4-byte aligned")
        if buf[pos:pos + 6] not in (b"070701", b"070702"):
            return pos
        fields = [int(buf[pos + 6 + 8 * k:pos + 14 + 8 * k], 16) for k in range(13)]
        mode, size, namesize = fields[1], fields[6], fields[11]
        name_at = pos + 110
        name = buf[name_at:name_at + namesize - 1].decode()
        body = name_at + namesize
        body += -(base + body) & 3
        data = buf[body:body + size]
        pos = body + size
        pos += -(base + pos) & 3
        if name == "TRAILER!!!":
            continue
        if (mode & 0o170000) == 0o040000 and name in files:
            continue    # an existing directory keeps its mode
        files[name] = (mode, bytes(data))
    return pos


def kernel_unpack(initrd: bytes) -> dict:
    """The rootfs the kernel builds from the initrd (unpack_to_rootfs): zero
    bytes are skipped, an aligned '0' starts uncompressed cpio, anything else
    is a compressed stream (gzip or LZ4 legacy) of cpio archives."""
    data = initrd[:bootconfig_start(initrd)]
    files: dict = {}
    pos = this_header = 0
    while pos < len(data):
        if data[pos] == ord("0") and not this_header & 3:
            n = newc_archives(data[pos:], this_header, files)
            if n == 0:
                raise ValueError(f"no cpio magic at {pos:#x}")
            pos += n
            this_header += n
            continue
        if data[pos] == 0:
            pos += 1
            this_header += 1
            continue
        saved = this_header
        if data[pos:pos + 2] == b"\x1f\x8b":
            d = zlib.decompressobj(16 + zlib.MAX_WBITS)
            out = d.decompress(data[pos:])
            if not d.eof:
                raise ValueError("gzip stream does not end")
            used = len(data) - pos - len(d.unused_data)
        elif data[pos:pos + 4] == (0x184C2102).to_bytes(4, "little"):
            out, used = unlz4_legacy(data[pos:])
        else:
            raise ValueError(f"invalid magic at {pos:#x}")
        n = newc_archives(out, 0, files)
        if n != len(out):
            raise ValueError("junk within compressed archive")
        this_header = saved + used
        pos += used
    return files


def literal_items(section: dict[str, str]) -> dict[str, str]:
    return {k: v for k, v in section.items() if v and "${" not in v}


def check_prepared(inst: Path, out: Path, manifest: dict, profiles_dir: Path, e2fsck: str | None,
                   bootconfig_tool: str | None, options: bool) -> list[str]:
    problems = []
    boot = json.loads((out / "boot.json").read_text())
    if boot.get("format") != 2:
        return [f"boot.json format {boot.get('format')}"]
    prof = vanprofile.load(profiles_dir / f"{manifest['support']['profile']}.profile")
    cmdline = boot["kernel_cmdline"]
    words = cmdline.split()
    props = vanprofile.section(prof, "props")
    delivery = prof["boot.props"]
    if delivery == "bootconfig":
        if "bootconfig" not in words:
            problems.append("cmdline lacks 'bootconfig'")
        if "androidboot." in cmdline:
            problems.append("androidboot.* on the cmdline with bootconfig delivery")
        initrd = Path(boot["initrd"]["path"]).read_bytes()
        delivered = bootconfig_from_initrd(initrd)
        if delivered != boot["androidboot"]:
            problems.append("bootconfig trailer differs from boot.json")
        if bootconfig_tool:
            # The kernel's tools/bootconfig parses the trailer with lib/bootconfig.c.
            t = run([bootconfig_tool, "-l", boot["initrd"]["path"]], timeout=60)
            listed = {}
            for line in t.stdout.splitlines():
                if " = " in line:
                    k, v = line.split(" = ", 1)
                    listed[k.strip()] = v.strip().strip('"\'')
            if t.returncode != 0 or listed != boot["androidboot"]:
                problems.append(f"kernel bootconfig tool: exit {t.returncode}, "
                                f"{len(listed)} keys: {t.stderr.strip()[:300]}")
    else:
        delivered = {}
        for w in words:
            if w.startswith("androidboot."):
                k, v = w.split("=", 1)
                delivered[k] = v
        for k, v in literal_items(vanprofile.section(prof, "cmdline_props")).items():
            if f"{k}={v}" not in words:
                problems.append(f"cmdline lacks {k}={v}")
    for k, v in literal_items(props).items():
        if delivered.get("androidboot." + k) != v:
            problems.append(f"androidboot.{k}: {delivered.get('androidboot.' + k)!r} != {v!r}")
    if delivered.get("androidboot.serialno") != SERIAL:
        problems.append("serialno")
    want_selinux = "permissive" if options or prof.get("boot.selinux") == "permissive" else "enforcing"
    if (delivered.get("androidboot.selinux") == "permissive") != (want_selinux == "permissive") or \
            boot["selinux"] != want_selinux:
        problems.append(f"selinux {boot['selinux']}, androidboot.selinux {delivered.get('androidboot.selinux')!r}")
    debug = options and prof.get("boot.debug_ramdisk") == "force_debuggable"
    if (delivered.get("androidboot.verifiedbootstate") == "orange") != debug:
        problems.append(f"androidboot.verifiedbootstate {delivered.get('androidboot.verifiedbootstate')!r}")
    if boot["boot_animation"] == options:
        problems.append(f"boot_animation {boot['boot_animation']}")
    effect = prof.get("options.no_boot_animation", "")
    target, _, kv = effect.partition(":")
    key, _, value = kv.partition("=")
    where = {"props": {k[len("androidboot."):]: v for k, v in delivered.items()},
             "qemud_props": boot["qemud_props"]}.get(target, {})
    if (where.get(key) == value) != options:
        problems.append(f"no_boot_animation effect {effect!r} {'missing' if options else 'present'}")
    want_debug = {"ro.hw_timeout_multiplier": "20"} if debug else {}
    if boot["debug_props"] != want_debug or boot["hw_timeout_multiplier"] != (20 if debug else 0):
        problems.append(f"debug props {boot['debug_props']}")
    # The board, transport and display as the profile states them.
    devices = vanprofile.section(prof, "devices")
    for sw in DEVICE_SWITCHES:
        if boot["devices"][sw] != (devices[sw] == "1"):
            problems.append(f"devices.{sw}")
    for sw in ("console2", "sound", "wifi"):
        if boot["devices"][sw] != (devices.get(sw, "0") == "1"):
            problems.append(f"devices.{sw}")
    if boot["devices"]["touchscreens"] != int(devices["touchscreens"]):
        problems.append("devices.touchscreens")
    tokens = []
    for port in boot["devices"]["console_ports"]:
        tokens.append(("hvc" if port["console"] else "port") + (":" + port["name"] if port["name"] else ""))
    if tokens != devices["console_ports"].split():
        problems.append(f"console ports {tokens}")
    tokens2 = ["-"] * (max([p["id"] for p in boot["devices"]["console2_ports"]], default=-1) + 1)
    for port in boot["devices"]["console2_ports"]:
        tokens2[port["id"]] = "port:" + port["name"]
    if tokens2 != devices.get("console2_ports", "").split():
        problems.append(f"console2 ports {tokens2}")
    tr = boot["transport"]
    for k in ("pipe_device", "graphics", "services", "services_fallback", "adb", "binder"):
        if tr[k] != prof[f"transport.{k}"]:
            problems.append(f"transport.{k} {tr[k]!r}")
    if tr["graphics_services"] != prof["transport.graphics_services"].split():
        problems.append("transport.graphics_services")
    if (tr["vsock_guest_cid"], tr["vsock_host_cid"], tr["vsock_pipe_port"], tr["adb_port"]) != (77, 2, 5000, 5555):
        problems.append("vsock CIDs and ports")
    skin = prof["defaults.skin"].split("x")
    disp = boot["display"]
    if [disp["width"], disp["height"]] != [int(s) for s in skin] or \
            disp["density"] != int(prof["defaults.lcd_density"]) or disp["vsync"] != int(prof["defaults.vsync"]):
        problems.append(f"display {disp}")
    vbp = inst / "VerifiedBootParams.textproto"
    if vbp.is_file():
        for m in re.finditer(r'param:\s*"([^=]+)=([^"]*)"', vbp.read_text()):
            if delivered.get(m.group(1)) != m.group(2):
                problems.append(f"{m.group(1)} not delivered from VerifiedBootParams")
    elif props.get("vbmeta.digest"):
        problems.append("profile needs vbmeta but the image has no VerifiedBootParams")
    if prof["boot.initrd"] == "none":
        if boot["initrd"] is not None or f"root={prof['boot.root']}" not in words:
            problems.append("no-initrd boot not set up")
    else:
        info = boot["initrd"]
        initrd = Path(info["path"]).read_bytes()
        ramdisk = (inst / "ramdisk.img").read_bytes()
        if initrd[:len(ramdisk)] != ramdisk or info["ramdisk_size"] != len(ramdisk):
            problems.append("initrd does not start with the stock ramdisk")
        # What first-stage init finds: the stock ramdisk's files, the empty
        # modules.load, the debug ramdisk files.
        try:
            rootfs = kernel_unpack(initrd)
            stock = kernel_unpack(ramdisk)
            if "init" not in rootfs or rootfs["init"] != stock.get("init"):
                problems.append("unpacked initrd lacks the stock init")
            for path in prof.get("boot.modules_overlay", "").split():
                if rootfs.get(path, (0, b"x"))[1] != b"":
                    problems.append(f"unpacked {path} is not empty")
            if debug:
                if "force_debuggable" not in rootfs or \
                        rootfs.get("adb_debug.prop", (0, b""))[1] != b"ro.hw_timeout_multiplier=20\n":
                    problems.append("unpacked initrd lacks the debug ramdisk files")
            elif "force_debuggable" in rootfs:
                problems.append("force_debuggable without the debug options")
            changed = {k for k in rootfs if stock.get(k) != rootfs[k]}
            expected = set(prof.get("boot.modules_overlay", "").split()) | \
                ({"force_debuggable", "adb_debug.prop"} if debug else set())
            if changed - expected:
                problems.append(f"overlay changes more than expected: {sorted(changed - expected)[:5]}")
        except (ValueError, IndexError) as e:
            problems.append(f"initramfs unpack: {e}")
        if prof.get("boot.modules_overlay") or debug:
            ov = initrd[info["overlay_offset"]:info["overlay_offset"] + info["overlay_size"]]
            if info["overlay_offset"] % 4 or any(initrd[len(ramdisk):info["overlay_offset"]]):
                problems.append("overlay not on a zero-padded 4-byte boundary")
            if shutil.which("cpio"):
                (out / "overlay.cpio").write_bytes(ov)
                with open(out / "overlay.cpio", "rb") as f:
                    t = subprocess.run(["cpio", "-t"], stdin=f, capture_output=True, text=True, timeout=60)
                listed = t.stdout.split()
                want = prof.get("boot.modules_overlay", "").split() + (["force_debuggable", "adb_debug.prop"]
                                                                       if debug else [])
                if t.returncode != 0 or not set(want) <= set(listed):
                    problems.append(f"cpio -t: {t.returncode} {listed} {t.stderr.strip()}")
    disks = [(d["slot"], d["role"]) for d in boot["disks"]]
    if disks != ROLES:
        problems.append(f"disk order {disks}")
    if [d["mmio"] for d in boot["disks"]] != DISK_MMIO:
        problems.append(f"disk addresses {[hex(d['mmio']) for d in boot['disks']]}")
    if prof["boot.initrd"] != "none" and delivered.get("androidboot.boot_devices") != "a003600.virtio_mmio":
        problems.append(f"androidboot.boot_devices {delivered.get('androidboot.boot_devices')!r}")
    if boot.get("serial") != SERIAL:
        problems.append(f"boot.json serial {boot.get('serial')!r}")
    if prof.get("boot.dt_fstab") == "vendor":
        dev = boot["device_tree"]["fstab"].get("vendor.dev")
        if dev != "/dev/block/platform/a003e00.virtio_mmio/by-name/vendor":
            problems.append(f"DT fstab vendor.dev {dev!r}")
    if Path(boot["disks"][0]["path"]) != inst / "system.img":
        problems.append("vda is not system.img")
    if e2fsck and not options:
        for name in ("userdata.img", "cache.img"):
            r = run([e2fsck, "-fn", out / name], timeout=600)
            if r.returncode != 0:
                problems.append(f"e2fsck -fn {name}: exit {r.returncode}: {r.stdout[-1500:]}")
    if manifest["package"]["api_level"] == "37.0" and options:
        problems += check_b1_37(boot, delivered)
    return problems


def check_b1_37(boot: dict, delivered: dict[str, str]) -> list[str]:
    """API 37.0 with the B1 options: the exact command line, and exactly the
    documented differences from the stock emulator's bootconfig."""
    problems = []
    if boot["kernel_cmdline"] != B1_37_CMDLINE:
        problems.append(f"37.0 cmdline {boot['kernel_cmdline']!r}")
    ours = {k: v for k, v in delivered.items() if k != "androidboot.serialno"}
    diff = {k: (ours.get(k), STOCK_37.get(k)) for k in set(ours) | set(STOCK_37) if ours.get(k) != STOCK_37.get(k)}
    if diff != B1_37_DIFF:
        problems.append(f"37.0 bootconfig vs stock: unexpected {sorted(set(diff.items()) ^ set(B1_37_DIFF.items()))}")
    words = boot["kernel_cmdline"].split()
    dropped = set(STOCK_37_CMDLINE) - set(words)
    if dropped != STOCK_37_CMDLINE_DROPPED or set(words) - set(STOCK_37_CMDLINE):
        problems.append(f"37.0 cmdline vs stock: dropped {sorted(dropped)}, added "
                        f"{sorted(set(words) - set(STOCK_37_CMDLINE))}")
    print("API 37.0 B1 boot inputs:")
    print(f"  cmdline: {boot['kernel_cmdline']}")
    for k, v in sorted(delivered.items()):
        stock = STOCK_37.get(k)
        note = "" if stock == v else f"   (stock: {stock})" if stock is not None else "   (not in stock)"
        print(f"  {k}={v}{note}")
    for k in sorted(set(STOCK_37) - set(delivered)):
        print(f"  {k} omitted   (stock: {STOCK_37[k]})")
    return problems


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--vanimg", required=True)
    ap.add_argument("--profiles", type=Path, required=True)
    ap.add_argument("--samples", type=Path, action="append", required=True)
    ap.add_argument("--e2fsck")
    ap.add_argument("--bootconfig-tool", help="the kernel's tools/bootconfig binary")
    ap.add_argument("--mirror", default=os.environ.get("VAN_IMAGES_MIRROR", ""))
    ap.add_argument("--keep", action="store_true", help="keep installed images and instances")
    args = ap.parse_args()
    scratch = Path(os.environ.get("VAN_TEST_SCRATCH", "/tmp/vanimg-real"))
    if scratch.exists():
        shutil.rmtree(scratch)
    scratch.mkdir(parents=True)
    common = ["--profiles", args.profiles, "--quiet", "--cache", scratch / "cache"]
    if args.mirror:
        common += ["--mirror", args.mirror]
    have_catalog = run([args.vanimg, "catalog"] + common, timeout=900).returncode == 0
    print(f"catalog for SHA-1 verification: {'yes' if have_catalog else 'no (offline)'}")
    archives = index_archives(scratch / "cache") if have_catalog else {}

    rows, failures, seen = [], 0, set()
    for src in candidates(args.samples):
        sp = identity(src)
        if not sp or sp.get("SystemImage.Abi") != "arm64-v8a":
            continue
        api = sp.get("AndroidVersion.ApiLevel", "?")
        tag = sp.get("SystemImage.TagId", "default").split(",")[0]
        key = (api, sp.get("SystemImage.TagId", ""))
        if key in seen:
            continue
        seen.add(key)
        major = int(api.split(".")[0])
        row = {"api": api, "tag": tag, "source": "zip" if src.is_file() else "dir", "problems": []}
        store = scratch / "store"
        cmd = [args.vanimg, "install", src, "--store", store, "--replace"] + common
        listed = archives.get(sha1_of(src)) if src.is_file() and archives else None
        if listed:
            # The index lists this exact archive: it must install verified
            # under that identity; any failure is a test failure.
            cmd += ["--package", listed[0], "--revision", str(listed[1])]
        else:
            cmd += ["--unverified"]
            if src.is_file():
                row["note"] = ("not in the index (older revision or other archive)" if have_catalog
                               else "no catalog (offline)")
        r = run(cmd)
        m = re.search(r"-> (.+)$", r.stdout, re.MULTILINE)
        if r.returncode != 0 or not m:
            row["problems"].append(f"install failed: {r.stderr.strip()[-500:]}")
            rows.append(row)
            failures += 1
            continue
        inst = Path(m.group(1).strip())
        manifest = json.loads((inst / "manifest.json").read_text())
        row["layout"] = "/".join(manifest["layout"][k] for k in ("system", "userdata", "vendor", "metadata"))
        row["tier"] = manifest["support"]["tier"]
        row["verified"] = manifest["source"]["verified"]
        if listed and not row["verified"]:
            row["problems"].append("listed in the index but not marked verified")
        out = scratch / f"vm-{api}"
        p = run([args.vanimg, "prepare", inst, "--out", out, "--userdata-size", "2", "--serial", SERIAL] + common)
        if major < 28 or row["tier"] == 0:
            if p.returncode == 0 or "not supported" not in p.stderr:
                row["problems"].append("prepare should refuse an unsupported image")
            row["prepare"] = "refused"
        elif p.returncode != 0:
            row["problems"].append(f"prepare failed: {p.stderr.strip()[-500:]}")
        else:
            row["prepare"] = "ok"
            row["problems"] += check_prepared(inst, out, manifest, args.profiles, args.e2fsck,
                                              args.bootconfig_tool, options=False)
            row["cmdline_bytes"] = len((out / "cmdline.txt").read_text().strip())
            # The same instance with the B1 launch options (API 28 has no
            # debug ramdisk: the multiplier is refused there).
            prof = vanprofile.load(args.profiles / f"{manifest['support']['profile']}.profile")
            opts = B1_OPTIONS if prof.get("boot.debug_ramdisk") == "force_debuggable" else B1_OPTIONS[:3]
            p = run([args.vanimg, "prepare", inst, "--out", out, "--serial", SERIAL] + opts + common)
            if p.returncode != 0:
                row["problems"].append(f"prepare with options failed: {p.stderr.strip()[-500:]}")
            else:
                row["problems"] += check_prepared(inst, out, manifest, args.profiles, args.e2fsck,
                                                  args.bootconfig_tool, options=True)
            if opts != B1_OPTIONS:
                q = run([args.vanimg, "prepare", inst, "--out", out, "--hw-timeout-multiplier", "20"] + common)
                if q.returncode == 0 or "no debug ramdisk" not in q.stderr:
                    row["problems"].append("the multiplier should be refused without a debug ramdisk")
        if row["problems"]:
            failures += 1
        rows.append(row)
        if not args.keep:
            shutil.rmtree(inst, ignore_errors=True)
            shutil.rmtree(out, ignore_errors=True)

    print(f"{'API':6} {'tag':8} {'src':4} {'layout':45} {'tier':4} {'sha1':5} {'prepare':8} result")
    for r in rows:
        print(f"{r['api']:6} {r['tag']:8} {r['source']:4} {r.get('layout', '-'):45} {r.get('tier', '-')!s:4} "
              f"{'yes' if r.get('verified') else 'no':5} {r.get('prepare', '-'):8} "
              f"{'ok' if not r['problems'] else 'FAIL'}")
        for prob in r["problems"]:
            print(f"       - {prob}")
        if r.get("note"):
            print(f"       note: {r['note']}")
    apis = {r["api"] for r in rows}
    print(f"{len(rows)} images, {failures} failed; APIs {sorted(apis, key=vanprofile.api_key)}")
    return 1 if failures or not rows else 0


if __name__ == "__main__":
    sys.exit(main())

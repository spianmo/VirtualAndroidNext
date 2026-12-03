#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Validates every images profile: an independent reading of the per-API
contract (reports in docs/architecture.md and images/README.md), then the
library's own validator through `vanimg profiles --check`. Its own rules
are checked too: a trailing comment and a guest Vulkan driver (a copy of
the profiles with `vulkan = ranchu` in one of them) are refused. The
guest's Vulkan driver is the `vulkan` launch option's alone (a renderer
with Vulkan: runtime/README.md, Vulkan), on API 37.0 only."""
from __future__ import annotations

import argparse
import os
import shutil
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "pylib"))
import vanprofile  # noqa: E402

EXPECTED_APIS = ["28", "29", "30", "31", "32", "33", "34", "35", "36", "37.0"]
# libqemupipe of each image: the graphics services open only the goldfish pipe
# device; 31-33 try vsock and fall back to /dev/goldfish_pipe, 34+ use vsock
# only; 28-30 have no vsock client.
GRAPHICS_SERVICES = ["opengles", "GLProcessPipe", "refcount"]
DEVICE_SWITCHES = ["rng", "net", "battery", "sync", "rtc", "pipe", "address_space", "vsock", "console",
                   "keyboard", "goldfish_events"]
# The optional devices (absent: 0) of the board's slots: the second
# console with the radio HAL's modem from 36 on; the sound card
# (virtio-snd) from 33 on, as the stock emulator gives those images
# (VirtioSndCard in their advancedFeatures.ini); wifi (virtio
# mac80211_hwsim) exactly where the image makes its radio (31+,
# qemu.virtiowifi=1).
SOUND_FROM = 33
# The B1 bootconfig (research R1) and the Wi-Fi's qemu.virtiowifi: every
# bootconfig-era profile delivers exactly these keys (plus the optional adb
# key and first-stage console).
B1_PROPS = {"boot_devices", "dalvik.vm.heapsize", "debug.hwui.renderer", "hardware", "hardware.gltransport",
            "logcat", "opengles.version", "qemu", "qemu.camera_protocol_ver",
            "qemu.gltransport.drawFlushInterval", "qemu.gltransport.name",
            "qemu.settings.system.screen_off_timeout", "qemu.skin", "qemu.virtiowifi", "qemu.vsync", "serialno",
            "vbmeta.digest", "vbmeta.hash_alg", "vbmeta.size", "veritymode"}
# hardware.vulkan: set only for a host renderer with Vulkan (the `vulkan` default).
OPTIONAL_PROPS = {"qemu.adb.pubkey", "first_stage_console", "hardware.vulkan"}
DISKS = {"vda": "system", "vdb": "cache", "vdc": "userdata", "vdd": "metadata", "vde": "vendor"}
# docs/architecture.md, "Virtual hardware": disks a003600..a003e00.
DISK_MMIO = [0xa003600, 0xa003800, 0xa003a00, 0xa003c00, 0xa003e00]


def expect(problems: list[str], pid: str, cond: bool, what: str) -> None:
    if not cond:
        problems.append(f"{pid}: {what}")


def check(profiles: dict[str, dict[str, str]], directory: Path) -> list[str]:
    problems: list[str] = []
    apis = sorted((p["profile.api"] for p in profiles.values()), key=vanprofile.api_key)
    if apis != EXPECTED_APIS:
        problems.append(f"profiles cover {apis}, expected {EXPECTED_APIS}")
    for f in list(directory.glob("*.profile")) + list(directory.glob("*.inc")):
        head = f.read_text(encoding="utf-8").splitlines()[:3]
        if not any("SPDX-License-Identifier: GPL-2.0-or-later" in line for line in head):
            problems.append(f"{f.name}: no SPDX header")
    for pid, p in profiles.items():
        api = p["profile.api"]
        major, minor = vanprofile.api_key(api)
        get = p.get
        expect(problems, pid, pid == f"api{api}", f"id should be api{api}")
        # 33-37 boot (tier 1); 28-32 are unsupported with the profile's note
        # as the reason (images/README.md, Support)
        tier = 1 if major >= 33 else 0
        expect(problems, pid, get("profile.tier") == str(tier), f"tier {get('profile.tier')} != {tier}")
        expect(problems, pid, bool(get("profile.note")) == (tier == 0), "a note exactly on an unsupported level")
        expect(problems, pid, get("profile.abi") == "arm64-v8a", "abi")
        expect(problems, pid, get("profile.page_size") == "4096", "page size")
        expect(problems, pid, vanprofile.section(p, "disks") == DISKS, "disk order vda..vde")
        try:
            mmio = [vanprofile.disk_mmio(p, i) for i in range(5)]
        except (KeyError, ValueError):
            mmio = []
        expect(problems, pid, mmio == DISK_MMIO, f"disk virtio-mmio addresses {[hex(m) for m in mmio]}")
        ram = int(get("defaults.ram_mib", "0"))
        want_ram = {34: 2560, 35: 2560, 37: 4096}.get(major)
        if want_ram:
            expect(problems, pid, ram == want_ram, f"RAM {ram} != {want_ram} MiB")
        expect(problems, pid, ram >= 2048, "RAM below the stock emulator's 2048 MiB")
        expect(problems, pid, int(get("defaults.userdata_mib", "0")) >= 2048, "userdata default")
        expect(problems, pid, get("defaults.opengles_version") == "196608", "GLES 3.0 (196608)")
        props = vanprofile.section(p, "props")
        expect(problems, pid, props.get("hardware") == "ranchu", "androidboot.hardware=ranchu")
        expect(problems, pid, props.get("serialno") == "${serial}", "serialno")
        features = get("kernel.features", "").split()
        for f in ("ashmem", "selinux", "ext4", "goldfish_sync", "goldfish_battery"):
            expect(problems, pid, f in features, f"kernel feature {f}")
        if major == 28:
            expect(problems, pid, get("boot.initrd") == "none" and get("boot.root") == "/dev/vda1",
                   "28 boots without initrd from /dev/vda1")
            expect(problems, pid, get("boot.dt_fstab") == "vendor", "28 DT fstab")
            expect(problems, pid, vanprofile.expand_mmio(p, vanprofile.section(p, "dt_fstab").get("vendor.dev", "")) ==
                   "/dev/block/platform/a003e00.virtio_mmio/by-name/vendor", "DT fstab vendor dev")
            expect(problems, pid, get("archive.system") == "gpt-system", "28 system layout")
            expect(problems, pid, not props.get("boot_devices"), "28 has no boot_devices")
        else:
            expect(problems, pid, get("boot.initrd") == "ramdisk", "initrd")
            expect(problems, pid, vanprofile.expand_mmio(p, props.get("boot_devices", "")) == "a003600.virtio_mmio",
                   "boot_devices")
            expect(problems, pid, props.get("vbmeta.digest") == "${vbmeta.digest}", "vbmeta digest")
            expect(problems, pid, get("archive.system") == "gpt-super", "super layout")
        if major <= 29:
            expect(problems, pid, get("boot.selinux") == "permissive", "28/29 permissive")
            expect(problems, pid, get("transport.binder") == "devices", "binder devices")
            expect(problems, pid, "binder_devices" in features, "binder_devices feature")
        else:
            expect(problems, pid, get("boot.selinux") == "enforcing", "enforcing")
            expect(problems, pid, get("transport.binder") == "binderfs", "binderfs")
            expect(problems, pid, get("boot.modules_overlay") == "lib/modules/modules.load",
                   "modules.load overlay")
            expect(problems, pid, "module_sink" in features, "module_sink feature")
            expect(problems, pid, "dm_default_key" in features, "dm_default_key feature")
            expect(problems, pid, get("archive.metadata") == "gpt-metadata", "metadata GPT")
        expect(problems, pid, get("transport.graphics") == "goldfish_pipe", "graphics on the goldfish pipe")
        expect(problems, pid, get("transport.graphics_services", "").split() == GRAPHICS_SERVICES,
               "graphics services")
        expect(problems, pid, "pipe" not in vanprofile.section(p, "transport"), "no transport.pipe key")
        devices = vanprofile.section(p, "devices")
        for sw in DEVICE_SWITCHES:
            expect(problems, pid, devices.get(sw) in ("0", "1"), f"devices.{sw} is 0 or 1")
        expect(problems, pid, devices.get("pipe") == "1", "goldfish pipe device on every API level")
        want_events = major == 28
        expect(problems, pid, (devices.get("goldfish_events") == "1") == want_events, "goldfish_events on 28 only")
        expect(problems, pid, (devices.get("address_space") == "1") == (major >= 29), "address space from 29")
        want_input = "1" if major >= 29 else "0"
        expect(problems, pid, devices.get("touchscreens") == want_input and devices.get("keyboard") == want_input,
               "virtio-input from 29")
        want_ports = ["hvc", "hvc", "hvc:uwb", "port:bluetooth"] if major >= 36 else \
            ["hvc", "hvc", "port:bluetooth"] if major >= 31 else []
        expect(problems, pid, devices.get("console_ports", "").split() == want_ports, f"console ports {want_ports}")
        # The second console with the radio HAL's "modem" where the image's
        # android.hardware.radio-service.ranchu opens it (36+; 30-35 have
        # libgoldfish-rild, 28/29 rild)
        want_modem = major >= 36
        expect(problems, pid, devices.get("console2", "0") == ("1" if want_modem else "0"),
               f"devices.console2 {'on' if want_modem else 'off'}")
        expect(problems, pid, devices.get("console2_ports", "").split() == (["-", "port:modem"] if want_modem else []),
               "console2 ports" + (" - port:modem" if want_modem else ": none"))
        want_sound = "1" if major >= SOUND_FROM else "0"
        expect(problems, pid, devices.get("sound", "0") == want_sound, f"devices.sound {want_sound} (33+)")
        expect(problems, pid, ("virtio_snd" in features) == (want_sound == "1"),
               "kernel feature virtio_snd exactly with the sound card")
        want_wifi = major >= 31
        expect(problems, pid, devices.get("wifi", "0") == ("1" if want_wifi else "0"), "devices.wifi from 31")
        expect(problems, pid, ("mac80211_hwsim" in features) == want_wifi, "kernel feature mac80211_hwsim from 31")
        expect(problems, pid, props.get("qemu.virtiowifi", "") == ("1" if want_wifi else ""),
               "androidboot.qemu.virtiowifi=1 from 31 (the radio of devices.wifi)")
        # The renderer has Vulkan only for a guest whose instance asks for it
        # (gfx/README.md, Vulkan): no profile, nor a per-API override, may
        # name the guest's Vulkan driver by default (it would wait for a
        # renderer without Vulkan for good: images/README.md); only the
        # `vulkan` launch option does, on 37.0, with the guest's ANGLE as its
        # GLES and ANGLE's MSAA render-to-texture emulation off
        expect(problems, pid, get("defaults.vulkan", "") == "",
               f"defaults.vulkan is '{get('defaults.vulkan', '')}': the renderer has no Vulkan by default")
        for sec in ("props", "cmdline_props"):
            v = vanprofile.section(p, sec).get("hardware.vulkan", "")
            expect(problems, pid, v in ("", "${vulkan?}"), f"{sec} hardware.vulkan is '{v}', not the empty vulkan")
        want_vulkan = ("props:hardware.vulkan=ranchu props:hardwareegl=angle "
                       "props:hardware.angle_feature_overrides_disabled=enableMultisampledRenderToTexture"
                       if pid == "api37.0" else "")
        expect(problems, pid, get("options.vulkan", "") == want_vulkan,
               f"options.vulkan is '{get('options.vulkan', '')}', not '{want_vulkan}'")
        misc = "binder.misc_devices=1" in get("kernel.cmdline", "").split()
        expect(problems, pid, "mac80211_hwsim.radios=0" in get("kernel.cmdline", "").split(),
               "mac80211_hwsim.radios=0 (the built-in hwsim makes no radio)")
        expect(problems, pid, misc == (major <= 29), "binder.misc_devices=1 on 28/29 only")
        # 29-31 first-stage init also needs /userdebug_plat_sepolicy.cil.
        expect(problems, pid, get("boot.debug_ramdisk") == ("none" if major <= 31 else "force_debuggable"),
               "debug ramdisk from 32")
        if major <= 30:
            expect(problems, pid, get("boot.props") == "cmdline", "28-30 props on the command line")
            expect(problems, pid, get("transport.services") == "goldfish_pipe", "services on the goldfish pipe")
            expect(problems, pid, get("transport.services_fallback") == "none", "no fallback")
            expect(problems, pid, get("transport.adb") == "qemud", "adb over qemud")
            expect(problems, pid, devices.get("vsock") == "0" and devices.get("console") == "0", "no vsock/console")
            cp = vanprofile.section(p, "cmdline_props")
            expect(problems, pid, cp.get("qemu") == "1", "qemu=1")
            expect(problems, pid, cp.get("qemu.gltransport") == "pipe", "qemu.gltransport")
            expect(problems, pid, get("options.no_boot_animation") == "qemud_props:qemu.android.bootanim=0",
                   "no boot animation through qemu-props")
        else:
            expect(problems, pid, get("boot.props") == "bootconfig", "31+ bootconfig")
            expect(problems, pid, get("transport.services") == "vsock", "services on vsock")
            want_fb = "goldfish_pipe" if major <= 33 else "none"
            expect(problems, pid, get("transport.services_fallback") == want_fb, f"fallback {want_fb}")
            expect(problems, pid, get("transport.adb") == "vsock", "adb on vsock")
            expect(problems, pid, get("transport.vsock_pipe_port") == "5000", "pipe port 5000")
            expect(problems, pid, get("transport.vsock_guest_cid") == "77", "guest CID 77")
            expect(problems, pid, get("transport.vsock_host_cid") == "2", "host CID 2")
            expect(problems, pid, get("transport.adb_port") == "5555", "adb port 5555")
            expect(problems, pid, devices.get("vsock") == "1" and devices.get("console") == "1", "vsock/console")
            for k, v in {"qemu": "1", "hardware.gltransport": "pipe", "qemu.gltransport.name": "pipe",
                         "qemu.gltransport.drawFlushInterval": "800", "debug.hwui.renderer": "skiagl",
                         "opengles.version": "${opengles_version}", "veritymode": "enforcing"}.items():
                expect(problems, pid, props.get(k) == v, f"androidboot.{k}={v}")
            keys = {k for k, v in props.items() if v}
            expect(problems, pid, B1_PROPS <= keys and keys <= B1_PROPS | OPTIONAL_PROPS,
                   f"bootconfig keys differ from the B1 set: {sorted(keys ^ B1_PROPS - OPTIONAL_PROPS)}")
            # 33/34 keep the boot animation: their composer crashes at the
            # first frame without it
            want_anim = "none" if major in (33, 34) else "props:debug.sf.nobootanimation=1"
            expect(problems, pid, get("options.no_boot_animation") == want_anim,
                   f"no_boot_animation {want_anim}")
            expect(problems, pid, "cgroup_disable=pressure" in get("kernel.cmdline", "").split(),
                   "cgroup_disable=pressure (stock built-in command line)")
        # 33 and 34: a -mainline release, so that their libvintf skips the
        # kernel requirements (kernel/README.md); no other level changes it
        suffix = [w for w in get("kernel.cmdline", "").split() if w.startswith("uts_release_suffix=")]
        expect(problems, pid, suffix == (["uts_release_suffix=-mainline"] if major in (33, 34) else []),
               f"uts_release_suffix {suffix}")
        # 33: a oneway call to a frozen process completes as before Linux 6.7
        # (its libbinder knows no BR_TRANSACTION_PENDING_FROZEN)
        frozen = [w for w in get("kernel.cmdline", "").split() if w.startswith("binder.pending_frozen=")]
        expect(problems, pid, frozen == (["binder.pending_frozen=0"] if major == 33 else []),
               f"binder.pending_frozen {frozen}")
        want_pipe = "goldfish_pipe_dprctd" if major >= 34 else "goldfish_pipe"
        expect(problems, pid, get("transport.pipe_device") == want_pipe, f"pipe device {want_pipe}")
        want_userdata = "empty_data_disk" if major >= 35 else "seed"
        expect(problems, pid, get("archive.userdata") == want_userdata, f"userdata {want_userdata}")
        if major >= 34:
            for f in ("erofs_lz4", "bpf_jit_sysctl"):
                expect(problems, pid, f in features, f"kernel feature {f}")
        if major >= 36:
            expect(problems, pid, "bpf_jited_len" in features, "kernel feature bpf_jited_len")
        if major >= 31:
            expect(problems, pid, "bootconfig" in features and "vsock" in features, "bootconfig/vsock")
    return problems


def check_comment_rule(scratch: Path, vanimg: str) -> list[str]:
    """A value followed by '# ...' is rejected by both readers."""
    problems = []
    scratch.mkdir(parents=True, exist_ok=True)
    bad = scratch / "trailing.profile"
    bad.write_text("# SPDX-License-Identifier: GPL-2.0-or-later\n[profile]\nid = x  # comment\n", encoding="utf-8")
    try:
        vanprofile.load(bad)
        problems.append("vanprofile accepts a trailing comment")
    except ValueError:
        pass
    r = subprocess.run([vanimg, "profiles", "--check", "--profiles", str(scratch)], capture_output=True,
                       text=True, stdin=subprocess.DEVNULL, timeout=60)
    if r.returncode == 0 or "own line" not in r.stderr:
        problems.append(f"vanimg accepts a trailing comment: {r.returncode} {r.stderr.strip()}")
    return problems


def check_vulkan_rule(scratch: Path, directory: Path) -> list[str]:
    """A copy of the profiles with `vulkan = ranchu` in api36's defaults (a
    per-API override) is refused, as the real images-unit-prepare test
    checks API 37's only."""
    problems = []
    copy = scratch / "profiles"
    shutil.rmtree(copy, ignore_errors=True)
    copy.mkdir(parents=True)
    for f in list(directory.glob("*.profile")) + list(directory.glob("*.inc")):
        shutil.copy(f, copy / f.name)
    api36 = copy / "api36.profile"
    text = api36.read_text(encoding="utf-8")
    if "\n[defaults]\n" not in text:
        return ["api36.profile has no [defaults] section for the Vulkan rule's check"]
    api36.write_text(text.replace("\n[defaults]\n", "\n[defaults]\nvulkan = ranchu\n", 1), encoding="utf-8")
    found = [p for p in check(vanprofile.load_dir(copy), copy) if p.startswith("api36:") and "Vulkan" in p]
    if not found:
        problems.append("a profile with vulkan = ranchu passes")
    return problems


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--profiles", type=Path, required=True)
    ap.add_argument("--vanimg", required=True)
    args = ap.parse_args()
    profiles = vanprofile.load_dir(args.profiles)
    problems = check(profiles, args.profiles)
    r = subprocess.run([args.vanimg, "profiles", "--check", "--profiles", str(args.profiles)],
                       capture_output=True, text=True, stdin=subprocess.DEVNULL, timeout=60)
    print(r.stdout, end="")
    if r.returncode != 0 or f"{len(EXPECTED_APIS)} profiles, 0 problems" not in r.stdout:
        problems.append(f"vanimg profiles --check failed ({r.returncode}): {r.stderr.strip()}")
    scratch = Path(os.environ.get("VAN_TEST_SCRATCH", "/tmp/vanimg-profiles"))
    problems += check_comment_rule(scratch / "comment-rule", args.vanimg)
    problems += check_vulkan_rule(scratch / "vulkan-rule", args.profiles)
    for p in problems:
        print("error:", p, file=sys.stderr)
    print(f"{len(profiles)} profiles, {len(problems)} problems")
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())

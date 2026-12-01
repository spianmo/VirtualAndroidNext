#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""runtime-vm-darwin: the in-process guest of van/vm.h on a stock image.

Prepares an instance of the installed image (vanimg prepare, as the
Android boot test does), boots it in the process of van-vm-probe through
the C API with a headless present sink, and checks with the guest's own
tools over the runtime's adb forward (runtime/scripts/adb.py):

  - the boot completes (state RUNNING, sys.boot_completed), the launcher is
    resumed, frames arrive as IOSurfaces, and the last one equals the
    renderer's readback pixel for pixel;
  - frames come only after guest posts: in 10 s windows never more than
    SurfaceFlinger presented (its TimeStats; but two of posts at a window's
    edges), none in a window of a static screen (or, without one, with the
    display off: the host's count only), and again afterwards;
  - SurfaceFlinger hands its layers to the renderer (host composition):
    while Settings' list scrolls at most a quarter of the frames it
    presented were its own client composition, and the host's composed
    frame of the settled list matches the guest's own screenshot (98 % of
    the pixels within 16 per channel);
  - a tap on an empty spot of the home screen reaches the touchscreen with
    the units of the mapping (getevent) and the dispatcher at the tap's
    pixels from the virtio device (dumpsys input); a tap on the launcher's
    Phone icon (its place from the window hierarchy) opens an activity;
    KEY_HOME from the keyboard returns to the launcher;
  - text typed into the Settings search field (key presses: every
    character the US layout has, at once, with no input buffer overrun in
    the guest's log; MOVE_HOME and MOVE_END move the caret, KEY_DELETE deletes forward), CJK text (the clipboard and the paste key), the host
    clipboard pasted, and the field's text copied back to the host's
    clipboard (Ctrl+A from the keyboard, KEY_COPY); after a host text the same copy reaches
    the host again, and a paste of that earlier copy pastes it (not the
    host text the guest's clipboard held, nor one set right after it);
  - the probe's synthetic host peripherals (van-vm-probe --host,
    van_vm_set_host()): the ranchu camera provider lists its camera and
    vendor.qemu.sf.fake_camera is none, its acceleration is in the recent
    events of the guest's sensor service, dumpsys battery follows
    van_vm_battery_set(), its network (van_vm_host.network) gives the
    guest's Wi-Fi the access point (runtime.log), 10.0.2.16 on wlan0 and
    an HTTP fetch from a server on the host's 127.0.0.1 through 10.0.2.2;
    every host callback a run turned on is off before the run's
    REBOOTING or STOPPED state;
  - the guest's keyboard through the C API: the probe's host starts with
    the guest's own (van_vm_host.keyboard, --keyboard guest), so the
    runtime sets show_ime_with_hard_keyboard to 1 once the boot completed
    (its runtime log line; the guest's dumpsys settings has the shell as
    its writer); van_vm_set_keyboard() refuses a value past
    VAN_VM_KEYBOARD_GUEST (-1) and, with the host's, sets the shell's 1
    back to 0 within 60 s; the in-process reboot's run keeps the host's
    (the 0 read and left); the start after the stop takes
    van_vm_host.keyboard again (1 again). An image whose own default is 1
    (API 33 to 35; the writer "android") keeps it
    throughout: the runtime leaves another writer's 1 (runtime/README.md,
    Guest settings);
  - a guest reboot runs the kernel again in the same process and the guest
    boots again; a stop ends the run within its bound and gives the guest's
    RAM back (the footprint falls by at least FREED_MIB within SETTLE_S,
    sampled each second, the lowest counted), and a start in the same
    process boots once more;
  - every boot runs on all of the guest's vCPUs (--vcpus N, default the
    runtime's: 4 where the host has at least 4 cores, else 1):
    van_vm_info's vCPUs started equal its vCPUs;
  - the instance and its logs lie in a directory with spaces in its path
    (as an application's "Application Support"), so the initrd and the
    option file reach the kernel's command line quoted.

    vm-test.py --probe <van-vm-probe> --kernel <package> --image <store dir>
               --vanimg <vanimg> --gfx <libvan_gfx> [--vcpus N] [--scratch <dir>] [--timeout S]
               [--display-change | --files | --grow | --snapshots | --ring | --webview
                | --gpu-cycles N --metal-refuse <lib> [--no-gate] [--no-lost]]

runtime-vm-darwin-display (--display-change) checks instead the display
across starts of one process: the instance prepared at 720x1280 boots
(frames of that size, the surface equal to the readback), is stopped,
prepared again at 1080x1920 (420 dpi, its data kept) and started in the
same process: it boots with the renderer of the first run at the new
display (van_vm_info's display, frames and surface of 1080x1920 equal to
the readback, the guest's `wm size` and `wm density`); stopped, prepared
at 720x1280 again and started, it boots at that display once more. The
probe must live through all of it (before the renderer followed the
display, the second start's kernel panicked and the process died of
SIGABRT).

runtime-vm-darwin-files (--files) checks the guest's files of van/vm.h
(van_vm_files_*, van_vm_install_apk) on the booted image, against the
guest's own tools over the adb forward: the free space as df gives it;
the shared storage's standard folders listed (Download a folder); a
folder made with a name of spaces, a quote and CJK; a file of random
bytes pushed into it (progress to its size), listed with its size and
the host file's time, its sha256sum in the guest the host file's, pulled
back byte for byte; the lanes: /sdcard listed every 200 ms while 200 MiB
are pushed (the probe's "bg"), at least 3 listings ended before the push,
nine in ten within a second and each within 3 s (lanes_verdict(): a
listing behind the push waits for its end), the listings alone logged
beside them; a push into folders that do not exist yet (made); a
rename and its refusal over an existing name; a stat of a missing path;
a folder the shell user cannot read ("no access"); the writes outside
the storage refused; a push cancelled from its progress, after which the
next operation runs; a push onto a folder's name and to names the
storage refuses (* : ? and a newline) refused without a partial file
left; the removal of a folder of 6000 files (on the Mac longer than the
30 s a silent rm could take); the removal of the folder with
everything in it;
an install of an APK of the image's (BasicDreams, pulled from
/system/app) from the host (Success, the package, its update in
/data/app) and from the shared storage with the verify filter (dexopt
status verify), a file that is no APK refused with pm's code, no
temporary copy left in /data/local/tmp, the image's own version restored
(pm uninstall-system-updates); the 216 MiB WebView APK pushed and pulled
(throughput logged) and installed with the verify filter (its time
logged); after a stop every operation fails with "the guest is not
running".

runtime-vm-darwin-files-profile (--profile-apk <apk>, an APK with a
baseline profile: VAN_TEST_PROFILE_APK) checks van_vm_install_apk's .dm
(runtime/README.md, The guest's files: baseline profiles): the host's APK
installed with dexopt speed-profile, `pm art dump` [status=speed-profile]
[reason=install-dm], base.dm kept beside the installed APK and the
runtime's line "with a .dm of its baseline profile (profile 015: ...";
with the verify filter verify install-dm, and after `pm compile -m
speed-profile` (the filter of the guest's background dexopt)
speed-profile; the same APK as a guest file without a .dm (the runtime's
line says why), verify install, still verify after that compile.

runtime-vm-darwin-grow (--grow) checks the growth of the userdata disk
(images/README.md, runtime/README.md): a fresh instance with a 2 GiB
userdata disk boots and a marker is written to /data; vanimg grow to
4 GiB is refused while the run holds the disk ("running"); after a stop
it grows the disk (the record and the clone kept); the start after it
in the same process boots, the runtime logs "/data grew" (no failed
try), df /data is larger than before and at least 90% of 4 GiB, the
marker reads back, and the record and the clone are gone.

runtime-vm-darwin-snapshots (--snapshots) checks a cold snapshot of the
instance's storage (images/README.md, Snapshots) across starts of one
process: the instance boots and a marker file with a random token is
written to the shared storage and synced; while the guest runs, vanimg
snapshot create and restore refuse (exit 4, "in use": the runtime holds
the instance's lock); stopped, a snapshot is taken (its manifest lists the
four files; on APFS they are clones that share every block: no bytes of
its own); the instance boots with the marker, the marker is deleted and
the guest stopped (on APFS the snapshot now holds blocks of its own); the
snapshot is restored and the instance boots with the marker back, its
token unchanged; the snapshot is deleted.

runtime-vm-darwin-ring (--ring) checks the ring's vibration (runtime/
README.md, Host bridges: the ring's end): a fresh instance with the probe's
vibrate() (--vibrate: each call with the host's realtime) and virtual SIM
(--cellular); lines of Telecom's tag that the shell logs (STOP_VIBRATOR in
the system and the main log, START_VIBRATOR) give no line of the
runtime's reader; four simulated incoming calls ring (the probe's
"incoming", van_vm_modem_incoming_call()): answered (KEYCODE_CALL, 3 s
active, then KEYCODE_ENDCALL), rejected (KEYCODE_ENDCALL after 5 s; at
the runtime's hold of its stop the guest paused 35 s, longer than the
silence's tries), silenced (KEYCODE_VOLUME_DOWN after 5 s; at the hold a
vibration of the shell's, 350 ms, 250 ms off, 350 ms; rejected 4 s later)
and unanswered (the modem's caller gives up after 30 s); 3 s after each
call's end dumpsys input has the keyboard's Vibrator Input Mapper
"Vibrating: false", and 12 s of the host's calls are watched. Against
Telecom's own START_VIBRATOR and STOP_VIBRATOR lines (logcat -v epoch
--uid=1000; the guest's realtime moved to the host's by clock_offset(),
the fastest of 20 exchanges with a guest shell, read at the start and
the end) ring_verdict() wants each ring's plays vibrate(1000, 255) 2 s
apart (within 150 ms); for each STOP_VIBRATOR the runtime's hold (its
line "<call> stopped ringing", the host's time at which a watcher of
runtime.log, every 20 ms, saw it) within 2 s, the host's vibration ended
within 100 ms of the hold and no play of the ring after it (a play that
the guest stepped between the stop and the hold, the reader's latency,
is noted: the hold stops it); after the unanswered call's stop another
vibration on the host (the missed call's notification), and each
vibration that the guest's service forwarded to the input devices but
the ring's and the silence's (dumpsys vibrator_manager, kept in the
scratch directory: the shell's and the missed call's notification's, both
wanted) a host play from 0.25 s before to 0.5 s after it; four
STOP_VIBRATORs, no failed silence in the runtime's log and one that
waited for the guest's pause.

runtime-vm-darwin-webview (--webview) checks WebGPU in the guest's web
views on the Mac's renderer, ANGLE on Metal, whose GLES is 3.0, and the
runtime's WebView command-line file (runtime/README.md, Guest settings):
a fresh instance started with ext.android.webview_webgpu=off (the app's
"Turn off WebGPU in web views" on) gets the file, its one line
"virtualandroidnext --disable-features=WebGPUService", mode 644, and the
runtime log says it was written; WebView Shell opens a page on the
guest's own localhost (a secure context, served by toybox nc) that asks
for a WebGPU adapter: the adapter is null and the app is alive 10 s
later; the next start keeps the runtime's line (its log line); started
with ext.android.webview_webgpu=on (the switch off) the runtime removes it
and the same page ends WebView Shell's process again: WebView 145's abort
in the log (gl_version_info.cc's FATAL or the SIGTRAP in Chrome_InProcGp)
and the process gone (the guest EGL's EGL_BAD_CONFIG refusal before it is
logged, no verdict; an abort whose process stays fails; the check needs
that WebView on an ES 3.0 host to prove anything, and fails otherwise); a
file of the user's, the same switch written by hand with "_" for its
first word, is kept as it is with the switch off and with it on, and
said so.

runtime-vm-darwin-gpu (--gpu-cycles N --metal-refuse <lib>) checks the
renderer's GPU gate (gfx/README.md, The GPU gate; van_vm_gpu_pause())
across N background stays of a booted guest, with Metal refusing the
process's command buffers in the background as iOS refuses an
application's (gfx/tests/metal_refuse.mm, inserted into the probe with
DYLD_INSERT_LIBRARIES, its control file in the scratch directory) while
swipes on the launcher keep the guest drawing: an odd stay as the app's
(the gate closed, then the refusal, Android paused 2.5 s later, back
after 2 s: the refusal off, the resume, the gate open), an even one a
background right after the foreground and back at once (0.4 s, no
pause). No command buffer may reach Metal in the background; afterwards
none failed on the GPU, runtime.log has no "Failed to create EGL fence
sync", logcat no RenderThread crash (bindTextureToScratchUnit) and the
crash buffer no new fatal signal, the GPU context is kept, the gate
closed N times, at least GPU_HOST_COMPOSED of the frames SurfaceFlinger
presented through the stays were host composition's (the renderer's post
worker composed and posted them: TimeStats' frames less its client
composition's; the launcher's blurred drawer is the client's), and a tap
brings a frame. Then one command buffer fails
on the GPU ("2 once": a timeout, as a buffer that waits for a lost fence
signal): the run ends FAILED within 60 s with "the renderer's GPU
context was lost" in van_vm_info.error and runtime.log, and a start
after it is refused with the same words (--no-lost: not this part).
--no-gate runs the stays without the gate, as before it (the check then
fails: buffers reach Metal in the background).

Every wait is bounded. Exit status 0 on success, 1 on a failed check, 2 on
usage.
"""
from __future__ import annotations

import argparse
import datetime
import functools
import hashlib
import http.server
import importlib.util
import json
import os
import queue
import re
import subprocess
import sys
import threading
import time
from xml.etree import ElementTree

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "scripts"))
import adb  # noqa: E402  (runtime/scripts/adb.py)

TOUCH_MAX = 0x7FFF
KEY_LEFTCTRL, KEY_A, KEY_HOME, KEY_DELETE, KEY_COPY, KEY_PASTE = 29, 30, 102, 111, 133, 135
MOVE_HOME, MOVE_END = 452, 453  # qwerty2.kl's caret keys (the host's Home and End)
PHONE = (102.0, 1019.0)  # API 37's hotseat Phone icon, 720x1280, where the hierarchy has none
EMPTY = (360.0, 300.0)   # an empty spot of its home screen
# every character the text path types as keys of the US layout (vm_input.h)
KEY_TEXT = "".join(chr(c) for c in range(0x20, 0x7F) if chr(c) not in "`~")
OVERRUN = "input event buffer overrun"  # InputReader's, after evdev's buffer overran
# WindowManager's, when a configuration change of the young system recreated
# the search activity (its field's text, selection and focus are gone)
RELAUNCH = re.compile(r"relaunch: Window\{[^}]*/com\.android\.settings\.intelligence\.search\.SearchActivity\}")
FREED_MIB = 512  # a stop gives back at least this much of a booted guest's RAM
SETTLE_S = 30    # the footprint after a stop: sampled each second for this long


class Failure(Exception):
    pass


def log(msg: str) -> None:
    print(f"vm-test: {msg}", flush=True)


def units(x: float, extent: int) -> int:
    """vm_input.h's touch_units()"""
    u = int(x * (TOUCH_MAX + 1) / extent + 0.5)
    return max(0, min(TOUCH_MAX, u))


class Probe:
    def __init__(self, cmd: list[str], stderr_path: str, env: dict[str, str] | None = None):
        self.err = open(stderr_path, "w")
        self.p = subprocess.Popen(cmd, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=self.err, text=True,
                                  bufsize=1, env=env)
        # the lines that are no reply ("ready", "bye", "eof" at the end)
        self.replies: queue.Queue[str] = queue.Queue()
        self.lock = threading.Lock()
        self.call_lock = threading.Lock()  # one command line at a time
        self.seq = 0
        # the replies by sequence number, until taken ("bg" commands' come
        # later, after other replies)
        self.answers: dict[str, str] = {}
        self.answered = threading.Condition()
        self.eof = False
        self.states: list[tuple[float, int, int]] = []
        self.clips: list[str] = []
        # the state and host callback lines, in the order the probe wrote them
        self.events: list[str] = []
        self.ended = threading.Event()  # every line of the probe's output read
        threading.Thread(target=self._read, daemon=True).start()

    def _read(self) -> None:
        assert self.p.stdout
        for line in self.p.stdout:
            line = line.rstrip("\n")
            if line.startswith("state "):
                _, s, d = line.split()
                with self.lock:
                    self.states.append((time.monotonic(), int(s), int(d)))
                    self.events.append(line)
                log(f"probe: {line}")
            elif line.startswith("host "):
                with self.lock:
                    self.events.append(line)
                if not line.startswith("host sensor ") or line.split()[3] == "0":
                    log(f"probe: {line}")
            elif line.startswith("clipboard "):
                text = bytes.fromhex(line.split(" ", 1)[1] if " " in line else "").decode("utf-8", "replace")
                with self.lock:
                    self.clips.append(text)
                log(f"probe: guest clipboard {text!r}")
            elif line.startswith("reply "):
                parts = line.split(" ", 2)
                with self.answered:
                    self.answers[parts[1]] = parts[2] if len(parts) == 3 else ""
                    self.answered.notify_all()
            else:
                self.replies.put(line)
        with self.answered:
            self.eof = True
            self.answered.notify_all()
        self.replies.put("eof")
        self.ended.set()

    def start(self, line: str) -> str:
        """Sends line; its sequence number (result() takes its reply)"""
        assert self.p.stdin
        with self.call_lock:
            self.seq += 1
            seq = str(self.seq)
            self.p.stdin.write(f"{seq} {line}\n")
            self.p.stdin.flush()
        return seq

    def result(self, seq: str, timeout: float, line: str = "") -> str | None:
        """The reply of seq's command, once it came within timeout (None
        otherwise; a Failure when the probe ended first)"""
        deadline = time.monotonic() + timeout
        with self.answered:
            while seq not in self.answers:
                left = deadline - time.monotonic()
                if self.eof:
                    raise Failure(f"probe: ended before answering {line or seq!r}")
                if left <= 0:
                    return None
                self.answered.wait(timeout=left)
            return self.answers.pop(seq)

    def call(self, line: str, timeout: float = 60) -> str:
        """The reply to line (\"ok ...\"); the reply of an earlier command
        that timed out stays unread"""
        seq = self.start(line)
        reply = self.result(seq, timeout, line)
        if reply is None:
            raise Failure(f"probe: no answer to {line!r} in {timeout:.0f} s")
        if not reply.startswith("ok"):
            raise Failure(f"probe: {line!r}: {reply}")
        return reply

    def gone(self) -> Failure:
        """The probe's end (its output is over: the process ended, as an
        abort ends it)"""
        try:
            status = str(self.p.wait(timeout=10))
        except subprocess.TimeoutExpired:
            status = "none (its output closed)"
        with self.lock:
            states = self.states[-5:]
        return Failure(f"the probe ended with status {status} (states {states})")

    def failed(self) -> Failure:
        """The run's FAILED state with its reason (van_vm_info.error)"""
        try:
            info = self.info()
            error = bytes.fromhex(info.get("error", "")).decode("utf-8", "replace")
        except (Failure, ValueError) as e:
            error = f"(no info: {e})"
        return Failure(f"the guest failed: {error or '(no error)'}")

    def alive(self) -> None:
        """A Failure at once when the probe ended or its run's latest state
        is FAILED (nothing of the guest answers until a start)"""
        if self.ended.is_set():
            raise self.gone()
        with self.lock:
            failed = bool(self.states) and self.states[-1][1] == 6
        if failed:
            raise self.failed()

    def wait_state(self, state: int, timeout: float, after: float = 0.0) -> tuple[float, int, int]:
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            # before the states: a state of its last lines still counts
            ended = self.ended.is_set()
            with self.lock:
                for st in self.states:
                    if st[0] >= after and st[1] == state:
                        return st
                bad = [st for st in self.states if st[0] >= after and st[1] == 6]
            if ended:
                raise self.gone()
            if bad:
                raise self.failed()
            time.sleep(0.5)
        raise Failure(f"no state {state} in {timeout:.0f} s (states {self.states[-5:]})")

    def info(self) -> dict[str, str]:
        reply = self.call("info")
        return dict(kv.split("=", 1) for kv in reply.split()[2:])

    def frames(self) -> tuple[int, int]:
        f = self.call("frames").split()
        return int(f[2]), int(f[3])

    def text(self, s: str) -> None:
        self.call("text " + s.encode().hex(), timeout=60)

    def clip(self, s: str) -> None:
        self.call("clip " + s.encode().hex())

    def paste(self, s: str) -> None:
        self.call("paste " + s.encode().hex(), timeout=60)

    def footprint_mib(self) -> int:
        return int(self.call("footprint").split()[2]) >> 20

    def close(self) -> None:
        try:
            if self.p.poll() is None and self.p.stdin:
                self.p.stdin.write("0 quit\n")
                self.p.stdin.flush()
                self.p.wait(timeout=90)
        except (subprocess.TimeoutExpired, BrokenPipeError, OSError):
            pass
        if self.p.poll() is None:
            self.p.kill()
            self.p.wait(timeout=30)
        self.err.close()


class Guest:
    def __init__(self, probe: Probe):
        self.probe = probe
        self.cached_port = 0

    def port(self) -> int:
        if not self.cached_port:
            self.cached_port = int(self.probe.info().get("adb", "0"))
        if not self.cached_port:
            raise Failure("no adb forward")
        return self.cached_port

    def sh(self, cmd: str, timeout: float = 60) -> str:
        last = None
        for _ in range(3):
            try:
                return adb.shell("127.0.0.1", self.port(), cmd, timeout).decode("utf-8", "replace")
            except (adb.AdbError, OSError) as e:
                last = e
                self.cached_port = 0  # a new run has another forward
                time.sleep(2)
        raise Failure(f"adb {cmd!r}: {last}")

    def wait(self, what: str, pred, timeout: float, interval: float = 3):
        deadline = time.monotonic() + timeout
        last = ""
        while time.monotonic() < deadline:
            self.probe.alive()
            try:
                last = pred()
                if last:
                    return last
            except Failure as e:
                last = str(e)
            time.sleep(interval)
        raise Failure(f"{what}: not within {timeout:.0f} s (last: {str(last)[:300]})")

    def resumed(self) -> str:
        out = self.sh("dumpsys activity activities | grep -m1 topResumedActivity")
        return out.strip()

    def focus(self) -> str:
        """The window with input focus"""
        return self.sh("dumpsys window | grep -m1 mCurrentFocus").strip()

    def boot(self, timeout: float) -> None:
        self.wait("sys.boot_completed", lambda: self.sh("getprop sys.boot_completed").strip() == "1", timeout, 5)
        self.wait("the launcher resumed", lambda: "com.android.launcher3/" in self.resumed(), timeout, 5)

    def recent(self) -> str:
        out = self.sh("dumpsys input")
        m = re.search(r"RecentQueue:.*?\n((?:\s{4,}.*\n)+)", out)
        return m.group(1) if m else ""

    def devices(self) -> dict[str, str]:
        out = self.sh("getevent -pl")
        devs = {}
        for m in re.finditer(r'add device \d+: (\S+)\s*\n\s*name:\s*"([^"]*)"', out):
            devs[m.group(2)] = m.group(1)
        return devs

    def field_text(self) -> str:
        """The search field's text from the window's hierarchy (an XML
        document: a text with a double quote is in single quotes)"""
        out = self.sh("uiautomator dump /data/local/tmp/vm-ui.xml >/dev/null 2>&1; cat /data/local/tmp/vm-ui.xml",
                      timeout=120)
        try:
            root = ElementTree.fromstring(out[out.find("<?xml"):] if "<?xml" in out else out)
        except ElementTree.ParseError:
            return "(no hierarchy)"
        for node in root.iter("node"):
            if node.get("resource-id") == "android:id/search_src_text":
                return node.get("text", "")
        return "(no search field)"

    def launcher_icon(self, label: str) -> tuple[float, float] | None:
        """The centre of the launcher's icon of that label (its content-desc
        or text) in the window's hierarchy, in display pixels; None when
        the hierarchy has none (the hotseat sits elsewhere on each
        launcher: API 37's at y 1019, 33 and 34's lower)"""
        out = self.sh("uiautomator dump /data/local/tmp/vm-ui.xml >/dev/null 2>&1; cat /data/local/tmp/vm-ui.xml",
                      timeout=120)
        try:
            root = ElementTree.fromstring(out[out.find("<?xml"):] if "<?xml" in out else out)
        except ElementTree.ParseError:
            return None
        for node in root.iter("node"):
            if node.get("package") != "com.android.launcher3" or label not in (node.get("content-desc"),
                                                                                node.get("text")):
                continue
            m = re.fullmatch(r"\[(\d+),(\d+)\]\[(\d+),(\d+)\]", node.get("bounds", ""))
            if m:
                x0, y0, x1, y1 = (int(v) for v in m.groups())
                return ((x0 + x1) / 2, (y0 + y1) / 2)
        return None


def getevent(guest: Guest, device: str, seconds: int, count: int, out: list[str]) -> threading.Thread:
    """getevent of count events on device (it exits after them, which
    flushes its output to the pipe; a kill would lose it)"""
    def run() -> None:
        try:
            out.append(guest.sh(f"timeout {seconds} getevent -lt -c {count} {device}", timeout=seconds + 30))
        except Failure as e:
            out.append(f"(getevent failed: {e})")

    t = threading.Thread(target=run, daemon=True)
    t.start()
    return t


def wait_quiet(probe: Probe, quiet_s: float, timeout: float) -> int:
    """Waits until no frame came for quiet_s; the frame count then"""
    deadline = time.monotonic() + timeout
    n, _ = probe.frames()
    since = time.monotonic()
    while time.monotonic() < deadline:
        time.sleep(0.5)
        m, _ = probe.frames()
        if m != n:
            n, since = m, time.monotonic()
        elif time.monotonic() - since >= quiet_s:
            return n
    raise Failure(f"frames never stopped for {quiet_s} s in {timeout:.0f} s")


def check_surface(probe: Probe) -> None:
    for attempt in range(10):
        wait_quiet(probe, 2, 120)
        reply = probe.call("compare")
        f = dict(kv.split("=", 1) for kv in reply.split()[2:])
        if f["before"] != f["after"]:
            continue  # a post in between
        if f["differing"] == "0":
            log(f"surface equals the readback ({f['pixels']} pixels, frame {f['after']})")
            return
        log(f"surface differs from the readback: {reply} (attempt {attempt + 1})")
    raise Failure("the last frame's surface never equalled the renderer's readback")


def flips(guest: Guest) -> int | None:
    """The frames SurfaceFlinger presented so far (its TimeStats, turned on
    here; each one a post of HWC's client target); None without them"""
    out = guest.sh("dumpsys SurfaceFlinger --timestats -enable >/dev/null 2>&1; "
                   "dumpsys SurfaceFlinger --timestats -dump 2>&1 | grep -m1 '^totalFrames'")
    m = re.search(r"totalFrames = (\d+)", out)
    return int(m.group(1)) if m else None


EDGE_FRAMES = 2  # frames of posts at a window's edges (the two counts are read apart)


def check_idle(probe: Probe, guest: Guest) -> None:
    """Frames only after guest posts: never more frames than SurfaceFlinger
    composited (up to EDGE_FRAMES more, also in a window in which it
    composited nothing), and none in a 10 s window of a static screen
    (neither count moved); without one in four windows, a
    window with the display off (HWC posts nothing then) gives no frame: its
    TimeStats may count frames that never reach a display, so only the
    host's count"""
    def window(label: str) -> tuple[int, int | None]:
        f0, s0 = probe.frames()[0], flips(guest)
        time.sleep(10)
        f1, s1 = probe.frames()[0], flips(guest)
        d = None if s0 is None or s1 is None else s1 - s0
        log(f"{label}: {f1 - f0} frames, {d if d is not None else '?'} SurfaceFlinger frames in 10 s")
        if d is not None and f1 - f0 > d + EDGE_FRAMES:
            raise Failure(f"{f1 - f0} frames for {d} composited frames")
        return f1 - f0, d

    for attempt in range(4):
        wait_quiet(probe, 3, 180)
        n, d = window(f"idle window {attempt + 1}")
        if n == 0 and (d is None or d == 0):
            log("a static screen gave no frame")
            return
    guest.sh("input keyevent KEYCODE_SLEEP")
    guest.wait("the display off", lambda: "mWakefulness=Asleep" in guest.sh("dumpsys power | grep mWakefulness="),
               60, 2)
    time.sleep(3)
    n, d = window("display off")
    guest.sh("input keyevent KEYCODE_WAKEUP")
    if n:
        raise Failure(f"{n} frames with the display off ({d} SurfaceFlinger frames)")
    before = probe.frames()[0]
    guest.wait("frames after the display is on", lambda: probe.frames()[0] > before, 60, 1)
    guest.sh("wm dismiss-keyguard")
    log("the display off gave no frame; frames came again when it was on")
    # the launcher may relaunch after the wake-up: its window takes input
    # again once it has the focus and is drawn
    guest.wait("the launcher focused after the wake-up", lambda: "com.android.launcher3/" in guest.focus(), 180, 3)
    wait_quiet(probe, 3, 180)


COMPOSED_TOLERANCE = 16  # per channel: the host's composition against SurfaceFlinger's own
COMPOSED_SHARE = 0.98    # of the pixels within it


def composition_counts(guest: Guest) -> tuple[int, int]:
    """SurfaceFlinger's TimeStats: frames presented, frames it composed
    itself (client composition), since the last clear"""
    out = guest.sh("dumpsys SurfaceFlinger --timestats -dump 2>&1 | head -40")
    total = re.search(r"^totalFrames = (\d+)", out, re.M)
    client = re.search(r"^clientCompositionFrames = (\d+)", out, re.M)
    if not total or not client:
        raise Failure(f"no TimeStats: {out[:300]!r}")
    return int(total.group(1)), int(client.group(1))


def screencap(guest: Guest, scratch: str) -> tuple[int, int, int, bytes]:
    """The guest's own screenshot (`screencap -p`: SurfaceFlinger's
    RenderEngine draws the layers): width, height, channels, rows
    (runtime/tests/png-compare.py reads it)"""
    path = os.path.join(scratch, "screencap.png")
    with open(path, "wb") as f:
        f.write(adb.shell("127.0.0.1", guest.port(), "screencap -p", 120))
    spec = importlib.util.spec_from_file_location(
        "png_compare", os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "png-compare.py"))
    png = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(png)
    try:
        return png.read_png(path)
    except png.PngError as e:
        raise Failure(f"screencap: {e}")


def check_host_composition(probe: Probe, guest: Guest, scratch: str) -> None:
    """The renderer composes SurfaceFlinger's layers (host composition,
    gfx/README.md, Frames): scrolling Settings' list, at most a quarter of
    the frames SurfaceFlinger presented were composed by its client
    (with HostComposition:disabled all are), and the host's composed
    frame of the settled list matches the guest's own screenshot
    (COMPOSED_SHARE of the pixels within COMPOSED_TOLERANCE)"""
    guest.sh("am start -W -n com.android.settings/.Settings")
    guest.wait("Settings focused", lambda: "com.android.settings/" in guest.focus(), 120, 2)
    wait_quiet(probe, 3, 180)
    guest.sh("dumpsys SurfaceFlinger --timestats -disable -clear >/dev/null 2>&1; "
             "dumpsys SurfaceFlinger --timestats -enable >/dev/null 2>&1")
    # off EMPTY's column: check_input's tap is then on a fresh position of
    # the touchscreen's slot (evdev drops an unchanged coordinate)
    for _ in range(2):
        probe.call("swipe 560 1000 560 400 400")
        time.sleep(1.5)
        probe.call("swipe 560 400 560 1000 400")
        time.sleep(1.5)
    wait_quiet(probe, 3, 120)
    total, client = composition_counts(guest)
    guest.sh("dumpsys SurfaceFlinger --timestats -disable >/dev/null 2>&1")
    log(f"host composition: {total} frames presented while scrolling, {client} composed by SurfaceFlinger")
    if total < 20:
        raise Failure(f"scrolling Settings presented only {total} frames")
    if client * 4 > total:
        raise Failure(f"SurfaceFlinger composed {client} of {total} frames itself (no host composition)")
    path = os.path.join(scratch, "readback.rgba")
    last = None
    for attempt in range(5):
        before = wait_quiet(probe, 3, 120)
        w, h, channels, guest_px = screencap(guest, scratch)
        reply = probe.call(f"readback {hexs(path)}")
        if probe.frames()[0] != before:
            continue  # a post in between
        if reply != f"ok readback {w}x{h}":
            raise Failure(f"readback {reply!r} for a screenshot of {w}x{h}")
        with open(path, "rb") as f:
            host_px = f.read()
        off = 0
        for k in range(w * h):
            i, j = 4 * k, channels * k
            if (abs(host_px[i] - guest_px[j]) > COMPOSED_TOLERANCE or
                    abs(host_px[i + 1] - guest_px[j + 1]) > COMPOSED_TOLERANCE or
                    abs(host_px[i + 2] - guest_px[j + 2]) > COMPOSED_TOLERANCE):
                off += 1
        log(f"host composition: {off} of {w * h} pixels differ from the guest's screenshot by more than "
            f"{COMPOSED_TOLERANCE} (attempt {attempt + 1})")
        if off > (1 - COMPOSED_SHARE) * w * h:
            last = off
            os.replace(os.path.join(scratch, "screencap.png"), os.path.join(scratch, f"screencap-{attempt + 1}.png"))
            os.replace(path, os.path.join(scratch, f"readback-{attempt + 1}.rgba"))
            time.sleep(5)
            continue
        guest.sh("input keyevent KEYCODE_HOME")
        guest.wait("the launcher focused", lambda: "com.android.launcher3/" in guest.focus(), 120, 2)
        wait_quiet(probe, 3, 180)
        return
    if last is not None:
        raise Failure(f"the host's composed frame differs from the guest's screenshot in {last} pixels")
    raise Failure("frames came between every screenshot and readback")


def check_input(probe: Probe, guest: Guest) -> None:
    devs = guest.devices()
    touch, kbd = devs.get("virtio_input_multi_touch_1"), devs.get("qwerty2")
    if not touch or not kbd:
        raise Failure(f"input devices: {devs}")
    # a tap on an empty spot of the home screen (nothing opens, so the
    # dispatcher's recent events keep it), seen by getevent: the tap's
    # first frame on a fresh position: TRACKING_ID, X, Y, (PRESSURE),
    # BTN_TOUCH, SYN; then TRACKING_ID -1, BTN_TOUCH
    raw: list[str] = []
    t = getevent(guest, touch, 30, 8, raw)
    time.sleep(4)
    probe.call(f"tap {EMPTY[0]} {EMPTY[1]}")
    down = re.compile(r"MotionEvent\(deviceId=(\d+),[^\n]*source=TOUCHSCREEN[^\n]*action=DOWN[^\n]*"
                      r"pointers=\[0: \(([\d.]+), ([\d.]+)\)\]")
    recent = guest.wait("the tap in the dispatcher", lambda: (r := guest.recent()) and down.search(r) and r, 60, 1)
    t.join(60)
    ev = raw[0] if raw else ""
    want_x, want_y = units(EMPTY[0], 720), units(EMPTY[1], 1280)
    for what, value in (("ABS_MT_POSITION_X", want_x), ("ABS_MT_POSITION_Y", want_y)):
        if not re.search(rf"EV_ABS\s+{what}\s+{value:08x}\b", ev):
            raise Failure(f"getevent: no {what} {value:08x} on {touch}:\n{ev[-1500:]}")
    if not re.search(r"EV_KEY\s+BTN_TOUCH\s+DOWN", ev) or not re.search(r"EV_KEY\s+BTN_TOUCH\s+UP", ev):
        raise Failure(f"getevent: no BTN_TOUCH down and up:\n{ev[-1500:]}")
    log(f"getevent: the tap at {EMPTY} as units ({want_x:#x}, {want_y:#x}) with BTN_TOUCH down and up")
    m = down.search(recent)
    if not m or abs(float(m.group(2)) - EMPTY[0]) > 0.5 or abs(float(m.group(3)) - EMPTY[1]) > 0.5:
        raise Failure(f"dumpsys input: no touchscreen DOWN at {EMPTY} from a device:\n{recent}")
    log(f"dispatcher: DOWN from device {m.group(1)} at ({m.group(2)}, {m.group(3)})")
    # the launcher's Phone icon opens the dialer (its window focused, so
    # that the tap has a window to touch)
    guest.wait("the launcher focused", lambda: "com.android.launcher3/" in guest.focus(), 180, 3)
    phone = guest.launcher_icon("Phone") or PHONE
    log(f"the launcher's Phone icon at {phone}")
    frames0, _ = probe.frames()
    probe.call(f"tap {phone[0]} {phone[1]}")
    guest.wait("an activity over the launcher after the tap",
               lambda: (r := guest.resumed()) and "com.android.launcher3/" not in r and r, 180, 3)
    log(f"the tap opened {guest.resumed()}")
    if probe.frames()[0] <= frames0:
        raise Failure("no frame after the tap")

    raw = []
    t = getevent(guest, kbd, 30, 3, raw)  # KEY_HOME DOWN, SYN, KEY_HOME UP
    time.sleep(4)
    probe.call(f"key {KEY_HOME}")
    home = re.compile(r"KeyEvent\(deviceId=(\d+),[^\n]*action=DOWN[^\n]*keyCode=HOME\(3\), scanCode=102")
    recent = guest.wait("KEY_HOME in the dispatcher", lambda: (r := guest.recent()) and home.search(r) and r, 60, 1)
    t.join(60)
    ev = raw[0] if raw else ""
    if not re.search(r"EV_KEY\s+KEY_HOME\s+DOWN", ev) or not re.search(r"EV_KEY\s+KEY_HOME\s+UP", ev):
        raise Failure(f"getevent: no KEY_HOME down and up on {kbd}:\n{ev[-1500:]}")
    m = home.search(recent)
    if not m:
        raise Failure(f"dumpsys input: no HOME from scan code 102:\n{recent}")
    log(f"KEY_HOME: getevent and the dispatcher (device {m.group(1)}, scan code 102)")
    guest.wait("the launcher after KEY_HOME", lambda: "com.android.launcher3/" in guest.resumed(), 120, 3)


def field_holds(guest: Guest, what: str, want: str, timeout: float) -> None:
    """The search field holds want; a Failure with what it holds"""
    seen = [""]

    def check() -> bool:
        seen[0] = guest.field_text()
        return seen[0] == want

    try:
        guest.wait(what, check, timeout, 5)
    except Failure as e:
        raise Failure(f"{what}: the search field holds {seen[0]!r}, not {want!r}") from e


def logcat_lines(logs: str, pred) -> int:
    """The lines of logcat.log for which pred holds"""
    try:
        with open(os.path.join(logs, "logcat.log"), encoding="utf-8", errors="replace") as f:
            return sum(1 for line in f if pred(line))
    except OSError:
        return 0


def overruns(logs: str) -> int:
    """InputReader's reports of an input buffer overrun"""
    return logcat_lines(logs, lambda line: OVERRUN in line)


def relaunches(logs: str) -> int:
    """The search activity recreated (RELAUNCH)"""
    return logcat_lines(logs, lambda line: RELAUNCH.search(line) is not None)


def select_all(probe: Probe) -> None:
    """Ctrl+A in the field from the keyboard, as the app's Select All sends
    it (on API 33, whose key layout has no Ctrl, the runtime sends Ctrl+A
    through the guest's shell)"""
    probe.call(f"keydown {KEY_LEFTCTRL}")
    probe.call(f"key {KEY_A}")
    probe.call(f"keyup {KEY_LEFTCTRL}")
    time.sleep(2)


def select_all_and_copy(probe: Probe, guest: Guest, want: str) -> None:
    """Ctrl+A and KEY_COPY in the field: want reaches the host's clipboard"""
    with probe.lock:
        clips_before = len(probe.clips)
    select_all(probe)
    probe.call(f"key {KEY_COPY}")
    deadline = time.monotonic() + 120
    while time.monotonic() < deadline:
        with probe.lock:
            if want in probe.clips[clips_before:]:
                return
        time.sleep(1)
    with probe.lock:
        raise Failure(f"the guest's copy of {want!r} did not reach the host (since: {probe.clips[clips_before:]})")


def text_and_clipboard_once(probe: Probe, guest: Guest, logs: str) -> None:
    # a fresh search activity, focused, before any key
    guest.sh("am force-stop com.android.settings.intelligence")
    guest.sh("am start -a com.android.settings.action.SETTINGS_SEARCH")
    guest.wait("the Settings search", lambda: "SearchActivity" in guest.resumed(), 180, 3)
    focused = re.compile(r'resource-id="android:id/search_src_text"[^>]*focused="true"')
    guest.wait("its search field focused",
               lambda: focused.search(guest.sh("uiautomator dump /data/local/tmp/vm-ui.xml >/dev/null 2>&1; "
                                               "cat /data/local/tmp/vm-ui.xml", timeout=120)), 180, 5)
    time.sleep(3)
    # every key character at once: paced, none lost
    before = overruns(logs)
    t0 = time.monotonic()
    probe.text(KEY_TEXT)
    took = time.monotonic() - t0
    field_holds(guest, "a long typed text", KEY_TEXT, 120)
    if overruns(logs) != before:
        raise Failure(f"the guest's input buffer overran while {len(KEY_TEXT)} characters were typed")
    log(f"key presses: {len(KEY_TEXT)} characters in {took:.1f} s, all in the field, no overrun")
    # over the selection: the field then holds only what follows
    select_all(probe)
    # with the caret keys: "an", to the start, "V", to the end, "1" (on API
    # 33 and 34 the runtime sends Alt+Left and Alt+Right for them)
    probe.text("an")
    probe.call(f"key {MOVE_HOME}")
    probe.text("V")
    probe.call(f"key {MOVE_END}")
    probe.text("1")
    field_holds(guest, "typed text with MOVE_HOME and MOVE_END", "Van1", 120)
    # the forward delete at the start (on API 33 and 34, whose layout has
    # no FORWARD_DEL, through the guest's shell), the "V" again
    probe.call(f"key {MOVE_HOME}")
    probe.call(f"key {KEY_DELETE}")
    field_holds(guest, "the forward delete at the start", "an1", 120)
    probe.text("V")
    probe.call(f"key {MOVE_END}")
    field_holds(guest, "typed text after the forward delete", "Van1", 120)
    log("key presses, the caret keys and the forward delete: the search field holds 'Van1'")
    probe.text("你好")
    field_holds(guest, "composed text", "Van1你好", 120)
    log("composed text through the clipboard and KEY_PASTE: 'Van1你好'")
    probe.clip("Zq-7")
    time.sleep(2)
    probe.call(f"key {KEY_PASTE}")
    want = "Van1你好Zq-7"
    field_holds(guest, "the host clipboard pasted", want, 120)
    log(f"host to guest: the host clipboard pasted: {want!r}")
    select_all_and_copy(probe, guest, want)
    log(f"guest to host: the copied text reached the host: {want!r}")
    # the host sets another text; the same copy again reaches the host
    probe.clip("Host-M")
    time.sleep(2)
    select_all_and_copy(probe, guest, want)
    log("guest to host: the same copy again after a host text")
    # text over the selection (its clipboard then holds 世), then a paste of
    # the earlier copy: that copy, not 世
    probe.text("世")
    field_holds(guest, "composed text over the selection", "世", 120)
    probe.paste(want)
    # a host clipboard right after the paste waits for the paste's clip
    probe.clip("Host-N")
    field_holds(guest, "a paste of the guest's earlier copy", "世" + want, 120)
    log(f"host to guest: a paste of the guest's earlier copy, a host text right after it: {'世' + want!r}")


def check_text_and_clipboard(probe: Probe, guest: Guest, logs: str) -> None:
    """Typed and pasted text, the clipboard both ways; again (up to three
    times) when the attempt failed and the search activity was recreated
    meanwhile: a configuration change of the young system relaunches its
    window, which loses the field's text, selection and keys"""
    for attempt in range(1, 4):
        before = relaunches(logs)
        try:
            text_and_clipboard_once(probe, guest, logs)
            break
        except Failure as e:
            if attempt == 3 or relaunches(logs) == before:
                raise
            log(f"attempt {attempt}: {e}; the search activity was recreated meanwhile: again")
    probe.call(f"key {KEY_HOME}")
    guest.wait("the launcher", lambda: "com.android.launcher3/" in guest.resumed(), 120, 3)


def check_wifi(guest: Guest, logs: str, scratch: str) -> None:
    """van_vm_host.network = 1: the guest's Wi-Fi joined the access point
    (runtime.log), wlan0 has 10.0.2.16/24, and a file from an HTTP server
    on the host's 127.0.0.1 reaches the guest whole through 10.0.2.2"""
    def joined() -> bool:
        try:
            with open(os.path.join(logs, "runtime.log"), encoding="utf-8", errors="replace") as f:
                return re.search(r"^van-rt: wifi: station \S+ joined the access point", f.read(), re.M) is not None
        except OSError:
            return False
    guest.wait("the guest's Wi-Fi joined the access point", joined, 300, 3)
    guest.wait("10.0.2.16/24 on wlan0", lambda: "inet 10.0.2.16/24" in guest.sh("ip -4 addr show wlan0"), 300, 5)
    www = os.path.join(scratch, "www")
    os.makedirs(www, exist_ok=True)
    blob = os.urandom(65536)
    with open(os.path.join(www, "blob"), "wb") as f:
        f.write(blob)
    class Quiet(http.server.SimpleHTTPRequestHandler):
        def log_message(self, *args) -> None:
            pass
    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), functools.partial(Quiet, directory=www))
    threading.Thread(target=server.serve_forever, daemon=True).start()
    try:
        port = server.server_address[1]
        # the reply's last 64 KiB: the body (Content-Length 65536)
        got = guest.sh(f"(printf 'GET /blob HTTP/1.0\\r\\n\\r\\n'; sleep 3) | nc -w 20 10.0.2.2 {port} | "
                       "tail -c 65536 | md5sum", timeout=90)
    finally:
        server.shutdown()
        server.server_close()
    if got.split()[:1] != [hashlib.md5(blob).hexdigest()]:
        raise Failure(f"HTTP from the host's 127.0.0.1 through 10.0.2.2: md5 {got.strip()!r}")
    log("host: the Wi-Fi joined the access point, wlan0 10.0.2.16/24, 64 KiB over HTTP from the host's "
        "127.0.0.1 through 10.0.2.2")


def ranchu_camera_instance(guest: Guest) -> str | None:
    """The ranchu camera provider's VINTF instance: its manifest fragment's
    <fqname> (ICameraProvider/<instance>) or, on older vendors, an
    <instance> of its <interface>; on API 33, whose vendor declares that
    HIDL provider in its own manifest.xml, that one's <fqname>"""
    manifest = guest.sh("cat /vendor/etc/vintf/manifest/*camera.provider.ranchu*.xml 2>/dev/null")
    m = re.search(r"<fqname>[^<]*ICameraProvider/(\S+?)</fqname>", manifest) or \
        re.search(r"<name>ICameraProvider</name>\s*<instance>(\S+?)</instance>", manifest)
    if not m:
        own = guest.sh("cat /vendor/etc/vintf/manifest.xml")
        m = re.search(r"<name>android\.hardware\.camera\.provider</name>\s*<transport>hwbinder</transport>\s*"
                      r"<fqname>[^<]*ICameraProvider/(\S+?)</fqname>", own)
    return m.group(1) if m else None


def provider_devices(dumpsys: str, instance: str) -> int | None:
    """The devices dumpsys media.camera lists for the provider of that
    instance: an AIDL one as <descriptor>/<instance>-<id>, a HIDL one (API
    33's ranchu provider) as <instance>-<id>; None without it"""
    m = re.search(rf"== Camera Provider HAL (?:\S*?ICameraProvider/)?{re.escape(instance)}-\d+ \(.*?\) "
                  r"static info: (\d+) devices", dumpsys)
    return int(m.group(1)) if m else None


def check_host(probe: Probe, guest: Guest) -> None:
    """The probe's synthetic van_vm_host (--host) in the guest: its camera
    listed by the ranchu provider (the stock fake camera off), its
    acceleration in the recent events of the guest's sensor service (the
    window manager's orientation listener keeps the accelerometer on), its
    battery in dumpsys battery"""
    if guest.sh("getprop vendor.qemu.sf.fake_camera").strip() != "none":
        raise Failure("vendor.qemu.sf.fake_camera is not none with a host camera")
    ranchu = ranchu_camera_instance(guest)
    if not ranchu:
        raise Failure("no VINTF instance of the ranchu camera provider")
    n = provider_devices(guest.sh("dumpsys media.camera"), ranchu)
    if n != 1:
        raise Failure(f"the ranchu provider ({ranchu}) does not list the host camera ({n} devices)")
    log(f"host: the ranchu provider {ranchu} lists 1 camera, fake_camera none")

    def accel() -> bool:
        out = guest.sh("dumpsys sensorservice")
        m = re.search(r"Goldfish 3-axis Accelerometer: last \d+ events\n((?:\s+\d+ \(ts=.*\n)+)", out)
        return bool(m and "0.50, 9.50, 2.00" in m.group(1))
    guest.wait("the host's acceleration in the sensor service's recent events", accel, 60, 3)
    log("host: the acceleration (0.5, 9.5, 2.0) in the guest's recent sensor events")

    def battery(level: str, ac: str):
        def check() -> bool:
            out = guest.sh("dumpsys battery")
            return f"level: {level}" in out and f"AC powered: {ac}" in out
        return check
    probe.call("battery 42 0 0")
    guest.wait("dumpsys battery at the host's 42 %", battery("42", "false"), 60, 2)
    probe.call("battery -1 0 0")
    guest.wait("dumpsys battery on external power, full", battery("100", "true"), 60, 2)
    log("host: dumpsys battery followed 42 % and then the unknown battery (100 %, external power)")


def check_host_off(probe: Probe, state: int, after: int) -> None:
    """Every host callback the run turned on (sensors, location, cameras) is
    off before the probe's state line `state` (REBOOTING or STOPPED): the
    events after the after-th state line, in the probe's order"""
    with probe.lock:
        events = list(probe.events)
    states = [i for i, e in enumerate(events) if e.startswith("state ")]
    begin = states[after] if after < len(states) else len(events)
    on: set[str] = set()
    seen: set[str] = set()
    for e in events[begin:]:
        w = e.split()
        if w[0] == "state":
            if int(w[1]) == state:
                if on:
                    raise Failure(f"still on at state {state}: {sorted(on)}")
                log(f"host: {sorted(seen)} on in the run, all off before state {state}")
                return
            continue
        key = " ".join(w[1:3])
        if w[1] == "sensor":
            turned = w[3] != "0"
        elif w[1] == "location":
            key, turned = "location", w[2] != "0"
        elif w[1] == "camera":
            turned = w[3] == "start"
        else:
            continue
        if turned:
            on.add(key)
            seen.add(key)
        else:
            on.discard(key)
    raise Failure(f"no state {state} after the run's start")


IME = "show_ime_with_hard_keyboard"


def runtime_log_lines(logs: str) -> list[str]:
    path = os.path.join(logs, "runtime.log")
    if not os.path.exists(path):
        return []
    with open(path, encoding="utf-8", errors="replace") as f:
        return f.read().splitlines()


def wait_setting_line(guest: Guest, logs: str, what: str, after: int, timeout: float) -> int:
    """The runtime log's line "android: guest setting show_ime_with_hard_keyboard<what>"
    after its first `after` lines, within timeout; the lines up to it"""
    want = f"van-rt: android: guest setting {IME}{what}"

    def found() -> int:
        lines = runtime_log_lines(logs)
        for i in range(after, len(lines)):
            if lines[i].startswith(want):
                return i + 1
        return 0
    return guest.wait(f"the runtime log's {want!r}", found, timeout, 1)


def guest_setting(guest: Guest) -> tuple[str, str]:
    """The setting's value and its writer (dumpsys settings' pkg:)"""
    out = guest.sh(f"settings get secure {IME} && dumpsys settings 2>/dev/null | grep -m 1 ' name:{IME} '")
    lines = out.splitlines() + ["", ""]
    m = re.search(r"\bpkg:(\S+)", lines[1])
    return lines[0].strip(), m.group(1) if m else ""


def check_keyboard(probe: Probe, guest: Guest, logs: str) -> bool:
    """The start's guest keyboard (1 by the shell), a bad value refused,
    the host's live (the shell's 1 back to 0). On an image whose own
    default is 1 (Android 13 to 15's images: the system's "android" its
    writer) the guest keyboard leaves it, and so does the
    host's (another writer's 1 is kept: runtime/README.md, Guest settings);
    true on such an image"""
    wait_setting_line(guest, logs, "", 0, 180)
    image_default = any(line.startswith(f"van-rt: android: guest setting {IME}: 1 already (the guest's keyboard; "
                                        "set by android, left as it is)") for line in runtime_log_lines(logs))
    if image_default:
        got = guest_setting(guest)
        if got != ("1", "android"):
            raise Failure(f"the image's own default: {IME} is {got[0]!r} by {got[1]!r}, not 1 by android")
        log(f"keyboard: the image's own {IME} 1 (by android) left as it is")
        try:
            probe.call("keyboard 3")
            raise Failure("van_vm_set_keyboard(vm, 3) did not return -1")
        except Failure as e:
            if "err keyboard" not in str(e):
                raise
        after = len(runtime_log_lines(logs))
        probe.call("keyboard 1")
        wait_setting_line(guest, logs, ": untouched (the host's keyboard; its 1 was set by android, not the runtime)",
                          after, 60)
        if guest_setting(guest) != ("1", "android"):
            raise Failure(f"the host's keyboard changed the image's own {IME}")
        log(f"keyboard: van_vm_set_keyboard(vm, VAN_VM_KEYBOARD_HOST) left the image's own {IME} 1")
        return True
    wait_setting_line(guest, logs, " = 1 (the guest's keyboard", 0, 180)
    got = guest_setting(guest)
    if got != ("1", "com.android.shell"):
        raise Failure(f"the start's guest keyboard: {IME} is {got[0]!r} by {got[1]!r}, not 1 by the shell")
    log(f"keyboard: the start's guest keyboard set {IME} to 1 (by com.android.shell)")
    try:
        probe.call("keyboard 3")
        raise Failure("van_vm_set_keyboard(vm, 3) did not return -1")
    except Failure as e:
        if "err keyboard" not in str(e):
            raise
    log("keyboard: van_vm_set_keyboard(vm, 3) returned -1")
    after = len(runtime_log_lines(logs))
    t = time.monotonic()
    probe.call("keyboard 1")
    wait_setting_line(guest, logs, " = 0 (the host's keyboard; the runtime's 1 undone)", after, 60)
    got = guest_setting(guest)
    if got[0] != "0":
        raise Failure(f"the host's keyboard live: {IME} is {got[0]!r}, not 0")
    log(f"keyboard: van_vm_set_keyboard(vm, VAN_VM_KEYBOARD_HOST) set {IME} to 0 in {time.monotonic() - t:.1f} s")
    return False


def stop_and_check_footprint(probe: Probe) -> None:
    """A stop of a booted guest: stopped, and its RAM out of the footprint
    within SETTLE_S (the system takes the freed pages back over tens of
    seconds, with pauses: sampled each second for SETTLE_S, the lowest
    counts)"""
    running = probe.footprint_mib()
    reply = probe.call("stop 60000", timeout=90)
    if probe.info()["state"] != "0":
        raise Failure(f"not stopped: {probe.info()}")
    t0 = time.monotonic()
    samples: list[tuple[float, int]] = []
    while True:
        time.sleep(1)
        t = time.monotonic() - t0
        samples.append((t, probe.footprint_mib()))
        if t >= SETTLE_S:
            break
    low = min(f for _, f in samples)
    first, last = samples[0], samples[-1]
    log(f"stop: {reply}; footprint {running} MiB running; stopped {first[1]} MiB at {first[0]:.0f} s, "
        f"{last[1]} MiB at {last[0]:.0f} s, lowest {low} MiB")
    if running - low < FREED_MIB:
        raise Failure(f"the stop gave back {running - low} MiB in {last[0]:.0f} s, not {FREED_MIB}: "
                      "the guest's RAM stayed")


def frame_size(probe: Probe) -> str:
    """The last frame's WxH (the probe's frames reply)"""
    return probe.call("frames").split()[4]


def display_change(args, data: str) -> int:
    """runtime-vm-darwin-display: start, stop, start with another display
    in the same process (module docstring)"""
    vm, logs = os.path.join(data, "vm"), os.path.join(data, "logs")

    def prepare(skin: str, density: int, reset: bool) -> None:
        cmd = [args.vanimg, "prepare", args.image, "--out", vm, "--skin", skin, "--density", str(density),
               "--no-boot-anim", "--hw-timeout-multiplier", "20", "--selinux", "enforcing"]
        prep = subprocess.run(cmd + (["--reset-data"] if reset else []), stdin=subprocess.DEVNULL,
                              stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=600)
        if prep.returncode:
            print(prep.stdout, file=sys.stderr)
            raise Failure(f"vanimg prepare --skin {skin} failed")

    probe = Probe([args.probe, "--kernel", args.kernel, "--instance", vm, "--logs", logs, "--gfx", args.gfx,
                   "--vcpus", str(args.vcpus)], os.path.join(args.scratch, "probe.err"))
    guest = Guest(probe)
    try:
        if probe.replies.get(timeout=60) != "ready":
            raise Failure("the probe did not start")
        for n, (skin, density) in enumerate([("720x1280", 320), ("1080x1920", 420), ("720x1280", 320)]):
            prepare(skin, density, n == 0)
            t0 = time.monotonic()
            reply = probe.call("start")
            log(f"start {n + 1} ({skin} at {density} dpi): {reply}")
            probe.wait_state(3, args.timeout, t0)
            guest.boot(600)
            info = probe.info()
            if info["display"] != skin:
                raise Failure(f"start {n + 1}: the guest's display is {info['display']}, not {skin}")
            guest.wait(f"a frame of {skin}", lambda: frame_size(probe) == skin, 120, 1)
            check_surface(probe)
            size = guest.sh("wm size").strip()
            dens = guest.sh("wm density").strip()
            log(f"start {n + 1}: booted in {time.monotonic() - t0:.0f} s; {size}; {dens}; frames of {skin}")
            if f"Physical size: {skin}" not in size or f"Physical density: {density}" not in dens:
                raise Failure(f"start {n + 1}: the guest's display is not {skin} at {density} dpi")
            reply = probe.call("stop 60000", timeout=90)
            if probe.info()["state"] != "0":
                raise Failure(f"start {n + 1}: not stopped: {reply}")
        with open(os.path.join(logs, "runtime.log"), encoding="utf-8", errors="replace") as f:
            kept = [line.strip() for line in f if "of an earlier run, display" in line]
        log(f"the last run's renderer: {kept[-1] if kept else '(no line)'}")
        if not kept or "(was 1080x1920 at 420 dpi)" not in kept[-1]:
            raise Failure("the last run did not get the earlier run's renderer at its display")
        log("PASS")
        return 0
    except Failure as e:
        log(f"FAIL: {e}")
        if probe.p.poll() is not None:
            log(f"the probe ended with status {probe.p.returncode}")
        for name in ("runtime.log", "kernel.log"):
            path = os.path.join(logs, name)
            if os.path.exists(path):
                with open(path, encoding="utf-8", errors="replace") as f:
                    tail = f.readlines()[-15:]
                log(f"{name} ends:\n" + "".join(tail))
        return 1
    finally:
        probe.close()


def df_kib(guest: Guest) -> int:
    """df -k /data's size in KiB"""
    lines = guest.sh("df -k /data").strip().splitlines()
    try:
        return int(lines[-1].split()[1])
    except (IndexError, ValueError) as e:
        raise Failure(f"df -k /data: {lines}") from e


def userdata_json(args, vm: str) -> dict:
    out = subprocess.run([args.vanimg, "userdata", vm, "--json"], stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                         stderr=subprocess.STDOUT, text=True, timeout=60)
    if out.returncode:
        raise Failure(f"vanimg userdata: {out.stdout}")
    return json.loads(out.stdout)


def grow_check(args, data: str) -> int:
    """runtime-vm-darwin-grow: the userdata disk grown between two starts
    (module docstring)"""
    vm, logs = os.path.join(data, "vm"), os.path.join(data, "logs")
    prep = subprocess.run([args.vanimg, "prepare", args.image, "--out", vm, "--skin", "720x1280", "--no-boot-anim",
                           "--selinux", "enforcing", "--userdata-size", "2", "--reset-data"],
                          stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                          timeout=600)
    if prep.returncode:
        print(prep.stdout, file=sys.stderr)
        return 1
    disk = os.path.join(vm, "userdata.img")
    probe = Probe([args.probe, "--kernel", args.kernel, "--instance", vm, "--logs", logs, "--gfx", args.gfx,
                   "--vcpus", str(args.vcpus)], os.path.join(args.scratch, "probe.err"))
    guest = Guest(probe)
    marker = hashlib.sha256(os.urandom(16)).hexdigest()
    path = "/data/local/tmp/grow-marker"

    def grow(size: str) -> subprocess.CompletedProcess:
        return subprocess.run([args.vanimg, "grow", vm, size], stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                              stderr=subprocess.STDOUT, text=True, timeout=120)

    try:
        if probe.replies.get(timeout=60) != "ready":
            raise Failure("the probe did not start")
        t0 = time.monotonic()
        probe.call("start")
        probe.wait_state(3, args.timeout)
        guest.boot(600)
        log(f"booted in {time.monotonic() - t0:.0f} s")
        if guest.sh(f"echo {marker} > {path} && sync && cat {path}").strip() != marker:
            raise Failure("the marker was not written")
        before = df_kib(guest)
        log(f"df /data {before} KiB on the 2 GiB disk; marker written")
        # the run holds the disk: no grow
        r = grow("4G")
        if r.returncode != 1 or "running" not in r.stdout or os.path.getsize(disk) != 2 << 30:
            raise Failure(f"a grow while the run holds the disk: {r.returncode} {r.stdout!r}")
        log(f"grow while running refused: {r.stdout.strip()}")
        reply = probe.call("stop 60000", timeout=90)
        if probe.info()["state"] != "0":
            raise Failure(f"not stopped: {reply}")
        r = grow("4G")
        if r.returncode or os.path.getsize(disk) != 4 << 30:
            raise Failure(f"the grow after the stop: {r.returncode} {r.stdout!r}")
        u = userdata_json(args, vm)
        g = u.get("grow") or {}
        if g.get("from_bytes") != 2 << 30 or g.get("to_bytes") != 4 << 30 or not u.get("backup"):
            raise Failure(f"the grow's record: {u}")
        log(f"grown to 4 GiB while stopped: {r.stdout.strip()}; record and clone kept")

        t1 = time.monotonic()
        probe.call("start")
        probe.wait_state(3, args.timeout, t1)
        guest.boot(600)
        log(f"booted again in {time.monotonic() - t1:.0f} s")

        # the runtime's lines of the grow: done, or failed at once
        deadline = time.monotonic() + 300
        line = ""
        while not line:
            probe.alive()
            lines = [ln for ln in runtime_log_lines(logs) if "android: userdata grow:" in ln]
            failed = [ln for ln in lines if "failed" in ln]
            if failed:
                raise Failure(f"the runtime's grow failed: {failed[-1]}")
            done = [ln for ln in lines if "/data grew" in ln]
            line = done[-1] if done else ""
            if not line and time.monotonic() > deadline:
                raise Failure(f"no grow in the runtime's log within 300 s: {lines}")
            if not line:
                time.sleep(2)
        log(f"runtime: {line}")
        after = df_kib(guest)
        if after <= before or after * 1024 < 0.9 * (4 << 30):
            raise Failure(f"df /data {after} KiB after the grow, {before} KiB before")
        got = guest.sh(f"cat {path}").strip()
        if got != marker:
            raise Failure(f"the marker reads {got!r}")
        u = userdata_json(args, vm)
        if u.get("grow") is not None or u.get("size") != 4 << 30 or u.get("backup"):
            raise Failure(f"after the grow: {u}")
        for name in ("userdata-grow.json", "userdata.img.before-grow"):
            if os.path.exists(os.path.join(vm, name)):
                raise Failure(f"{name} is still there")
        log(f"df /data {before} -> {after} KiB; the marker intact; the record and the clone deleted")
        reply = probe.call("stop 60000", timeout=90)
        if probe.info()["state"] != "0":
            raise Failure(f"not stopped: {reply}")
        log("PASS")
        return 0
    except Failure as e:
        log(f"FAIL: {e}")
        if probe.p.poll() is not None:
            log(f"the probe ended with status {probe.p.returncode}")
        for name in ("runtime.log", "kernel.log"):
            p = os.path.join(logs, name)
            if os.path.exists(p):
                with open(p, encoding="utf-8", errors="replace") as f:
                    tail = f.readlines()[-15:]
                log(f"{name} ends:\n" + "".join(tail))
        return 1
    finally:
        probe.close()


def shq(text: str) -> str:
    """for the guest's sh: single-quoted"""
    return "'" + text.replace("'", "'\\''") + "'"


def hexs(text: str) -> str:
    return text.encode("utf-8").hex()


def fields(reply: str) -> dict[str, str]:
    """the key=value words of a probe reply"""
    return dict(w.split("=", 1) for w in reply.split() if "=" in w)


def text_of(value: str) -> str:
    return bytes.fromhex(value).decode("utf-8", "replace")


def listing(probe: Probe, path: str) -> dict[str, dict]:
    """van_vm_files_list() of path: name -> type, mode, size, mtime, symlink"""
    reply = probe.call(f"ls {hexs(path)}", timeout=120)
    out = {}
    for word in reply.split()[2:]:
        t, mode, size, mtime, link, name = word.split(":")
        out[text_of(name)] = {"type": int(t), "mode": int(mode), "size": int(size), "mtime": int(mtime),
                              "symlink": link == "1"}
    return out


def probe_error(probe: Probe, line: str, timeout: float = 120) -> str:
    """the error text of a probe command that must fail"""
    try:
        reply = probe.call(line, timeout=timeout)
    except Failure as e:
        msg = str(e)
        err = msg.rsplit(": err ", 1)
        if len(err) != 2:
            raise
        word = err[1].split()[0]
        try:
            return text_of(word)
        except ValueError:
            return err[1]
    raise Failure(f"{line!r} did not fail: {reply}")


def sha256(path: str) -> str:
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


LANES_MIB = 200      # the push beside the listings
LANES_EVERY_S = 0.2  # a listing of /sdcard this often while it runs
LANES_ALONE = 5      # listings before the push (their times only logged)
LANES_BESIDE = 3     # at least this many end while the push still runs
LANES_P90_S = 1.0    # nine in ten listings within this
LANES_MAX_S = 3.0    # every one within this (behind the push: its whole time)


def lanes_summary(times: list[float]) -> str:
    """The listings' times: their number, median, 90th percentile and most"""
    if not times:
        return "no listing"
    ordered = sorted(times)
    p90 = ordered[max(0, -(-len(ordered) * 9 // 10) - 1)]
    return (f"{len(ordered)} listings: median {ordered[len(ordered) // 2] * 1000:.0f} ms, 90% within "
            f"{p90 * 1000:.0f} ms, at most {ordered[-1] * 1000:.0f} ms")


def lanes_verdict(times: list[float], beside: list[bool]) -> str:
    """'' when the listings during the push show the quick lane beside it,
    else why: at least LANES_BESIDE ended while the push still ran (none
    can behind a push that holds the guest's files), nine in ten within
    LANES_P90_S and each within LANES_MAX_S (a loaded host slows a few;
    one behind the push waits for its end)"""
    ended = sum(beside)
    if ended < LANES_BESIDE:
        return f"{ended} of {len(times)} listings ended while the push ran (at least {LANES_BESIDE})"
    ordered = sorted(times)
    p90 = ordered[max(0, -(-len(ordered) * 9 // 10) - 1)]
    if p90 >= LANES_P90_S:
        return f"fewer than nine in ten listings within {LANES_P90_S:.0f} s"
    if ordered[-1] >= LANES_MAX_S:
        return f"a listing took {ordered[-1]:.3f} s ({LANES_MAX_S:.0f} s or more)"
    return ""


def check_lanes(probe: Probe, host: str, folder: str) -> None:
    """The quick lane beside a transfer: /sdcard listed LANES_ALONE times,
    then every 200 ms while 200 MiB are pushed (the probe's "bg"), judged
    by lanes_verdict(); both sets' times logged"""
    src = os.path.join(host, "lanes.bin")
    with open(src, "wb") as f:
        for _ in range(LANES_MIB):
            f.write(os.urandom(1 << 20))
    alone: list[float] = []
    for _ in range(LANES_ALONE):
        t = time.monotonic()
        listing(probe, "/sdcard")
        alone.append(time.monotonic() - t)
    target = folder + "/lanes.bin"
    line = f"bg push {hexs(src)} {hexs(target)}"
    seq = probe.start(line)
    t0 = time.monotonic()
    times: list[float] = []
    beside: list[bool] = []
    reply = None
    while reply is None:
        t = time.monotonic()
        entries = listing(probe, "/sdcard")
        times.append(time.monotonic() - t)
        # the push's reply not read yet: the listing ended first
        reply = probe.result(seq, 0, line)
        beside.append(reply is None)
        if "Download" not in entries:
            raise Failure(f"/sdcard beside the push lists {sorted(entries)}")
        if reply is None:
            reply = probe.result(seq, max(0.0, LANES_EVERY_S - (time.monotonic() - t)), line)
        if reply is None and time.monotonic() - t0 > 1800:
            raise Failure(f"the {LANES_MIB} MiB push did not end in 1800 s")
    if not reply.startswith("ok"):
        raise Failure(f"the push beside the listings: {reply}")
    p = fields(reply)
    if int(p["done"]) != LANES_MIB << 20:
        raise Failure(f"the push beside the listings: {reply}")
    summary = (f"alone {lanes_summary(alone)}; while {LANES_MIB} MiB were pushed in {p['ms']} ms "
               f"{lanes_summary(times)}, {sum(beside)} ended before the push")
    why = lanes_verdict(times, beside)
    if why:
        slow = [round(x, 3) for x in times if x >= LANES_P90_S]
        raise Failure(f"lanes: {why}: {summary}; {LANES_P90_S:.0f} s or more: {slow}")
    log(f"lanes: /sdcard {summary}")
    probe.call(f"rm {hexs(target)}")
    os.remove(src)


def snapshots_check(args, data: str) -> int:
    """runtime-vm-darwin-snapshots: a cold snapshot of the instance's
    storage restored (module docstring)"""
    vm, logs = os.path.join(data, "vm"), os.path.join(data, "logs")
    marker = "/storage/emulated/0/Download/van-snapshot-marker.txt"
    token = os.urandom(8).hex()

    def vanimg(*a: str, expect: int = 0) -> subprocess.CompletedProcess:
        r = subprocess.run([args.vanimg, *a], stdin=subprocess.DEVNULL, capture_output=True, text=True, timeout=600)
        if r.returncode != expect:
            raise Failure(f"vanimg {' '.join(a[:2])}: exit {r.returncode}, not {expect}: "
                          f"{(r.stderr or r.stdout).strip()[-500:]}")
        return r

    def prepare(reset: bool) -> None:
        vanimg("prepare", args.image, "--out", vm, "--skin", "720x1280", "--no-boot-anim", "--hw-timeout-multiplier",
               "20", "--selinux", "enforcing", *(["--reset-data"] if reset else []))

    def usage(sid: str) -> tuple[int, int]:
        f = vanimg("snapshot", "usage", vm, sid).stdout.split()
        return int(f[1]), int(f[3])

    prepare(True)
    # an earlier run's snapshots (--reset-data keeps them)
    for old in json.loads(vanimg("snapshot", "list", vm, "--json").stdout):
        vanimg("snapshot", "delete", vm, old["id"])
    probe = Probe([args.probe, "--kernel", args.kernel, "--instance", vm, "--logs", logs, "--gfx", args.gfx,
                   "--vcpus", str(args.vcpus)], os.path.join(args.scratch, "probe.err"))
    guest = Guest(probe)

    def boot(what: str) -> None:
        t0 = time.monotonic()
        probe.call("start")
        probe.wait_state(3, args.timeout, t0)
        guest.boot(600)
        log(f"{what}: booted in {time.monotonic() - t0:.0f} s")

    def stop(what: str) -> None:
        reply = probe.call("stop 60000", timeout=90)
        if probe.info()["state"] != "0":
            raise Failure(f"{what}: not stopped: {reply}")

    def marker_text() -> str:
        return guest.sh(f"cat {marker} 2>/dev/null; true").strip()

    try:
        if probe.replies.get(timeout=60) != "ready":
            raise Failure("the probe did not start")
        boot("first boot")
        # the shared storage is mounted a while after the boot completed
        guest.wait("the marker written to the shared storage",
                   lambda: guest.sh(f"echo {token} > {marker} && sync && cat {marker} 2>/dev/null; true").strip()
                   == token, 180, 3)
        # the guest runs: the runtime holds the instance's lock
        r = vanimg("snapshot", "create", vm, expect=4)
        if "in use" not in r.stderr:
            raise Failure(f"snapshot create while the guest runs: {r.stderr.strip()!r}")
        vanimg("snapshot", "restore", vm, "20990101-000000-000-0000", expect=4)
        log("while the guest runs: snapshot create and restore refused (in use)")
        stop("first boot")

        r = vanimg("snapshot", "create", vm, "--name", "with the marker")
        sid = r.stdout.split()[1]
        snaps = json.loads(vanimg("snapshot", "list", vm, "--json").stdout)
        if len(snaps) != 1 or snaps[0]["id"] != sid or \
                snaps[0]["files"] != ["userdata.img", "cache.img", "metadata.img", "instance.json"]:
            raise Failure(f"snapshot list: {snaps}")
        allocated, own = usage(sid)
        log(f"snapshot {sid}: {snaps[0]['size']} bytes, {allocated} allocated, {own} its own, "
            f"{'cloned' if snaps[0]['cloned'] else 'copied'}")
        if snaps[0]["cloned"] and own != 0:
            raise Failure(f"a fresh clone holds {own} bytes of its own")

        prepare(False)
        boot("after the snapshot")
        guest.wait("the marker after the snapshot", lambda: marker_text() == token, 180, 3)
        # (the shared storage's FUSE daemon may still be settling: removed
        # again until it is gone)
        guest.wait("the marker removed",
                   lambda: guest.sh(f"rm -f {marker}; sync; ls {marker} 2>/dev/null; true").strip() == "", 120, 3)
        stop("marker removed")
        allocated, own = usage(sid)
        log(f"snapshot {sid} after the device wrote: {own} bytes its own")
        if snaps[0]["cloned"] and own <= 0:
            raise Failure("the snapshot shares every block although the device wrote")

        r = vanimg("snapshot", "restore", vm, sid)
        log(r.stdout.strip())
        prepare(False)
        boot("after the restore")
        guest.wait("the marker back after the restore", lambda: marker_text() == token, 180, 3)
        log("after the restore: the marker is back with its token")
        stop("after the restore")
        vanimg("snapshot", "delete", vm, sid)
        if json.loads(vanimg("snapshot", "list", vm, "--json").stdout):
            raise Failure("the snapshot is still listed after its deletion")
        log("PASS")
        return 0
    except Failure as e:
        log(f"FAIL: {e}")
        if probe.p.poll() is not None:
            log(f"the probe ended with status {probe.p.returncode}")
        for name in ("runtime.log", "kernel.log"):
            path = os.path.join(logs, name)
            if os.path.exists(path):
                with open(path, encoding="utf-8", errors="replace") as f:
                    tail = f.readlines()[-15:]
                log(f"{name} ends:\n" + "".join(tail))
        return 1
    finally:
        probe.close()


def files_check(args, data: str) -> int:
    """runtime-vm-darwin-files: the guest's files of van/vm.h (module
    docstring)"""
    vm, logs = os.path.join(data, "vm"), os.path.join(data, "logs")
    host = os.path.join(args.scratch, "host files")
    os.makedirs(host, exist_ok=True)
    prep = subprocess.run([args.vanimg, "prepare", args.image, "--out", vm, "--skin", "720x1280", "--no-boot-anim",
                           "--hw-timeout-multiplier", "20", "--selinux", "enforcing", "--reset-data"],
                          stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                          timeout=600)
    if prep.returncode:
        print(prep.stdout, file=sys.stderr)
        return 1
    probe = Probe([args.probe, "--kernel", args.kernel, "--instance", vm, "--logs", logs, "--gfx", args.gfx,
                   "--vcpus", str(args.vcpus)], os.path.join(args.scratch, "probe.err"))
    guest = Guest(probe)
    root = "/storage/emulated/0"
    folder = f"{root}/Download/van files 日本 it's"
    try:
        if probe.replies.get(timeout=60) != "ready":
            raise Failure("the probe did not start")
        t0 = time.monotonic()
        probe.call("start")
        probe.wait_state(3, args.timeout)
        guest.boot(600)
        log(f"booted in {time.monotonic() - t0:.0f} s")

        # the storage's standard folders (the guest's media provider makes
        # them after a first boot)
        want = {"Alarms", "DCIM", "Documents", "Download", "Movies", "Music", "Pictures"}

        def standard() -> dict | None:
            t = listing(probe, "/sdcard")
            return t if want <= set(t) else None

        top = guest.wait("the standard folders in /sdcard", standard, 300, 5)
        if top["Download"]["type"] != 2:
            raise Failure(f"/sdcard lists {top}")
        log(f"/sdcard: {len(top)} entries, the standard folders among them")

        # free space: df's own numbers
        avail, total = (int(x) for x in probe.call(f"space {hexs('/sdcard')}").split()[2:4])
        out = guest.sh("df -k /storage/emulated/0").strip().splitlines()
        df = out[-1].split() if len(out) > 1 else []
        if len(df) < 4 or total != int(df[1]) * 1024 or abs(avail - int(df[3]) * 1024) > 64 << 20 or \
                not 0 < avail <= total:
            raise Failure(f"space {avail}/{total} is not df's {out}")
        log(f"space: {avail >> 20} MiB free of {total >> 20} MiB")

        # a folder, a file pushed into it, listed, checked in the guest, pulled back
        probe.call(f"mkdir {hexs(folder)}")
        why = probe_error(probe, f"mkdir {hexs(folder)}")
        if "File exists" not in why:
            raise Failure(f"a second mkdir: {why}")
        src = os.path.join(host, "random 1.bin")
        payload = os.urandom(3 * 1024 * 1024 + 4321)
        with open(src, "wb") as f:
            f.write(payload)
        os.utime(src, (1700000000, 1700000000))
        name = "random it's 日本 1.bin"
        reply = probe.call(f"push {hexs(src)} {hexs(folder + '/' + name)}", timeout=300)
        p = fields(reply)
        if int(p["done"]) != len(payload) or int(p["total"]) != len(payload):
            raise Failure(f"push progress: {reply}")
        entries = listing(probe, folder)
        e = entries.get(name)
        if not e or e["type"] != 1 or e["size"] != len(payload) or e["mtime"] != 1700000000:
            raise Failure(f"the pushed file is listed as {e}")
        guest_sum = guest.sh(f"sha256sum {shq(folder + '/' + name)}").split()[0]
        if guest_sum != hashlib.sha256(payload).hexdigest():
            raise Failure(f"the guest's sha256 {guest_sum} differs")
        back = os.path.join(host, "pulled.bin")
        probe.call(f"pull {hexs(folder + '/' + name)} {hexs(back)}", timeout=300)
        with open(back, "rb") as f:
            if f.read() != payload:
                raise Failure("the pulled file differs")
        if os.path.exists(back + ".partial"):
            raise Failure("a .partial file was left")
        log(f"pushed, listed (size, time), checked in the guest and pulled back: {len(payload)} bytes ({p['ms']} ms)")

        # listings beside a 200 MiB push
        check_lanes(probe, host, folder)

        # a push into folders that do not exist yet
        probe.call(f"push {hexs(src)} {hexs(folder + '/a/b c/deep.bin')}", timeout=300)
        st = probe.call(f"stat {hexs(folder + '/a/b c/deep.bin')}").split()
        if st[2] != "1" or int(st[3].split(":")[2]) != len(payload):
            raise Failure(f"the deep file: {st}")
        # renames
        probe.call(f"rename {hexs(folder + '/' + name)} {hexs(folder + '/renamed.bin')}")
        if probe.call(f"stat {hexs(folder + '/' + name)}").split()[2] != "0":
            raise Failure("the old name is still there")
        why = probe_error(probe, f"rename {hexs(folder + '/renamed.bin')} {hexs(folder + '/a')}")
        if "already exists" not in why:
            raise Failure(f"a rename over a folder: {why}")
        log("a push into new folders, a rename, a rename over an existing name refused")

        # refusals
        why = probe_error(probe, f"ls {hexs('/data')}")
        if why != "no access":
            raise Failure(f"/data: {why}")
        why = probe_error(probe, f"push {hexs(src)} {hexs('/data/local/tmp/x.bin')}")
        if "shared storage" not in why:
            raise Failure(f"a push outside the storage: {why}")
        why = probe_error(probe, f"rm {hexs('/sdcard')}")
        if "shared storage" not in why:
            raise Failure(f"the storage's removal: {why}")
        why = probe_error(probe, f"ls {hexs('/sdcard/../data')}")
        if ".." not in why:
            raise Failure(f"a path with ..: {why}")
        log(f"refused: /data ('no access'), writes outside the storage, '..'")

        # a cancelled push, then the next operation: 256 MiB, which take
        # longer than the first report of progress (250 ms) at the 260-300
        # MiB/s of a push on an M2 Max (64 MiB could end before it)
        big = os.path.join(host, "big.bin")
        with open(big, "wb") as f:
            for _ in range(256):
                f.write(os.urandom(1 << 20))
        why = probe_error(probe, f"push {hexs(big)} {hexs(folder + '/big.bin')} {8 << 20}", timeout=300)
        if why != "cancelled":
            raise Failure(f"a cancelled push: {why}")
        left = [n for n in listing(probe, folder) if n == "big.bin" or n.startswith(".van-partial-")]
        if left:
            raise Failure(f"a cancelled push left {left}")
        log("a push cancelled from its progress: nothing left; the next operation runs")

        # a push onto a folder's name, names the storage refuses: refused,
        # no hidden partial file left
        small = os.path.join(host, "small.bin")
        with open(small, "wb") as f:
            f.write(os.urandom(4096))
        why = probe_error(probe, f"push {hexs(small)} {hexs(folder + '/a')}")
        if why != "a folder has that name":
            raise Failure(f"a push onto a folder's name: {why}")
        for bad in ("a*b.bin", "a:b.bin", "a?b.bin", "a\nb.bin"):
            why = probe_error(probe, f"push {hexs(small)} {hexs(folder + '/' + bad)}")
            if why != "the storage refused the name":
                raise Failure(f"a push to {bad!r}: {why}")
        left = [n for n in listing(probe, folder) if n.startswith(".van-partial-")]
        if left:
            raise Failure(f"refused pushes left {left}")
        log("a push onto a folder's name and to names the storage refuses: refused, no partial file left")

        # a removal that takes longer than the bound without progress (30 s)
        # would allow a silent rm (6000 files through the FUSE daemon)
        many = folder + "/many"
        # in batches, each of them safe to run again (Guest.sh's retries)
        for first in range(1, 6001, 2000):
            guest.sh(f"mkdir -p {shq(many)} && cd {shq(many)} && seq {first} {first + 1999} | xargs touch",
                     timeout=600)
        made = guest.sh(f"ls {shq(many)} | wc -l").strip()
        if made != "6000":
            raise Failure(f"made {made} files of 6000")
        t0 = time.monotonic()
        probe.call(f"rm {hexs(many)}", timeout=900)
        took = time.monotonic() - t0
        if probe.call(f"stat {hexs(many)}").split()[2] != "0":
            raise Failure("the folder of 6000 files is still there")
        log(f"removed a folder of 6000 files in {took:.1f} s")

        # the removal of the folder with everything in it
        probe.call(f"rm {hexs(folder)}")
        if probe.call(f"stat {hexs(folder)}").split()[2] != "0":
            raise Failure("the folder is still there")
        log("removed the folder with everything in it")

        # installs: an APK of the image's, from the host and from the storage
        apk = os.path.join(host, "BasicDreams.apk")
        probe.call(f"pull {hexs('/system/app/BasicDreams/BasicDreams.apk')} {hexs(apk)}")
        reply = probe.call(f"install {hexs(apk)} - 0", timeout=1800)
        r = fields(reply)
        log(f"install from the host: {text_of(r['message'])}, {text_of(r['package'])} "
            f"{text_of(r['version'])}, dexopt {text_of(r['dexopt'])}, {r['ms']} ms")
        if text_of(r["package"]) != "com.android.dreams.basic" or text_of(r["message"]) != "Success":
            raise Failure(f"install: {reply}")
        if "/data/app/" not in guest.sh("pm path com.android.dreams.basic"):
            raise Failure("the update is not in /data/app")
        probe.call(f"push {hexs(apk)} {hexs(root + '/Download/Basic Dreams.apk')}")
        reply = probe.call(f"install - {hexs(root + '/Download/Basic Dreams.apk')} 1", timeout=1800)
        r = fields(reply)
        log(f"install from the storage with the verify filter: {text_of(r['message'])}, dexopt {text_of(r['dexopt'])}")
        if text_of(r["package"]) != "com.android.dreams.basic" or text_of(r["dexopt"]) != "verify":
            raise Failure(f"install (verify): {reply}")
        not_apk = os.path.join(host, "not an apk.apk")
        with open(not_apk, "wb") as f:
            f.write(b"this is no zip archive\n" * 100)
        try:
            reply = probe.call(f"install {hexs(not_apk)} - 0", timeout=600)
        except Failure as e:
            reply = str(e)
        # (pm's parser throws: its message, no code, no stack frames)
        m = re.search(r"err install .*code=(\S*) message=(\S*)", reply)
        message = text_of(m.group(2)) if m else ""
        if not m or "parse" not in message.lower() or "\tat " in message:
            raise Failure(f"a file that is no APK: {reply}")
        log(f"no APK: refused: code '{text_of(m.group(1))}', {message!r}")
        left = guest.sh("ls /data/local/tmp").split()
        if any(x.startswith("van-install-") for x in left):
            raise Failure(f"temporary copies left: {left}")
        guest.sh("pm uninstall-system-updates com.android.dreams.basic")
        probe.call(f"rm {hexs(root + '/Download/Basic Dreams.apk')}")

        # a large APK of the image's: throughput and the install's time
        wv = os.path.join(host, "webview.apk")
        reply = probe.call(f"pull {hexs('/product/app/webview/webview.apk')} {hexs(wv)}", timeout=1800)
        size = os.path.getsize(wv)
        pull_ms = int(fields(reply)["ms"])
        reply = probe.call(f"push {hexs(wv)} {hexs(root + '/Download/webview.apk')}", timeout=1800)
        push_ms = int(fields(reply)["ms"])
        guest_sum = guest.sh(f"sha256sum {root}/Download/webview.apk").split()[0]
        if guest_sum != sha256(wv):
            raise Failure("the large file differs in the guest")
        log(f"{size >> 20} MiB: pulled in {pull_ms} ms ({size / max(pull_ms, 1) / 1048.576:.0f} MiB/s), "
            f"pushed in {push_ms} ms ({size / max(push_ms, 1) / 1048.576:.0f} MiB/s)")
        reply = probe.call(f"install {hexs(wv)} - 1", timeout=1800)
        r = fields(reply)
        log(f"install of the {size >> 20} MiB WebView APK with the verify filter: {text_of(r['message'])} in "
            f"{int(r['ms']) / 1000:.1f} s, dexopt {text_of(r['dexopt'])}")
        if text_of(r["message"]) != "Success":
            raise Failure(f"the large install: {reply}")
        guest.sh("pm uninstall-system-updates com.android.webview")
        probe.call(f"rm {hexs(root + '/Download/webview.apk')}")

        # after a stop: not running
        probe.call("stop 60000", timeout=90)
        why = probe_error(probe, f"ls {hexs('/sdcard')}")
        if why != "the guest is not running":
            raise Failure(f"after the stop: {why}")
        log("after the stop: 'the guest is not running'")
        log("PASS")
        return 0
    except Failure as e:
        log(f"FAIL: {e}")
        if probe.p.poll() is not None:
            log(f"the probe ended with status {probe.p.returncode}")
        for name in ("runtime.log", "kernel.log"):
            path = os.path.join(logs, name)
            if os.path.exists(path):
                with open(path, encoding="utf-8", errors="replace") as f:
                    tail = f.readlines()[-15:]
                log(f"{name} ends:\n" + "".join(tail))
        return 1
    finally:
        probe.close()


def art_dump(guest: Guest, package: str) -> str:
    """pm art dump's first `[status=...] [reason=...]` of the package"""
    m = re.search(r"\[status=([^\]]*)\] \[reason=([^\]]*)\]", guest.sh(f"pm art dump {shq(package)}"))
    return f"{m.group(1)} {m.group(2)}" if m else ""


def profile_check(args, data: str) -> int:
    """runtime-vm-darwin-files-profile: an APK's install with the .dm of
    its baseline profile (module docstring)"""
    vm, logs = os.path.join(data, "vm"), os.path.join(data, "logs")
    prep = subprocess.run([args.vanimg, "prepare", args.image, "--out", vm, "--skin", "720x1280", "--no-boot-anim",
                           "--hw-timeout-multiplier", "20", "--selinux", "enforcing", "--reset-data"],
                          stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                          timeout=600)
    if prep.returncode:
        print(prep.stdout, file=sys.stderr)
        return 1
    probe = Probe([args.probe, "--kernel", args.kernel, "--instance", vm, "--logs", logs, "--gfx", args.gfx,
                   "--vcpus", str(args.vcpus)], os.path.join(args.scratch, "probe.err"))
    guest = Guest(probe)
    apk = args.profile_apk
    copy = "/storage/emulated/0/Download/van-profile-test.apk"
    try:
        if probe.replies.get(timeout=60) != "ready":
            raise Failure("the probe did not start")
        t0 = time.monotonic()
        probe.call("start")
        probe.wait_state(3, args.timeout)
        guest.boot(600)
        log(f"booted in {time.monotonic() - t0:.0f} s")

        # from the host: with the .dm, dexopt speed-profile at the install
        reply = probe.call(f"install {hexs(apk)} - 0", timeout=1800)
        r = fields(reply)
        package = text_of(r.get("package", ""))
        log(f"install from the host: {text_of(r['message'])}, {package} {text_of(r['version'])}, "
            f"dexopt {text_of(r['dexopt'])}, {r['ms']} ms")
        if text_of(r["message"]) != "Success" or not package:
            raise Failure(f"install: {reply}")
        if text_of(r["dexopt"]) != "speed-profile" or art_dump(guest, package) != "speed-profile install-dm":
            raise Failure(f"with the .dm: dexopt {text_of(r['dexopt'])}, pm art dump {art_dump(guest, package)!r}")
        lines = [x for x in runtime_log_lines(logs) if "android: files: install of a" in x]
        if not lines or "with a .dm of its baseline profile (profile 015:" not in lines[-1]:
            raise Failure(f"the runtime's line: {lines[-1:]}")
        code = guest.sh(f"pm path {shq(package)}").strip().splitlines()[0].split(":", 1)[-1]
        if "base.dm" not in guest.sh(f"ls {shq(os.path.dirname(code))}").split():
            raise Failure(f"no base.dm beside {code}")
        log(f"with the .dm: speed-profile install-dm, base.dm kept beside the APK; {lines[-1].split('files: ')[-1]}")
        guest.sh(f"pm uninstall {shq(package)}")

        # with the verify filter: the .dm goes, the install stays verify, a
        # later speed-profile compile (the guest's background dexopt's
        # filter) takes the .dm's profile
        reply = probe.call(f"install {hexs(apk)} - 1", timeout=1800)
        r = fields(reply)
        if text_of(r["message"]) != "Success" or art_dump(guest, package) != "verify install-dm":
            raise Failure(f"with the .dm and verify: {reply}, pm art dump {art_dump(guest, package)!r}")
        guest.sh(f"pm compile -m speed-profile {shq(package)}", timeout=1800)
        if art_dump(guest, package) != "speed-profile cmdline":
            raise Failure(f"the later compile: pm art dump {art_dump(guest, package)!r}")
        log("with the .dm and the verify filter: verify install-dm, then speed-profile after pm compile")
        guest.sh(f"pm uninstall {shq(package)}")

        # a guest file: no .dm, verify at the install; the same compile then
        # has no profile
        probe.call(f"push {hexs(apk)} {hexs(copy)}", timeout=600)
        reply = probe.call(f"install - {hexs(copy)} 0", timeout=1800)
        r = fields(reply)
        if text_of(r["message"]) != "Success" or art_dump(guest, package) != "verify install":
            raise Failure(f"a guest file: {reply}, pm art dump {art_dump(guest, package)!r}")
        lines = [x for x in runtime_log_lines(logs) if "android: files: install of a" in x]
        if not lines or "without a .dm (the APK is the guest's file)" not in lines[-1]:
            raise Failure(f"the runtime's line: {lines[-1:]}")
        guest.sh(f"pm compile -m speed-profile {shq(package)}", timeout=1800)
        if art_dump(guest, package) != "verify install":
            raise Failure(f"no profile, yet: pm art dump {art_dump(guest, package)!r}")
        log("a guest file: without a .dm, verify install, and verify after pm compile -m speed-profile")
        guest.sh(f"pm uninstall {shq(package)}; rm -f {shq(copy)}")
        log("PASS")
        return 0
    except Failure as e:
        log(f"FAIL: {e}")
        if probe.p.poll() is not None:
            log(f"the probe ended with status {probe.p.returncode}")
        path = os.path.join(logs, "runtime.log")
        if os.path.exists(path):
            with open(path, encoding="utf-8", errors="replace") as f:
                log("runtime.log ends:\n" + "".join(f.readlines()[-15:]))
        return 1
    finally:
        probe.close()

# the guest's clocks: /proc/uptime's boot time, and the monotonic clock of
# /proc/timer_list's "now at" (root: adbd's root: service, a userdebug image)
TIMER_NOW = re.compile(r"^now at (\d+) nsecs", re.M)
GAINED = re.compile(r"^\[ *(\d+\.\d+)\].*host suspended for (\d+\.\d+) s: the boot and real-time clocks gained it",
                    re.M)
# the most CPU time of the process over the pause (all its threads): about
# 0.03 s over 30 s on an M2 Max
PAUSE_CPU_S = 0.3


# runtime-vm-darwin-webview's page: a WebGPU adapter asked for, each step a
# console line (WebView logs them as chromium's "[INFO:CONSOLE...] \"VANTEST ...")
WEBGPU_PAGE = """<!doctype html><html><head><meta charset="utf-8"><title>webgpu</title></head><body>
<pre id="o">webgpu</pre><script>
function log(s){document.getElementById('o').textContent+='\\n'+s;console.log('VANTEST '+s);}
log('secure='+window.isSecureContext+' gpu='+('gpu' in navigator));
if (navigator.gpu) {
  log('requestAdapter');
  navigator.gpu.requestAdapter().then(function(a){log('adapter='+(a?'some':'null'));},
                                      function(e){log('error='+e);});
}
</script></body></html>
"""
# one HTTP/1.0 response per connection (toybox nc -L -p 8080 sh <this>): the
# page on the guest's own localhost, a secure context, where navigator.gpu is
PAGE_SERVER = """#!/system/bin/sh
read -r m p v
while read -r h; do
  h=${h%$(printf '\\r')}
  [ -z "$h" ] && break
done
f=/data/local/tmp/vm-webgpu.html
printf 'HTTP/1.0 200 OK\\r\\nContent-Type: text/html; charset=utf-8\\r\\nContent-Length: %s\\r\\nCache-Control: no-store\\r\\nConnection: close\\r\\n\\r\\n' "$(wc -c < $f)"
cat $f
sleep 1
"""
WEBVIEW_FILE = "/data/local/tmp/webview-command-line"
WEBVIEW_LINE = "virtualandroidnext --disable-features=WebGPUService"
SHELL_PKG = "org.chromium.webview_shell"
# WebView 145's abort when the page's adapter asks its in-process GPU
# thread for ES 3.1 on a guest whose GLES is 3.0 (gfx/README.md, ANGLE on
# Metal): the FATAL (Chromium's own line or debuggerd's abort message) and
# the SIGTRAP in Chrome_InProcGp
WEBVIEW_ABORT = re.compile(r"FATAL:\S*gl_version_info\.cc|Fatal signal 5 \(SIGTRAP\).*\(Chrome_InProcGp\)")
# the guest EGL's refusal before it: logged, no verdict (a WebView with
# M146's fix logs it too and gives the page no adapter)
WEBVIEW_REFUSAL = re.compile(r"EGL_BAD_CONFIG: no ES 3\.1")


def page_verdict(lines: list[str], alive: bool) -> str:
    """load_webgpu_page()'s verdict of the log's lines and whether WebView
    Shell's process is there: "crash" (WebView's abort and the process
    gone), "aborting" (the abort, the process still there: debuggerd dumps
    it, or it survived), "answered" (the page's adapter answered, the
    process there), "gone" (answered, then the process gone without the
    abort) or "" (nothing yet)"""
    if any(WEBVIEW_ABORT.search(ln) for ln in lines):
        return "aborting" if alive else "crash"
    if any("VANTEST adapter=" in ln or "VANTEST error=" in ln for ln in lines):
        return "answered" if alive else "gone"
    return ""


def load_webgpu_page(guest: Guest, label: str) -> tuple[bool, list[str]]:
    """The page loaded in WebView Shell: True when its WebView answered the
    adapter (no abort, its process there 10 s later), False when WebView
    aborted and the app's process is gone; the log lines either way. A
    Failure for an abort whose process stays (60 s after the line) or an
    answer whose process went without one"""
    guest.sh("am force-stop " + SHELL_PKG + "; logcat -c; logcat -b crash -c")
    adb.push("127.0.0.1", guest.port(), WEBGPU_PAGE.encode(), "/data/local/tmp/vm-webgpu.html", 60)
    adb.push("127.0.0.1", guest.port(), PAGE_SERVER.encode(), "/data/local/tmp/vm-webgpu-server.sh", 60)
    # in a session of its own (the adb shell's end hangs up its session),
    # once per boot (a server of an earlier load still listens)
    guest.sh("setsid -d toybox nc -L -p 8080 sh /data/local/tmp/vm-webgpu-server.sh </dev/null >/dev/null 2>&1 & "
             "sleep 1; echo ok")
    served = guest.sh("printf 'GET / HTTP/1.0\\r\\n\\r\\n' | toybox nc 127.0.0.1 8080 | head -1", timeout=60)
    if "200 OK" not in served:
        raise Failure(f"{label}: the page's server does not answer: {served.strip()[:200]!r}")
    out = guest.sh(f"am start -W -n {SHELL_PKG}/.WebViewBrowserActivity -d http://localhost:8080/webgpu.html",
                   timeout=120)
    if "Status: ok" not in out:
        raise Failure(f"{label}: WebView Shell did not start: {out.strip()[-300:]}")
    lines: list[str] = []

    def outcome() -> str:
        dump = guest.sh("logcat -d -v brief | grep -a -E 'VANTEST|gl_version_info|Fatal signal|EGL_BAD|WebGPU'"
                        " | grep -a -v -E 'crashpad|adbd'", timeout=60)
        lines[:] = [ln.strip() for ln in dump.splitlines() if ln.strip()]
        got = page_verdict(lines, bool(guest.sh("pidof " + SHELL_PKG).strip()))
        if got == "aborting":
            raise Failure("WebView's abort in the log, WebView Shell's process still there: "
                          + next(ln for ln in lines if WEBVIEW_ABORT.search(ln))[:200])
        return got
    got = guest.wait(f"{label}: the page's adapter or WebView's abort with its process gone", outcome, 120, 2)
    if got == "answered":
        time.sleep(10)
        got = guest.wait(f"{label}: WebView Shell 10 s after the page's answer", outcome, 60, 2)
    if got == "gone":
        raise Failure(f"{label}: the page answered but WebView Shell is gone: {lines[-5:]}")
    if any(WEBVIEW_REFUSAL.search(ln) for ln in lines):
        log(f"{label}: the guest's EGL refused WebView's ES 3.1 context (EGL_BAD_CONFIG)")
    guest.sh("am force-stop " + SHELL_PKG + "; input keyevent KEYCODE_HOME")
    return got == "answered", lines


def webview_line(logs: str, after: int, what: str) -> str | None:
    """The runtime log's line "android: guest WebView: <what>..." after its
    first `after` lines"""
    for ln in runtime_log_lines(logs)[after:]:
        if ln.startswith("van-rt: android: guest WebView: " + what):
            return ln
    return None


def webview_check(args, data: str) -> int:
    """runtime-vm-darwin-webview: WebView's WebGPU on the Mac's ES 3.0 and
    the runtime's command-line file (module docstring)"""
    vm, logs = os.path.join(data, "vm"), os.path.join(data, "logs")
    prep = subprocess.run([args.vanimg, "prepare", args.image, "--out", vm, "--skin", "720x1280", "--no-boot-anim",
                           "--hw-timeout-multiplier", "20", "--selinux", "enforcing", "--reset-data"],
                          stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                          timeout=600)
    if prep.returncode:
        print(prep.stdout, file=sys.stderr)
        return 1
    probe: Probe | None = None

    def boot(option: str, label: str) -> Guest:
        nonlocal probe
        if probe:
            probe.close()
        probe = Probe([args.probe, "--kernel", args.kernel, "--instance", vm, "--logs", logs, "--gfx", args.gfx,
                       "--vcpus", str(args.vcpus), "--option", "ext.android.webview_webgpu=" + option],
                      os.path.join(args.scratch, f"probe-{label}.err"))
        if probe.replies.get(timeout=60) != "ready":
            raise Failure(f"{label}: the probe did not start")
        t0 = time.monotonic()
        probe.call("start")
        probe.wait_state(3, args.timeout)
        g = Guest(probe)
        g.boot(600)
        log(f"{label}: booted in {time.monotonic() - t0:.0f} s (ext.android.webview_webgpu={option})")
        return g

    def wait_line(g: Guest, what: str, label: str) -> str:
        line = g.wait(f"{label}: the runtime log's 'guest WebView: {what}'",
                      lambda: webview_line(logs, 0, what) or "", 240, 2)
        log(f"{label}: runtime: {line}")
        return line

    def file_of(g: Guest) -> str:
        return g.sh(f"if [ -e {WEBVIEW_FILE} ]; then stat -c %a {WEBVIEW_FILE}; cat {WEBVIEW_FILE}; "
                    "else echo none; fi")

    try:
        # the app's switch on (off: WebGPU off in web views): the file
        # written on fresh data; the page's adapter answered (null), the
        # app alive
        g = boot("off", "switch on")
        failures = []
        try:
            wait_line(g, f"{WEBVIEW_FILE} written (", "switch on")
        except Failure as e:
            failures.append(str(e))
        got = file_of(g)
        if got != f"644\n{WEBVIEW_LINE}\n":
            failures.append(f"the guest's {WEBVIEW_FILE}: {got!r}")
        try:
            alive, lines = load_webgpu_page(g, "switch on")
            log("switch on: " + ("the page's adapter answered, the app alive" if alive else "WebView ended the app")
                + ": " + " | ".join(lines[-4:]))
            if not alive:
                failures.append("the page's WebGPU adapter ended WebView Shell's process")
            elif not any("VANTEST adapter=null" in ln for ln in lines):
                failures.append(f"the adapter is not null: {lines[-4:]}")
        except Failure as e:
            failures.append(str(e))
        if failures:
            raise Failure("; ".join(failures))

        # the next start: the runtime's line kept
        g = boot("off", "next start")
        wait_line(g, f"{WEBVIEW_FILE} has the runtime's line ({WEBVIEW_LINE}), kept", "next start")
        if file_of(g) != f"644\n{WEBVIEW_LINE}\n":
            raise Failure(f"next start: the guest's {WEBVIEW_FILE}: {file_of(g)!r}")

        # the switch off (on: WebGPU as WebView has it): the runtime's file
        # removed; the page ends the app again (WebView 145's own abort)
        g = boot("on", "switch off")
        wait_line(g, f"the runtime's {WEBVIEW_FILE} removed", "switch off")
        if file_of(g).strip() != "none":
            raise Failure(f"switch off: {WEBVIEW_FILE} is still there: {file_of(g)!r}")
        alive, lines = load_webgpu_page(g, "switch off")
        log("switch off: " + ("the page's adapter answered" if alive else "WebView ended the app") + ": "
            + " | ".join(lines[-4:]))
        if alive:
            raise Failure("switch off: the page's adapter did not end the app: this WebView is not 145's or "
                          "this host's GLES is not 3.0, so the check proves nothing")
        # a file of the user's, the same switch written by hand ("_" for
        # the program's name): kept as it is with the switch off (never
        # taken for the runtime's) and with the switch on
        own = "_ --disable-features=WebGPUService"
        g.sh(f"echo '{own}' > {WEBVIEW_FILE} && sync")
        for option, label in (("on", "user's file, switch off"), ("off", "user's file, switch on")):
            g = boot(option, label)
            wait_line(g, f"{WEBVIEW_FILE} is not the runtime's ({len(own) + 1} bytes: '{own}'), kept as it is", label)
            if g.sh(f"cat {WEBVIEW_FILE}") != own + "\n":
                raise Failure(f"{label}: {WEBVIEW_FILE} is {g.sh(f'cat {WEBVIEW_FILE}')!r}")
        assert probe
        probe.call("stop 60000", timeout=90)
        log("PASS")
        return 0
    except Failure as e:
        log(f"FAIL: {e}")
        for name in ("runtime.log",):
            path = os.path.join(logs, name)
            if os.path.exists(path):
                with open(path, encoding="utf-8", errors="replace") as f:
                    tail = f.readlines()[-15:]
                log(f"{name} ends:\n" + "".join(tail))
        return 1
    finally:
        if probe:
            probe.close()


def guest_clocks(guest: Guest) -> tuple[float, float, float]:
    """(boot time s, monotonic s, the host's time.time() at the read), read
    in one shell command"""
    out = guest.sh("cat /proc/uptime; grep -m1 'now at' /proc/timer_list")
    host = time.time()
    m = TIMER_NOW.search(out)
    if not m:
        raise Failure(f"no monotonic clock in /proc/timer_list: {out[:200]!r}")
    return float(out.split()[0]), int(m.group(1)) / 1e9, host


def pause_check(args, data: str) -> int:
    """runtime-vm-darwin-pause: a booted guest paused for args.pause s"""
    vm, logs = os.path.join(data, "vm"), os.path.join(data, "logs")
    prep = subprocess.run([args.vanimg, "prepare", args.image, "--out", vm, "--skin", "720x1280", "--no-boot-anim",
                           "--hw-timeout-multiplier", "20", "--selinux", "enforcing", "--reset-data"],
                          stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                          timeout=600)
    if prep.returncode:
        print(prep.stdout, file=sys.stderr)
        return 1
    probe = Probe([args.probe, "--kernel", args.kernel, "--instance", vm, "--logs", logs, "--gfx", args.gfx,
                   "--vcpus", str(args.vcpus)], os.path.join(args.scratch, "probe.err"))
    guest = Guest(probe)
    try:
        if probe.replies.get(timeout=60) != "ready":
            raise Failure("the probe did not start")
        reply = probe.call("pause 1000")
        raise Failure(f"a pause before the start was taken: {reply}")
    except Failure as e:
        if "err pause -2 " not in str(e):
            log(f"FAIL: {e}")
            probe.close()
            return 1
        log("pause before the start: refused (NOT_RUNNING)")
    try:
        t0 = time.monotonic()
        probe.call("start")
        probe.wait_state(3, args.timeout)
        log(f"boot completed (state RUNNING) {time.monotonic() - t0:.0f} s after the start")
        guest.boot(600)
        # the clocks as root (timer_list); adbd restarts as root
        try:
            adb.service("127.0.0.1", guest.port(), "root:", 20)
        except (adb.AdbError, OSError):
            pass
        guest.wait("adbd as root", lambda: guest.sh("id -u").strip() == "0", 60, 2)
        # the guest's own work after the boot settles a little
        time.sleep(20)
        boot0, mono0, host0 = guest_clocks(guest)
        with open(os.path.join(logs, "kernel.log"), "rb") as f:
            klog_from = len(f.read())
        frames0, _ = probe.frames()
        cpu0 = int(probe.call("cpu").split()[2])
        t_pause = time.monotonic()
        reply = probe.call("pause 10000", timeout=30)
        info = probe.info()
        if info["paused"] != "1" or info["state"] != "3":
            raise Failure(f"not paused: {info}")
        runs0 = int(info["engine_runs"])
        loops0 = int(info["loop_runs"])
        log(f"pause: {reply}; engine runs {runs0}, the device loops' runs {loops0}")
        # a second pause answers at once
        t = time.monotonic()
        probe.call("pause 10000")
        if time.monotonic() - t > 1:
            raise Failure("a second pause did not answer at once")
        cpu1 = int(probe.call("cpu").split()[2])
        time.sleep(args.pause)
        cpu2 = int(probe.call("cpu").split()[2])
        info = probe.info()
        frames1, _ = probe.frames()
        paused_cpu = (cpu2 - cpu1) / 1e9
        log(f"paused {args.pause} s: {paused_cpu:.3f} s of the process's CPU time "
            f"({100 * paused_cpu / args.pause:.2f}% of a core), engine runs {runs0} -> {info['engine_runs']}, "
            f"the device loops' runs {loops0} -> {info['loop_runs']}, frames {frames0} -> {frames1}")
        if int(info["engine_runs"]) != runs0:
            raise Failure("an engine run while paused")
        if loops0 == 0 or int(info["loop_runs"]) != loops0:
            raise Failure("the device loops ran while paused")
        if frames1 != frames0:
            raise Failure("frames while paused")
        if paused_cpu > PAUSE_CPU_S:
            raise Failure(f"{paused_cpu:.3f} s of CPU time while paused, not at most {PAUSE_CPU_S} s")
        reply = probe.call("resume")
        paused_s = time.monotonic() - t_pause
        info = probe.info()
        log(f"resume: {reply}; paused {info['paused']}, pauses {info['pauses']}, paused_ms {info['paused_ms']}")
        if info["paused"] != "0" or info["pauses"] != "1" or int(info["paused_ms"]) < args.pause * 1000:
            raise Failure(f"the pause not counted: {info}")
        # the guest answers, its clocks as after a suspend to RAM
        t = time.monotonic()
        boot1, mono1, host1 = guest.wait("the guest's clocks after the resume", lambda: guest_clocks(guest), 60, 1)
        log(f"adb answered {time.monotonic() - t:.1f} s after the resume")
        host_s = host1 - host0
        log(f"over {host_s:.1f} s of the host's time ({paused_s:.1f} s paused): the guest's boot clock "
            f"{boot1 - boot0:.1f} s, its monotonic clock {mono1 - mono0:.1f} s")
        if abs((boot1 - boot0) - host_s) > 3:
            raise Failure("the boot clock did not gain the pause")
        if (mono1 - mono0) > host_s - args.pause + 3 or (mono1 - mono0) < 0:
            raise Failure("the monotonic clock did not leave the pause out")
        with open(os.path.join(logs, "kernel.log"), "rb") as f:
            f.seek(klog_from)
            klog = f.read().decode("utf-8", "replace")
        m = GAINED.search(klog)
        if not m or "van-kernel: paused: " not in klog or "van-kernel: resumed after " not in klog:
            raise Failure("kernel.log: no pause, resume and gained time lines")
        log(f"kernel.log: {m.group(0).strip()}")
        if abs(float(m.group(2)) - paused_s) > 3:
            raise Failure(f"the kernel gained {m.group(2)} s for {paused_s:.1f} s paused")
        rt = "".join(runtime_log_lines(logs))
        if ("runtime: paused: 3 device loops hold (virtio, devices, sound)" not in rt
                or "runtime: resumed: the device loops run" not in rt):
            raise Failure("runtime.log: no pause of the three device loops and their resume")
        if int(probe.info()["loop_runs"]) <= loops0:
            raise Failure("the device loops did not run after the resume")
        # frames again after a tap, and the CPU time of the running guest
        frames_before, _ = probe.frames()
        probe.call(f"tap {EMPTY[0]} {EMPTY[1]}")
        guest.wait("a frame after the resume", lambda: probe.frames()[0] > frames_before, 60, 1)
        cpu3 = int(probe.call("cpu").split()[2])
        time.sleep(5)
        cpu4 = int(probe.call("cpu").split()[2])
        log(f"running: {(cpu4 - cpu3) / 1e9 / 5 * 100:.1f}% of a core over 5 s (paused: "
            f"{100 * paused_cpu / args.pause:.2f}%); {(cpu1 - cpu0) / 1e9:.3f} s for the pause itself")
        # a stop while paused
        probe.call("pause 10000", timeout=30)
        reply = probe.call("stop 30000", timeout=60)
        info = probe.info()
        if info["state"] != "0" or info["paused"] != "0":
            raise Failure(f"the stop while paused: {info}")
        log(f"stop while paused: {reply}")
        try:
            probe.call("pause 1000")
            raise Failure("a pause after the stop was taken")
        except Failure as e:
            if "err pause -2 " not in str(e):
                raise
        log("PASS")
        return 0
    except Failure as e:
        log(f"FAIL: {e}")
        for name in ("runtime.log", "kernel.log"):
            path = os.path.join(logs, name)
            if os.path.exists(path):
                with open(path, encoding="utf-8", errors="replace") as f:
                    tail = f.readlines()[-15:]
                log(f"{name} ends:\n" + "".join(tail))
        return 1
    finally:
        probe.close()


# ---- runtime-vm-darwin-ring (--ring) ----

# the host's vibration ends this soon after the runtime's hold of the
# ring's stop (as the check's watcher of runtime.log saw it, every 20 ms;
# the hold stops the play at once)
RING_LIMIT_S = 0.1
# the runtime's hold comes this soon after Telecom's stop at most: the
# reader's latency (0.02-0.9 s seen on the Mac, the longest in a stall of
# the whole guest) and a margin; one ring period
RING_READ_S = 2.0
RING_PLAY = (1000, 255)  # each on step of Telecom's ring: 1000 ms at full amplitude
RING_PERIOD_S = 2.0  # on 1 s, off 1 s
RING_JITTER_S = 0.15
RING_LEAD_S = 0.5  # a ring's first play may come this much before its START_VIBRATOR (as moved)
RING_PAUSE_S = 35  # the guest's pause in a hold: longer than the silence's 3 tries of 10 s
RING_OTHER = "350 255 250 0 350 255"  # cmd vibrator_manager's waveform: a notification's 350 ms, 250 off, 350
RING_SEEN_S = (-0.25, 0.5)  # a vibration of the guest's service reaches the host this soon (s)
# lines of Telecom's tag that no Telecom wrote (the shell's), which the
# runtime's reader takes for nothing
RING_FAKES = (("system", "TC@90", "STOP"), ("main", "TC@91", "STOP"), ("system", "TC@92", "START"))
TELECOM_VIBRATOR = re.compile(r"^\s*(\d+\.\d+)\s+\d+\s+\d+\s+\w\s+Telecom\s*: .*RecordEntry (\S+): "
                              r"(START|STOP)_VIBRATOR\b", re.M)
HOST_VIBRATE = re.compile(r"^host vibrate (\d+) (\d+) real (\d+)$")
# a row of dumpsys vibrator_manager's recent vibrations (API 37; a
# notification's has its audio usage after the usage)
GUEST_VIBRATION = re.compile(r"^\s+(\d\d-\d\d \d\d:\d\d:\d\d\.\d{3}) \|[^|]*\| (\w+) \|.*?\| usage: (\w+) "
                             r"\|(?: audioUsage=\w+ \|)? (\S+) \(uid=[^|]*\| reason: ([^|]*)\| played: (.*?) \| original",
                             re.M)
RING_HOLD = re.compile(r"android: ring vibration: (\S+) stopped ringing")
RING_SILENCED = re.compile(r"android: ring vibration: the guest's input-device vibrators silenced in (\d+) ms "
                           r"\(tries (\d+), the guest's pauses since the stop (\d+)\)")


def clock_offset(guest: Guest, samples: int = 20) -> tuple[float, float]:
    """The guest's realtime minus the host's (s) and the round trip it was
    read in (s): the fastest of `samples` exchanges with one shell of the
    guest that answers each line with its $EPOCHREALTIME (mksh), the
    guest's time at the middle of the exchange"""
    conn = adb.Connection("127.0.0.1", guest.port(), time.monotonic() + 60)
    best: tuple[float, float] | None = None
    try:
        conn.connect()
        local = 1
        conn.send(adb.A_OPEN, local, 0, b"shell:while read l; do echo $EPOCHREALTIME; done\0")
        remote = 0
        while not remote:
            command, arg0, _arg1, _data = conn.recv()
            if command == adb.A_OKAY:
                remote = arg0
            elif command == adb.A_CLSE:
                raise Failure("the clock's shell was refused")
        for _ in range(samples):
            t1 = time.time()
            conn.send(adb.A_WRTE, local, remote, b"x\n")
            got = b""
            while not got.endswith(b"\n"):
                command, arg0, _arg1, data = conn.recv()
                if command == adb.A_WRTE:
                    got += data
                    conn.send(adb.A_OKAY, local, arg0)
                elif command == adb.A_CLSE:
                    raise Failure("the clock's shell closed")
            t2 = time.time()
            try:
                g = float(got.split()[-1])
            except ValueError as e:
                raise Failure(f"the guest's clock: {got[:80]!r}") from e
            if best is None or t2 - t1 < best[1]:
                best = (g - (t1 + t2) / 2, t2 - t1)
        conn.send(adb.A_CLSE, local, remote)
    except (adb.AdbError, OSError) as e:
        raise Failure(f"the guest's clock: {e}") from e
    finally:
        conn.close()
    assert best is not None
    return best


def host_vibrations(events: list[str]) -> list[tuple[float, int, int]]:
    """The probe's host vibrate() lines as (host realtime s, duration ms, amplitude)"""
    out = []
    for e in events:
        m = HOST_VIBRATE.match(e)
        if m:
            out.append((int(m.group(3)) / 1000.0, int(m.group(1)), int(m.group(2))))
    return out


def telecom_vibrator(logcat: str, offset: float) -> list[tuple[float, str, str]]:
    """Telecom's START_VIBRATOR and STOP_VIBRATOR lines of `logcat -v epoch`
    as (host realtime s, call, START|STOP), the guest's times moved by
    offset (the guest's realtime minus the host's)"""
    return [(float(m.group(1)) - offset, m.group(2), m.group(3)) for m in TELECOM_VIBRATOR.finditer(logcat)]


def guest_vibrations(dump: str, year: int, utc_offset: str, offset: float) -> list[tuple[float, str]]:
    """The vibrations of dumpsys vibrator_manager's "Recent vibrations"
    that the guest's service forwarded to the input devices with an on
    step, but the ring's (RINGTONE) and the runtime's silence (reason
    van-ring-end), as (host realtime s, "<usage> <package> <reason>"): the
    guest's local times (year, its date +%z) moved by offset (the guest's
    realtime minus the host's)"""
    sign = -1 if utc_offset.startswith("-") else 1
    tz = datetime.timezone(sign * datetime.timedelta(hours=int(utc_offset[1:3]), minutes=int(utc_offset[3:5])))
    out = []
    for m in GUEST_VIBRATION.finditer(dump):
        when, status, usage, package, reason, played = m.groups()
        if status != "forwarded_to_input_devices" or usage == "RINGTONE" or reason.strip() == "van-ring-end":
            continue
        if not any(float(a) != 0 for a in re.findall(r"Step=\d+ms\(amplitude=(-?\d+\.\d+)", played)):
            continue
        t = datetime.datetime.strptime(f"{year}-{when}", "%Y-%m-%d %H:%M:%S.%f").replace(tzinfo=tz).timestamp()
        out.append((t - offset, f"{usage} {package} {reason.strip()}"))
    return out


def ring_verdict(telecom: list[tuple[float, str, str]], vib: list[tuple[float, int, int]], end: float,
                 limit: float = RING_LIMIT_S, guest_other: list[tuple[float, str]] = (),
                 holds: dict[str, float] | None = None,
                 other_after: tuple[str, ...] = ()) -> tuple[list[str], list[str]]:
    """(problems, notes) of the host's vibrations against Telecom's ring
    (all times host realtime s; end: the observation's end). holds: the
    runtime's hold of each call's stop (its log line as seen), None to
    take each STOP_VIBRATOR for its hold. After each STOP_VIBRATOR until
    RING_LEAD_S before the next START_VIBRATOR (or end): its hold within
    RING_READ_S of it (no hold of a call in holds is a problem); the ring's
    vibration that played at the hold (RING_PLAY; the latest that started
    by limit after it) ends (its length, or the host's next call: a stop,
    a play that replaced it) within limit of the hold, and no play of the
    ring's starts later than limit after the hold; ring plays between the
    stop and the hold and other vibrations are noted, and after the stop
    of each call of other_after another vibration is wanted (the missed
    call's notification). From RING_LEAD_S before each START_VIBRATOR to
    its STOP_VIBRATOR the plays are the ring's, one each RING_PERIOD_S
    (within RING_JITTER_S), at least two where it rang for 4 s or more.
    Each of the guest's other vibrations (guest_vibrations(): a missed
    call's notification's) has a host play that starts from RING_SEEN_S[0]
    to RING_SEEN_S[1] after it."""
    problems: list[str] = []
    notes: list[str] = []
    events = sorted(telecom)
    for i, (t, call, what) in enumerate(events):
        nxt = next((u - RING_LEAD_S for u, _c, w in events[i + 1:] if w == "START"), end)
        if what == "START":
            stop = next((u for u, c, w in events[i + 1:] if w == "STOP" and c == call), None)
            until = stop if stop is not None else nxt
            plays = [(v, d, a) for v, d, a in vib if t - RING_LEAD_S <= v <= until and d > 0]
            other = [(d, a) for _v, d, a in plays if (d, a) != RING_PLAY]
            if other:
                problems.append(f"{call} rang with plays other than {RING_PLAY}: {other[:4]}")
            gaps = [round(b[0] - a[0], 3) for a, b in zip(plays, plays[1:])]
            bad = [g for g in gaps if abs(g - RING_PERIOD_S) > RING_JITTER_S]
            if bad:
                problems.append(f"{call}: its plays {bad[:4]} s apart, not {RING_PERIOD_S} s")
            if until - t >= 4 and len(plays) < 2:
                problems.append(f"{call}: {len(plays)} plays in {until - t:.1f} s of ringing")
            spread = f", {min(gaps):.3f} to {max(gaps):.3f} s apart" if gaps else ""
            notes.append(f"{call} rang {until - t:.1f} s: {len(plays)} plays{spread}")
            continue
        # the runtime's hold of this stop: from the stop on
        held = "STOP_VIBRATOR"
        h = t
        if holds is not None:
            if call in holds:
                held = "the runtime's hold"
                h = max(t, holds[call])
                if holds[call] - t > RING_READ_S:
                    problems.append(f"{call}: the runtime's hold {1000 * (holds[call] - t):.0f} ms after "
                                    f"STOP_VIBRATOR")
            else:
                problems.append(f"{call}: no hold of the runtime's at its STOP_VIBRATOR")
        # the ring's vibration playing at the hold: its last play that
        # started by the limit, until its length or the host's next call (a
        # stop, or a play that replaces it)
        before = [(v, d) for v, d, a in vib if v <= h + limit and (d, a) == RING_PLAY]
        ended = t
        if before:
            v0, d0 = before[-1]
            later = [v for v, _d, _a in vib if v > v0]
            ended = min([v0 + d0 / 1000.0] + later[:1])
        ring_after = [round(v - t, 3) for v, d, a in vib if h + limit < v < nxt and (d, a) == RING_PLAY]
        sneaked = [round(v - t, 3) for v, d, a in vib if t < v <= h + limit and (d, a) == RING_PLAY]
        if ended - h > limit:
            problems.append(f"{call}: the host's vibration ended {1000 * (ended - h):.0f} ms after {held}")
        if ring_after:
            problems.append(f"{call}: {len(ring_after)} plays of the ring after {held}, the first "
                            f"{ring_after[0]:.3f} s after STOP_VIBRATOR")
        hold_note = f"the runtime's hold {1000 * (holds[call] - t):+.0f} ms, " if holds and call in holds else ""
        sneak_note = f" ({len(sneaked)} ring plays between the stop and the hold, at {sneaked} s)" if sneaked else ""
        notes.append(f"{call} STOP_VIBRATOR: {hold_note}the host's vibration ended {1000 * (ended - t):+.0f} ms "
                     f"from it{sneak_note}, {len(ring_after)} ring plays later over the next {nxt - t:.1f} s")
        other = [(round(v - t, 3), d, a) for v, d, a in vib if t < v < nxt and d > 0 and (d, a) != RING_PLAY]
        if other:
            notes.append(f"{call}: other vibrations after it (s after, ms, amplitude): {other[:4]}")
        elif call in other_after:
            problems.append(f"{call}: no other vibration reached the host after its STOP_VIBRATOR (the missed "
                            f"call's notification)")
    if not any(w == "STOP" for _t, _c, w in events):
        problems.append("no STOP_VIBRATOR of Telecom's")
    for g, what in guest_other:
        seen = [v for v, d, _a in vib if g + RING_SEEN_S[0] <= v <= g + RING_SEEN_S[1] and d > 0]
        if seen:
            notes.append(f"the guest's vibration ({what}) reached the host {1000 * (seen[0] - g):+.0f} ms from it")
        else:
            problems.append(f"the guest's vibration ({what}) did not reach the host")
    return problems, notes


def ring_check(args, data: str) -> int:
    """runtime-vm-darwin-ring: the ring's vibration ends with the ring"""
    vm, logs = os.path.join(data, "vm"), os.path.join(data, "logs")
    prep = subprocess.run([args.vanimg, "prepare", args.image, "--out", vm, "--skin", "720x1280", "--no-boot-anim",
                           "--hw-timeout-multiplier", "20", "--selinux", "enforcing", "--reset-data"],
                          stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                          timeout=600)
    if prep.returncode:
        print(prep.stdout, file=sys.stderr)
        return 1
    probe = Probe([args.probe, "--kernel", args.kernel, "--instance", vm, "--logs", logs, "--gfx", args.gfx,
                   "--vcpus", str(args.vcpus), "--host", "--vibrate", "--cellular"],
                  os.path.join(args.scratch, "probe.err"))
    guest = Guest(probe)

    def call_state() -> int:
        m = re.search(r"mCallState=(\d+)", guest.sh("dumpsys telephony.registry"))
        return int(m.group(1)) if m else -1

    def vibrating() -> str:
        m = re.search(r"Vibrator Input Mapper:\n\s+Vibrating: (\w+)", guest.sh("dumpsys input"))
        return m.group(1) if m else "(no Vibrator Input Mapper)"

    still: list[str] = []  # the calls after which the keyboard's vibrator vibrated on
    # the runtime's holds: the host's time at which each call's hold line
    # was first seen in runtime.log (written at once, as it happens)
    holds: dict[str, float] = {}
    watched = threading.Event()

    def watch_holds() -> None:
        path = os.path.join(logs, "runtime.log")
        pos, rest = 0, b""
        while not watched.is_set():
            chunk = b""
            try:
                with open(path, "rb") as f:
                    f.seek(pos)
                    chunk = f.read()
            except OSError:
                pass
            now = time.time()
            pos += len(chunk)
            *lines, rest = (rest + chunk).split(b"\n")
            for x in lines:
                m = RING_HOLD.search(x.decode("utf-8", "replace"))
                if m:
                    holds.setdefault(m[1], now)
            watched.wait(0.02)

    watcher = threading.Thread(target=watch_holds, daemon=True)

    def stops_held() -> int:
        return sum("android: ring vibration: " in x and " stopped ringing" in x for x in runtime_log_lines(logs))

    def wait_hold(n: int, before: int) -> None:
        """The runtime's hold of call n's stop (its line after the first
        `before`)"""
        deadline = time.monotonic() + 15
        while stops_held() == before:
            if time.monotonic() > deadline:
                raise Failure(f"call {n}: no hold of its stop in the runtime's log within 15 s")
            time.sleep(0.05)

    def pause_in_hold(n: int, before: int) -> None:
        """The guest paused RING_PAUSE_S at once after the runtime's hold
        of call n's stop"""
        wait_hold(n, before)
        t = time.monotonic()
        reply = probe.call("pause 30000", timeout=60)
        log(f"call {n}: the guest paused {1000 * (time.monotonic() - t):.0f} ms after the hold's line ({reply})")
        time.sleep(RING_PAUSE_S)
        log(f"call {n}: {probe.call('resume', timeout=60)} after {RING_PAUSE_S} s")

    def ring(n: int, what: str) -> None:
        """A simulated incoming call, its ring ended as `what` says (the
        rejected one with the guest paused RING_PAUSE_S at once after the
        runtime's hold); then 12 s of the host's vibrations (six of the
        ring's periods)"""
        probe.call(f"incoming +1202555014{n}")
        guest.wait(f"call {n} ringing", lambda: call_state() == 1, 60, 0.5)
        if what == "unanswered":
            # the modem's caller gives up after 30 s
            guest.wait(f"call {n} missed", lambda: call_state() == 0, 60, 1)
        else:
            time.sleep(5)
            if what == "silenced":
                # in its hold a vibration of the shell's (a notification's
                # pattern), which replaces the ring's loop in the guest
                held = stops_held()
                guest.sh("input keyevent KEYCODE_VOLUME_DOWN")
                wait_hold(n, held)
                guest.sh(f"cmd vibrator_manager synced -d van-test waveform -a {RING_OTHER}")
                time.sleep(4)
                key = "KEYCODE_ENDCALL"
            else:
                key = "KEYCODE_CALL" if what == "answered" else "KEYCODE_ENDCALL"
            held = stops_held()
            guest.sh(f"input keyevent {key}")
            if what == "rejected":
                pause_in_hold(n, held)
            if what == "answered":
                guest.wait(f"call {n} active", lambda: call_state() == 2, 30, 0.5)
                time.sleep(3)
                guest.sh("input keyevent KEYCODE_ENDCALL")
            guest.wait(f"call {n} ended", lambda: call_state() == 0, 30, 0.5)
        log(f"call {n}: {what}")
        time.sleep(3)
        state = vibrating()
        if state != "false":
            still.append(f"call {n} ({what}): 3 s after its end the keyboard's vibrator is vibrating: {state}")
            log(still[-1])
        time.sleep(9)

    try:
        if probe.replies.get(timeout=60) != "ready":
            raise Failure("the probe did not start")
        t0 = time.monotonic()
        probe.call("start")
        probe.wait_state(3, args.timeout)
        log(f"boot completed (state RUNNING) {time.monotonic() - t0:.0f} s after the start")
        guest.boot(600)
        guest.wait("the voice service", lambda: "mVoiceRegState=0(IN_SERVICE)" in guest.sh(
            "dumpsys telephony.registry"), 300, 3)
        guest.wait("vibrate_input_devices 1 (the runtime's guest setting)",
                   lambda: guest.sh("settings get system vibrate_input_devices").strip() == "1", 180, 3)
        try:
            guest.wait("the runtime's reader of Telecom's log",
                       lambda: any("android: ring vibration: Telecom's log read" in line
                                   for line in runtime_log_lines(logs)), 180, 1)
        except Failure as e:
            # the calls still ring: their vibrations say what the host got
            still.append(str(e))
            log(still[-1])
        time.sleep(20)  # the boot's own work settles
        # Telecom's lines from the shell (any writer may log any tag): no
        # event of the runtime's
        for buf, call, what in RING_FAKES:
            guest.sh(f'log -b {buf} -t Telecom "Event: RecordEntry {call}: {what}_VIBRATOR, null: van-test"')
        time.sleep(3)
        fakes = [x for x in runtime_log_lines(logs)
                 if any(f"android: ring vibration: {c} " in x or f"android: ring vibration: {c}:" in x
                        for _b, c, _w in RING_FAKES)]
        log(f"the shell's lines of Telecom's tag: {len(fakes)} lines of the runtime's of them")
        if fakes:
            still.append(f"the runtime took the shell's line of Telecom's tag: {fakes[0]}")
        offset, rtt = clock_offset(guest)
        log(f"the guest's realtime is the host's {1000 * offset:+.1f} ms (read in {1000 * rtt:.1f} ms)")
        if rtt > 0.02:
            raise Failure(f"the guest's clock read in {1000 * rtt:.1f} ms at best")
        watcher.start()
        calls = ("answered", "rejected", "silenced", "unanswered")
        for n, what in enumerate(calls, start=1):
            ring(n, what)
        end = time.time()
        offset2, rtt2 = clock_offset(guest)
        log(f"the guest's realtime is the host's {1000 * offset2:+.1f} ms at the end (read in {1000 * rtt2:.1f} ms)")
        # Telecom's own lines (system_server's, uid 1000), not the shell's
        logcat = guest.sh("logcat -d -v epoch -b main,system --uid=1000 -s Telecom:I", timeout=120)
        telecom = telecom_vibrator(logcat, (offset + offset2) / 2)
        with probe.lock:
            vib = host_vibrations(probe.events)
        # the guest's other vibrations (the shell's in the silenced call's
        # hold, a missed call's notification's) reach the host
        dump = guest.sh("dumpsys vibrator_manager", timeout=120)
        with open(os.path.join(args.scratch, "dumpsys-vibrator_manager.txt"), "w", encoding="utf-8") as f:
            f.write(dump)
        when = guest.sh("date +%Y%z").strip()
        other = guest_vibrations(dump, int(when[:4]), when[4:], (offset + offset2) / 2)
        log(f"the guest's other vibrations: {[w for _t, w in other]}")
        watched.set()
        watcher.join(5)
        # the calls in order (Telecom's ids), the unanswered one's stop
        # followed by its missed call's notification
        starts = [c for _t, c, w in sorted(telecom) if w == "START"]
        missed = (starts[calls.index("unanswered")],) if len(starts) == len(calls) else ()
        problems, notes = ring_verdict(telecom, vib, end, guest_other=other, holds=dict(holds),
                                       other_after=missed)
        if not any("van-test" in w for _t, w in other):
            problems.append("the shell's vibration in the silenced call's hold is not among the guest's")
        if not any(w.startswith("NOTIFICATION ") for _t, w in other):
            problems.append("no notification's vibration (the missed call's) among the guest's")
        problems = still + problems
        for line in notes:
            log(line)
        if len([e for e in telecom if e[2] == "STOP"]) != 4:
            problems.append(f"{len([e for e in telecom if e[2] == 'STOP'])} STOP_VIBRATORs of Telecom's, not 4")
        lines = runtime_log_lines(logs)
        silenced = [m for m in (RING_SILENCED.search(x) for x in lines) if m]
        failed = [x for x in lines if "android: ring vibration: the silence failed" in x]
        log(f"the runtime silenced the input devices {len(silenced)} times "
            f"({', '.join(f'{m[1]} ms, {m[2]} tries, {m[3]} pauses' for m in silenced)}); {len(failed)} silences failed")
        for x in lines:
            if "android: ring vibration: " in x and ("the silence " in x or "released" in x or "not held" in x):
                log(f"runtime: {x}")
        if failed:
            problems.append(f"the runtime's silence failed: {failed[0]}")
        if not any(int(m[3]) > 0 for m in silenced):
            problems.append(f"no silence of the runtime's waited for the guest's pause of {RING_PAUSE_S} s")
        if problems:
            raise Failure("; ".join(problems))
        reply = probe.call("stop 30000", timeout=60)
        log(f"stop: {reply}")
        log("PASS")
        return 0
    except Failure as e:
        log(f"FAIL: {e}")
        for name in ("runtime.log", "kernel.log"):
            path = os.path.join(logs, name)
            if os.path.exists(path):
                with open(path, encoding="utf-8", errors="replace") as f:
                    tail = f.readlines()[-15:]
                log(f"{name} ends:\n" + "".join(tail))
        return 1
    finally:
        watched.set()
        probe.close()


# the swipes of the GPU cycles' guest activity: the launcher's all-apps
# drawer up and down, the home pages sideways (drawing, animations, uploads)
GPU_SWIPES = [(360, 1150, 360, 300, 250), (360, 300, 360, 1150, 250), (600, 640, 120, 640, 200),
              (120, 640, 600, 640, 200)]
# what a broken renderer shows: gfxstream's fence errors (runtime.log),
# hwui's crash in Skia on a GL that answers nothing, a RenderThread's fatal
# signal (logcat)
FENCE_ERROR = "Failed to create EGL fence sync"
GPU_CRASH = re.compile(r"bindTextureToScratchUnit|Fatal signal \d+ \(SIG\w+\).*\(RenderThread\)")
GPU_LOST = "the renderer's GPU context was lost"
# frames that host composition composed and posted through the stays, at
# least (SurfaceFlinger's frames less its client composition's)
GPU_HOST_COMPOSED = 20


def injector_counts(path: str) -> tuple[int, int]:
    """metal_refuse's lines in the probe's standard error: the command
    buffers refused and those that failed on the GPU"""
    try:
        with open(path, encoding="utf-8", errors="replace") as f:
            lines = [l for l in f.read().splitlines() if l.startswith("mtl-refuse: ")]
    except OSError:
        return 0, 0
    return (sum(1 for l in lines if l.startswith("mtl-refuse: refused a command buffer")),
            sum(1 for l in lines if "failed on the GPU" in l))


def gpu_check(args, data: str) -> int:
    """runtime-vm-darwin-gpu: the renderer's GPU gate across background
    stays, with Metal refusing the process's command buffers in the
    background as iOS does (gfx/tests/metal_refuse.mm, inserted into the
    probe)"""
    vm, logs = os.path.join(data, "vm"), os.path.join(data, "logs")
    prep = subprocess.run([args.vanimg, "prepare", args.image, "--out", vm, "--skin", "720x1280", "--no-boot-anim",
                           "--hw-timeout-multiplier", "20", "--selinux", "enforcing", "--reset-data"],
                          stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                          timeout=600)
    if prep.returncode:
        print(prep.stdout, file=sys.stderr)
        return 1
    control = os.path.join(args.scratch, "metal-refuse")
    if os.path.exists(control):
        os.unlink(control)
    env = dict(os.environ, DYLD_INSERT_LIBRARIES=args.metal_refuse, VAN_MTL_REFUSE=control)
    err_path = os.path.join(args.scratch, "probe.err")
    probe = Probe([args.probe, "--kernel", args.kernel, "--instance", vm, "--logs", logs, "--gfx", args.gfx,
                   "--vcpus", str(args.vcpus)], err_path, env)
    guest = Guest(probe)
    gate = not args.no_gate
    stop = threading.Event()

    def activity() -> None:
        i = 0
        while not stop.is_set():
            x0, y0, x1, y1, ms = GPU_SWIPES[i % len(GPU_SWIPES)]
            try:
                probe.call(f"swipe {x0} {y0} {x1} {y1} {ms}", timeout=60)
            except Failure as e:
                log(f"activity: {e}")
                return
            i += 1
            time.sleep(0.3)

    def refuse(on: bool, code: str = "7") -> None:
        if on:
            with open(control, "w") as f:
                f.write(code)
        elif os.path.exists(control):
            os.unlink(control)

    def fence_errors() -> int:
        return sum(1 for l in runtime_log_lines(logs) if FENCE_ERROR in l)

    try:
        if probe.replies.get(timeout=60) != "ready":
            raise Failure("the probe did not start")
        if "mtl-refuse: command buffers refused while" not in open(err_path, errors="replace").read():
            raise Failure(f"the probe runs without {args.metal_refuse}")
        t0 = time.monotonic()
        probe.call("start")
        probe.wait_state(3, args.timeout)
        log(f"boot completed (state RUNNING) {time.monotonic() - t0:.0f} s after the start")
        guest.boot(600)
        time.sleep(20)
        crashes0 = guest.sh("logcat -d -b crash | grep -c 'Fatal signal' || true").strip()
        # host composition through the stays (gfx/README.md, The GPU gate):
        # SurfaceFlinger's TimeStats count what it composed itself
        guest.sh("dumpsys SurfaceFlinger --timestats -disable -clear >/dev/null 2>&1; "
                 "dumpsys SurfaceFlinger --timestats -enable >/dev/null 2>&1")
        stop.clear()
        swiping = threading.Thread(target=activity, daemon=True)
        swiping.start()
        time.sleep(5)
        refused0, failed0 = injector_counts(err_path)
        frames0, _ = probe.frames()
        leaked = 0  # command buffers that reached Metal in the background
        log(f"before the stays: {frames0} frames, {refused0} buffers refused, {failed0} failed, "
            f"{fence_errors()} fence errors, crash buffer {crashes0} fatal signals; the gate {'on' if gate else 'OFF'}")
        for cycle in range(1, args.gpu_cycles + 1):
            # odd: a stay as the app's (the gate at inactive, the refusal at
            # the background, Android paused 2.5 s later, back after 2 s);
            # even: a background right after the foreground and back at once
            full = cycle % 2 == 1
            r0, f0 = injector_counts(err_path)
            close = probe.call("gpu-pause 2000", timeout=30) if gate else "(no gate)"
            refuse(True)
            if full:
                time.sleep(2.5)
                paused = probe.call("pause 5000", timeout=30)
                time.sleep(2.0)
            else:
                time.sleep(0.4)
                paused = "(not paused)"
            r1, f1 = injector_counts(err_path)
            refuse(False)
            if full:
                probe.call("resume", timeout=30)
            if gate:
                probe.call("gpu-resume", timeout=30)
            frames_back, _ = probe.frames()
            time.sleep(6 if full else 2)
            frames_after, _ = probe.frames()
            log(f"cycle {cycle} ({'stay' if full else 'rapid'}): {close}; {paused}; {r1 - r0} buffers refused in "
                f"the background, {f1 - f0} failed; frames {frames_back} -> {frames_after} after the return")
            leaked += r1 - r0
        stop.set()
        swiping.join(timeout=90)
        time.sleep(3)
        total, client = composition_counts(guest)
        guest.sh("dumpsys SurfaceFlinger --timestats -disable >/dev/null 2>&1")
        log(f"host composition through the stays: {total} frames presented, {client} composed by SurfaceFlinger, "
            f"{total - client} by the renderer")
        refused1, failed1 = injector_counts(err_path)
        gpu = dict(kv.split("=", 1) for kv in probe.call("gpu").split()[2:])
        frames_before, _ = probe.frames()
        probe.call(f"tap {EMPTY[0]} {EMPTY[1]}")
        guest.wait("a frame after the stays", lambda: probe.frames()[0] > frames_before, 60, 1)
        # (adbd logs each shell command it runs, this one's pattern too)
        logcat = guest.sh("logcat -d | grep -v ' adbd ' | grep -E 'bindTextureToScratchUnit|Fatal signal|" +
                          FENCE_ERROR + "' | tail -20 || true")
        crashes1 = guest.sh("logcat -d -b crash | grep -c 'Fatal signal' || true").strip()
        errors = fence_errors()
        log(f"after {args.gpu_cycles} stays: {refused1 - refused0} buffers refused, {failed1 - failed0} failed on "
            f"the GPU, {errors} fence errors, crash buffer {crashes0} -> {crashes1} fatal signals, gpu {gpu}")
        if leaked:
            raise Failure(f"{leaked} command buffers reached Metal in the background ({failed1 - failed0} failed on "
                          f"the GPU, {errors} fence errors, crash buffer {crashes0} -> {crashes1})")
        if failed1 != failed0:
            raise Failure(f"{failed1 - failed0} command buffers failed on the GPU")
        if errors:
            raise Failure(f"runtime.log: {errors} x {FENCE_ERROR!r}")
        if GPU_CRASH.search(logcat):
            raise Failure("a RenderThread crashed:\n" + logcat)
        if crashes1 != crashes0:
            raise Failure(f"the crash buffer's fatal signals {crashes0} -> {crashes1}")
        if gpu.get("lost") != "0" or gpu.get("paused") != "0":
            raise Failure(f"the GPU after the stays: {gpu}")
        if gate and int(gpu.get("pauses", "0")) < args.gpu_cycles:
            raise Failure(f"the gate closed {gpu.get('pauses')} times, not {args.gpu_cycles}")
        if gpu.get("probe") != "1":
            raise Failure(f"the renderer's GPU probe has no context (the closes did not wait for the GPU): {gpu}")
        if total - client < GPU_HOST_COMPOSED:
            raise Failure(f"{total - client} of {total} frames through the stays were host composition's (the gate "
                          f"was not checked with host composition)")
        if gate and not args.no_lost:
            # a command buffer that fails on the GPU (as one waiting for a
            # lost fence signal): the run ends FAILED with the reason, and a
            # later start is refused with it
            stop.clear()
            swiping = threading.Thread(target=activity, daemon=True)
            swiping.start()
            time.sleep(2)
            t_lost = time.monotonic()
            refuse(True, "2 once")
            st = None
            deadline = time.monotonic() + 60
            while time.monotonic() < deadline and st is None:
                with probe.lock:
                    st = next((x for x in probe.states if x[0] >= t_lost and x[1] == 6), None)
                time.sleep(0.5)
            stop.set()
            swiping.join(timeout=90)
            if st is None:
                raise Failure(f"no FAILED state within 60 s of a failed command buffer ({probe.call('gpu')})")
            info = probe.info()
            error = bytes.fromhex(info["error"]).decode()
            log(f"a failed command buffer: FAILED {st[0] - t_lost:.1f} s later: {error}")
            if not error.startswith(GPU_LOST):
                raise Failure(f"the failed run's error: {error!r}")
            if not any(GPU_LOST in l for l in runtime_log_lines(logs)):
                raise Failure("runtime.log: no line of the lost GPU context")
            try:
                reply = probe.call("start")
                raise Failure(f"a start after the lost GPU context was taken: {reply}")
            except Failure as e:
                if GPU_LOST not in bytes.fromhex(probe.info()["error"]).decode() or "taken" in str(e):
                    raise
            log("a start after it: refused with the same words")
        log("PASS")
        return 0
    except Failure as e:
        log(f"FAIL: {e}")
        for name in ("runtime.log", "kernel.log"):
            path = os.path.join(logs, name)
            if os.path.exists(path):
                with open(path, encoding="utf-8", errors="replace") as f:
                    tail = f.readlines()[-15:]
                log(f"{name} ends:\n" + "".join(tail))
        return 1
    finally:
        stop.set()
        refuse(False)
        probe.close()



# ---- runtime-vm-darwin-native: native code (README.md, Native code) ----

NATIVE_WINDOW_S = 60   # each workload window of the native check


def native_status(probe: Probe) -> dict[str, int | str]:
    """van_vm_native_get_status() as the probe prints it"""
    reply = probe.call("native-status")
    out: dict[str, int | str] = {}
    for kv in reply.split()[1:]:
        k, v = kv.split("=", 1)
        out[k] = bytes.fromhex(v).decode("utf-8", "replace") if k == "error" else int(v)
    return out


def kernel_log_size(logs: str) -> int:
    """kernel.log's length now: where the lines of what follows start (the
    runtime appends to it for every run of every process)"""
    try:
        return os.path.getsize(os.path.join(logs, "kernel.log"))
    except OSError:
        return 0


def kernel_log_text(logs: str, start: int = 0) -> str:
    """kernel.log from byte `start` on (a log shorter than that: all of it)"""
    path = os.path.join(logs, "kernel.log")
    try:
        with open(path, "rb") as f:
            if os.fstat(f.fileno()).st_size >= start:
                f.seek(start)
            return f.read().decode("utf-8", "replace")
    except OSError:
        return ""


def native_workload(probe: Probe, guest: Guest, seconds: float) -> None:
    """Settings opened and scrolled, the launcher's home and all-apps list,
    for about `seconds`"""
    deadline = time.monotonic() + seconds
    while time.monotonic() < deadline:
        guest.sh("am start -W -n com.android.settings/.Settings", timeout=120)
        for _ in range(4):
            probe.call("swipe 360 1000 360 300 300")
            time.sleep(0.6)
        for _ in range(2):
            probe.call("swipe 360 300 360 1000 300")
            time.sleep(0.6)
        probe.call(f"key {KEY_HOME}")
        time.sleep(1.5)
        probe.call("swipe 360 1100 360 300 300")   # the all-apps list
        time.sleep(1.5)
        probe.call("swipe 360 400 360 1100 300")
        time.sleep(1.5)
        probe.call(f"key {KEY_HOME}")
        time.sleep(1)


def native_check(args, data: str) -> int:
    """runtime-vm-darwin-native: the guest profiled, a pack generated from its
    hot pages, signed ad hoc, written, loaded and registered while it runs;
    its units entered with the guest healthy; the next start registers it
    again; the next launch (a new process) loads it from disk; off and
    forget"""
    vm, logs = os.path.join(data, "vm"), os.path.join(data, "logs")
    prep = subprocess.run([args.vanimg, "prepare", args.image, "--out", vm, "--skin", "720x1280", "--no-boot-anim",
                           "--hw-timeout-multiplier", "20", "--selinux", "enforcing", "--reset-data"],
                          stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                          timeout=600)
    if prep.returncode:
        print(prep.stdout, file=sys.stderr)
        return 1
    def new_probe(name: str) -> Probe:
        return Probe([args.probe, "--kernel", args.kernel, "--instance", vm, "--logs", logs, "--gfx", args.gfx,
                      "--vcpus", str(args.vcpus)],
                     os.path.join(args.scratch, name))

    probe = new_probe("probe.err")
    guest = Guest(probe)
    native_dir = os.path.join(vm, "native")

    def packs_on_disk() -> list[str]:
        out = []
        for root, _, files in os.walk(native_dir):
            out += [os.path.join(root, f) for f in files if f.endswith(".dylib")]
        return sorted(out)

    def crashes() -> int:
        return logcat_lines(logs, lambda line: "Fatal signal" in line or "*** *** ***" in line)

    def healthy(when: str) -> None:
        if guest.sh("getprop sys.boot_completed").strip() != "1":
            raise Failure(f"{when}: sys.boot_completed is not 1")
        before, _ = probe.frames()
        guest.sh("am start -W -n com.android.settings/.Settings", timeout=120)
        guest.wait(f"{when}: Settings focused", lambda: "com.android.settings/" in guest.focus(), 120, 2)
        probe.call("swipe 360 1000 360 300 300")
        guest.wait(f"{when}: frames", lambda: probe.frames()[0] > before, 60, 1)
        probe.call(f"key {KEY_HOME}")

    try:
        if probe.replies.get(timeout=60) != "ready":
            raise Failure("the probe did not start")
        t0 = time.monotonic()
        probe.call("start")
        probe.wait_state(3, args.timeout)
        guest.boot(600)
        log(f"booted in {time.monotonic() - t0:.0f} s")
        st = native_status(probe)
        if st["enabled"] != 0 or st["activity"] != 0:
            raise Failure(f"native code is not off by default: {st}")
        crashes0 = crashes()

        # on during the run: profiling at once
        probe.call("native on 256")
        st = native_status(probe)
        if st["enabled"] != 1 or st["activity"] != 2 or st["budget"] != 256 << 20:
            raise Failure(f"native on: {st}")
        native_workload(probe, guest, NATIVE_WINDOW_S)
        st = guest.wait("profile samples and hot pages",
                        lambda: (s := native_status(probe))["samples"] > 200 and s["hot"] > 0 and s, 120, 2)
        log(f"profiled: {st['samples']} samples, {st['hot']} hot pages, sampling {st['sampling_ns'] / 1e6:.1f} ms, "
            f"the pipeline {st['pipeline_ns'] / 1e6:.1f} ms")

        # generated now: a pack made, signed ad hoc, written, loaded, registered
        t1 = time.monotonic()
        mark = kernel_log_size(logs)
        probe.call("native-generate")
        st = guest.wait("a pack registered",
                        lambda: (s := native_status(probe))["loaded"] >= 1 and s["units"] > 0 and s["activity"] == 2
                        and s, 600, 2)
        if st["problem"] != 0:
            raise Failure(f"generation: problem {st['problem']}: {st['error']}")
        made = re.search(r"van-native: made (pack-\d+\.dylib): (\d+) units.*", kernel_log_text(logs, mark))
        if not made:
            raise Failure("kernel.log: no 'van-native: made pack-...' line")
        log(f"generated in {time.monotonic() - t1:.0f} s: {made.group(0).strip()}")
        if len(packs_on_disk()) != st["packs"] or not st["packs"]:
            raise Failure(f"{st['packs']} packs in the status, {packs_on_disk()} on disk")

        # its units run, the guest is healthy
        entries0, samples0, covered0 = st["entries"], st["samples"], st["covered"]
        native_workload(probe, guest, NATIVE_WINDOW_S)
        st = guest.wait("entries reported", lambda: (s := native_status(probe))["entries"] > entries0 and s, 60, 2)
        share = (st["covered"] - covered0) / max(1, st["samples"] - samples0)
        log(f"with native code: {st['entries'] - entries0} entries, {share:.1%} of {st['samples'] - samples0} "
            f"samples at covered words, {st['units']} pages native")
        if st["covered"] <= covered0:
            raise Failure("no sample at a covered word after the pack")
        healthy("with native code")
        if crashes() != crashes0:
            raise Failure(f"{crashes() - crashes0} crashes in logcat with native code")

        # the next start of this process: the pack it loaded registered again
        # (each check reads only the lines kernel.log gained since its step began)
        mark = kernel_log_size(logs)
        probe.call("stop 60000", timeout=90)
        if probe.info()["state"] != "0":
            raise Failure("not stopped")
        if not re.search(r"van-native: the run ended: \d+ samples .* the vCPUs took \d+ samples in",
                         kernel_log_text(logs, mark)):
            raise Failure("kernel.log: no 'the run ended' line with the sampling's cost")
        t2 = time.monotonic()
        mark = kernel_log_size(logs)
        probe.call("start")
        probe.wait_state(3, args.timeout, t2)
        guest.boot(600)
        if not re.search(r"van-native: registered \d+ units of 1 packs", kernel_log_text(logs, mark)):
            raise Failure("the next start: no 'registered' line")
        st = native_status(probe)
        if st["loaded"] != 1 or st["units"] <= 0:
            raise Failure(f"the next start: {st}")
        log(f"the next start: {st['units']} pages native")
        # (each start's logs are new: crashes counted from its boot)

        # the next launch (a new process): the pack from disk, checked,
        # loaded and registered before the boot
        probe.call("stop 60000", timeout=90)
        probe.close()
        probe = new_probe("probe2.err")
        guest = Guest(probe)
        if probe.replies.get(timeout=60) != "ready":
            raise Failure("the second probe did not start")
        probe.call("native on 256")
        t3 = time.monotonic()
        mark = kernel_log_size(logs)
        probe.call("start")
        probe.wait_state(3, args.timeout, t3)
        guest.boot(600)
        text = kernel_log_text(logs, mark)
        loaded = re.search(r"van-native: loaded (pack-\d+\.dylib): \d+ units.*", text)
        if not loaded or not re.search(r"van-native: registered \d+ units of 1 packs", text):
            raise Failure("the next launch: no 'loaded' and 'registered' lines")
        log(f"the next launch: {loaded.group(0).strip()}")
        crashes0 = crashes()
        st = native_status(probe)
        if st["loaded"] < 1 or st["units"] <= 0:
            raise Failure(f"the next launch: {st}")
        native_workload(probe, guest, NATIVE_WINDOW_S / 2)
        st = guest.wait("entries after the next launch", lambda: (s := native_status(probe))["entries"] > 0 and s,
                        60, 2)
        healthy("after the next launch")
        if crashes() != crashes0:
            raise Failure(f"{crashes() - crashes0} crashes in logcat after the next launch")
        log(f"the next launch: {st['entries']} entries, {st['units']} pages native")

        # off: profiling stops, the units stay for the run; forget: the packs go
        probe.call("native off")
        st = native_status(probe)
        if st["enabled"] != 0 or st["activity"] != 0:
            raise Failure(f"native off: {st}")
        reply = probe.result(probe.start("native-generate"), 60, "native-generate")
        if not reply or not reply.startswith("err "):
            raise Failure(f"native-generate while off was not refused: {reply}")
        probe.call("native-forget")
        st = native_status(probe)
        if st["packs"] != 0 or packs_on_disk():
            raise Failure(f"forget: {st['packs']} packs, {packs_on_disk()} on disk")
        healthy("after forget")
        probe.call("stop 60000", timeout=90)
        log("PASS")
        return 0
    except Failure as e:
        log(f"FAIL: {e}")
        for name in ("runtime.log", "kernel.log"):
            path = os.path.join(logs, name)
            if os.path.exists(path):
                with open(path, encoding="utf-8", errors="replace") as f:
                    tail = f.readlines()[-15:]
                log(f"{name} ends:\n" + "".join(tail))
        return 1
    finally:
        probe.close()


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--probe", required=True)
    ap.add_argument("--kernel", required=True)
    ap.add_argument("--image", required=True)
    ap.add_argument("--vanimg", required=True)
    ap.add_argument("--gfx", required=True)
    ap.add_argument("--scratch", default=os.environ.get("VAN_TEST_SCRATCH", ""))
    ap.add_argument("--timeout", type=float, default=1500, help="per boot")
    ap.add_argument("--vcpus", type=int, default=0, help="0: the runtime's default")
    ap.add_argument("--display-change", action="store_true", help="runtime-vm-darwin-display's checks")
    ap.add_argument("--files", action="store_true", help="runtime-vm-darwin-files' checks")
    ap.add_argument("--grow", action="store_true", help="runtime-vm-darwin-grow's checks")
    ap.add_argument("--profile-apk", default="", help="runtime-vm-darwin-files-profile's checks with this APK")
    ap.add_argument("--pause", type=float, default=0, help="runtime-vm-darwin-pause's checks, paused this long (s)")
    ap.add_argument("--snapshots", action="store_true", help="runtime-vm-darwin-snapshots' checks")
    ap.add_argument("--ring", action="store_true", help="runtime-vm-darwin-ring's checks")
    ap.add_argument("--webview", action="store_true", help="runtime-vm-darwin-webview's checks")
    ap.add_argument("--gpu-cycles", type=int, default=0, help="runtime-vm-darwin-gpu's checks, this many stays")
    ap.add_argument("--metal-refuse", default="", help="gfx/tests' metal_refuse library (--gpu-cycles)")
    ap.add_argument("--no-gate", action="store_true", help="--gpu-cycles without the GPU gate (as before it)")
    ap.add_argument("--no-lost", action="store_true", help="--gpu-cycles without the lost GPU context at the end")
    ap.add_argument("--native", action="store_true", help="runtime-vm-darwin-native's checks")
    args = ap.parse_args()
    if not args.scratch:
        print("vm-test: --scratch or VAN_TEST_SCRATCH is needed", file=sys.stderr)
        return 2
    os.makedirs(args.scratch, exist_ok=True)
    # the instance and its logs in a directory with spaces, as an
    # application's data ("Application Support"): its paths go on the
    # kernel's command line quoted
    data = os.path.join(args.scratch, "Application Support", "VM one")
    if args.display_change:
        return display_change(args, data)
    if args.files:
        return files_check(args, data)
    if args.profile_apk:
        return profile_check(args, data)
    if args.grow:
        return grow_check(args, data)
    if args.pause:
        return pause_check(args, data)
    if args.snapshots:
        return snapshots_check(args, data)
    if args.ring:
        return ring_check(args, data)
    if args.webview:
        return webview_check(args, data)
    if args.native:
        return native_check(args, data)
    if args.gpu_cycles:
        if not args.metal_refuse:
            print("vm-test: --gpu-cycles needs --metal-refuse", file=sys.stderr)
            return 2
        return gpu_check(args, data)
    vm, logs = os.path.join(data, "vm"), os.path.join(data, "logs")
    prep = subprocess.run([args.vanimg, "prepare", args.image, "--out", vm, "--skin", "720x1280", "--no-boot-anim",
                           "--hw-timeout-multiplier", "20", "--selinux", "enforcing", "--reset-data"],
                          stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                          timeout=600)
    if prep.returncode:
        print(prep.stdout, file=sys.stderr)
        return 1
    probe = Probe([args.probe, "--kernel", args.kernel, "--instance", vm, "--logs", logs, "--gfx", args.gfx,
                   "--vcpus", str(args.vcpus), "--host", "--keyboard", "guest"],
                  os.path.join(args.scratch, "probe.err"))

    def run_states(state: int) -> int:
        """the state lines up to the first `state` line (the next run's
        events follow them)"""
        with probe.lock:
            return next(i for i, s in enumerate(probe.states) if s[1] == state) + 1

    def check_vcpus(when: str) -> None:
        info = probe.info()
        want = args.vcpus or int(info["vcpus"])
        if int(info["vcpus"]) != want or int(info["started"]) != want:
            raise Failure(f"{when}: {info['started']} of {info['vcpus']} vCPUs started, {want} wanted")
        log(f"{when}: {info['started']} of {info['vcpus']} vCPUs started")

    guest = Guest(probe)
    try:
        if probe.replies.get(timeout=60) != "ready":
            raise Failure("the probe did not start")
        t0 = time.monotonic()
        probe.call("start")
        probe.wait_state(3, args.timeout)
        log(f"boot completed (state RUNNING) {time.monotonic() - t0:.0f} s after the start")
        guest.boot(600)
        check_vcpus("first boot")
        image_default = check_keyboard(probe, guest, logs)
        # the value the host's keyboard leaves: 0, or the image's own 1
        host_left = ("1", "android") if image_default else ("0", "com.android.shell")
        info = probe.info()
        log(f"renderer {bytes.fromhex(info['renderer']).decode()}, display {info['display']}")
        n, number = probe.frames()
        if not n:
            raise Failure("no frame")
        log(f"{n} frames, the last of post {number}")
        check_surface(probe)
        check_idle(probe, guest)
        check_host_composition(probe, guest, args.scratch)
        check_input(probe, guest)
        check_text_and_clipboard(probe, guest, logs)
        check_host(probe, guest)
        check_wifi(guest, logs, args.scratch)

        # a guest reboot: the kernel runs again in this process; the host's
        # callbacks the run turned on are off before REBOOTING; its run
        # keeps the keyboard van_vm_set_keyboard() chose
        log_before_reboot = len(runtime_log_lines(logs))
        t1 = time.monotonic()
        frames_before, _ = probe.frames()
        try:
            guest.sh("reboot", timeout=20)
        except Failure:
            pass  # the connection ends with the guest
        probe.wait_state(4, 300, t1)
        check_host_off(probe, 4, 0)
        second_run = run_states(4)
        st = probe.wait_state(2, 300, t1)
        if st[2] != 2:
            raise Failure(f"the run after the reboot is {st[2]}")
        probe.wait_state(3, args.timeout, t1)
        guest.boot(600)
        if probe.frames()[0] <= frames_before:
            raise Failure("no frame after the reboot")
        check_vcpus("in-process reboot")
        wait_setting_line(guest, logs, ": untouched (the host's keyboard; its 1 was set by android, not the runtime)"
                          if image_default else ": untouched (the host's keyboard; it is 0)", log_before_reboot, 180)
        if guest_setting(guest)[0] != host_left[0]:
            raise Failure(f"in-process reboot: {IME} is {guest_setting(guest)[0]!r}, not {host_left[0]}")
        log(f"in-process reboot: the host's keyboard kept, {IME} {host_left[0]} read and left")
        info = probe.info()
        log(f"in-process reboot: run {info['boots']} booted {time.monotonic() - t1:.0f} s after the reboot")
        check_surface(probe)

        # a stop (the host's callbacks off before STOPPED), then a start in
        # the same process
        stop_and_check_footprint(probe)
        check_host_off(probe, 0, second_run)
        t2 = time.monotonic()
        probe.call("start")
        probe.wait_state(3, args.timeout, t2)
        guest.boot(600)
        check_vcpus("start after the stop")
        # van_vm_start() takes van_vm_host.keyboard again (the logs are new)
        wait_setting_line(guest, logs, ": 1 already (the guest's keyboard; set by android"
                          if image_default else " = 1 (the guest's keyboard", 0, 180)
        want = ("1", "android") if image_default else ("1", "com.android.shell")
        if guest_setting(guest) != want:
            raise Failure(f"start after the stop: {IME} is {guest_setting(guest)!r}, not 1 by {want[1]}")
        log(f"start after the stop: van_vm_host.keyboard again, {IME} 1")
        frames_before, _ = probe.frames()
        probe.call(f"tap {PHONE[0]} {PHONE[1]}")
        guest.wait("a frame after the tap", lambda: probe.frames()[0] > frames_before, 60, 1)
        log(f"start after the stop: booted again in {time.monotonic() - t2:.0f} s, frames after a tap")
        stop_and_check_footprint(probe)
        log("PASS")
        return 0
    except Failure as e:
        log(f"FAIL: {e}")
        for name in ("runtime.log", "kernel.log"):
            path = os.path.join(logs, name)
            if os.path.exists(path):
                with open(path, encoding="utf-8", errors="replace") as f:
                    tail = f.readlines()[-15:]
                log(f"{name} ends:\n" + "".join(tail))
        return 1
    finally:
        probe.close()


if __name__ == "__main__":
    sys.exit(main())

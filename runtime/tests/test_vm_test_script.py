#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Tooling test of runtime/tests/vm/vm-test.py's checks (runtime-vm-darwin)
on a stand-in probe and guest with a simulated clock:

  - check_idle(): a static window passes at once; a young system that is
    never still falls back to a window with the display off, which passes
    with no host frame even when SurfaceFlinger's TimeStats count frames
    meanwhile, and fails with host frames; more host frames than
    SurfaceFlinger composited fail;
  - Guest.field_text(): the search field's text from the hierarchy, also
    when the text has a double quote (the dump then quotes it with single
    quotes) or markup characters;
  - check_text_and_clipboard(): a failed attempt is tried again only when
    logcat shows the search activity recreated meanwhile (WindowManager's
    relaunch line), at most three times; any other failure fails at once;
  - stop_and_check_footprint(): the footprint is sampled for SETTLE_S after
    the stop and the lowest counts: one that pauses at FREED_MIB below the
    running one and falls later is judged by the later value, one that
    falls by FREED_MIB only some seconds after the stop passes, and one
    that never falls that far fails;
  - check_host_off(): the host callbacks a run turned on (sensors,
    location, cameras) all off before its REBOOTING or STOPPED line passes
    (an off after STOPPING too), one still on there fails, and so does a
    run without that state;
  - check_keyboard(): a stand-in runtime that writes the setting through
    the shell and logs it passes; one that accepts
    van_vm_set_keyboard(vm, 3), one whose 0 never comes within 60 s and
    one whose 1 is not the shell's fail;
  - a probe that ends (a process that aborts, as the app did when a
    kernel panic reached abort()): Probe.wait_state() and Guest.wait() fail
    within seconds with its exit status, not at their timeouts, and a state
    among the probe's last lines still counts; a run that ended FAILED (as
    a GPU hang of another process ends it: the renderer's lost context)
    while the probe lives: both fail within seconds with van_vm_info.error;
  - replies by sequence number (the probe's "bg" commands, as
    check_lanes() runs a push beside listings): a later command's reply
    that comes first is its own, the earlier one's is there once it came
    and not before;
  - native_status(): runtime-vm-darwin-native's reading of the probe's
    native-status reply (numbers, the error hex-decoded); its kernel.log
    read from a mark on (the log is appended across runs and processes:
    an earlier run's lines never satisfy a later step);
  - lanes_verdict(): listings beside a push pass with a few slow ones of a
    loaded host (2 of 62 at 1.6 s), fail behind the push (none ended
    before it), with more than one in ten over a second, or with one of
    3 s or more;
  - the older levels: select_all() from the probe's keyboard, as the
    app's Select All sends it (on API 33 the runtime routes it); the
    ranchu camera provider's instance from its manifest fragment (API
    37's <fqname>, 34's <instance>) or, on 33, the vendor's manifest.xml,
    and its devices in dumpsys media.camera of an AIDL and of 33's HIDL
    provider;
  - load_webgpu_page() (runtime-vm-darwin-webview) on a stand-in WebView
    Shell: WebView's abort (gl_version_info.cc's FATAL or the SIGTRAP in
    Chrome_InProcGp) with the process gone ends the app; the guest EGL's
    EGL_BAD_CONFIG refusal is no verdict (a WebView that logs it and
    answers the page passes as answered); an abort whose process stays and
    an answer whose process went fail; a SIGTRAP of another thread is not
    WebView's abort.

  - ring_verdict() (runtime-vm-darwin-ring): a ring that ends with the
    host's stop within 100 ms of the runtime's hold of Telecom's
    STOP_VIBRATOR passes, as do a stop in the ring's off step, a ring play
    stepped before a late hold and stopped by it, a notification's play
    that replaced the ring's and the next call's first play just before
    its START_VIBRATOR; no hold, a hold 2.5 s late, plays of the ring
    after the hold, a stop 550 ms after it, a play of another length, a
    gap off the 2 s period, no STOP_VIBRATOR, no vibration after a missed
    call's stop and a vibration of the guest's that did not reach the host
    fail; Telecom's lines of logcat -v epoch, the probe's vibrate lines
    and the guest's vibrations of dumpsys vibrator_manager as the check
    reads them.

Works in $VAN_TEST_SCRATCH (or a temporary directory).
"""
from __future__ import annotations

import importlib.util
import os
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
spec = importlib.util.spec_from_file_location("vm_test", ROOT / "runtime" / "tests" / "vm" / "vm-test.py")
vt = importlib.util.module_from_spec(spec)
spec.loader.exec_module(vt)
failures = 0


def check(cond: bool, what: str) -> None:
    global failures
    print(f"{'ok  ' if cond else 'FAIL'} {what}")
    if not cond:
        failures += 1


class Clock:
    """time for vm-test.py: sleep() moves the clock and the guest"""

    def __init__(self) -> None:
        self.t = 1000.0
        self.world = None

    def monotonic(self) -> float:
        return self.t

    def sleep(self, s: float) -> None:
        s = max(0.0, s)
        if self.world:
            self.world.advance(s)
        self.t += s


class World:
    """Frames per second reaching the host and composited by SurfaceFlinger,
    awake and with the display off"""

    def __init__(self, awake: tuple[float, float], asleep: tuple[float, float]) -> None:
        self.rates = {True: awake, False: asleep}
        self.awake = True
        self.host = 0.0
        self.sf = 0.0

    def advance(self, s: float) -> None:
        h, f = self.rates[self.awake]
        self.host += h * s
        self.sf += f * s


class FakeProbe:
    def __init__(self, world: World) -> None:
        self.world = world

    def alive(self) -> None:
        pass

    def frames(self) -> tuple[int, int]:
        n = int(self.world.host)
        return n, n


class FakeGuest(vt.Guest):
    def __init__(self, probe: FakeProbe, world: World, hierarchy: str = "") -> None:
        super().__init__(probe)
        self.world = world
        self.hierarchy = hierarchy

    def sh(self, cmd: str, timeout: float = 60) -> str:
        if "--timestats" in cmd:
            return f"totalFrames = {int(self.world.sf)}\n"
        if "KEYCODE_SLEEP" in cmd:
            self.world.awake = False
        elif "KEYCODE_WAKEUP" in cmd:
            self.world.awake = True
        elif "dumpsys power" in cmd:
            return f"  mWakefulness={'Awake' if self.world.awake else 'Asleep'}\n"
        elif "mCurrentFocus" in cmd:
            self.focus_asked = getattr(self, "focus_asked", 0) + 1
            return "  mCurrentFocus=Window{1 u0 com.android.launcher3/com.android.launcher3.uioverrides.QuickstepLauncher}\n"
        elif "uiautomator dump" in cmd:
            return self.hierarchy
        return ""


LAST: dict[str, FakeGuest] = {}


def idle(awake: tuple[float, float], asleep: tuple[float, float]) -> str:
    """check_idle()'s verdict: "" or the failure"""
    clock = Clock()
    world = World(awake, asleep)
    clock.world = world
    vt.time.monotonic = clock.monotonic
    vt.time.sleep = clock.sleep
    probe = FakeProbe(world)
    guest = FakeGuest(probe, world)
    LAST["guest"] = guest
    try:
        vt.check_idle(probe, guest)
        return ""
    except vt.Failure as e:
        return str(e) or "failure"


class FakeTime:
    """vm-test.py's time module, replaced per case"""

    def __init__(self) -> None:
        self.monotonic = None
        self.sleep = None


RELAUNCH_LINE = ("11-22 13:13:45.333   562  1217 I WindowManager: finishDrawing of relaunch: Window{b56b25b u0 "
                 "com.android.settings.intelligence/com.android.settings.intelligence.search.SearchActivity} 1405ms\n")
OTHER_RELAUNCH = ("11-22 13:13:22.821   567   978 I WindowManager: finishDrawing of relaunch: Window{c60fab2 u0 "
                  "com.android.launcher3/com.android.launcher3.uioverrides.QuickstepLauncher} 1717ms\n")


def retries() -> None:
    """check_text_and_clipboard()'s retry rule on a stand-in attempt that
    appends to logcat.log"""
    scratch = os.environ.get("VAN_TEST_SCRATCH") or tempfile.mkdtemp()
    os.makedirs(scratch, exist_ok=True)
    logcat = os.path.join(scratch, "logcat.log")

    def run(outcomes: list[str]) -> tuple[str, int]:
        """outcomes per attempt: "ok", "fail" or "relaunch" (a failure after
        a recreated activity), "other" (a failure after another window's
        relaunch); the verdict and the attempts made"""
        with open(logcat, "w") as f:
            f.write("11-22 13:00:00.000     1     1 I init: start\n")
        calls = []

        def once(probe, guest, logs) -> None:
            what = outcomes[len(calls)]
            calls.append(what)
            if what == "ok":
                return
            if what in ("relaunch", "other"):
                with open(os.path.join(logs, "logcat.log"), "a") as f:
                    f.write(RELAUNCH_LINE if what == "relaunch" else OTHER_RELAUNCH)
            raise vt.Failure(f"attempt {len(calls)} failed")

        saved_once, saved_resumed = vt.text_and_clipboard_once, vt.Guest.resumed
        vt.text_and_clipboard_once = once
        vt.Guest.resumed = lambda self: "com.android.launcher3/.Launcher"
        probe = FakeProbe(World((0, 0), (0, 0)))
        probe.call = lambda line, timeout=60: "ok"
        guest = FakeGuest(probe, World((0, 0), (0, 0)))
        try:
            vt.check_text_and_clipboard(probe, guest, scratch)
            return "", len(calls)
        except vt.Failure as e:
            return str(e), len(calls)
        finally:
            vt.text_and_clipboard_once, vt.Guest.resumed = saved_once, saved_resumed

    check(run(["ok"]) == ("", 1), "a passing attempt: once")
    check(run(["fail", "ok"]) == ("attempt 1 failed", 1), "a failure without a recreated activity fails at once")
    check(run(["other", "ok"]) == ("attempt 1 failed", 1), "another window's relaunch does not count")
    check(run(["relaunch", "ok"]) == ("", 2), "after a recreated search activity: again")
    check(run(["relaunch", "relaunch", "relaunch"]) == ("attempt 3 failed", 3), "three attempts at most")
    check(run(["relaunch", "fail"]) == ("attempt 2 failed", 2), "a later failure without a relaunch fails")


def footprint(curve, running: int = 2000) -> tuple[str, float, int]:
    """stop_and_check_footprint() on a stand-in probe whose footprint after
    the stop is curve(seconds since the stop): the verdict, the seconds it
    sampled and the footprint it sampled last"""
    clock = Clock()
    vt.time.monotonic = clock.monotonic
    vt.time.sleep = clock.sleep
    probe = FakeProbe(World((0, 0), (0, 0)))
    state = {"stopped_at": None}

    def call(line: str, timeout: float = 60) -> str:
        if line == "footprint":
            at = state["stopped_at"]
            mib = running if at is None else curve(clock.t - at)
            return f"ok footprint {mib << 20}"
        if line.startswith("stop"):
            state["stopped_at"] = clock.t
            return "ok stopped"
        return "ok"

    probe.call = call
    probe.footprint_mib = lambda: int(call("footprint").split()[2]) >> 20
    probe.info = lambda: {"state": "0"}
    try:
        vt.stop_and_check_footprint(probe)
        verdict = ""
    except vt.Failure as e:
        verdict = str(e)
    last = curve(clock.t - state["stopped_at"])
    return verdict, clock.t - state["stopped_at"], last


class EventProbe:
    """the probe's state and host callback lines, as check_host_off() reads them"""

    def __init__(self, events: list[str]) -> None:
        import threading
        self.lock = threading.Lock()
        self.events = events


def host_off(events: list[str], state: int, after: int) -> str:
    try:
        vt.check_host_off(EventProbe(events), state, after)
        return ""
    except vt.Failure as e:
        return str(e)


def host_offs() -> None:
    run1 = ["state 1 0", "state 2 1", "host sensor 0 1 200", "host sensor 7 1 200", "host sensor 0 1 66",
            "state 3 0", "host location 1", "host camera 0 start 640x480", "host camera 0 stop"]
    offs = ["host location 0", "host sensor 0 0 0", "host sensor 7 0 0"]
    got = host_off(run1 + offs + ["state 4 1", "state 2 2", "host sensor 0 1 200"], 4, 0)
    check(got == "", f"every host callback off before REBOOTING ({got!r})")
    got = host_off(run1 + offs[:2] + ["state 4 1"], 4, 0)
    check("sensor 7" in got, f"a sensor still on at REBOOTING fails ({got!r})")
    got = host_off(run1 + offs + ["state 4 1"] + ["state 2 2", "host camera 0 start 320x240", "state 5 0",
                                                  "state 0 0"], 0, 4)
    check("camera 0" in got, f"the second run's camera on at STOPPED fails ({got!r})")
    got = host_off(run1 + offs + ["state 4 1", "state 2 2", "host camera 0 start 320x240", "state 5 0",
                                  "host camera 0 stop", "state 0 0"], 0, 4)
    check(got == "", f"off after STOPPING, before STOPPED, passes ({got!r})")
    got = host_off(run1, 4, 0)
    check("no state 4" in got, f"no REBOOTING fails ({got!r})")


class KbdProbe:
    """van-vm-probe's keyboard command on a stand-in runtime: the guest's
    setting with its writer, and the runtime log"""

    def __init__(self, logs: str, accepts_3: bool = False, writes_0: bool = True,
                 writer: str = "com.android.shell") -> None:
        self.logs = logs
        self.accepts_3, self.writes_0 = accepts_3, writes_0
        self.value, self.writer = "1", writer
        with open(os.path.join(logs, "runtime.log"), "w") as f:
            f.write("van-rt: android: guest keyboard the guest's\n"
                    "van-rt: android: guest setting show_ime_with_hard_keyboard = 1 (the guest's keyboard; it was 0)\n")

    def alive(self) -> None:
        pass

    def call(self, line: str, timeout: float = 60) -> str:
        k = line.split()[1]
        if k not in ("0", "1", "2") and not self.accepts_3:
            raise vt.Failure(f"probe: {line!r}: err keyboard")
        if k == "1" and self.writes_0 and self.value == "1" and self.writer == "com.android.shell":
            self.value = "0"
            with open(os.path.join(self.logs, "runtime.log"), "a") as f:
                f.write("van-rt: android: guest setting show_ime_with_hard_keyboard = 0 (the host's keyboard; "
                        "the runtime's 1 undone)\n")
        return "ok"


class KbdGuest(vt.Guest):
    def sh(self, cmd: str, timeout: float = 60) -> str:
        assert cmd == ("settings get secure show_ime_with_hard_keyboard && dumpsys settings 2>/dev/null | "
                       "grep -m 1 ' name:show_ime_with_hard_keyboard '"), cmd
        p = self.probe
        return (f"{p.value}\n_id:115 name:show_ime_with_hard_keyboard pkg:{p.writer} value:{p.value} default:0 "
                "defaultSystemSet:true\n")


def keyboard(**kw) -> str:
    clock = Clock()
    vt.time.monotonic = clock.monotonic
    vt.time.sleep = clock.sleep
    base = tempfile.mkdtemp(dir=os.environ.get("VAN_TEST_SCRATCH") or None)
    logs = os.path.join(base, "logs")
    os.makedirs(logs)
    probe = KbdProbe(logs, **kw)
    try:
        vt.check_keyboard(probe, KbdGuest(probe), logs)
        return ""
    except vt.Failure as e:
        return str(e)


def keyboards() -> None:
    got = keyboard()
    check(got == "", f"the start's 1, a refused 3, the host's 0 live pass ({got!r})")
    got = keyboard(accepts_3=True)
    check("did not return -1" in got, f"a keyboard 3 accepted fails ({got!r})")
    got = keyboard(writes_0=False)
    check("= 0 (the host's keyboard" in got and "not within 60 s" in got, f"no 0 within 60 s fails ({got!r})")
    got = keyboard(writer="com.android.settings")
    check("not 1 by the shell" in got, f"a 1 the shell did not write fails ({got!r})")


def probe_ends() -> None:
    """A real Probe on stand-in processes that end: answers within seconds,
    on the real clock (before main() replaces vm-test.py's)"""
    scratch = os.environ.get("VAN_TEST_SCRATCH") or tempfile.mkdtemp()
    os.makedirs(scratch, exist_ok=True)
    err = os.path.join(scratch, "probe-ends.err")
    aborts = "import os; print('ready', flush=True); print('state 1 0', flush=True); os.abort()"
    probe = vt.Probe([sys.executable, "-I", "-c", aborts], err)
    t0 = vt.time.monotonic()
    try:
        probe.wait_state(3, 60)
        got = "returned"
    except vt.Failure as e:
        got = str(e)
    took = vt.time.monotonic() - t0
    check(got.startswith("the probe ended with status -6") and took < 15,
          f"wait_state() fails at once when the probe aborts ({got!r}, {took:.1f} s)")
    guest = vt.Guest(probe)
    t0 = vt.time.monotonic()
    try:
        guest.wait("the boot", lambda: guest.sh("getprop sys.boot_completed").strip() == "1", 60, 1)
        got = "returned"
    except vt.Failure as e:
        got = str(e)
    took = vt.time.monotonic() - t0
    check(got.startswith("the probe ended with status -6") and took < 15,
          f"Guest.wait() fails at once when the probe ended ({got!r}, {took:.1f} s)")
    probe.close()
    last = "print('ready', flush=True); print('state 3 0', flush=True)"
    probe = vt.Probe([sys.executable, "-I", "-c", last], err)
    probe.p.wait(timeout=30)
    probe.ended.wait(timeout=30)
    try:
        got = str(probe.wait_state(3, 60)[1])
    except vt.Failure as e:
        got = str(e)
    check(got == "3", f"a state among the last lines of a probe that ended counts ({got!r})")
    probe.close()
    error = "the renderer's GPU context was lost"
    failing = "\n".join([
        "import sys",
        "print('ready', flush=True)",
        "print('state 2 1', flush=True)",
        "print('state 6 -1', flush=True)",
        "for line in sys.stdin:",
        "    seq, cmd = line.split()[:2]",
        "    if cmd == 'quit':",
        "        break",
        f"    print('reply ' + seq + ' ok info state=6 adb=0 error={error.encode().hex()}', flush=True)",
    ])
    probe = vt.Probe([sys.executable, "-I", "-c", failing], err)
    check(probe.replies.get(timeout=30) == "ready", "the failed run's stand-in started")
    guest = vt.Guest(probe)
    t0 = vt.time.monotonic()
    try:
        guest.wait("the launcher resumed", lambda: "com.android.launcher3/" in guest.resumed(), 60, 1)
        got = "returned"
    except vt.Failure as e:
        got = str(e)
    took = vt.time.monotonic() - t0
    check(got == f"the guest failed: {error}" and took < 15,
          f"Guest.wait() fails at once on a FAILED run, with its error ({got!r}, {took:.1f} s)")
    t0 = vt.time.monotonic()
    try:
        probe.wait_state(3, 60)
        got = "returned"
    except vt.Failure as e:
        got = str(e)
    took = vt.time.monotonic() - t0
    check(got == f"the guest failed: {error}" and took < 15,
          f"wait_state() fails at once on a FAILED run, with its error ({got!r}, {took:.1f} s)")
    probe.close()


def replies_by_sequence() -> None:
    """A real Probe on a stand-in that answers a later command first (as
    the probe answers a listing while its "bg" push runs)"""
    scratch = os.environ.get("VAN_TEST_SCRATCH") or tempfile.mkdtemp()
    os.makedirs(scratch, exist_ok=True)
    err = os.path.join(scratch, "probe-replies.err")
    later = ("import sys, time; print('ready', flush=True); a = sys.stdin.readline().split()[0]; "
             "b = sys.stdin.readline().split()[0]; print(f'reply {b} ok ls', flush=True); time.sleep(0.5); "
             "print(f'reply {a} ok push done=5', flush=True); sys.stdin.readline()")
    probe = vt.Probe([sys.executable, "-I", "-c", later], err)
    check(probe.replies.get(timeout=30) == "ready", "the stand-in started")
    seq = probe.start("bg push 00 00")
    check(probe.result(seq, 0) is None, "a background command's reply is not there before it came")
    got = probe.call("ls 00", timeout=10)
    check(got == "ok ls", f"a later command's reply that came first is its own ({got!r})")
    got = probe.result(seq, 10)
    check(got == "ok push done=5", f"the background command's reply once it came ({got!r})")
    probe.close()


def lanes_verdicts() -> None:
    """lanes_verdict() on listings as runs saw them"""
    loaded = [0.05] * 60 + [1.571, 1.598]
    got = vt.lanes_verdict(loaded, [True] * 61 + [False])
    check(got == "", f"a loaded host's two slow listings of 62 pass ({got!r})")
    got = vt.lanes_verdict([6.8], [False])
    check(got.startswith("0 of 1 listings ended while the push ran"), f"a listing behind the push fails ({got!r})")
    got = vt.lanes_verdict([0.05, 0.05, 2.9, 0.05], [False, False, False, False])
    check(got.startswith("0 of 4"), f"listings that all ended after the push fail ({got!r})")
    got = vt.lanes_verdict([0.05] * 17 + [1.2] * 3, [True] * 20)
    check(got.startswith("fewer than nine in ten"), f"3 of 20 over a second fail ({got!r})")
    got = vt.lanes_verdict([0.05] * 18 + [1.2] * 2, [True] * 20)
    check(got == "", f"2 of 20 over a second pass ({got!r})")
    got = vt.lanes_verdict([0.05] * 40 + [3.2], [True] * 41)
    check(got.startswith("a listing took 3.200 s"), f"one of 3 s or more fails ({got!r})")
    got = vt.lanes_summary([0.3, 0.1, 0.2])
    check(got == "3 listings: median 200 ms, 90% within 300 ms, at most 300 ms", f"the summary ({got!r})")


class ShellGuest(vt.Guest):
    """A guest whose shell answers from a table (first matching key) and
    records its commands"""

    def __init__(self, answers: dict[str, str]) -> None:
        super().__init__(None)
        self.answers = answers
        self.commands: list[str] = []

    def sh(self, cmd: str, timeout: float = 60) -> str:
        self.commands.append(cmd)
        return next((v for k, v in self.answers.items() if k in cmd), "")


class CallProbe:
    def __init__(self) -> None:
        self.lines: list[str] = []

    def call(self, line: str, timeout: float = 60) -> str:
        self.lines.append(line)
        return "ok"


FRAGMENT_37 = """<manifest version="1.0" type="device">
    <hal format="aidl">
        <name>android.hardware.camera.provider</name>
        <version>1</version>
        <fqname>ICameraProvider/internal/1</fqname>
    </hal>
</manifest>
"""
FRAGMENT_34 = """<manifest version="1.0" type="device">
    <hal format="aidl">
        <name>android.hardware.camera.provider</name>
        <interface>
            <name>ICameraProvider</name>
            <instance>internal/1</instance>
        </interface>
    </hal>
</manifest>
"""
MANIFEST_33 = """<manifest version="1.0" type="device" target-level="5">
    <hal format="hidl">
        <name>android.hardware.audio</name>
        <transport>hwbinder</transport>
        <fqname>@7.1::IDevicesFactory/default</fqname>
    </hal>
    <hal format="hidl">
        <name>android.hardware.camera.provider</name>
        <transport>hwbinder</transport>
        <fqname>@2.4::ICameraProvider/legacy/0</fqname>
    </hal>
</manifest>
"""
CAMERA_DUMPSYS = """== Camera Provider HAL android.hardware.camera.provider.ICameraProvider/internal/0-0 (v2.0, remote) static info: 0 devices: ==
== Camera Provider HAL android.hardware.camera.provider.ICameraProvider/internal/1-1 (v2.0, remote) static info: 1 devices: ==
"""
CAMERA_DUMPSYS_33 = """== Camera Provider HAL legacy/0-0 (v2.4, remote) static info: 1 devices: ==
== Camera Provider HAL android.hardware.camera.provider.ICameraProvider/internal/0-1 (v2.0, remote) static info: 0 devices: ==
"""


def older_levels() -> None:
    saved = vt.time
    vt.time = FakeTime()
    vt.time.sleep = lambda s: None
    try:
        # Ctrl+A from the probe's keyboard, as the app's Select All sends it,
        # on every level (on API 33 the runtime routes it through the shell)
        probe = CallProbe()
        vt.select_all(probe)
        check(probe.lines == ["keydown 29", "key 30", "keyup 29"],
              f"select_all: Ctrl+A from the keyboard ({probe.lines})")
    finally:
        vt.time = saved
    frag = "manifest/*camera.provider.ranchu*"
    got = vt.ranchu_camera_instance(ShellGuest({frag: FRAGMENT_37}))
    check(got == "internal/1", f"the ranchu provider of API 37's fragment ({got!r})")
    got = vt.ranchu_camera_instance(ShellGuest({frag: FRAGMENT_34}))
    check(got == "internal/1", f"the ranchu provider of API 34's fragment ({got!r})")
    got = vt.ranchu_camera_instance(ShellGuest({frag: "", "vintf/manifest.xml": MANIFEST_33}))
    check(got == "legacy/0", f"API 33's ranchu provider in the vendor's manifest.xml ({got!r})")
    got = vt.ranchu_camera_instance(ShellGuest({frag: "", "vintf/manifest.xml": MANIFEST_33.replace("camera", "x")}))
    check(got is None, f"no camera provider anywhere ({got!r})")
    check(vt.provider_devices(CAMERA_DUMPSYS, "internal/1") == 1, "an AIDL provider's devices")
    check(vt.provider_devices(CAMERA_DUMPSYS, "internal/0") == 0, "the other AIDL provider's devices")
    check(vt.provider_devices(CAMERA_DUMPSYS_33, "legacy/0") == 1, "API 33's HIDL provider's devices")
    check(vt.provider_devices(CAMERA_DUMPSYS_33, "internal/1") is None, "a provider the dump does not have")


def ring_verdicts() -> None:
    """ring_verdict(): a ring of 1 s plays every 2 s that ends with the
    host's stop at the runtime's hold of STOP_VIBRATOR (within 100 ms of
    it, the hold itself within 2 s of the stop) passes, as do a stop in
    the ring's off step, a ring play that the guest stepped between the
    stop and a late hold (stopped by the hold, noted), a notification's
    play that replaced the ring's before the hold and the next call's
    first play shortly before its START_VIBRATOR; the loop that plays on
    after it (no hold: the guest before the runtime's silence), a stop
    550 ms after the hold, a hold 2.5 s late, a ring play after the hold,
    another play's length, a gap off the period, no STOP_VIBRATOR, no
    other vibration after a missed call's stop and a vibration of the
    guest's that did not reach the host fail; a later notification's
    vibration is noted, not a problem; without holds each STOP_VIBRATOR is
    its hold; Telecom's lines of logcat -v epoch moved by the clock's
    offset, the guest's vibrations of dumpsys vibrator_manager (its local
    times, not the ring's, the silence's, one without an on step or one
    not forwarded)"""
    ring = [(100.0 + 2 * i, 1000, 255) for i in range(4)]  # 100, 102, 104, 106
    # the ring stops at 106.5 mid-play: the hold seen 30 ms later, the
    # host's stop 40 ms after the stop
    telecom = [(99.9, "TC@1", "START"), (106.5, "TC@1", "STOP")]
    held = {"TC@1": 106.53}
    problems, notes = vt.ring_verdict(telecom, ring + [(106.54, 0, 0), (110.0, 350, 255)], 120.0, holds=held)
    check(problems == [], f"a ring that ends with its hold passes ({problems})")
    check(any("other vibrations" in n for n in notes), f"a later notification is noted ({notes})")
    check(any("the runtime's hold +30 ms" in n for n in notes), f"the hold's latency is noted ({notes})")
    # without holds the stop is the hold
    problems, _ = vt.ring_verdict(telecom, ring + [(106.54, 0, 0)], 120.0)
    check(problems == [], f"a stop 40 ms after STOP_VIBRATOR passes without holds ({problems})")
    problems, _ = vt.ring_verdict(telecom, ring + [(106.9, 0, 0)], 120.0)
    check(any("ended 400 ms after STOP_VIBRATOR" in p for p in problems), f"... 400 ms after fails ({problems})")
    # the reader's latency: the hold and the host's stop 400 ms after it
    problems, _ = vt.ring_verdict(telecom, ring + [(106.9, 0, 0)], 120.0, holds={"TC@1": 106.91})
    check(problems == [], f"a stop with a hold 410 ms after it passes ({problems})")
    # a stall of the guest: the stop in the off step at 107.5, the ring's
    # next play at 108.0 before the hold (108.09), which stops it
    late = [(99.9, "TC@1", "START"), (107.5, "TC@1", "STOP")]
    problems, notes = vt.ring_verdict(late, ring + [(108.0, 1000, 255), (108.087, 0, 0)], 120.0,
                                      holds={"TC@1": 108.09})
    check(problems == [], f"a ring play before a late hold, stopped by it, passes ({problems})")
    check(any("1 ring plays between the stop and the hold" in n for n in notes), f"... and is noted ({notes})")
    # ... not stopped by it: plays its length
    problems, _ = vt.ring_verdict(late, ring + [(108.0, 1000, 255)], 120.0, holds={"TC@1": 108.09})
    check(any("ended 910 ms after the runtime's hold" in p for p in problems), f"... not stopped fails ({problems})")
    # a ring play after the hold
    problems, _ = vt.ring_verdict(late, ring + [(110.0, 1000, 255)], 120.0, holds={"TC@1": 107.6})
    check(any("1 plays of the ring after the runtime's hold" in p for p in problems), f"a play after it fails "
          f"({problems})")
    # a notification that replaced the ring's play on the host before the
    # hold (the runtime held nothing)
    problems, _ = vt.ring_verdict(telecom, ring + [(106.95, 350, 255), (107.55, 350, 255)], 120.0,
                                  holds={"TC@1": 107.0})
    check(problems == [], f"a notification's play that replaced the ring's passes ({problems})")
    # the loop plays on after the stop (stopped at 106.3), no hold
    loop = ring + [(100.0 + 2 * i, 1000, 255) for i in range(4, 10)]
    stop = [(99.9, "TC@1", "START"), (106.3, "TC@1", "STOP")]
    problems, _ = vt.ring_verdict(stop, loop, 120.0, holds={})
    check(any("no hold of the runtime's" in p for p in problems), f"no hold fails ({problems})")
    check(any("plays of the ring after STOP_VIBRATOR" in p for p in problems), f"the loop fails ({problems})")
    check(any("ended 700 ms after" in p for p in problems), f"its play at the stop ends by its length ({problems})")
    # a stop 550 ms after the hold; a hold 2.5 s after the stop
    problems, _ = vt.ring_verdict(stop, ring + [(106.9, 0, 0)], 120.0, holds={"TC@1": 106.35})
    check(any("ended 550 ms after the runtime's hold" in p for p in problems), f"a late stop fails ({problems})")
    problems, _ = vt.ring_verdict(late, ring, 120.0, holds={"TC@1": 110.0})
    check(any("the runtime's hold 2500 ms after STOP_VIBRATOR" in p for p in problems), f"a late hold fails "
          f"({problems})")
    # a stop in the off step (the last play ended at 107): nothing to stop
    problems, _ = vt.ring_verdict(late, ring, 120.0, holds={"TC@1": 107.52})
    check(problems == [], f"a stop in the off step passes ({problems})")
    # a missed call: another vibration after its stop is wanted
    problems, _ = vt.ring_verdict(late, ring + [(108.3, 350, 255)], 120.0, holds={"TC@1": 107.52},
                                  other_after=("TC@1",))
    check(problems == [], f"a missed call's notification after its stop passes ({problems})")
    problems, _ = vt.ring_verdict(late, ring, 120.0, holds={"TC@1": 107.52}, other_after=("TC@1",))
    check(any("no other vibration reached the host" in p for p in problems), f"none fails ({problems})")
    # the next call's first play 2 ms before its START_VIBRATOR (as moved
    # by the clock's offset): its ring's, not the stopped one's
    two = telecom + [(120.0, "TC@2", "START"), (126.5, "TC@2", "STOP")]
    nxt = [(119.998 + 2 * i, 1000, 255) for i in range(4)] + [(126.52, 0, 0)]
    problems, _ = vt.ring_verdict(two, ring + [(106.54, 0, 0)] + nxt, 140.0, holds={"TC@1": 106.53, "TC@2": 126.51})
    check(problems == [], f"the next call's play just before its start passes ({problems})")
    # another length, a gap off the period
    problems, _ = vt.ring_verdict(telecom, [(100.0, 1000, 255), (102.0, 500, 255), (104.5, 1000, 255),
                                            (106.54, 0, 0)], 120.0)
    problems, _ = vt.ring_verdict([(99.9, "TC@1", "START")], ring, 120.0)
    check(any("no STOP_VIBRATOR" in p for p in problems), f"no stop fails ({problems})")
    # the guest's other vibrations: one that reached the host, one that
    # did not (held back with the ring's)
    vib = ring + [(106.54, 0, 0), (107.02, 350, 255), (107.62, 350, 255)]
    problems, notes = vt.ring_verdict(telecom, vib, 120.0, guest_other=[(106.95, "NOTIFICATION x")])
    check(problems == [] and any("reached the host +70 ms" in n for n in notes),
          f"a guest's vibration that reached the host passes ({problems}, {notes})")
    problems, _ = vt.ring_verdict(telecom, ring + [(106.54, 0, 0)], 120.0, guest_other=[(106.95, "NOTIFICATION x")])
    check(any("NOTIFICATION x) did not reach the host" in p for p in problems), f"one that did not fails ({problems})")
    # the lines as the image logs them, the guest's clock 0.25 s ahead
    lc = ("         1795834837.028   614  2554 I Telecom : Event: RecordEntry TC@1: START_VIBRATOR, "
          "hasVibrator=true: ICSBC.oSC@AMQ\n"
          "         1795834840.000   614  2554 I Telecom : Event: RecordEntry TC@1: STOP_RINGER, null: x\n"
          "         1795834842.346   614  1303 I Telecom : Event: RecordEntry TC@1: STOP_VIBRATOR, null: TSI@APE\n"
          "         1795834842.400   614  1303 I Other   : Event: RecordEntry TC@1: STOP_VIBRATOR, null\n")
    got = vt.telecom_vibrator(lc, 0.25)
    check([(round(t, 3), c, w) for t, c, w in got] == [(1795834836.778, "TC@1", "START"),
                                                        (1795834842.096, "TC@1", "STOP")], f"Telecom's lines ({got})")
    got = vt.host_vibrations(["host vibrate 1000 255 real 1795834838116", "host audio 0 1 48000 2",
                              "host vibrate 0 0 real 1795834842120"])
    check(got == [(1795834838.116, 1000, 255), (1795834842.12, 0, 0)], f"the probe's vibrate lines ({got})")
    # dumpsys vibrator_manager's recent vibrations (API 37), local time UTC+8
    row = ("      11-28 {t} |   effect | {status} | duration:    27ms | start:              | end: 13:27:50.802 | "
           "scale:      NONE (1.00) | adaptiveScale=1.00 | flags:    0 | usage: {usage} | {pkg} (uid=1000, "
           "deviceId=0) | reason: {reason} | played: {played} | original: null\n")
    steps = "[Step=0ms(amplitude=0.00, startTime=-1),Step=350ms(amplitude=1.00, startTime=-1)], repeat=-1"
    dump = ("  Recent vibrations:\n    RINGTONE:\n"
            + row.format(t="13:27:50.774", status="forwarded_to_input_devices", usage="RINGTONE",
                         pkg="com.android.server.telecom", reason="null", played=steps)
            + "    \n    NOTIFICATION:\n"
            + row.format(t="13:28:18.446", status="forwarded_to_input_devices",
                         usage="NOTIFICATION | audioUsage=USAGE_NOTIFICATION", pkg="android",
                         reason="Notification (com.android.dialer 10103) ", played=steps)
            + row.format(t="13:28:19.000", status="ignored_for_settings", usage="NOTIFICATION",
                         pkg="com.android.dialer", reason="null", played=steps)
            + "    COMMUNICATION_REQUEST:\n"
            + row.format(t="13:28:18.817", status="forwarded_to_input_devices", usage="COMMUNICATION_REQUEST",
                         pkg="com.android.shell", reason="van-ring-end",
                         played="Step=1ms(amplitude=0.00, startTime=-1)")
            + row.format(t="13:29:00.000", status="forwarded_to_input_devices", usage="COMMUNICATION_REQUEST",
                         pkg="com.android.shell", reason="van-test", played=steps)
            + row.format(t="13:29:05.000", status="forwarded_to_input_devices", usage="COMMUNICATION_REQUEST",
                         pkg="com.android.shell", reason="quiet", played="Step=5ms(amplitude=0.00, startTime=-1)"))
    got = vt.guest_vibrations(dump, 2026, "+0800", 0.25)
    want = [(1795843698.196, "NOTIFICATION android Notification (com.android.dialer 10103)"),
            (1795843739.75, "COMMUNICATION_REQUEST com.android.shell van-test")]
    check([(round(t, 3), w) for t, w in got] == want, f"the guest's vibrations ({got})")


REFUSAL = "E/gfxstream( 2639): eglCreateContext: EGL_BAD_CONFIG: no ES 3.1 support"
SIGTRAP = ("F/libc    ( 2639): Fatal signal 5 (SIGTRAP), code 1 (TRAP_BRKPT), fault addr 0x73f2b732f4 in tid 2692 "
           "(Chrome_InProcGp), pid 2639 (m.webview_shell)")
ABORT_MESSAGE = ("F/DEBUG   ( 2763): Abort message: '[FATAL:ui/gl/gl_version_info.cc:73] Chrome runs only on top of "
                 "OpenGL ES through either ANGLE or native: VERSION = '")
NO_PROVIDER = "E/chromium( 2639): [ERROR:gpu_channel.cc(1)] Failed to create WebGPU Context Provider"
ANSWER_NULL = "I/chromium( 2639): [INFO:CONSOLE(5)] \"VANTEST adapter=null\", source: http://localhost:8080/"


class PageProbe:
    def alive(self) -> None:
        pass


class PageGuest(vt.Guest):
    """WebView Shell on a stand-in guest: its logcat has each event's line
    from its time (s after the page's start), its process is gone from
    `gone_at` (None: never)"""

    def __init__(self, clock: list[float], events: list[tuple[float, str]], gone_at: float | None) -> None:
        super().__init__(PageProbe())
        self.cached_port = 5555
        self.clock, self.events, self.gone_at = clock, events, gone_at

    def sh(self, cmd: str, timeout: float = 60) -> str:
        t = self.clock[0]
        if cmd.startswith("pidof"):
            return "" if self.gone_at is not None and t >= self.gone_at else "2639\n"
        if "logcat -d -v brief" in cmd:
            return "".join(ln + "\n" for at, ln in self.events if at <= t)
        if "toybox nc 127.0.0.1 8080" in cmd:
            return "HTTP/1.0 200 OK\r\n"
        if "am start -W" in cmd:
            return "Status: ok\n"
        return ""


def page(events: list[tuple[float, str]], gone_at: float | None) -> str:
    """load_webgpu_page()'s verdict on a stand-in WebView Shell: "answered",
    "ended" or the Failure"""
    clock = [0.0]
    saved = vt.time, vt.adb.push
    vt.time = FakeTime()
    vt.time.monotonic = lambda: clock[0]
    vt.time.sleep = lambda s: clock.__setitem__(0, clock[0] + s)
    vt.adb.push = lambda *a, **k: None
    try:
        alive, _ = vt.load_webgpu_page(PageGuest(clock, events, gone_at), "page")
        return "answered" if alive else "ended"
    except vt.Failure as e:
        return "Failure: " + str(e)
    finally:
        vt.time, vt.adb.push = saved


def webview_pages() -> None:
    # WebView 145 on ES 3.0: the refusal, the SIGTRAP, debuggerd's abort
    # message, the process gone some seconds later (debuggerd dumps it)
    got = page([(1, REFUSAL), (2, SIGTRAP), (3, ABORT_MESSAGE)], gone_at=7)
    check(got == "ended", f"WebView 145's abort with its process gone: ended ({got!r})")
    got = page([(1, REFUSAL), (2, ABORT_MESSAGE)], gone_at=2)
    check(got == "ended", f"the FATAL alone with the process gone: ended ({got!r})")
    # the runtime's file there: no adapter, the app alive
    got = page([(1, NO_PROVIDER), (2, ANSWER_NULL)], gone_at=None)
    check(got == "answered", f"the file's WebView: answered ({got!r})")
    # a WebView that logs the guest EGL's refusal and lives (M146's fix):
    # not WebView's abort
    got = page([(1, REFUSAL), (2, ANSWER_NULL)], gone_at=None)
    check(got == "answered", f"the refusal logged, the page answered, the app alive: answered ({got!r})")
    got = page([(1, REFUSAL)], gone_at=None)
    check(got.startswith("Failure: page: the page's adapter or WebView's abort"),
          f"the refusal alone is no verdict ({got[:120]!r})")
    # the abort's process stays: no verdict either way
    got = page([(1, SIGTRAP), (2, ABORT_MESSAGE)], gone_at=None)
    check(got.startswith("Failure: ") and "still there" in got, f"an abort whose process stays fails ({got[:160]!r})")
    # the page answered, then the process went without WebView's abort
    got = page([(1, ANSWER_NULL)], gone_at=5)
    check(got.startswith("Failure: page: the page answered but WebView Shell is gone"),
          f"an answer whose process went fails ({got[:120]!r})")
    # answered, then WebView's abort within the 10 s: ended
    got = page([(1, ANSWER_NULL), (6, SIGTRAP)], gone_at=8)
    check(got == "ended", f"an abort after the answer: ended ({got!r})")
    # a SIGTRAP of another thread is not WebView's abort
    other = SIGTRAP.replace("(Chrome_InProcGp)", "(RenderThread)")
    check(vt.page_verdict([other], False) == "", "a SIGTRAP of another thread: no verdict")
    check(vt.page_verdict([REFUSAL], False) == "", "the refusal: no verdict")
    check(vt.page_verdict([ABORT_MESSAGE], True) == "aborting", "the abort, the process there: aborting")


class NativeProbe:
    """A probe whose native-status reply is given"""

    def __init__(self, reply: str):
        self.reply = reply

    def call(self, line: str, timeout: float = 60) -> str:
        assert line == "native-status", line
        return self.reply


def native_statuses() -> None:
    """native_status(): the probe's key=value fields as numbers, the error
    decoded from hex"""
    error = "deleted pack-000002.dylib: the system refused it"
    got = vt.native_status(NativeProbe(
        "ok enabled=1 activity=2 problem=5 packs=1 loaded=1 units=1234 bytes=5000 budget=268435456 last=1780000000 "
        "expiry=0 samples=900 covered=600 hot=17 entries=123456 sampling_ns=1500000 pipeline_ns=42000000 error="
        + error.encode().hex()))
    check(got["enabled"] == 1 and got["activity"] == 2 and got["units"] == 1234 and got["entries"] == 123456
          and got["sampling_ns"] == 1500000 and got["budget"] == 256 << 20, f"native status fields ({got!r})")
    check(got["error"] == error, f"native status error decoded ({got['error']!r})")
    got = vt.native_status(NativeProbe("ok enabled=0 activity=0 problem=0 error="))
    check(got["error"] == "" and got["enabled"] == 0, f"native status without an error ({got!r})")
    with tempfile.TemporaryDirectory() as logs:
        check(vt.kernel_log_size(logs) == 0 and vt.kernel_log_text(logs, 5) == "", "no kernel.log: empty")
        path = os.path.join(logs, "kernel.log")
        with open(path, "w", encoding="utf-8") as f:
            f.write("van-native: registered 2041 units of 1 packs\n")
        mark = vt.kernel_log_size(logs)
        with open(path, "a", encoding="utf-8") as f:
            f.write("van-native: on\n")
        got = vt.kernel_log_text(logs, mark)
        check(got == "van-native: on\n", f"kernel.log from the mark: the earlier run's line left out ({got!r})")
        check("registered" in vt.kernel_log_text(logs), "kernel.log from its start")
        with open(path, "w", encoding="utf-8") as f:
            f.write("x\n")
        check(vt.kernel_log_text(logs, mark) == "x\n", "a log shorter than the mark: all of it")


def main() -> int:
    older_levels()
    webview_pages()
    probe_ends()
    replies_by_sequence()
    lanes_verdicts()
    vt.time = FakeTime()
    # frames only while the guest posts: wait_quiet() needs 3 s without one,
    # which a world of steady rates never gives; the checks of the windows
    # are what is tested
    vt.wait_quiet = lambda probe, quiet_s, timeout: probe.frames()[0]

    check(idle((0, 0), (0, 0)) == "", "a static screen passes at the first window")
    # the review's run: never still, SurfaceFlinger counts 8 frames in the
    # display-off window, the host gets none
    check(idle((0.2, 1.0), (0, 0.8)) == "", "display off: no host frame passes though TimeStats count frames")
    check(getattr(LAST["guest"], "focus_asked", 0) > 0, "after the wake-up it waits for the launcher's focus")
    got = idle((0.2, 1.0), (0.3, 0.8))
    check(got.startswith("3 frames with the display off"), f"display off: host frames fail ({got!r})")
    got = idle((0.2, 1.0), (0, 0))
    check(got == "", f"display off: no frame of either passes ({got!r})")
    got = idle((1.0, 0.2), (0, 0))
    check("composited frames" in got, f"more host frames than composited fail ({got!r})")
    got = idle((0.5, 0), (0, 0))
    check(got == "5 frames for 0 composited frames", f"host frames while SurfaceFlinger composited nothing fail ({got!r})")
    # a frame of a post at a window's edge: another window, then the display off
    got = idle((0.1, 0), (0, 0))
    check(got == "", f"one frame at a window's edge is not a failure ({got!r})")
    got = idle((0.1, 0), (0.1, 0))
    check(got.startswith("1 frames with the display off"), f"but the display-off window needs none ({got!r})")

    xml = ("<?xml version='1.0' encoding='UTF-8' standalone='yes' ?><hierarchy rotation=\"0\">"
           "<node index=\"0\" text=\"Search\" resource-id=\"android:id/search_button\" />"
           "<node index=\"1\" text=' !\"#$%&amp;&apos;()*+,-./09:;&lt;=&gt;?@AZ[\\]^_az{|}' "
           "resource-id=\"android:id/search_src_text\" focused=\"true\" /></hierarchy>")
    guest = FakeGuest(FakeProbe(World((0, 0), (0, 0))), World((0, 0), (0, 0)), xml)
    got = guest.field_text()
    check(got == " !\"#$%&'()*+,-./09:;<=>?@AZ[\\]^_az{|}", f"a text with quotes and markup ({got!r})")
    guest.hierarchy = xml.replace("' !\"#$%&amp;&apos;()*+,-./09:;&lt;=&gt;?@AZ[\\]^_az{|}'", "\"你好\"")
    check(guest.field_text() == "你好", "a CJK text")
    guest.hierarchy = "ERROR: could not get idle state.\n"
    check(guest.field_text().startswith("("), "no hierarchy")
    retries()

    # the footprint after a stop: a run's pause 1 s to 10 s after the stop
    # (756 MiB of 1268, just FREED_MIB given back), then lower
    got = footprint(lambda t: 756 if t < 10 else 252, running=1268)
    check(got[0] == "" and got[2] == 252 and got[1] >= vt.SETTLE_S,
          f"a footprint that pauses is sampled for the whole settle ({got!r})")
    got = footprint(lambda t: 1500 if t < 12 else 600)
    check(got[0] == "", f"RAM given back only 12 s after the stop passes ({got!r})")
    got = footprint(lambda t: 1800)
    check("not 512" in got[0] and got[1] >= vt.SETTLE_S, f"RAM that stays fails after the settle ({got!r})")
    host_offs()
    keyboards()
    ring_verdicts()
    native_statuses()
    if failures:
        print(f"{failures} failed", file=sys.stderr)
        return 1
    print("all passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())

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
    quotes) or markup characters.
"""
from __future__ import annotations

import importlib.util
import sys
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


def main() -> int:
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
    if failures:
        print(f"{failures} failed", file=sys.stderr)
        return 1
    print("all passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())

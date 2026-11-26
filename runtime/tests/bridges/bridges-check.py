#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""The checks of the bridges boot test (runtime/tests/android-bridges-test.sh)
on what it captured from the guest, against van-run-bridges' synthetic host
(tests/bridges/test_host.cpp). Each prints what it found; exit status 0 when
the check passes, 1 when it fails, 2 on usage or an unreadable input.

    bridges-check.py ui <uiautomator.xml> <resource-id|text> [--nav-top Y]
        the centre "x y" of the first node with that resource id or text, of
        its part above Y (default the navigation bar's top in the dump: a
        tap below it is the bar's); fails when there is none
    bridges-check.py providers <dumpsys media.camera> <ranchu fqname> <google fqname>
        the ranchu provider has 1 camera device, Google's emulated one 0
    bridges-check.py bars <png> [--tolerance N] [--min-pixels N]
        each of the seven colour bars (white, yellow, cyan, green, magenta,
        red, blue) on at least --min-pixels pixels within --tolerance
        (default 3) of every channel (the preview: 0 and 255 only)
    bridges-check.py fps <dumpsys media.camera> <dumpsys media.camera> [--min N]
                         [--host <counts line> <counts line>]
        the preview stream's frames (SurfaceTexture) between two captures,
        by their timestamps: at least --min (default 20) a second; with
        --host, the synthetic host's camera counts at about the same two
        times (files with its line "van-run-bridges: camera 0 counts at T
        s: pushed P, read R, new N"): the frames the guest read new, the
        host's frames that reached it, at least --min a second as well (the
        guest's own frame rate counts its reads, which repeat the latest
        frame without a new one)
    bridges-check.py photo <jpeg> [--lat L --lon L]
        (Pillow) full-range levels (luma down to 4 or less, up to 251 or
        more), the bars within 8, and with --lat and --lon an EXIF position
        that is the fix
    bridges-check.py sensors <dumpsys sensorservice> <probe output>
        the host's values (test_host.cpp) in the guest's recent events and
        at the sensor probe: gravity of 9.81 m/s^2 turning in the x-y plane,
        gyroscope (0, 0, 2 pi / 20), magnetic field (22, -5, -40), pressure
        1000.5
    bridges-check.py location <dumpsys location> --lat L --lon L
        the gps provider's last location is the fix (within 1e-5 degrees),
        received from the GNSS HAL
    bridges-check.py battery <dumpsys battery>...
        the samples, in order, go through the host's four steps (80 %
        discharging, 50 % charging, 100 % on external power, 15 %
        discharging) in their cyclic order, each seen
    bridges-check.py modem <logcat> <crash log> <getprop> <getprop later> [--sim on|off]
        the radio HAL on the runtime's modem: vendor.qemu.vport.modem is
        /dev/vport9p1 (the second console's port 1); vendor.radio-ranchu
        running with the same pid in both captures, started at most once and
        never ended in the log, no tombstone of it, no "is empty" or "Can't
        init the host channel"; gsm.sim.state ABSENT (--sim off, the
        default), LOADED or READY with the virtual SIM (--sim on);
        sys.init.updatable_crashing not set for it; com.android.phone
        neither ANRs nor waits for the radio services (the getprop captures
        as root: the vendor services' init.svc.* are not the shell's)
    bridges-check.py cellular-default <dumpsys connectivity>
        a connected cellular network is the default network
    bridges-check.py cellular --props <getprop> --registry <dumpsys telephony.registry>
                              --addr <ip addr show eth0> --connectivity <dumpsys connectivity>
                              --dns <ping output> --local <HTTP reply> --blob <file>
                              [--external <HTTP reply>] --dial <dumpsys telephony.registry>
                              --radio <logcat -b radio> --sms <service call output>
                              --logcat <logcat> --crash <crash log> --props-before <getprop>
                              [--validated <dumpsys connectivity>] [--captive-mode <settings get output>]
                              [--runtime <runtime.log>]
        the virtual SIM (runtime/README.md, Host bridges): gsm.sim.state
        LOADED (or READY), the SIM's operator 310260 (its name printed:
        the carrier configuration's where it overrides the SIM's), the
        network "Virtual Network" 310260, LTE; telephony.registry's
        service state voice and data IN_SERVICE on "Virtual Network";
        without a Wi-Fi network (the guest's Wi-Fi off, or without the
        access point's uplink) a connected cellular network the default,
        eth0 with 10.0.2.15/24, the name resolved to 10.0.2.2, the host's
        blob whole through 10.0.2.2 (and, with --external, example.com); a
        dial answered by the modem (the radio log's DIAL without an error:
        a simulated call) and, once ended, no call left (mCallState=0); an
        SMS taken
        (the ISms call without an exception, SEND_SMS answered with error
        code 0); the radio HAL the same pid as --props-before and running,
        no tombstone, crash or ANR of it or of com.android.phone;
        cellular-validated: with --validated, the connected cellular
        network VALIDATED (not PARTIAL_CONNECTIVITY) there; with
        --captive-mode the guest's captive_portal_mode 0; with --runtime,
        the runtime's write of it on the fresh data ("android: guest
        setting captive_portal_mode = 0 (the guest's data had none)")
    bridges-check.py calls --telecom <dumpsys telecom> --after N --radio <logcat -b radio>
                           --host <kernel.log> --runtime <runtime.log> --logcat <logcat>
                           --crash <crash log> --props-before <getprop> --props <getprop>
                           --number <dialled number> --emergency <emergency number>
        the calls stage's six calls (runtime/README.md, Host bridges:
        calls): Telecom's records after CallTC@N in order (the dump's own,
        not the earlier dumps Telecom saved after the emergency call; a
        record's last copy), a simulated outgoing call dialling, active,
        disconnected; an incoming one ringing, active, disconnected; an
        unknown caller's ringing and disconnected, never active; a cancelled hand-off dialling and
        disconnected, never active; a connected hand-off dialling, active,
        disconnected; the emergency call disconnected, never active; the
        radio log's call lists with the outgoing call DIALING, ALERTING,
        ACTIVE and the incoming one INCOMING, ACTIVE; the synthetic host's
        two hand-offs of the number (the first cancelled, the second
        connected and ended by the guest) and one of the emergency number
        as an emergency number, and its incoming calls (one from a number,
        one without); the emergency call through Android's emergency path:
        the radio log's EMERGENCY_DIAL request answered without an error
        (and no DIAL error of the emergency number's) and the runtime log's
        modem line of a dial in the HAL's emergency form; no number in the
        runtime log, its line of the calls' plan; the radio HAL the same
        pid as --props-before and running, no tombstone of it or of
        com.android.phone, no death, ANR or crash of com.android.phone, no
        "Can't parse" or "Timeout for" of the HAL
    bridges-check.py uwb <logcat> <crash log> <getprop>
        the UWB stack on the runtime's controller: UwbServiceCore's
        "Initialization success", vendor.uwb_hal running; no UWB enable
        error, no bug report (UwbDiagnostics, bugreportd) and no SIGSYS of
        android-hardware-media-c2-goldfish (a bug report's backtrace kills it)
    bridges-check.py health <logcat> <crash log> <dumpsys window> <getprop>
                            [--busy <proc stats> <proc stats>]
        no tombstone, ANR, crash or ANR dialog, restart loop (a service
        that ended abnormally 3 times) or bug report, but the known ones of
        PLAN items not done yet, which are listed (KNOWN; never a bug
        report); with --busy (two
        captures of "cat /proc/uptime /proc/[0-9]*/stat"), no process that
        ran in both used more than half a CPU between them (a busy loop,
        such as a HAL polling for a device that never comes: 0.57 to 0.98;
        the busiest otherwise, Camera2 with its preview, about 0.25), the
        known ones (KNOWN_BUSY) listed
    bridges-check.py bluetooth-on <dumpsys bluetooth_manager>
        Bluetooth is on (State ON, mEnable true) and crashed 0 times
    bridges-check.py bluetooth-enable <logcat> <getprop>
        the adapter's start (BluetoothAdapterState): each BLE_TURNING_ON to
        BLE_ON and TURNING_ON to ON within the stack's limit (AdapterState's
        start timeouts: 4 s, or 8 s times ro.hw_timeout_multiplier where a
        multiplier is set), with the least margin, and no timeout of the
        adapter's state machine
    bridges-check.py bluetooth-scan <logcat>
        a discovery started (discoveryStateChangeCallback state 1) and
        ended (state 0) at least 10 s later: its inquiry ran to its end
        (12.8 s; the classic inquiry finds nothing)
    bridges-check.py bluetooth-end <dumpsys bluetooth_manager> <logcat> <crash log>
                                   <dumpsys window> <getprop> <runtime.log>
                                   --pids <before> <after>
        still on, crashed 0 times; the HAL and the app the same processes
        as before (pidof of each); no tombstone, FORTIFY abort or init
        restart of a Bluetooth process, no "keeps stopping" or ANR dialog
        of com.android.bluetooth, no Bluetooth service in
        sys.init.updatable_crashing; the guest opened the controller's
        port once and never closed it (runtime.log)
    bridges-check.py bluetooth-counts <runtime.log>
        the controller's counts at the run's end: at least 50 commands
        answered, at most 2 unknown (the vendor capabilities of each
        enable), an inquiry ended with Inquiry Complete
    bridges-check.py ble-probe <am instrument output> --mode scan|gatt [--devices N] [--connectable N]
        the BLE probe's run (tests/bridges/bleprobe, its "INSTRUMENTATION_
        STATUS: step=<step> ..." and "INSTRUMENTATION_RESULT: result=..."
        lines): result ok; scan: its counts at least --devices devices and
        --connectable connectable ones; gatt: every step ok (scan, connect,
        mtu, services, read, long-read, write, write-error, long-write,
        notify, notify-off, disconnect)
    bridges-check.py ble-host <kernel.log> <runtime.log>
        the synthetic host's side of the gatt run (its "van-run-bridges:
        bluetooth: ..." lines): its scan on (active), VAN Pulse asked for and
        connected with its database, Body Sensor Location and the test
        value read, the Control Point written (accepted and refused with
        0x80), the 300 bytes written whole and read back, notifications on,
        at least 3 sent and off, the guest's disconnect; and the runtime's
        lines of the host's scan and connection on and off
    bridges-check.py bluetooth-le-counts <runtime.log>
        the controller's LE counts at the run's end: a scan, at least 10
        reports, a connection, at least 10 ATT requests (8 to the host, an
        error), 3 notifications and 10 ACL packets in
    bridges-check.py audio-out <probe output> <speaker lines> [--flinger <dumpsys>] [--logcat <log>]
        the guest probe's AAudio playback (its line "probe: play rate R
        channels C frames F xruns X result T") played at least 3 s of
        frames without an error, and the synthetic host's speaker (its
        lines "van-run-bridges: audio: speaker at T s: R Hz, N frames, rms
        V, F at 1000 Hz, S silent, K of W windows tonal") had at least 50
        tonal 20 ms windows (1 s) of the 1 kHz tone (rms at least 30: the
        guest's media volume scales it; the guest's own glitches, on a
        loaded host, break up the rest); with --flinger, dumpsys
        media.audio_flinger has an output
        thread on AUDIO_DEVICE_OUT_SPEAKER out of standby; with --logcat,
        the audio HAL never fell back (no NullSink, no tone source, no
        failed pcm_open or pcm_prepare)
    bridges-check.py audio-in <probe output> [--flinger <dumpsys>] [--logcat <log>] [--host <kernel.log>]
        the guest probe's AAudio capture (its line "probe: record rate R
        channels C frames F rms V tone1k F windows W tonal K xruns X result
        T") recorded at least 3 s, its RMS at least 1000 (the host's tone,
        a quarter of full scale, has 5792) and at least 50 tonal 20 ms
        windows (1 s) of it;
        with --flinger, an input thread on AUDIO_DEVICE_IN_BUILTIN_MIC out
        of standby; --logcat as above; with --host, the synthetic host's
        microphone stream was on ("van-run-bridges: audio in on")
    bridges-check.py wifi --status <cmd wifi status> --addr <ip addr show wlan0>
                          --connectivity <dumpsys connectivity> --dns <ping output> [--dns-want A]
                          --local <HTTP reply> --blob <file> [--external <HTTP reply>]
                          [--want-validated] [--captive-mode <settings get output>]
        the Wi-Fi connected to "AndroidWifi" with 10.0.2.16/24 on wlan0, its
        network connected and the default one (dumpsys connectivity), a
        name resolved (the ping's "PING name (address)" line; with
        --dns-want, that address), the local reply an HTTP 200 whose body is
        the blob, the external one (when given) an HTTP 200 or a redirect;
        whether Android validated the network (VALIDATED), checked with
        --want-validated (wifi-validated), and with --captive-mode the
        guest's captive_portal_mode 0 (wifi-validated)
    bridges-check.py validated [--cellular] <dumpsys connectivity>
        exit status 0 when a connected Wi-Fi network (with --cellular, a
        cellular one) has VALIDATED, else 1 (quiet: the boot test's wait)
    bridges-check.py offs <runtime.log> [--at-end <what>]...
        the first run ended (its runtime's "stopped"), every host camera,
        location and sensor it turned on was off by then (by the guest, or
        by the runtime at the run's end), it turned the camera and location
        on, and each --at-end ("camera 0", "location", "sensor 7",
        "vibration") was turned off by the runtime at the run's end
    bridges-check.py evdev <getevent -pl> <name>
        the event device of the input device with that name
    bridges-check.py ime <dumpsys input_method> (--shown | --hidden) [--ime <package>]
        the focused field asked for the input method (the manager's
        mInputShown=true) and the input method's own state (its section
        "Input method service state for <package>..."; default LatinIME's,
        com.android.inputmethod.latin): --shown, its window visible
        (mWindowVisible=true) with its input view shown
        (mIsInputViewShown=true); --hidden, not both (Android hides the
        input view while a hardware keyboard is there and
        show_ime_with_hard_keyboard is off)
    bridges-check.py imekey <dumpsys window windows> [--column F] [--row F]
        "x y" in the input method's window (its touchable region): the
        fraction --column (default 0.5) of its width and --row (default
        0.47, LatinIME's second key row, under its suggestion strip) of its
        height: LatinIME's "g" on its qwerty layout
    bridges-check.py setting <dumpsys settings> <name> --value V [--by P | --not-by P]
        Settings.Secure's line of that setting (dumpsys settings, "name:<n>
        pkg:<p> value:<v> default:<d> ..."): its value V, and with --by,
        written last by the package P (SettingsProvider's record of the
        writer: the runtime's writes go through the guest's shell,
        com.android.shell), with --not-by by another package
    bridges-check.py vibrate <dumpsys vibrator_manager> <host lines> <guest-probe light> <getevent>
                             --zone +HHMM [--before <host lines>] [--year Y] [--duration MS]
                             [--count N] [--within MS] [--amplitude A]
        the synthetic host's vibrate() calls after --before's ("van-run-bridges:
        vibrate <ms> ms, amplitude <a>, marker <m>, at <t> ms"): --count
        (default 3) of --duration ms (default 300) at an amplitude of 1..255
        (with --amplitude, that one);
        as many rumble plays on the keyboard's event device (getevent); as many
        of VibratorManagerService's records whose reason is van-bridges-test
        forwarded to the input devices as a Step of that duration (their time,
        "MM-dd HH:mm:ss.SSS", in the guest's zone --zone); and each call's
        marker at the guest's light sensor (guest-probe light: the guest's
        realtime) at most --within ms (default 100) after the service's record
        it served: the host's call, in the guest's own clock
    bridges-check.py ime-frame <dumpsys window>
        the soft keyboard's area: the IME's window (InputMethod) shown
        (mViewVisibility=0x0) with a touchable region at least 200 pixels
        high and wide, whose bounds it prints, "left top right bottom" (the
        window's frame is the whole screen below the status bar; the region
        is LatinIME's keys and suggestion strip; the hidden keyboard of a
        hardware keyboard is a thin bar)
    bridges-check.py keyboard-haptics <dumpsys vibrator_manager> <host lines> --before <host lines>
                                      [--count N] [--duration MS]
        LatinIME's key presses as the haptics overlay makes them: at least
        --count (default 4) of VibratorManagerService's records of
        com.android.inputmethod.latin forwarded to the input devices as a
        Step of --duration ms (default 12), and as many of the synthetic
        host's vibrate() calls of that duration after --before's, at an
        amplitude of 1..255; LatinIME's prebaked clicks (its key presses
        without the overlay) are counted and named
    bridges-check.py ime-writes <dumpsys settings> --since EPOCH --now EPOCH --uptime S --zone +HHMM
                                [--history-records-selection [--history-before VALUE]]
        Android's input method settings (each Settings.Secure name with
        "input_method" in it: the default and the enabled input methods,
        the subtypes and their history) not written from --since on (the
        guest's seconds since the epoch): the secure table's historical
        operations have no insert, update, delete or reset of one at or
        after it, and reach back before it (SettingsProvider keeps only
        the latest operations); the earlier writes (the first boot's) are
        named. The history's times have no zone: system_server's at its
        start, which on a first boot is UTC while the guest's (--zone,
        date +%z) is set later; they are taken in UTC or --zone, whichever
        puts every one of them between the boot (--now less --uptime, the
        guest's /proc/uptime) and --now, each within 120 s; where both do,
        a write after --since in either fails. --history-records-selection
        (API 33): updates of the input method subtype history alone pass
        where the history is the value before --since (--history-before,
        read before the overlay's APK was written; without it the fresh
        data's "<the default input method>;-1") or that fresh value became
        the selection alone, "<the default input method>;<its selected
        subtype>" (Android 13's InputMethodManagerService records the
        selection, unchanged, in the history at any package change, an
        identity compare of the subtype it parses anew; 14 compares with
        equals); any other history fails
    bridges-check.py notification <kernel.log> <kind> [--key K] [--field NAME=VALUE]... [--after N]
        the synthetic host's notification() calls (its lines "van-run-bridges:
        notification: <json>"), from the call after the first N on: one of
        that kind (posted, removed, synced, opened, state) with that key
        and each field at that value (NAME<=N and NAME>=N: a number at
        most or at least N; NAME^=PREFIX: a value that begins so, such as
        an avatar's "png 96x96"); prints it
    bridges-check.py notification-value <kernel.log> <kind> --key K --name NAME
        the field NAME of the host's last call of that kind and key
        (nothing printed, and a failure, without one)
    bridges-check.py notification-count <kernel.log>
        how many notification() calls the host had (for a later --after)
    bridges-check.py png <width> <height>
        a PNG of that size (opaque 32-pixel blocks) as base64 on one line, for
        cmd notification post's data:base64, icons
    bridges-check.py listener <dumpsys notification lines> --allowed yes|no --user-set yes|no
        the notification helper's listener among the notification
        service's allowed listeners of user 0 (the primary list, ':' apart;
        the full or the short form of the component), and among user 0's
        user-set ones, as asked; a dump without the listeners' lines fails
    bridges-check.py recents <dumpsys activity recents> --absent PACKAGE
        Recents as the launcher lists them (its "Visible recent tasks"
        block, not the raw list, which has the excluded tasks too): no task
        of PACKAGE among them
    bridges-check.py launcher <uiautomator.xml>... --present LABEL --absent LABEL
        the launcher's screens: --present (a launcher icon's label) on one
        of them at least, so they are the app list, and --absent on none
"""
from __future__ import annotations

import argparse
import base64
import datetime
import importlib.util
import json
import math
import re
import struct
import sys
import zlib
from pathlib import Path
from xml.etree import ElementTree

HERE = Path(__file__).resolve().parent

# The host's values (tests/bridges/test_host.cpp)
G = 9.81
GYRO_Z = 2 * math.pi / 20
MAGNETIC = (22.0, -5.0, -40.0)
PRESSURE = 1000.5
BARS = {
    "white": (255, 255, 255),
    "yellow": (255, 255, 0),
    "cyan": (0, 255, 255),
    "green": (0, 255, 0),
    "magenta": (255, 0, 255),
    "red": (255, 0, 0),
    "blue": (0, 0, 255),
}
BATTERY_STEPS = [(80, "3", "false"), (50, "2", "true"), (100, "5", "true"), (15, "3", "false")]

# Failures of the stock image on this board that belong to PLAN items not
# done yet: listed, not failed
KNOWN_CRASHES = {
    # its seccomp policy's SIGSYS when a native-stack dump (an ANR's, a bug
    # report's) asks it for a backtrace
    "android-hardware-media-c2-goldfish": "C2SYS",
}
KNOWN_ANRS: dict[str, str] = {}
KNOWN_LOOPS: dict[str, str] = {}
KNOWN_DIALOGS: dict[str, str] = {}
# Processes allowed to keep a CPU busy
KNOWN_BUSY: dict[str, str] = {}
BUSY_CPU = 0.5
CLK_TCK = 100  # USER_HZ: /proc's clock ticks


class Usage(Exception):
    pass


def read_text(path: str) -> str:
    try:
        with open(path, encoding="utf-8", errors="replace") as f:
            return f.read()
    except OSError as e:
        raise Usage(f"{path}: {e}") from e


def say(msg: str) -> None:
    print(f"bridges-check: {msg}", flush=True)


# ---- ui ----

BOUNDS = re.compile(r"\[(\d+),(\d+)\]\[(\d+),(\d+)\]")


def check_ui(path: str, what: str, nav_top: int) -> int:
    try:
        root = ElementTree.fromstring(read_text(path))
    except ElementTree.ParseError as e:
        raise Usage(f"{path}: {e}") from e
    if not nav_top:
        for node in root.iter("node"):
            m = BOUNDS.fullmatch(node.get("bounds", ""))
            if node.get("resource-id") == "android:id/navigationBarBackground" and m:
                nav_top = int(m.group(2))
    for node in root.iter("node"):
        if what not in (node.get("resource-id"), node.get("text")):
            continue
        m = BOUNDS.fullmatch(node.get("bounds", ""))
        if not m:
            continue
        x0, y0, x1, y1 = (int(v) for v in m.groups())
        if nav_top:
            y1 = min(y1, nav_top)
        if x1 <= x0 or y1 <= y0:
            continue
        print(f"{(x0 + x1) // 2} {(y0 + y1) // 2}")
        return 0
    return 1


# ---- camera ----

def check_providers(path: str, ranchu: str, google: str) -> int:
    text = read_text(path)
    found = {}
    # an AIDL provider as <descriptor>/<instance>-<id>, a HIDL one (API 33's
    # ranchu provider) as <instance>-<id>
    for m in re.finditer(r"== Camera Provider HAL (?:\S*?ICameraProvider/)?(\S+?)-\d+ \(.*?\) static info: "
                         r"(\d+) devices", text):
        found[m.group(1)] = int(m.group(2))
    say(f"camera providers: {found}")
    ok = found.get(ranchu) == 1 and found.get(google) == 0
    if not ok:
        say(f"FAIL: want {ranchu} 1 device and {google} 0, the dumpsys has {found}")
    return 0 if ok else 1


def load_png(path: str):
    spec = importlib.util.spec_from_file_location("png_compare", HERE.parent / "png-compare.py")
    assert spec and spec.loader
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    try:
        w, h, ch, data = mod.read_png(path)
    except (OSError, mod.PngError) as e:
        raise Usage(str(e)) from e
    return w, h, [tuple(data[i:i + 3]) for i in range(0, w * h * ch, ch)]


def count_bars(pixels, tolerance: int) -> dict[str, int]:
    counts = dict.fromkeys(BARS, 0)
    for p in pixels:
        for name, want in BARS.items():
            if all(abs(p[c] - want[c]) <= tolerance for c in range(3)):
                counts[name] += 1
                break
    return counts


def check_bars(path: str, tolerance: int, min_pixels: int) -> int:
    w, h, pixels = load_png(path)
    counts = count_bars(pixels, tolerance)
    say(f"bars in {w}x{h} (within {tolerance}): " + ", ".join(f"{k} {v}" for k, v in counts.items()))
    short = [k for k, v in counts.items() if v < min_pixels]
    if short:
        say(f"FAIL: fewer than {min_pixels} pixels of {', '.join(short)}")
        return 1
    return 0


STREAM = re.compile(r"Consumer name: (\S+).*?Frames produced: (\d+), last timestamp: (\d+) ns", re.S)


def preview_stream(path: str) -> tuple[int, int]:
    for m in STREAM.finditer(read_text(path)):
        if m.group(1).startswith("SurfaceTexture"):
            return int(m.group(2)), int(m.group(3))
    raise Usage(f"{path}: no SurfaceTexture stream")


HOST_COUNTS = re.compile(r"camera 0 counts at ([\d.]+) s: pushed (\d+), read (\d+), new (\d+)")


def host_counts(path: str) -> tuple[float, int, int, int]:
    m = None
    for m in HOST_COUNTS.finditer(read_text(path)):
        pass
    if not m:
        raise Usage(f"{path}: no host camera counts")
    return float(m.group(1)), int(m.group(2)), int(m.group(3)), int(m.group(4))


def check_fps(a: str, b: str, minimum: float, host: list[str] | None) -> int:
    n0, t0 = preview_stream(a)
    n1, t1 = preview_stream(b)
    if t1 <= t0:
        say(f"FAIL: no preview frame between the captures ({n0} then {n1})")
        return 1
    fps = (n1 - n0) / ((t1 - t0) / 1e9)
    say(f"preview: {n1 - n0} frames in {(t1 - t0) / 1e9:.1f} s: {fps:.1f} a second")
    rc = 0
    if fps < minimum:
        say(f"FAIL: fewer than {minimum:g} frames a second")
        rc = 1
    if host:
        h0, h1 = host_counts(host[0]), host_counts(host[1])
        dt = h1[0] - h0[0]
        if dt <= 0 or h1[3] < h0[3]:
            say(f"FAIL: no host counts between the captures (at {h0[0]} then {h1[0]} s; the camera started again?)")
            return 1
        new = (h1[3] - h0[3]) / dt
        say(f"host camera: {h1[1] - h0[1]} frames pushed, {h1[2] - h0[2]} read, {h1[3] - h0[3]} of them new in "
            f"{dt:.1f} s: {new:.1f} new a second")
        if new < minimum:
            say(f"FAIL: fewer than {minimum:g} of the host's frames a second reached the guest")
            rc = 1
    return rc


def dms(value) -> float:
    d, m, s = (float(v) for v in value)
    return d + m / 60 + s / 3600


def check_photo(path: str, lat: float | None, lon: float | None) -> int:
    try:
        from PIL import Image  # noqa: PLC0415 (the photo check only)
    except ImportError:
        say("FAIL: the photo check needs Pillow (python3 -c 'import PIL')")
        return 1
    try:
        im = Image.open(path)
        im.load()
    except OSError as e:
        raise Usage(f"{path}: {e}") from e
    luma = list(im.convert("L").getdata())
    lo, hi = min(luma), max(luma)
    counts = count_bars(list(im.convert("RGB").getdata()), 8)
    say(f"photo {im.size[0]}x{im.size[1]}: luma {lo}..{hi}; bars (within 8): " +
        ", ".join(f"{k} {v}" for k, v in counts.items()))
    rc = 0
    if lo > 4 or hi < 251:
        say(f"FAIL: luma {lo}..{hi}, not full range (0..255)")
        rc = 1
    short = [k for k, v in counts.items() if v < 1000]
    if short:
        say(f"FAIL: fewer than 1000 pixels of {', '.join(short)}")
        rc = 1
    if lat is not None and lon is not None:
        gps = im.getexif().get_ifd(0x8825)
        if 2 in gps and 4 in gps:
            plat = dms(gps[2]) * (-1 if gps.get(1) == "S" else 1)
            plon = dms(gps[4]) * (-1 if gps.get(3) == "W" else 1)
            say(f"photo position {plat:.6f}, {plon:.6f}")
            if abs(plat - lat) > 1e-4 or abs(plon - lon) > 1e-4:
                say(f"FAIL: the photo's position is not the fix {lat}, {lon}")
                rc = 1
        else:
            say(f"FAIL: the photo has no position in its EXIF (want the fix {lat}, {lon})")
            rc = 1
    return rc


# ---- sensors ----

def recent_events(text: str) -> dict[str, list[list[float]]]:
    """'Recent Sensor events' of dumpsys sensorservice: name -> values"""
    out: dict[str, list[list[float]]] = {}
    section = text.split("Recent Sensor events:", 1)
    if len(section) < 2:
        return out
    name = None
    for line in section[1].splitlines():
        head = re.match(r"^(\S.*?): last \d+ events", line)
        if head:
            name = head.group(1)
            out[name] = []
            continue
        ev = re.match(r"^\s+\d+ \(ts=[^)]*\) (.*)$", line)
        if ev and name:
            out[name].append([float(v) for v in ev.group(1).split(",") if v.strip()])
            continue
        if line and not line[0].isspace():
            break
    return out


def probe_lines(text: str) -> dict[int, tuple[int, list[float]]]:
    out = {}
    for m in re.finditer(r"^probe: type (\d+) events (\d+) last (\S+) (\S+) (\S+)", text, re.M):
        out[int(m.group(1))] = (int(m.group(2)), [float(m.group(i)) for i in (3, 4, 5)])
    return out


def near(a: float, b: float, eps: float) -> bool:
    return abs(a - b) <= eps


SENSORS = [
    # name in the dumpsys, probe type, check of one event's values (to
    # eps: the dumpsys prints 2 decimals, the probe 4)
    ("Goldfish 3-axis Accelerometer", 1,
     lambda v, eps: len(v) >= 3 and near(math.hypot(v[0], v[1]), G, 0.05) and near(v[2], 0, eps)),
    ("Goldfish 3-axis Gyroscope", 4,
     lambda v, eps: len(v) >= 3 and near(v[0], 0, eps) and near(v[1], 0, eps) and near(v[2], GYRO_Z, eps)),
    ("Goldfish 3-axis Magnetic field sensor", 2,
     lambda v, eps: len(v) >= 3 and all(near(v[i], MAGNETIC[i], eps) for i in range(3))),
    ("Goldfish Pressure sensor", 6, lambda v, eps: len(v) >= 1 and near(v[0], PRESSURE, eps)),
]
DUMPSYS_EPS = 0.006
PROBE_EPS = 0.001


def check_sensors(dumpsys: str, probe: str) -> int:
    events = recent_events(read_text(dumpsys))
    probed = probe_lines(read_text(probe))
    rc = 0
    for name, kind, ok in SENSORS:
        evs = events.get(name, [])
        good = [v for v in evs if ok(v, DUMPSYS_EPS)]
        n, last = probed.get(kind, (0, []))
        say(f"{name}: {len(good)} of {len(evs)} recent events with the host's values, last "
            f"{evs[-1] if evs else None}; probe {n} events, last {last}")
        if not evs or len(good) != len(evs):
            say(f"FAIL: {name}: the guest's recent events are not all the host's")
            rc = 1
        if not n or not ok(last, PROBE_EPS):
            say(f"FAIL: {name}: the probe did not read the host's values")
            rc = 1
    # the gravity turns: not one value
    accel = events.get(SENSORS[0][0], [])
    if len({(round(v[0], 2), round(v[1], 2)) for v in accel}) < 2:
        say("FAIL: the acceleration does not turn")
        rc = 1
    return rc


# ---- location ----

def check_location(path: str, lat: float, lon: float) -> int:
    text = read_text(path)
    # the gps provider's block: its request and listeners, then its last location
    at = text.find("gps provider:\n")
    m = re.match(r"last location=Location\[gps (-?[\d.]+),(-?[\d.]+)",
                 re.search(r"last location=.*", text[at:]).group(0)) if at >= 0 and "last location=" in text[at:] else None
    received = len(re.findall(r"gps provider received location", text))
    if not m:
        say(f"FAIL: the gps provider has no last location ({received} received)")
        return 1
    plat, plon = float(m.group(1)), float(m.group(2))
    say(f"gps provider: last location {plat}, {plon}; {received} received from the GNSS HAL in the log")
    if abs(plat - lat) > 1e-5 or abs(plon - lon) > 1e-5:
        say(f"FAIL: not the fix {lat}, {lon}")
        return 1
    return 0


# ---- battery ----

def battery_state(text: str):
    level = re.search(r"^\s*level: (\d+)", text, re.M)
    status = re.search(r"^\s*status: (\d+)", text, re.M)
    ac = re.search(r"^\s*AC powered: (\w+)", text, re.M)
    if not (level and status and ac):
        return None
    return int(level.group(1)), status.group(1), ac.group(1)


def check_battery(paths: list[str]) -> int:
    states = []
    for p in paths:
        s = battery_state(read_text(p))
        if s and (not states or states[-1] != s):
            states.append(s)
    say(f"battery states in order: {states}")
    # the guest's own state (boot.json's) only before the host's first step
    first = next((i for i, s in enumerate(states) if s in BATTERY_STEPS), len(states))
    seen = states[first:]
    others = [s for s in seen if s not in BATTERY_STEPS]
    if others:
        say(f"FAIL: states that are not the host's after its first step: {others}")
        return 1
    for a, b in zip(seen, seen[1:]):
        if BATTERY_STEPS.index(b) != (BATTERY_STEPS.index(a) + 1) % len(BATTERY_STEPS):
            say(f"FAIL: {b} after {a}: not the host's order")
            return 1
    missing = [s for s in BATTERY_STEPS if s not in seen]
    if missing:
        say(f"FAIL: never seen: {missing}")
        return 1
    return 0


# ---- the modem and UWB ports ----

def getprops(text: str) -> dict[str, str]:
    return dict(re.findall(r"^\[([^\]]+)\]: \[([^\]]*)\]", text, re.M))


def tombstones(text: str, cmdline: str) -> int:
    """debuggerd's Cmdline lines of a process (the same line in the crash
    log and the log counted once)"""
    return len({m.group(0) for m in re.finditer(r"^.*F DEBUG\s*: Cmdline: " + re.escape(cmdline) + r"(?:\s.*)?$",
                                                  text, re.M)})


RADIO = "vendor.radio-ranchu"


def check_modem(logcat: str, crash: str, props0: str, props1: str, sim: str = "off") -> int:
    log = read_text(logcat)
    p0, p1 = getprops(read_text(props0)), getprops(read_text(props1))
    problems: list[str] = []
    port = p1.get("vendor.qemu.vport.modem", "")
    if port != "/dev/vport9p1":
        problems.append(f"vendor.qemu.vport.modem is {port!r}, not /dev/vport9p1")
    for when, p in (("first", p0), ("second", p1)):
        if p.get(f"init.svc.{RADIO}") != "running":
            problems.append(f"{RADIO} is {p.get(f'init.svc.{RADIO}', '')!r} at the {when} capture")
    pid0, pid1 = p0.get(f"init.svc_debug_pid.{RADIO}", ""), p1.get(f"init.svc_debug_pid.{RADIO}", "")
    if not pid0 or pid0 != pid1:
        problems.append(f"{RADIO}'s pid {pid0!r}, then {pid1!r}")
    starts = len(re.findall(r"init\s*: starting service '" + re.escape(RADIO) + "'", log))
    if starts > 1:
        problems.append(f"{RADIO} started x{starts}")
    ends = len(re.findall(r"init\s*: Service '" + re.escape(RADIO) + r"' \(pid \d+\) (?:exited|received)", log))
    if ends:
        problems.append(f"{RADIO} ended x{ends}")
    n = tombstones(read_text(crash) + "\n" + log, "/vendor/bin/hw/android.hardware.radio-service.ranchu")
    if n:
        problems.append(f"tombstones of the radio HAL x{n}")
    for what in ("'vendor.qemu.vport.modem' is empty", "Can't init the host channel"):
        if log.count(what):
            problems.append(f"{what!r} x{log.count(what)}")
    want = ("LOADED", "READY") if sim == "on" else ("ABSENT",)
    sim = p1.get("gsm.sim.state", "")
    if sim not in want:
        problems.append(f"gsm.sim.state is {sim!r}, not {' or '.join(want)}")
    # (another HAL's crash loop, Bluetooth's without a controller, sets it too)
    crashing = p1.get("sys.init.updatable_crashing_process_name", "")
    if p1.get("sys.init.updatable_crashing", "") and crashing == RADIO:
        problems.append(f"sys.init.updatable_crashing {p1['sys.init.updatable_crashing']} ({crashing})")
    anrs = len(re.findall(r"ActivityManager: ANR in com\.android\.phone\b", log))
    if anrs:
        problems.append(f"ANR com.android.phone x{anrs}")
    waits = len(re.findall(r"Waited one second for android\.hardware\.radio\.", log))
    if waits:
        problems.append(f"waits for the radio services x{waits}")
    for p in problems:
        say(f"FAIL: {p}")
    if problems:
        return 1
    say(f"modem: {port}; {RADIO} running as pid {pid1} (starts in the log: {starts}); gsm.sim.state {sim}")
    return 0


def cellular_networks(text: str) -> tuple[str | None, list[str]]:
    """The default network's id and the dumpsys lines of cellular networks
    (NetworkAgentInfo with ni{MOBILE ...} or Transports: CELLULAR)."""
    m = re.search(r"^\s*Active default network: (\S+)", text, re.M)
    lines = [line for line in text.splitlines()
             if "NetworkAgentInfo{" in line and ("ni{MOBILE" in line or "Transports: CELLULAR" in line)]
    return (m.group(1) if m else None), lines


def cellular_default(text: str) -> tuple[str | None, str | None]:
    """The default network's id and that of the connected cellular network
    (None when there is none)"""
    default, nets = cellular_networks(text)
    for net in nets:
        if "CONNECTED" in net:
            m = re.search(r"network\{(\d+)\}", net)
            return default, m.group(1) if m else "?"
    return default, None


def check_cellular_default(path: str) -> int:
    default, nid = cellular_default(read_text(path))
    if nid is None:
        say("FAIL: no connected cellular network")
        return 1
    if default != nid:
        say(f"FAIL: the default network is {default}, not the cellular {nid}")
        return 1
    say(f"cellular: the cellular network {nid} is the default network")
    return 0


VIRTUAL_NETWORK = "Virtual Network"
VIRTUAL_PLMN = "310260"


def check_cellular(a) -> int:
    problems: list[str] = []
    found: list[str] = []
    props = getprops(read_text(a.props))
    sim = props.get("gsm.sim.state", "")
    if sim not in ("LOADED", "READY"):
        problems.append(f"gsm.sim.state is {sim!r}, not LOADED")
    # (the SIM's operator name is the carrier configuration's where it
    # overrides the SIM's: 310260's, T-Mobile US's, does)
    for name, want in (("gsm.sim.operator.numeric", VIRTUAL_PLMN), ("gsm.operator.alpha", VIRTUAL_NETWORK),
                       ("gsm.operator.numeric", VIRTUAL_PLMN), ("gsm.network.type", "LTE")):
        if props.get(name, "") != want:
            problems.append(f"{name} is {props.get(name, '')!r}, not {want!r}")
    found.append(f"SIM {sim}, {props.get('gsm.sim.operator.alpha', '')!r} on {props.get('gsm.operator.alpha', '')!r} "
                 f"({props.get('gsm.operator.numeric', '')}, {props.get('gsm.network.type', '')})")
    registry = read_text(a.registry)
    if "mServiceState={mVoiceRegState=0(IN_SERVICE), mDataRegState=0(IN_SERVICE)" not in registry:
        m = re.search(r"mServiceState=\{[^,]*, [^,]*", registry)
        problems.append(f"telephony.registry: not in service ({m.group(0) if m else 'no mServiceState'})")
    elif f"mOperatorAlphaLong={VIRTUAL_NETWORK}," not in registry:
        problems.append(f"telephony.registry: the operator is not {VIRTUAL_NETWORK!r}")
    else:
        found.append("voice and data in service (telephony.registry)")
    addr = read_text(a.addr)
    if re.search(r"inet 10\.0\.2\.15/24\b", addr):
        found.append("eth0 10.0.2.15/24")
    else:
        problems.append(f"eth0 has no 10.0.2.15/24: {addr.strip()[:200]!r}")
    default, nid = cellular_default(read_text(a.connectivity))
    if nid is None:
        problems.append("dumpsys connectivity has no connected cellular network")
    elif default != nid:
        problems.append(f"the default network is {default}, not the cellular {nid}")
    else:
        found.append(f"the cellular network {nid} the default (no Wi-Fi network)")
    ping = read_text(a.dns)
    m = re.search(r"^PING (\S+) \((\d+\.\d+\.\d+\.\d+)\)", ping, re.M)
    if not m or m.group(2) != "10.0.2.2":
        problems.append(f"the name did not resolve to 10.0.2.2: {ping.strip()[:200]!r}")
    else:
        found.append(f"DNS: {m.group(1)} is {m.group(2)}")
    try:
        with open(a.local, "rb") as f:
            local = f.read()
        with open(a.blob, "rb") as f:
            blob = f.read()
        ext = None
        if a.external:
            with open(a.external, "rb") as f:
                ext = f.read()
    except OSError as e:
        raise Usage(str(e)) from e
    code, body = http_reply(local)
    if code == 200 and body == blob:
        found.append(f"HTTP from the host through 10.0.2.2: 200, {len(body)} bytes, equal")
    else:
        problems.append(f"HTTP from the host through 10.0.2.2: status {code}, {len(body)} of {len(blob)} bytes")
    if ext is not None:
        code, body = http_reply(ext)
        if code == 200 or 300 <= code < 400:
            found.append(f"HTTP from the internet (example.com by name): {code}, {len(body)} bytes")
        else:
            problems.append(f"HTTP from the internet: status {code} ({len(ext)} bytes)")
    radio = read_text(a.radio)
    # the dial: a simulated call (the calls stage follows it), answered
    # without an error, none left after the guest's end
    dials = re.findall(r"\]< DIAL(?: error: com\.android\.internal\.telephony\.CommandException: (\w+))?", radio)
    if not dials:
        problems.append("the radio log has no answered DIAL")
    elif any(d for d in dials):
        problems.append(f"a DIAL refused with {[d for d in dials if d]}")
    calls = re.findall(r"mCallState=(\d+)", read_text(a.dial))
    if not calls or any(c != "0" for c in calls):
        problems.append(f"a call left after the dial (mCallState {calls})")
    if dials and not any(dials) and calls and all(c == "0" for c in calls):
        found.append("dial: a simulated call, ended, no call left")
    sms = read_text(a.sms)
    if not re.search(r"Result: Parcel\(\s*00000000\s", sms):
        problems.append(f"the ISms call failed: {sms.strip()[:200]!r}")
    sent = re.findall(r"< SEND_SMS \{ mMessageRef = (\d+), mErrorCode = (-?\d+)", radio)
    if not sent:
        problems.append("the radio log has no answered SEND_SMS")
    elif any(err != "0" for _, err in sent):
        problems.append(f"SEND_SMS answered with errors {sent}")
    else:
        found.append(f"SMS: taken (message ref {sent[-1][0]})")
    before = getprops(read_text(a.props_before))
    pid0, pid1 = before.get(f"init.svc_debug_pid.{RADIO}", ""), props.get(f"init.svc_debug_pid.{RADIO}", "")
    if props.get(f"init.svc.{RADIO}") != "running" or not pid0 or pid0 != pid1:
        problems.append(f"{RADIO} {props.get(f'init.svc.{RADIO}', '')!r}, pid {pid0!r} then {pid1!r}")
    log = read_text(a.logcat)
    crash = read_text(a.crash)
    n = tombstones(crash + "\n" + log, "/vendor/bin/hw/android.hardware.radio-service.ranchu")
    if n:
        problems.append(f"tombstones of the radio HAL x{n}")
    n = tombstones(crash + "\n" + log, "com.android.phone")
    if n:
        problems.append(f"tombstones of com.android.phone x{n}")
    for proc in ("com.android.phone",):
        dead = len(re.findall(r"ActivityManager: Process " + re.escape(proc) + r" \(pid \d+\) has died", log))
        anrs = len(re.findall(r"ActivityManager: ANR in " + re.escape(proc) + r"\b", log))
        if dead or anrs:
            problems.append(f"{proc}: died x{dead}, ANR x{anrs}")
    if re.search(r"Process: com\.android\.phone\b", crash):
        problems.append("the crash log has a crash of com.android.phone")
    # cellular-validated: Android's validation off (the runtime's
    # captive_portal_mode 0 for the host's network), so the mobile data
    # validates whether or not Google answers
    if a.validated:
        nets = [n for n in cellular_networks(read_text(a.validated))[1] if "CONNECTED" in n]
        if not nets:
            problems.append("cellular-validated: no connected cellular network")
        elif "VALIDATED" in capabilities(nets[0]):
            found.append("cellular-validated: the cellular network VALIDATED")
        else:
            caps = capabilities(nets[0])
            extra = " (PARTIAL_CONNECTIVITY)" if "PARTIAL_CONNECTIVITY" in caps else ""
            problems.append(f"cellular-validated: the cellular network is not VALIDATED{extra}")
    if a.captive_mode:
        mode = read_text(a.captive_mode).strip()
        if mode == "0":
            found.append("cellular-validated: the guest's captive_portal_mode is 0")
        else:
            problems.append(f"cellular-validated: the guest's captive_portal_mode is {mode[:40]!r}, not 0")
    if a.runtime:
        line = "android: guest setting captive_portal_mode = 0 (the guest's data had none)"
        if re.search(r"^van-rt: " + re.escape(line) + "$", read_text(a.runtime), re.M):
            found.append("cellular-validated: the runtime wrote captive_portal_mode 0 (the guest's data had none)")
        else:
            problems.append("cellular-validated: the runtime did not write captive_portal_mode 0 on the fresh data")
    for p in problems:
        say(f"FAIL: {p}")
    if problems:
        return 1
    for f in found:
        say(f"cellular: {f}")
    say(f"cellular: {RADIO} pid {pid1} since the first capture")
    return 0


def telecom_records(text: str) -> list[dict]:
    """dumpsys telecom's call records (Historical Events): each CallTC@<n>
    with its direction (MO, MT) and its events in order, a disconnect's
    cause code; one per number (its last record: the dump's own list comes
    after any copy), in the numbers' order. The earlier dumps Telecom keeps
    after an emergency call (EmergencyCallDiagnosticLogger's "PERSISTED
    DIAGNOSTIC DATA FROM DROP BOX", each with Historical Events of its own
    that end where the saved copy was cut) are left out: the block ends at
    its END OF line or at a line indented less than its header"""
    records: dict[int, dict] = {}
    cur: dict | None = None
    saved: int | None = None  # the saved dumps' header's indentation, in that block
    for line in text.splitlines():
        indent = len(line) - len(line.lstrip())
        if saved is not None:
            if line.strip() == "END OF PERSISTED DIAGNOSTIC DATA FROM DROP BOX":
                saved = None
                continue
            if not line.strip() or indent >= saved:
                continue
            saved = None
        if line.strip() == "PERSISTED DIAGNOSTIC DATA FROM DROP BOX":
            saved, cur = indent, None
            continue
        m = re.match(r"\s*CallTC@(\d+) \[[^]]*\]\((MO|MT) - ", line)
        if m:
            cur = {"n": int(m.group(1)), "dir": m.group(2), "events": [], "code": None}
            records[cur["n"]] = cur
            continue
        if cur is None:
            continue
        m = re.match(r"\s*\d\d:\d\d:\d\d\.\d+ - ([A-Z_]+)\b", line)
        if m:
            cur["events"].append(m.group(1))
            if m.group(1) == "SET_DISCONNECTED":
                c = re.search(r"Code: \((\w+)\)", line)
                cur["code"] = c.group(1) if c else None
        elif re.match(r"\S", line):
            cur = None
    return sorted(records.values(), key=lambda r: r["n"])


def radio_call_states(text: str) -> list[list[str]]:
    """The call lists of RILJ's GET_CURRENT_CALLS answers, in order: each
    call's state ("DIALING", "ALERTING", ...) with its direction (mo, mt)"""
    lists: list[list[str]] = []
    for line in text.splitlines():
        if "< GET_CURRENT_CALLS" not in line:
            continue
        lists.append([f"{s}/{d}" for s, d in re.findall(r"id=\d+,([A-Z]+),toa=\d+,\w+,(mo|mt),", line)])
    return lists


def check_calls(a) -> int:
    problems: list[str] = []
    found: list[str] = []
    # Telecom: the stage's six calls after --after, in order
    recs = [r for r in telecom_records(read_text(a.telecom)) if r["n"] > a.after]
    want = [
        ("the simulated outgoing call", "MO", ["SET_DIALING", "SET_ACTIVE", "SET_DISCONNECTED"], True),
        ("the simulated incoming call", "MT", ["SET_RINGING", "SET_ACTIVE", "SET_DISCONNECTED"], True),
        ("the unknown caller's call, rejected", "MT", ["SET_RINGING", "SET_DISCONNECTED"], False),
        ("the cancelled hand-off", "MO", ["SET_DIALING", "SET_DISCONNECTED"], False),
        ("the connected hand-off", "MO", ["SET_DIALING", "SET_ACTIVE", "SET_DISCONNECTED"], True),
        ("the emergency call", "MO", ["SET_DISCONNECTED"], False),
    ]
    if len(recs) < len(want):
        problems.append(f"Telecom has {len(recs)} calls after CallTC@{a.after}, not {len(want)}")
    for (what, direction, events, active), r in zip(want, recs):
        seq = [e for e in r["events"] if e in ("SET_DIALING", "SET_RINGING", "SET_ACTIVE", "SET_DISCONNECTED")]
        it = iter(seq)
        in_order = all(e in it for e in events)
        if r["dir"] != direction or not in_order or ("SET_ACTIVE" in seq) != active:
            problems.append(f"{what}: Telecom's CallTC@{r['n']} {r['dir']} {seq}, not {direction} {events}")
        else:
            found.append(f"{what}: CallTC@{r['n']} {r['dir']} {' '.join(seq)} ({r['code']})")
    # the radio log: the simulated outgoing call dialling, alerting, active;
    # the incoming one ringing, then active
    states = [s for lst in radio_call_states(read_text(a.radio)) for s in lst]
    for what, seq in (("outgoing", ["DIALING/mo", "ALERTING/mo", "ACTIVE/mo"]), ("incoming", ["INCOMING/mt", "ACTIVE/mt"])):
        it = iter(states)
        if all(s in it for s in seq):
            found.append(f"radio log: {what} {' -> '.join(seq)}")
        else:
            problems.append(f"the radio log's call lists have no {what} {' -> '.join(seq)}")
    # the synthetic host: the hand-offs with their numbers, answered
    host = read_text(a.host)
    dials = re.findall(r"van-run-bridges: call: hand-off (\d+) dial (\S+) emergency (\d)", host)
    normal = [d for d in dials if d[1] == a.number and d[2] == "0"]
    emergency = [d for d in dials if d[1] == a.emergency and d[2] == "1"]
    others = [d for d in dials if d not in normal and d not in emergency]
    if len(normal) != 2:
        problems.append(f"the host got {len(normal)} hand-offs of {a.number}, not 2")
    if not emergency:
        problems.append(f"the host got no hand-off of {a.emergency} as an emergency number")
    if others:
        problems.append(f"the host got other hand-offs {others}")
    if normal:
        first, second = normal[0][0], normal[-1][0]
        if f"call: hand-off {first}: cancelled (ended)" not in host:
            problems.append(f"hand-off {first} was not cancelled")
        if f"call: hand-off {second}: connected (active)" not in host or \
                f"call: hand-off {second} guest ended" not in host:
            problems.append(f"hand-off {second}: not connected, or the guest's end did not reach the host")
    if normal and emergency:
        found.append(f"host: hand-offs {', '.join(d[0] for d in normal)} of {a.number}, "
                     f"{', '.join(d[0] for d in emergency)} of {a.emergency} (emergency)")
    # the emergency number through Android's emergency path: the radio
    # HAL's emergency dial (EMERGENCY_DIAL, the modem's ATD<number>@...)
    # answered without an error
    radio = read_text(a.radio)
    asked = re.findall(r"\[(\d+)\]> EMERGENCY_DIAL\b", radio)
    answered = re.findall(r"\[(\d+)\]< EMERGENCY_DIAL(?! error)\b", radio)
    refused = re.findall(r"\[(\d+)\]< EMERGENCY_DIAL error", radio)
    if not asked:
        problems.append("the radio log has no EMERGENCY_DIAL: the emergency number did not take the emergency path")
    elif refused:
        problems.append(f"EMERGENCY_DIAL answered with an error ({sorted(set(refused))})")
    elif not set(asked) & set(answered):
        problems.append("the radio log's EMERGENCY_DIAL has no answer")
    else:
        found.append(f"radio log: EMERGENCY_DIAL [{sorted(set(asked) & set(answered))[0]}] answered")
    if not re.search(r"^van-rt: android: modem: call \d+ \(outgoing, to the host, emergency\): dialling "
                     r"\(the HAL's emergency dial\)$", read_text(a.runtime), re.M):
        problems.append("the runtime log has no modem dial in the HAL's emergency form")
    if "call: incoming +" not in host:
        problems.append("the host sent no incoming call")
    if "call: incoming: sent" not in host:
        problems.append("the host sent no unknown caller's call")
    # no number in the runtime's log
    rt = read_text(a.runtime)
    for n in (a.number, a.emergency + ";"):
        if n in rt:
            problems.append(f"the runtime log has the number {n!r}")
    if "android: modem: calls simulated; emergency numbers to the host" not in rt:
        problems.append("the runtime log has no plan of the modem's calls")
    # the radio HAL and com.android.phone: unharmed, and every line parsed
    log = read_text(a.logcat)
    crash = read_text(a.crash)
    before, props = getprops(read_text(a.props_before)), getprops(read_text(a.props))
    pid0, pid1 = before.get(f"init.svc_debug_pid.{RADIO}", ""), props.get(f"init.svc_debug_pid.{RADIO}", "")
    if props.get(f"init.svc.{RADIO}") != "running" or not pid0 or pid0 != pid1:
        problems.append(f"{RADIO} {props.get(f'init.svc.{RADIO}', '')!r}, pid {pid0!r} then {pid1!r}")
    for cmdline in ("/vendor/bin/hw/android.hardware.radio-service.ranchu", "com.android.phone"):
        n = tombstones(crash + "\n" + log, cmdline)
        if n:
            problems.append(f"tombstones of {cmdline} x{n}")
    dead = len(re.findall(r"ActivityManager: Process com\.android\.phone \(pid \d+\) has died", log))
    anrs = len(re.findall(r"ActivityManager: ANR in com\.android\.phone\b", log))
    if dead or anrs:
        problems.append(f"com.android.phone: died x{dead}, ANR x{anrs}")
    if re.search(r"Process: com\.android\.phone\b", crash):
        problems.append("the crash log has a crash of com.android.phone")
    for what in ("Can't parse", "Timeout for"):
        n = len(re.findall(r"radio-service\.ranchu: .*" + re.escape(what), log))
        if n:
            problems.append(f"the radio HAL logged {what!r} x{n}")
    for p in problems:
        say(f"FAIL: {p}")
    if problems:
        return 1
    for f in found:
        say(f"calls: {f}")
    say(f"calls: {RADIO} pid {pid1} since the stage's start")
    return 0


def check_uwb(logcat: str, crash: str, props: str) -> int:
    log = read_text(logcat)
    p = getprops(read_text(props))
    problems: list[str] = []
    if not re.search(r"UwbServiceCore\s*: Initialization success", log):
        problems.append("no 'UwbServiceCore: Initialization success'")
    if p.get("init.svc.vendor.uwb_hal") != "running":
        problems.append(f"vendor.uwb_hal is {p.get('init.svc.vendor.uwb_hal', '')!r}")
    for what in ("Error enabling UWB", "nativeDoInitialize failed", "UwbDiagnostics: Taking the bugreport"):
        if log.count(what):
            problems.append(f"{what!r} x{log.count(what)}")
    bug = len(re.findall(r"init\s*: starting service 'bugreportd'", log))
    if bug:
        problems.append(f"bugreportd started x{bug}")
    sigsys = len(re.findall(r"init\s*: Service 'android-hardware-media-c2-goldfish' \(pid \d+\) received SIGSYS", log))
    if sigsys:
        problems.append(f"SIGSYS of android-hardware-media-c2-goldfish x{sigsys}")
    n = tombstones(read_text(crash) + "\n" + log, "/vendor/bin/hw/android.hardware.uwb-service")
    if n:
        problems.append(f"tombstones of the UWB HAL x{n}")
    for q in problems:
        say(f"FAIL: {q}")
    if problems:
        return 1
    say("uwb: UwbServiceCore initialized, vendor.uwb_hal running; no bug report, no SIGSYS of media.c2")
    return 0


# ---- health ----

def proc_stats(path: str) -> tuple[float, dict[tuple[int, int], tuple[str, int]]]:
    """uptime and, by (pid, start time), (name, utime + stime) of a
    capture of /proc/uptime and /proc/[0-9]*/stat"""
    text = read_text(path)
    up = re.match(r"\s*([\d.]+) [\d.]+\s*$", text.splitlines()[0] if text else "")
    if not up:
        raise Usage(f"{path}: no /proc/uptime line first")
    procs = {}
    for line in text.splitlines()[1:]:
        m = re.match(r"^(\d+) \((.*)\) (.*)$", line)
        if not m:
            continue
        rest = m.group(3).split()  # from field 3 (state) on
        if len(rest) < 20:
            continue
        procs[(int(m.group(1)), int(rest[19]))] = (m.group(2), int(rest[11]) + int(rest[12]))
    return float(up.group(1)), procs


def busy_processes(a: str, b: str) -> list[tuple[float, str, int]]:
    """(CPUs, name, pid) of every process in both captures, busiest first"""
    t0, p0 = proc_stats(a)
    t1, p1 = proc_stats(b)
    if t1 <= t0:
        raise Usage(f"{b}: not later than {a}")
    out = [((p1[k][1] - p0[k][1]) / CLK_TCK / (t1 - t0), p1[k][0], k[0]) for k in p1 if k in p0]
    return sorted(out, reverse=True)


def check_health(logcat: str, crash: str, windows: str, props: str, busy: list[str] | None = None) -> int:
    log = read_text(logcat)
    crashes: dict[str, int] = {}
    # tombstones: the debuggerd lines of the crash buffer and the log (the
    # same line in both counted once)
    lines = {m.group(0) for m in re.finditer(r"^.*F DEBUG\s*: Cmdline: \S+.*$", read_text(crash) + "\n" + log, re.M)}
    for line in lines:
        m = re.search(r"Cmdline: (\S+)", line)
        if m:
            crashes[m.group(1)] = crashes.get(m.group(1), 0) + 1
    for m in re.finditer(r"init\s*: Service '([^']+)' \(pid \d+\) received (SIG\w+)", log):
        if m.group(2) not in ("SIGKILL", "SIGTERM"):
            crashes[m.group(1)] = crashes.get(m.group(1), 0) + 1
    anrs: dict[str, int] = {}
    for m in re.finditer(r"ActivityManager: ANR in (\S+)", log):
        anrs[m.group(1)] = anrs.get(m.group(1), 0) + 1
    exits: dict[str, int] = {}
    for m in re.finditer(r"init\s*: Service '([^']+)' \(pid \d+\) (exited with status (\d+)|received (SIG\w+))(.*)", log):
        if "oneshot" in m.group(5) or m.group(3) == "0" or m.group(4) in ("SIGKILL", "SIGTERM"):
            continue
        exits[m.group(1)] = exits.get(m.group(1), 0) + 1
    loops = {k: v for k, v in exits.items() if v >= 3}
    dialogs: dict[str, int] = {}
    for m in re.finditer(r"Window\{\S+ u\d+ Application (?:Error|Not Responding): (\S+?)\}", read_text(windows)):
        dialogs[m.group(1)] = dialogs.get(m.group(1), 0) + 1
    bugreports = len(re.findall(r"init\s*: starting service 'bugreportd'|started service 'bugreportd'", log))
    rc = 0

    def report(kind: str, found: dict[str, int], known: dict[str, str]) -> None:
        nonlocal rc
        for name, n in sorted(found.items()):
            if name in known:
                say(f"KNOWN ({known[name]}): {kind} {name} x{n}")
            else:
                say(f"FAIL: {kind} {name} x{n}")
                rc = 1

    report("crash", crashes, KNOWN_CRASHES)
    report("ANR", anrs, KNOWN_ANRS)
    report("restart loop", loops, KNOWN_LOOPS)
    report("dialog", dialogs, KNOWN_DIALOGS)
    if bugreports:
        say(f"FAIL: a bug report (init's bugreportd lines x{bugreports})")
        rc = 1
    if busy:
        procs = busy_processes(busy[0], busy[1])
        say("busiest: " + ", ".join(f"{name} ({pid}) {cpus:.2f}" for cpus, name, pid in procs[:3]))
        for cpus, name, pid in procs:
            if cpus <= BUSY_CPU:
                break
            if name in KNOWN_BUSY:
                say(f"KNOWN ({KNOWN_BUSY[name]}): busy {name} ({pid}) {cpus:.2f} of a CPU")
            else:
                say(f"FAIL: busy {name} ({pid}): {cpus:.2f} of a CPU")
                rc = 1
    crashing = re.search(r"\[sys\.init\.updatable_crashing_process_name\]: \[([^\]]*)\]", read_text(props))
    if crashing and crashing.group(1):
        if crashing.group(1) in KNOWN_LOOPS:
            say(f"KNOWN ({KNOWN_LOOPS[crashing.group(1)]}): sys.init.updatable_crashing {crashing.group(1)}")
        else:
            say(f"FAIL: sys.init.updatable_crashing {crashing.group(1)}")
            rc = 1
    if rc == 0:
        say("health: nothing but the known failures")
    return rc


# ---- bluetooth ----

BT_APP = "com.android.bluetooth"
LOGCAT_TIME = re.compile(r"^(\d\d)-(\d\d) (\d\d):(\d\d):(\d\d)\.(\d{3})\s")


def logcat_time(line: str) -> float | None:
    """seconds of a threadtime line's stamp (the day counts, not the month)"""
    m = LOGCAT_TIME.match(line)
    if not m:
        return None
    _, day, h, mi, s, ms = (int(g) for g in m.groups())
    return ((day * 24 + h) * 60 + mi) * 60 + s + ms / 1000


def getprop(text: str, name: str) -> str:
    m = re.search(r"^\[" + re.escape(name) + r"\]: \[([^\]]*)\]", text, re.M)
    return m.group(1) if m else ""


def bt_start_limit(props: str) -> float:
    """the stack's limit, in seconds, of each step of the adapter's start
    (AdapterState's BLE and BR/EDR start timeouts): 4 s, or 8 s times
    ro.hw_timeout_multiplier with a multiplier or the degraded mode"""
    text = read_text(props)
    m = re.fullmatch(r"0*([1-9]\d*)", getprop(text, "ro.hw_timeout_multiplier"))
    multiplier = int(m.group(1)) if m else 1
    degraded = getprop(text, "bluetooth.hardware.degraded_performance_mode.enabled") in ("1", "true")
    return 8.0 * multiplier if degraded or multiplier != 1 else 4.0


def bt_status(text: str) -> tuple[str | None, str | None, int | None]:
    """dumpsys bluetooth_manager: State, mEnable, crash count (API 37's
    "Bluetooth Status:" with "State:", or API 33-36's "Bluetooth Status"
    with "state:")"""
    status = re.split(r"^Bluetooth Status:?$", text, maxsplit=1, flags=re.M)
    state = re.search(r"^\s+[Ss]tate:\s+(\S+)", status[1], re.M) if len(status) == 2 else None
    enable = re.search(r"^\s+mEnable:(\w+)", text, re.M)
    crashed = re.search(r"^Bluetooth crashed (\d+) times", text, re.M)
    return (state.group(1) if state else None, enable.group(1) if enable else None,
            int(crashed.group(1)) if crashed else None)


def check_bluetooth_on(path: str) -> int:
    state, enable, crashed = bt_status(read_text(path))
    say(f"bluetooth_manager: State {state}, mEnable {enable}, crashed {crashed} times")
    if state == "ON" and enable == "true" and crashed == 0:
        return 0
    say("FAIL: Bluetooth is not on, or it crashed")
    return 1


def check_bluetooth_enable(logcat: str, props: str) -> int:
    limit = bt_start_limit(props)
    entered = []
    timeouts = []
    for line in read_text(logcat).splitlines():
        # API 37: "BluetoothAdapterState: ON : State entered"; 33-36:
        # "AdapterState: ON : entered"
        if not re.search(r"\b(Bluetooth)?AdapterState\s*:", line):
            continue
        m = re.search(r"\b(?:Bluetooth)?AdapterState\s*: (\w+) : (?:State )?entered", line)
        t = logcat_time(line)
        if m and t is not None:
            entered.append((t, m.group(1)))
        elif re.search(r"timeout|timed out", line, re.I):
            timeouts.append(line.strip())
    rc = 0
    steps = []
    for i, (t, state) in enumerate(entered):
        then, what = {"BLE_TURNING_ON": ("BLE_ON", "BLE"), "TURNING_ON": ("ON", "profiles")}.get(state, (None, None))
        if not then:
            continue
        nxt = entered[i + 1] if i + 1 < len(entered) else None
        if not nxt or nxt[1] != then:
            say(f"FAIL: {state} did not reach {then} (next: {nxt[1] if nxt else 'none'})")
            rc = 1
            continue
        took = nxt[0] - t
        steps.append((what, took))
        if took > limit:
            say(f"FAIL: {state} -> {then} took {took:.3f} s, over the stack's {limit:g} s")
            rc = 1
    for line in timeouts:
        say(f"FAIL: {line}")
        rc = 1
    if not any(w == "profiles" for w, _ in steps):
        say("FAIL: the adapter never reached ON")
        rc = 1
    if steps:
        worst = max(took for _, took in steps)
        say("adapter start: " + ", ".join(f"{w} {took:.3f} s" for w, took in steps) +
            f"; the stack's limit {limit:g} s each, the least margin {limit - worst:.3f} s")
    return rc


def check_bluetooth_scan(logcat: str) -> int:
    """A discovery that started and ran to its end (at least 10 s): the
    adapter's discoveryStateChangeCallback states (API 35 on), or the
    stack's device search, BTA_DM_API_SEARCH_EVT to BTA_DM_SEARCH_CMPL_EVT
    (API 34, which logs no state at the stream's level)"""
    changes = []
    for line in read_text(logcat).splitlines():
        m = re.search(r"discoveryStateChangeCallback with state:(\d)", line)
        if not m:
            m = re.search(r"bta_dm_search_sm_execute: state:BTA_DM_SEARCH_\w+, event:BTA_DM_(API_SEARCH|SEARCH_CMPL)_EVT",
                          line)
        t = logcat_time(line)
        if m and t is not None:
            changes.append((t, 1 if m.group(1) in ("1", "API_SEARCH") else 0))
    for i, (t, state) in enumerate(changes):
        if state != 1:
            continue
        end = next((t2 for t2, s2 in changes[i + 1:] if s2 == 0), None)
        if end is not None and end - t >= 10:
            say(f"discovery: started, ended {end - t:.1f} s later ({len(changes)} changes)")
            return 0
    say(f"FAIL: no discovery that started and ran to its end (changes: {changes})")
    return 1


def check_bluetooth_end(dumpsys: str, logcat: str, crash: str, windows: str, props: str, runtime_log: str,
                        pids: list[str]) -> int:
    rc = 0
    state, enable, crashed = bt_status(read_text(dumpsys))
    say(f"bluetooth_manager: State {state}, mEnable {enable}, crashed {crashed} times")
    if not (state == "ON" and enable == "true" and crashed == 0):
        say("FAIL: Bluetooth is not on, or it crashed")
        rc = 1
    before, after = (p.split() for p in pids)
    say(f"HAL and app: {' '.join(before)} then {' '.join(after)}")
    if len(before) != 2 or before != after:
        say("FAIL: the Bluetooth HAL and app are not the processes they were")
        rc = 1
    log = read_text(logcat)
    text = read_text(crash) + "\n" + log
    for line in sorted({m.group(0) for m in re.finditer(r"^.*F DEBUG\s*: Cmdline: \S*bluetooth\S*.*$", text, re.M)}):
        say(f"FAIL: tombstone: {line.strip()}")
        rc = 1
    for line in re.findall(r"^.*FORTIFY.*$", text, re.M):
        say(f"FAIL: {line.strip()}")
        rc = 1
    # an end that init restarts (a oneshot service's, or a clean exit, is none)
    for m in re.finditer(r"init\s*: Service '([^']*(?:bluetooth|bt_vhci)[^']*)' \(pid \d+\) "
                         r"(exited with status (\d+)|received SIG\w+)([^\n]*)", log):
        if m.group(3) == "0" or "oneshot" in m.group(4):
            continue
        say(f"FAIL: {m.group(0).strip()}")
        rc = 1
    for m in re.finditer(r"Window\{\S+ u\d+ Application (Error|Not Responding): (\S+?)\}", read_text(windows)):
        if m.group(2) == BT_APP:
            say(f"FAIL: dialog: Application {m.group(1)}: {BT_APP}")
            rc = 1
    crashing = re.search(r"\[sys\.init\.updatable_crashing_process_name\]: \[([^\]]*)\]", read_text(props))
    if crashing and "bluetooth" in crashing.group(1):
        say(f"FAIL: sys.init.updatable_crashing {crashing.group(1)}")
        rc = 1
    rt = read_text(runtime_log)
    opened = rt.count("van-rt: android: bluetooth: the guest opened the port")
    closed = rt.count("van-rt: android: bluetooth: the guest closed the port")
    say(f"the controller's port: opened {opened}, closed {closed} times")
    if opened != 1 or closed:
        say("FAIL: the guest did not open the controller's port once and keep it open")
        rc = 1
    if rc == 0:
        say("bluetooth: on, the same HAL and app, no crash")
    return rc


BT_COUNTS = re.compile(r"^van-rt: android: bluetooth: (\d+) commands \((\d+) unknown(?:, the last 0x([0-9a-f]+))?\), "
                       r"(\d+) resets, (\d+) inquiries \((\d+) ended\), (\d+) pages, (\d+) events \((\d+) dropped\)",
                       re.M)


def check_bluetooth_counts(path: str) -> int:
    m = BT_COUNTS.search(read_text(path))
    if not m:
        say(f"FAIL: {path} has no counts of the Bluetooth controller (its stop)")
        return 1
    commands, unknown, inquiries, ended, events = (int(m.group(i)) for i in (1, 2, 5, 6, 8))
    say(m.group(0)[len("van-rt: android: "):])
    rc = 0
    if commands < 50 or not events:
        say("FAIL: the controller answered too few commands for the stack's enable")
        rc = 1
    if unknown > 2:
        say(f"FAIL: {unknown} unknown commands (the stack sends its vendor capabilities once per enable)")
        rc = 1
    if inquiries < 1 or ended < 1:
        say("FAIL: no inquiry ended with Inquiry Complete")
        rc = 1
    return rc


# ---- Bluetooth LE (the host's central) ----

BLE_GATT_STEPS = ("scan", "connect", "mtu", "services", "read", "long-read", "write", "write-error", "long-write",
                  "notify", "notify-off", "disconnect")


def instrumentation(text: str) -> tuple[dict[str, str], str | None]:
    """am instrument -r: the steps (step=<name> <what>) and the result"""
    steps: dict[str, str] = {}
    result = None
    for line in text.splitlines():
        line = line.rstrip("\r")
        m = re.match(r"^INSTRUMENTATION_STATUS: step=(\S+) ?(.*)$", line)
        if m:
            steps[m.group(1)] = m.group(2)
            continue
        m = re.match(r"^INSTRUMENTATION_RESULT: result=(.*)$", line)
        if m:
            result = m.group(1)
    return steps, result


def check_ble_probe(path: str, mode: str, devices: int, connectable: int) -> int:
    text = read_text(path)
    steps, result = instrumentation(text)
    for name, what in steps.items():
        say(f"probe: {name} {what}")
    if result is None:
        tail = " | ".join(text.strip().splitlines()[-3:])
        say(f"FAIL: the probe did not finish (no result): {tail}")
        return 1
    rc = 0
    if result != "ok":
        say(f"FAIL: the probe: {result}")
        rc = 1
    if mode == "scan":
        counts = dict(re.findall(r"(\w+)=(\d+)", steps.get("scan", "")))
        found = int(counts.get("devices", "0"))
        conn = int(counts.get("connectable", "0"))
        say(f"scan: {found} devices, {conn} connectable")
        if not steps.get("scan", "").startswith("ok") or found < devices or conn < connectable:
            say(f"FAIL: the scan found {found} devices ({conn} connectable), not {devices} ({connectable})")
            rc = 1
        return rc
    for name in BLE_GATT_STEPS:
        if not steps.get(name, "").startswith("ok"):
            say(f"FAIL: the probe's step {name}: {steps.get(name, 'not reached')}")
            rc = 1
    return rc


BLE_HOST = (
    (r"^van-run-bridges: bluetooth: scan on \(active\)$", "the host's scan on (active)"),
    (r"^van-run-bridges: bluetooth: connect VAN Pulse on$", "VAN Pulse asked for"),
    (r"^van-run-bridges: bluetooth: VAN Pulse connected, its database pushed \(8 attributes\)$",
     "VAN Pulse connected with its database"),
    (r"^van-run-bridges: bluetooth: answered read 3 \(0 bytes\): error 0x00, 1 bytes$", "Body Sensor Location read"),
    (r"^van-run-bridges: bluetooth: answered read 5 \(0 bytes\): error 0x00, 100 bytes$", "the test value read"),
    (r"^van-run-bridges: bluetooth: answered write 4 \(1 bytes\): error 0x00", "the Control Point written"),
    (r"^van-run-bridges: bluetooth: answered write 4 \(1 bytes\): error 0x80", "the Control Point's refusal"),
    (r"^van-run-bridges: bluetooth: answered write 5 \(300 bytes\): error 0x00", "300 bytes written whole"),
    (r"^van-run-bridges: bluetooth: answered read 5 \(0 bytes\): error 0x00, 300 bytes$", "300 bytes read back"),
    (r"^van-run-bridges: bluetooth: answered notify-on 1 ", "notifications on"),
    (r"^van-run-bridges: bluetooth: notification 3$", "3 notifications"),
    (r"^van-run-bridges: bluetooth: answered notify-off 1 ", "notifications off"),
    (r"^van-run-bridges: bluetooth: connect VAN Pulse off$", "the guest's disconnect"),
)
BLE_RUNTIME = (
    (r"^van-rt: android: host bluetooth scan on \(active\)$", "the runtime's scan on"),
    (r"^van-rt: android: host bluetooth connect \d+ on$", "the runtime's connect on"),
    (r"^van-rt: android: host bluetooth connect \d+ off$", "the runtime's connect off"),
)


def check_ble_host(kernel_log: str, runtime_log: str) -> int:
    rc = 0
    for text, wants in ((read_text(kernel_log), BLE_HOST), (read_text(runtime_log), BLE_RUNTIME)):
        for pattern, what in wants:
            n = len(re.findall(pattern, text, re.M))
            if n:
                say(f"host: {what} ({n})")
            else:
                say(f"FAIL: host: no line of {what}")
                rc = 1
    return rc


BT_LE_COUNTS = re.compile(r"^van-rt: android: bluetooth: LE: (\d+) scans, (\d+) reports \((\d+) AD structures "
                          r"dropped\), (\d+) connects \((\d+) connected, (\d+) failed\), (\d+) disconnections, "
                          r"(\d+) ACL packets in, (\d+) out, (\d+) ATT \((\d+) to the host, (\d+) errors\), "
                          r"(\d+) notifications, (\d+) pairings refused", re.M)


def check_bluetooth_le_counts(path: str) -> int:
    m = BT_LE_COUNTS.search(read_text(path))
    if not m:
        say(f"FAIL: {path} has no LE counts of the Bluetooth controller (its stop)")
        return 1
    say(m.group(0)[len("van-rt: android: "):])
    v = [int(x) for x in m.groups()]
    scans, reports, connected, acl_in, att, to_host, errors, notifications = (v[0], v[1], v[4], v[7], v[9], v[10],
                                                                               v[11], v[12])
    want = (("a scan", scans >= 1), ("10 reports", reports >= 10), ("a connection", connected >= 1),
            ("10 ACL packets in", acl_in >= 10), ("10 ATT requests", att >= 10),
            ("8 of them to the host", to_host >= 8), ("an ATT error", errors >= 1),
            ("3 notifications", notifications >= 3))
    rc = 0
    for what, ok in want:
        if not ok:
            say(f"FAIL: the LE counts lack {what}")
            rc = 1
    return rc


# ---- audio ----

SPEAKER_RMS_MIN = 30.0
MIC_RMS_MIN = 1000.0
AUDIO_SECONDS = 3
TONAL_WINDOWS_MIN = 50  # 20 ms each: 1 s of the clean tone
SPEAKER_TONAL_MIN = 150  # 20 ms each: 3 s of the probe's 4 s tone
# The image's audio HAL (android.hardware.audio@7.1-impl.ranchu) when it
# finds no sound card: a null sink for the speaker, a tone for the mic
HAL_FALLBACK = re.compile(r"failed to create alsa (?:sink|source)|creating NullSink|creating a tone source|"
                          r"pcm_open (?:returned nullptr|failed)|pcm_prepare failed")
THREAD = re.compile(r"^(Output|Input) thread 0x[0-9a-f]+, name (\S+), tid \d+, type \d+ \((\w+)\):", re.M)


def flinger_threads(text: str) -> list[dict[str, str]]:
    """The open threads of dumpsys media.audio_flinger (not the "- "
    prefixed history of closed ones): kind, name, type, standby, devices"""
    threads = []
    marks = list(THREAD.finditer(text))
    for i, m in enumerate(marks):
        end = marks[i + 1].start() if i + 1 < len(marks) else len(text)
        block = text[m.end():end]
        cut = re.search(r"^(?:Historical Thread Log|- |\S)", block, re.M)
        if cut:
            block = block[:cut.start()]
        t = {"kind": m.group(1), "name": m.group(2), "type": m.group(3)}
        for key, pattern in (("standby", r"^\s+Standby: (\w+)"), ("out", r"^\s+Output devices: (.*)$"),
                             ("in", r"^\s+Input device: (.*)$")):
            f = re.search(pattern, block, re.M)
            t[key] = f.group(1).strip() if f else ""
        threads.append(t)
    return threads


def check_flinger(path: str, kind: str, device: str) -> int:
    threads = flinger_threads(read_text(path))
    say("audio_flinger threads: " + "; ".join(
        f"{t['kind']} {t['name']} {t['type']} standby {t['standby']} out [{t['out']}] in [{t['in']}]"
        for t in threads))
    key = "out" if kind == "Output" else "in"
    if any(t["kind"] == kind and device in t[key] and t["standby"] == "no" for t in threads):
        say(f"audio_flinger: an {kind.lower()} thread on {device}, not in standby")
        return 0
    say(f"FAIL: audio_flinger has no {kind.lower()} thread on {device} out of standby")
    return 1


def check_hal(path: str) -> int:
    lines = [line for line in read_text(path).splitlines() if HAL_FALLBACK.search(line)]
    for line in lines[:5]:
        say(f"FAIL: audio HAL: {line.strip()}")
    if lines:
        return 1
    say("audio HAL: no fallback to a null sink or a tone source, no failed pcm_open")
    return 0


def probe_line(path: str, what: str) -> dict[str, str]:
    for line in read_text(path).splitlines():
        if line.startswith(f"probe: {what} "):
            head, _, result = line.partition(" result ")
            words = head.split()[2:]
            fields = dict(zip(words[0::2], words[1::2]))
            fields["result"] = result.strip()
            return fields
    raise Usage(f"{path}: no 'probe: {what}' line")


def number(fields: dict[str, str], key: str) -> float:
    try:
        return float(fields.get(key, "0"))
    except ValueError:
        return 0.0


SPEAKER = re.compile(r"van-run-bridges: audio: speaker at ([\d.]+) s: (\d+) Hz, (\d+) frames, rms ([\d.]+), "
                     r"([\d.]+) at 1000 Hz, (\d+) silent, (\d+) of (\d+) windows tonal")


def check_audio_out(play: str, speaker: str, flinger: str | None, logcat: str | None) -> int:
    rc = 0
    p = probe_line(play, "play")
    rate, frames = number(p, "rate"), number(p, "frames")
    say(f"guest playback: {frames:.0f} frames at {rate:.0f} Hz, {p.get('channels')} channels, xruns "
        f"{p.get('xruns')}, {p['result']}")
    if p["result"] != "AAUDIO_OK" or rate <= 0 or frames < AUDIO_SECONDS * rate:
        say(f"FAIL: the guest did not play {AUDIO_SECONDS} s")
        rc = 1
    blocks = [(int(m.group(3)), float(m.group(4)), int(m.group(6)), int(m.group(7)), int(m.group(8)))
              for m in SPEAKER.finditer(read_text(speaker))]
    heard = sum(b[0] for b in blocks)
    silent = sum(b[2] for b in blocks)
    # the tone's span: its first half second with a tonal window to its last
    # (the silence around it is not counted)
    at = [i for i, b in enumerate(blocks) if b[3]]
    span = blocks[at[0]:at[-1] + 1] if at else []
    tonal = sum(b[3] for b in span)
    windows = sum(b[4] for b in span)
    loud = [b[1] for b in span if b[3]]
    say(f"host speaker: {len(blocks)} half seconds ({heard} frames, {silent} in silent runs); the tone's span "
        f"{len(span)} half seconds: {tonal} of {windows} 20 ms windows of the 1 kHz tone" +
        (f" (rms {min(loud):.0f}..{max(loud):.0f}; per half second {','.join(str(b[3]) for b in span)})"
         if loud else ""))
    if tonal < SPEAKER_TONAL_MIN:
        say(f"FAIL: fewer than {SPEAKER_TONAL_MIN} windows (3 s) of the guest's 4 s tone reached the host's speaker")
        rc = 1
    if flinger:
        rc |= check_flinger(flinger, "Output", "AUDIO_DEVICE_OUT_SPEAKER")
    if logcat:
        rc |= check_hal(logcat)
    return rc


def check_audio_in(record: str, flinger: str | None, logcat: str | None, host: str | None) -> int:
    rc = 0
    p = probe_line(record, "record")
    rate, frames = number(p, "rate"), number(p, "frames")
    rms, tone = number(p, "rms"), number(p, "tone1k")
    tonal, windows = number(p, "tonal"), number(p, "windows")
    say(f"guest capture: {frames:.0f} frames at {rate:.0f} Hz, {p.get('channels')} channels, rms {rms:.0f}, "
        f"{tone:.3f} at 1 kHz, {tonal:.0f} of {windows:.0f} 20 ms windows of the tone, xruns {p.get('xruns')}, "
        f"{p['result']}")
    if p["result"] != "AAUDIO_OK" or rate <= 0 or frames < AUDIO_SECONDS * rate:
        say(f"FAIL: the guest did not record {AUDIO_SECONDS} s")
        rc = 1
    if rms < MIC_RMS_MIN or tonal < TONAL_WINDOWS_MIN:
        say(f"FAIL: the capture is not the host's tone (rms at least {MIC_RMS_MIN:.0f}, at least "
            f"{TONAL_WINDOWS_MIN} windows of it)")
        rc = 1
    if flinger:
        rc |= check_flinger(flinger, "Input", "AUDIO_DEVICE_IN_BUILTIN_MIC")
    if logcat:
        rc |= check_hal(logcat)
    if host:
        on = re.findall(r"van-run-bridges: audio in on (\d+) Hz, (\d+) channels", read_text(host))
        if on:
            say(f"host microphone: on at {on[-1][0]} Hz, {on[-1][1]} channels")
        else:
            say("FAIL: the host's microphone stream was never on")
            rc = 1
    return rc


ON_OFF = [
    # runtime.log line -> resource, on
    (re.compile(r"^van-rt: android: host camera (\d+) started at "), "camera", True),
    (re.compile(r"^van-rt: android: host camera (\d+) stopped"), "camera", False),
    (re.compile(r"^van-rt: android: host location (on|off)"), "location", None),
    (re.compile(r"^van-rt: android: host sensor (\d+) (on|off)"), "sensor", None),
    (re.compile(r"^van-rt: android: host bluetooth scan (on|off)"), "bluetooth scan", None),
    (re.compile(r"^van-rt: android: host bluetooth connect (\d+) (on|off)"), "bluetooth connect", None),
]


# ---- wifi ----

def http_reply(raw: bytes) -> tuple[int, bytes]:
    """The status and body of an HTTP reply (0 without a status line)."""
    head, sep, body = raw.partition(b"\r\n\r\n")
    m = re.match(rb"HTTP/1\.[01] (\d{3})", head)
    return (int(m.group(1)) if m and sep else 0), body


def wifi_network(text: str) -> tuple[str | None, list[str]]:
    """The default network's id and the dumpsys lines of Wi-Fi networks
    (NetworkAgentInfo with ni{WIFI ...} or Transports: WIFI)."""
    m = re.search(r"^\s*Active default network: (\S+)", text, re.M)
    lines = [line for line in text.splitlines()
             if "NetworkAgentInfo{" in line and ("ni{WIFI" in line or "Transports: WIFI" in line)]
    return (m.group(1) if m else None), lines


def capabilities(line: str) -> set[str]:
    m = re.search(r"Capabilities: ([A-Z0-9_&]+)", line)
    return set(m.group(1).split("&")) if m else set()


def check_wifi(a) -> int:
    rc = 0
    status = read_text(a.status)
    if "AndroidWifi" in status and re.search(r"(?i)connected", status):
        say("wifi: connected to AndroidWifi (cmd wifi status)")
    else:
        say(f"FAIL: cmd wifi status has no connection to AndroidWifi: {status.strip()[:300]!r}")
        rc = 1
    addr = read_text(a.addr)
    if re.search(r"inet 10\.0\.2\.16/24\b", addr):
        say("wifi: wlan0 10.0.2.16/24")
    else:
        say(f"FAIL: wlan0 has no 10.0.2.16/24: {addr.strip()[:200]!r}")
        rc = 1
    default, nets = wifi_network(read_text(a.connectivity))
    connected = [n for n in nets if "CONNECTED" in n]
    if not connected:
        say("FAIL: dumpsys connectivity has no connected Wi-Fi network")
        rc = 1
    else:
        net = connected[0]
        m = re.search(r"network\{(\d+)\}", net)
        nid = m.group(1) if m else "?"
        if default != nid:
            say(f"FAIL: the default network is {default}, not the Wi-Fi's {nid}")
            rc = 1
        else:
            say(f"wifi: the Wi-Fi (network {nid}) is the default network")
        caps = capabilities(net)
        if "VALIDATED" in caps:
            say("wifi: validated: yes (VALIDATED)")
        else:
            extra = " (PARTIAL_CONNECTIVITY)" if "PARTIAL_CONNECTIVITY" in caps else ""
            portal = " (CAPTIVE_PORTAL)" if "CAPTIVE_PORTAL" in caps else ""
            if a.want_validated:
                say(f"FAIL: wifi-validated: the Wi-Fi network is not VALIDATED{extra}{portal}")
                rc = 1
            else:
                say(f"wifi: validated: no{extra}{portal} (not checked)")
    if a.captive_mode:
        mode = read_text(a.captive_mode).strip()
        if mode == "0":
            say("wifi: the guest's captive_portal_mode is 0")
        else:
            say(f"FAIL: wifi-validated: the guest's captive_portal_mode is {mode[:40]!r}, not 0")
            rc = 1
    ping = read_text(a.dns)
    m = re.search(r"^PING (\S+) \((\d+\.\d+\.\d+\.\d+)\)", ping, re.M)
    if not m:
        say(f"FAIL: the name did not resolve in the guest: {ping.strip()[:200]!r}")
        rc = 1
    elif a.dns_want != "any" and m.group(2) != a.dns_want:
        say(f"FAIL: {m.group(1)} resolved to {m.group(2)}, not {a.dns_want}")
        rc = 1
    else:
        say(f"wifi: DNS: {m.group(1)} is {m.group(2)}")
    try:
        with open(a.local, "rb") as f:
            local = f.read()
        with open(a.blob, "rb") as f:
            blob = f.read()
    except OSError as e:
        raise Usage(str(e)) from e
    code, body = http_reply(local)
    if code == 200 and body == blob:
        say(f"wifi: HTTP from the host's 127.0.0.1 through 10.0.2.2: 200, {len(body)} bytes, equal")
    else:
        say(f"FAIL: HTTP from the host through 10.0.2.2: status {code}, {len(body)} of {len(blob)} bytes"
            f"{', different' if code == 200 and len(body) == len(blob) else ''}")
        rc = 1
    if a.external:
        try:
            with open(a.external, "rb") as f:
                ext = f.read()
        except OSError as e:
            raise Usage(str(e)) from e
        code, body = http_reply(ext)
        if code == 200 or 300 <= code < 400:
            say(f"wifi: HTTP from the internet (example.com by name): {code}, {len(body)} bytes")
        else:
            say(f"FAIL: HTTP from the internet: status {code} ({len(ext)} bytes)")
            rc = 1
    else:
        say("wifi: no external fetch (the host has no internet)")
    return rc


def check_validated(path: str, cellular: bool = False) -> int:
    _, nets = (cellular_networks if cellular else wifi_network)(read_text(path))
    return 0 if any("CONNECTED" in n and "VALIDATED" in capabilities(n) for n in nets) else 1


def check_offs(path: str, want_at_end: list[str]) -> int:
    runs = 0
    ended = False
    state: dict[str, bool] = {}
    ever: set[str] = set()
    at_end: set[str] = set()
    for line in read_text(path).splitlines():
        # a run's lines: from its host peripherals' line (the extension's
        # init, before its board line) to its runtime's stop
        if line.startswith("van-rt: android: host peripherals: "):
            runs += 1
            if runs == 2:
                break
            continue
        if runs != 1:
            continue
        if line == "van-rt: stopped":
            ended = True
            break
        if line == "van-rt: android: host vibration off at the run's end":
            at_end.add("vibration")
            continue
        m = re.match(r"^van-rt: android: host sensors 0x([0-9a-f]+) off at the run's end", line)
        if m:
            bits = int(m.group(1), 16)
            for i in range(64):
                if bits >> i & 1:
                    state[f"sensor {i}"] = False
                    at_end.add(f"sensor {i}")
            continue
        for pattern, kind, on in ON_OFF:
            m = pattern.match(line)
            if not m:
                continue
            if kind in ("location", "bluetooth scan"):
                key, value = kind, m.group(1) == "on"
            elif kind == "sensor":
                key, value = f"sensor {m.group(1)}", m.group(2) == "on"
            elif kind == "bluetooth connect":
                key, value = f"bluetooth connect {m.group(1)}", m.group(2) == "on"
            else:
                key, value = f"camera {m.group(1)}", bool(on)
            state[key] = value
            if value:
                ever.add(key)
            elif "at the run's end" in line:
                at_end.add(key)
            break
    if not ended:
        say(f"FAIL: {path} does not show the first run's end (its runtime's stop)")
        return 1
    still = sorted(k for k, v in state.items() if v)
    say(f"the first run turned on {sorted(ever)}; off at the run's end: {sorted(at_end)}; still on: {still}")
    rc = 0
    if still:
        say(f"FAIL: still on at the next run: {still}")
        rc = 1
    for want in ("camera 0", "location"):
        if want not in ever:
            say(f"FAIL: the first run never turned {want} on")
            rc = 1
    for want in want_at_end:
        if want not in at_end:
            say(f"FAIL: {want} was not turned off at the run's end")
            rc = 1
    return rc


def check_evdev(path: str, name: str) -> int:
    """The event device of the input device called name in getevent -p(l)."""
    device = None
    for line in read_text(path).splitlines():
        m = re.match(r"^add device \d+: (\S+)", line)
        if m:
            device = m.group(1)
            continue
        m = re.match(r'^\s+name:\s+"(.*)"\s*$', line)
        if m and device and m.group(1) == name:
            print(device)
            return 0
    say(f"FAIL: no input device {name!r} in {path}")
    return 1


# ---- keyboard ----

LATIN = "com.android.inputmethod.latin"


def ime_state(text: str, package: str) -> tuple[dict[str, str], dict[str, str]]:
    """The manager's fields and the input method's own (its section)."""
    manager: dict[str, str] = {}
    own: dict[str, str] = {}
    section = None
    for line in text.splitlines():
        m = re.match(r"^Input method service state for (\S+)", line)
        if m:
            section = m.group(1)
            continue
        target = own if section and section.startswith(package + ".") else (None if section else manager)
        if target is None:
            continue
        for k, v in re.findall(r"\b(m[A-Za-z]+)=(\S+)", line):
            target.setdefault(k, v)
    return manager, own


def check_ime(path: str, shown: bool, package: str) -> int:
    manager, own = ime_state(read_text(path), package)
    if not own:
        say(f"FAIL: no input method service state of {package}")
        return 1
    asked = manager.get("mInputShown")
    visible = own.get("mWindowVisible")
    view = own.get("mIsInputViewShown")
    say(f"{package}: mInputShown={asked} (the manager's), mWindowVisible={visible}, mIsInputViewShown={view}, "
        f"mShowInputRequested={own.get('mShowInputRequested')}")
    if asked != "true":
        say("FAIL: the focused field did not ask for the input method (mInputShown is not true)")
        return 1
    up = visible == "true" and view == "true"
    if shown and not up:
        say("FAIL: the input method's view is not shown")
        return 1
    if not shown and up:
        say("FAIL: the input method's view is shown")
        return 1
    return 0


def check_imekey(path: str, column: float, row: float) -> int:
    text = read_text(path)
    m = re.search(r"Window\{[^}]*InputMethod\}:(.*?)(?:\n  Window #|\Z)", text, re.S)
    region = m and re.search(r"touchable region=SkRegion\(\((\d+),(\d+),(\d+),(\d+)\)\)", m.group(1))
    if not region:
        say(f"FAIL: no input method window with a touchable region in {path}")
        return 1
    x0, y0, x1, y1 = (int(v) for v in region.groups())
    if x1 <= x0 or y1 <= y0:
        say(f"FAIL: an empty touchable region ({x0},{y0},{x1},{y1})")
        return 1
    print(f"{x0 + round((x1 - x0) * column)} {y0 + round((y1 - y0) * row)}")
    return 0


def secure_setting(text: str, name: str) -> dict[str, str] | None:
    """The setting's line of the SECURE table (dumpsys settings)."""
    table = None
    for line in text.splitlines():
        m = re.match(r"^\s*(GLOBAL|SECURE|SYSTEM|CONFIG) SETTINGS", line)
        if m:
            table = m.group(1)
            continue
        if table != "SECURE" or f"name:{name} " not in line + " ":
            continue
        fields = dict(re.findall(r"\b(name|pkg|value|default|defaultSystemSet):(\S*)", line))
        if fields.get("name") == name:
            return fields
    return None


def check_setting(path: str, name: str, value: str, by: str | None, not_by: str | None) -> int:
    f = secure_setting(read_text(path), name)
    if f is None:
        say(f"FAIL: no line of {name} in the secure settings")
        return 1
    say(f"{name}: value {f.get('value')!r}, set by {f.get('pkg')!r}, default {f.get('default')!r}")
    if f.get("value") != value:
        say(f"FAIL: {name} is {f.get('value')!r}, not {value!r}")
        return 1
    if by is not None and f.get("pkg") != by:
        say(f"FAIL: {name} was not set by {by}")
        return 1
    if not_by is not None and f.get("pkg") == not_by:
        say(f"FAIL: {name} was set by {not_by}")
        return 1
    return 0


HOST_VIBRATE = re.compile(r"^van-run-bridges: vibrate (\d+) ms, amplitude (\d+), marker (\d+), at (\d+) ms$")
EV_FF = 0x15
FF_RUMBLE = 0x50
GUEST_TIME = re.compile(r"^(\d\d)-(\d\d) (\d\d):(\d\d):(\d\d)\.(\d{3})\b")
# before API 35 a record of dumpsys vibrator_manager is "createTime: <time>,
# ..., status: <status>, effect: ...Step{amplitude=..., frequencyHz=...,
# duration=<ms>}..., callerInfo: CallerInfo{ ..., opPkg=<package>,
# reason=<reason>}" (API 34) or "..., attrs: ..., opPkg: <package>, reason:
# <reason>" (API 33)
GUEST_TIME_OLD = re.compile(r"^createTime: (\d\d)-(\d\d) (\d\d):(\d\d):(\d\d)\.(\d{3})\b")


def vibration_step(line: str, duration: int) -> bool:
    """A service record's played step of duration ms: "Step=<ms>ms(...)" or,
    before API 35, "Step{..., duration=<ms>}"."""
    return f"Step={duration}ms" in line or re.search(r"Step\{[^}]*\bduration=" + str(duration) + r"\}", line) is not None


def host_vibrations(path: str) -> list[tuple[int, int, int, int]]:
    """The synthetic host's vibrate() calls: (ms, amplitude, marker, host realtime ms)."""
    out = []
    for line in read_text(path).splitlines():
        m = HOST_VIBRATE.match(line.strip())
        if m:
            out.append(tuple(int(x) for x in m.groups()))
    return out


def evdev_plays(path: str) -> int:
    """getevent's rumble plays (EV_FF of an effect id with a count)."""
    n = 0
    for line in read_text(path).splitlines():
        m = re.match(r"^(?:\[\s*[\d.]+\]\s+)?(?:/dev/input/event\d+: )?([0-9a-f]{4}) ([0-9a-f]{4}) ([0-9a-f]{8})$",
                     line.strip())
        if m and int(m.group(1), 16) == EV_FF and int(m.group(2), 16) < FF_RUMBLE and int(m.group(3), 16) > 0:
            n += 1
    return n


def zone_offset_s(zone: str) -> int:
    m = re.fullmatch(r"([+-])(\d\d)(\d\d)", zone.strip())
    if not m:
        raise Usage(f"--zone {zone!r} is not +HHMM or -HHMM")
    s = int(m.group(2)) * 3600 + int(m.group(3)) * 60
    return s if m.group(1) == "+" else -s


def service_vibrations(path: str, tag: str, zone_s: int, year: int) -> list[tuple[int, str]]:
    """dumpsys vibrator_manager's records (one line each, "MM-dd HH:mm:ss.SSS | ...") of
    the vibrations whose reason is tag: (their creation in the guest's realtime ms, the
    line), oldest first, each once."""
    import calendar
    seen: dict[int, str] = {}
    for line in read_text(path).splitlines():
        line = line.strip()
        m = GUEST_TIME.match(line)
        if m and f"reason: {tag} " not in line + " ":
            continue
        if not m:
            m = GUEST_TIME_OLD.match(line)
            if not m or (f"reason={tag}}}" not in line and
                         not re.search(r"\breason: " + re.escape(tag) + r"(?:,|$)", line)):
                continue
        mo, d, h, mi, sec, ms = (int(x) for x in m.groups())
        at = (calendar.timegm((year, mo, d, h, mi, sec, 0, 0, 0)) - zone_s) * 1000 + ms
        seen.setdefault(at, line)
    return sorted(seen.items())


def probe_light(path: str) -> dict[int, int]:
    """guest-probe light's lines: marker -> the guest's realtime ms it came."""
    out: dict[int, int] = {}
    for line in read_text(path).splitlines():
        m = re.match(r"^probe: light (\d+) at (\d+)$", line.strip())
        if m:
            out.setdefault(int(m.group(1)), int(m.group(2)))
    return out


def check_vibrate(dumpsys: str, host: str, probe: str, getevent: str, before: str | None, zone: str,
                  duration: int, count: int, within: int, year: int | None, amplitude: int | None = None) -> int:
    import time
    calls = host_vibrations(host)
    new = calls[len(host_vibrations(before)) if before else 0:]
    say(f"the host's vibrate() calls (ms, amplitude, marker, host realtime ms): {new}")
    ours = [c for c in new if c[0] == duration]
    rc = 0
    if len(ours) < count:
        say(f"FAIL: {len(ours)} host vibrations of {duration} ms, not {count}")
        rc = 1
    for d, a, _, _ in ours:
        if not 1 <= a <= 255 or (amplitude is not None and a != amplitude):
            say(f"FAIL: amplitude {a} of a {d} ms vibration is not {amplitude if amplitude is not None else '1..255'}")
            rc = 1
    plays = evdev_plays(getevent)
    say(f"rumble plays on the keyboard's event device: {plays}")
    if plays < count:
        say(f"FAIL: {plays} rumble plays on the keyboard's event device, not {count}")
        rc = 1
    zone_s = zone_offset_s(zone)
    year = year or time.gmtime(ours[0][3] / 1000 if ours else time.time()).tm_year
    records = service_vibrations(dumpsys, "van-bridges-test", zone_s, year)
    for at, line in records:
        say(f"VibratorManagerService at {at} ms: {line}")
    good = [r for r in records if "forwarded_to_input_devices" in r[1] and vibration_step(r[1], duration)]
    if len(good) < count:
        say(f"FAIL: {len(good)} of the service's vibrations of {duration} ms forwarded to the input devices, "
            f"not {count}")
        rc = 1
    # each host call against the service's vibration it served, both in the
    # guest's clock: the probe's time of the call's marker, which the host
    # pushed from the call, after the vibration's creation
    seen = probe_light(probe)
    used: set[int] = set()
    for d, a, marker, _ in ours:
        got = seen.get(marker)
        if got is None:
            say(f"FAIL: the guest's light sensor never showed marker {marker} of the {d} ms call")
            rc = 1
            continue
        start = max((at for at, _ in good if at <= got and at not in used), default=None)
        if start is None:
            say(f"FAIL: no vibration of the service before marker {marker} at {got} ms")
            rc = 1
            continue
        used.add(start)
        say(f"vibration created at {start} ms -> host's vibrate({d}, {a}) seen by the guest at {got} ms: "
            f"at most {got - start} ms")
        if got - start > within:
            say(f"FAIL: the host's vibrate() of the vibration created at {start} ms came up to {got - start} ms "
                f"after it, more than {within} ms")
            rc = 1
    return rc


def check_ime_frame(path: str) -> int:
    """The shown soft keyboard's area (its window's touchable region) in dumpsys window."""
    section, visible, frame, region = False, None, None, None
    for line in read_text(path).splitlines():
        if re.match(r"^\s+Window #\d+ Window\{[0-9a-f]+ u\d+ ", line):
            section = bool(re.search(r" InputMethod\}:\s*$", line))
            continue
        if not section:
            continue
        m = re.search(r"\bmViewVisibility=(0x[0-9a-f]+)", line)
        if m:
            visible = int(m.group(1), 16) == 0
        m = re.search(r"\bFrames: .*?\bframe=\[(-?\d+),(-?\d+)\]\[(-?\d+),(-?\d+)\]", line)
        if m:
            frame = [int(x) for x in m.groups()]
        # Region's toString: SkRegion((l,t,r,b)(l,t,r,b)...), SkRegion() for none
        m = re.search(r"\btouchable region=SkRegion\(((?:\(-?\d+,-?\d+,-?\d+,-?\d+\))*)\)", line)
        if m:
            rects = [[int(x) for x in r] for r in re.findall(r"\((-?\d+),(-?\d+),(-?\d+),(-?\d+)\)", m.group(1))]
            region = ([min(r[0] for r in rects), min(r[1] for r in rects), max(r[2] for r in rects),
                       max(r[3] for r in rects)] if rects else [])
    if frame is None:
        say(f"FAIL: no InputMethod window's frame in {path}")
        return 1
    if region is None:
        say(f"FAIL: no touchable region of the InputMethod window in {path}")
        return 1
    if not visible or not region or region[3] - region[1] < 200 or region[2] - region[0] < 200:
        say(f"FAIL: the soft keyboard is not shown (visible {visible}, frame {frame}, touchable region {region})")
        return 1
    print(" ".join(str(x) for x in region))
    return 0


LATIN_IME = "com.android.inputmethod.latin"


def check_keyboard_haptics(dumpsys: str, host: str, before: str, count: int, duration: int) -> int:
    rc = 0
    steps: dict[str, str] = {}
    prebaked: dict[str, str] = {}
    for line in read_text(dumpsys).splitlines():
        line = line.strip()
        m = GUEST_TIME.match(line)
        if m:
            if f"| {LATIN_IME} (" not in line:
                continue
            step, baked = f"played: Step={duration}ms" in line, "played: Prebaked=" in line
        else:
            # before API 35: the played effect, then originalEffect
            m = GUEST_TIME_OLD.match(line)
            if not m or not re.search(r"\bopPkg(?:=|: )" + re.escape(LATIN_IME) + ",", line):
                continue
            played = line.split(", originalEffect:", 1)[0]
            step, baked = vibration_step(played, duration), "Prebaked{" in played
        at = "{}-{} {}:{}:{}.{}".format(*m.groups())
        if "forwarded_to_input_devices" in line and step:
            steps.setdefault(at, line)
        elif baked:
            prebaked.setdefault(at, line)
    for at, line in sorted(steps.items()):
        say(f"LatinIME at {at}: {re.sub(r' +', ' ', line)[:200]}")
    say(f"LatinIME's records: {len(steps)} Step={duration}ms forwarded to the input devices, "
        f"{len(prebaked)} prebaked")
    if len(steps) < count:
        say(f"FAIL: {len(steps)} of LatinIME's key presses forwarded as a Step of {duration} ms, not {count}"
            + (f" ({len(prebaked)} prebaked: the overlay did not take)" if prebaked else ""))
        rc = 1
    calls = host_vibrations(host)[len(host_vibrations(before)):]
    say(f"the host's vibrate() calls (ms, amplitude, marker, host realtime ms): {calls}")
    ours = [c for c in calls if c[0] == duration]
    if len(ours) < count:
        say(f"FAIL: {len(ours)} host vibrations of {duration} ms, not {count}")
        rc = 1
    for d, a, _, _ in ours:
        if not 1 <= a <= 255:
            say(f"FAIL: amplitude {a} of a {d} ms vibration is not 1..255")
            rc = 1
    return rc


HISTORY = re.compile(r"^(\d{4}-\d\d-\d\d \d\d:\d\d:\d\d) (\S+)(?: (\S+))?$")


def secure_history(text: str) -> list[tuple[str, str, str]]:
    """The secure table's historical operations (time, operation, name)."""
    table, history, out = None, False, []
    for line in text.splitlines():
        m = re.match(r"^\s*(GLOBAL|SECURE|SYSTEM|CONFIG|SSAID) SETTINGS", line)
        if m:
            table, history = m.group(1), False
            continue
        if line.strip() == "Historical operations":
            history = table == "SECURE"
            continue
        if not history:
            continue
        h = HISTORY.match(line.strip())
        if h:
            out.append((h.group(1), h.group(2), h.group(3) or ""))
        else:
            history = False  # its operations end at a blank line
    return out


def naive_epoch(t: str) -> int:
    """A history time ("YYYY-MM-DD HH:MM:SS") read as UTC, in seconds."""
    return int(datetime.datetime.strptime(t, "%Y-%m-%d %H:%M:%S").replace(
        tzinfo=datetime.timezone.utc).timestamp())


SUBTYPE_HISTORY = "input_methods" + "_subtype_history"


def history_records_selection(text: str, before: str | None = None) -> str | None:
    """Where the input method subtype history is Android 13's record of the
    selection: the value before (before; unknown: the fresh data's
    "<input method>;-1", no subtype recorded) unchanged, or that fresh
    value become the selection ("<input method>;<subtype>") alone; the
    change in words, else None."""
    values = []
    for name in ("default" + "_input_method", "selected" + "_input_method_subtype", SUBTYPE_HISTORY):
        f = secure_setting(text, name)
        if f is None or not f.get("value"):
            return None
        values.append(f["value"])
    ime, subtype, history = values
    fresh = f"{ime};-1"
    was = before or fresh
    known = "" if before else " (the fresh data's)"
    if history == was:
        return f"{history}, as before{known}"
    if was == fresh and history == f"{ime};{subtype}":
        return f"{fresh}{known} -> {history}, the selection"
    return None


def check_ime_writes(path: str, since: int, now: int, uptime: float, zone: str,
                     records_selection: bool = False, history_before: str | None = None) -> int:
    zone_s = zone_offset_s(zone)
    text = read_text(path)
    history = secure_history(text)
    if not history:
        say("FAIL: no historical operations of the secure settings")
        return 1
    boot = now - uptime
    fits = []
    for offset in sorted({0, zone_s}):
        epochs = [naive_epoch(t) - offset for t, _, _ in history]
        if all(boot - 120 <= e <= now + 120 for e in epochs):
            fits.append(offset)
    if not fits:
        say(f"FAIL: the history's times ({history[-1][0]} .. {history[0][0]}) are not within the boot "
            f"in UTC or in {zone}")
        return 1
    rc = 0
    for offset in fits:
        name = "UTC" if offset == 0 else zone
        timed = [(naive_epoch(t) - offset, t, op, n) for t, op, n in history]
        writes = [h for h in timed if "input_method" in h[3] and h[2] in ("insert", "update", "delete", "reset")]
        before = [h for h in writes if h[0] < since]
        after = [h for h in writes if h[0] >= since]
        oldest = min(h[0] for h in timed)
        say(f"the secure settings' history in {name}: {len(history)} operations from {oldest - since:+d} s of "
            f"--since; input method writes before it: {len(before)} "
            f"({', '.join(sorted({h[3] for h in before})) or 'none'})")
        recorded = history_records_selection(text, history_before) if records_selection else None
        if after and records_selection and all(op == "update" and n == SUBTYPE_HISTORY for _, _, op, n in after):
            if recorded is not None:
                for e, t, op, n in sorted(after):
                    say(f"{t} ({e - since:+d} s) {op} {n}: {recorded} "
                        "(API 33's record of the selection at a package change)")
                after = []
            else:
                f = secure_setting(text, SUBTYPE_HISTORY)
                say(f"FAIL: the subtype history is {f.get('value') if f else None!r}: neither "
                    f"{history_before or 'the fresh data' + chr(39) + 's <input method>;-1'} nor the selection alone")
        if after:
            for e, t, op, n in sorted(after):
                say(f"FAIL: {t} ({e - since:+d} s) {op} {n}")
            say(f"FAIL: {len(after)} writes of Android's input method settings at or after --since")
            rc = 1
        elif oldest >= since:
            say(f"FAIL: the history begins {oldest - since:+d} s of --since, not before it: it may have lost a write")
            rc = 1
    return rc


# ---- notifications ----

LISTENER = "org.virtualandroidnext.notifications/org.virtualandroidnext.notifications.NotificationsListener"
LISTENER_SHORT = "org.virtualandroidnext.notifications/.NotificationsListener"


def host_notifications(path: str) -> list[dict]:
    out = []
    mark = "van-run-bridges: notification: "
    for line in read_text(path).splitlines():
        i = line.find(mark + "{")
        if i < 0:
            continue
        try:
            out.append(json.loads(line[i + len(mark):]))
        except ValueError:
            continue
    return out


FIELD = re.compile(r"^(\w+)(<=|>=|\^=|=)(.*)$", re.S)


def field_matches(n: dict, name: str, op: str, value: str) -> bool:
    if op == "=":
        return str(n.get(name)) == value
    if op == "^=":
        return name in n and str(n.get(name)).startswith(value)
    got = n.get(name)
    if not isinstance(got, (int, float)) or isinstance(got, bool):
        return False
    return got <= float(value) if op == "<=" else got >= float(value)


def check_notification(path: str, kind: str, key: str | None, fields: list[str], after: int) -> int:
    want = []
    for f in fields:
        m = FIELD.match(f)
        if not m:
            raise Usage(f"--field {f}: not NAME=VALUE, NAME^=PREFIX, NAME<=N or NAME>=N")
        if m.group(2) in ("<=", ">="):
            try:
                float(m.group(3))
            except ValueError as e:
                raise Usage(f"--field {f}: {m.group(3)!r} is no number") from e
        want.append((m.group(1), m.group(2), m.group(3)))
    got = host_notifications(path)[after:]
    for n in got:
        if n.get("kind") != kind or (key is not None and n.get("key") != key):
            continue
        if all(field_matches(n, name, op, v) for name, op, v in want):
            say(f"the host got {json.dumps(n, ensure_ascii=False)}")
            return 0
    kinds = sorted({n.get("kind", "?") for n in got})
    asked = ", ".join(name + op + v for name, op, v in want)
    say(f"FAIL: no {kind}{' of ' + key if key else ''}{' with ' + asked if want else ''} among the host's "
        f"{len(got)} notification calls after the first {after} ({', '.join(kinds) or 'none'})")
    return 1


def notification_value(path: str, kind: str, key: str, name: str) -> int:
    for n in reversed(host_notifications(path)):
        if n.get("kind") == kind and n.get("key") == key and name in n:
            print(n[name])
            return 0
    return 1


def png(width: int, height: int) -> bytes:
    """An opaque RGB pattern of that size (32-pixel blocks, so it compresses) as a PNG"""
    if not (0 < width <= 4096 and 0 < height <= 4096):
        raise Usage(f"png {width} {height}: sides of 1 to 4096")
    rows = bytearray()
    for y in range(height):
        rows.append(0)  # no filter
        for x in range(width):
            rows += bytes(((x // 32) * 37 % 256, (y // 32) * 59 % 256, 128))

    def chunk(name: bytes, data: bytes) -> bytes:
        return struct.pack(">I", len(data)) + name + data + struct.pack(">I", zlib.crc32(name + data) & 0xffffffff)

    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)) +
            chunk(b"IDAT", zlib.compress(bytes(rows), 9)) + chunk(b"IEND", b""))


def listener_state(text: str) -> tuple[bool, bool] | None:
    """(allowed, user set) of the helper's listener for user 0; None without the lines."""
    allowed = user_set = False
    at = None
    header = False
    for raw in text.splitlines():
        line = raw.strip()
        if line == "Allowed notification listeners:":
            at, header = "allowed", True
            continue
        if line == "Has user set:":
            at = "user_set"
            continue
        if line.startswith(("Approved uids", "All notification listeners")):
            at = None
            continue
        if at == "allowed":
            m = re.fullmatch(r"(.*) \(user: (\d+) isPrimary: (true|false)\)", line)
            if m and m.group(2) == "0" and m.group(3) == "true":
                if {LISTENER, LISTENER_SHORT} & {c.strip() for c in m.group(1).split(":")}:
                    allowed = True
        elif at == "user_set":
            m = re.fullmatch(r"userId=0 value=\{(.*)\}", line)
            if m and {LISTENER, LISTENER_SHORT} & {c.strip() for c in m.group(1).split(",")}:
                user_set = True
    return (allowed, user_set) if header else None


def check_listener(path: str, allowed: str, user_set: str) -> int:
    st = listener_state(read_text(path))
    if st is None:
        say("FAIL: no listeners' lines of the notification service")
        return 1
    want = (allowed == "yes", user_set == "yes")
    say(f"the helper's listener: allowed {'yes' if st[0] else 'no'}, user set {'yes' if st[1] else 'no'}")
    if st != want:
        say(f"FAIL: wanted allowed {allowed}, user set {user_set}")
        return 1
    return 0


def check_recents(path: str, absent: str) -> int:
    visible = []
    inside = False
    for line in read_text(path).splitlines():
        if line.strip().startswith("Visible recent tasks"):
            inside = True
            continue
        if inside:
            if line and not line.startswith("  "):
                break
            visible.append(line)
    tasks = [l for l in visible if l.strip().startswith("* RecentTaskInfo #")]
    found = [l.strip() for l in visible if absent in l]
    say(f"Recents: {len(tasks)} visible tasks")
    if found:
        say(f"FAIL: {absent} among them: {found[0][:200]}")
        return 1
    return 0


def check_launcher(paths: list[str], present: str, absent: str) -> int:
    seen_present = 0
    rc = 0
    for path in paths:
        try:
            root = ElementTree.fromstring(read_text(path))
        except ElementTree.ParseError as e:
            say(f"{path}: not a screen ({e})")
            continue
        labels = {n.get("text", "") for n in root.iter("node")} | {n.get("content-desc", "") for n in root.iter("node")}
        if present in labels:
            seen_present += 1
        if any(absent in label for label in labels):
            say(f"FAIL: {absent} on the launcher ({path})")
            rc = 1
    say(f"the launcher's screens: {len(paths)}, {present} on {seen_present} of them")
    if not seen_present:
        say(f"FAIL: {present} on none of the launcher's screens: they are not its app list")
        rc = 1
    return rc


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="op", required=True)
    p = sub.add_parser("ui")
    p.add_argument("xml")
    p.add_argument("what")
    p.add_argument("--nav-top", type=int, default=0)
    p = sub.add_parser("providers")
    p.add_argument("dumpsys")
    p.add_argument("ranchu")
    p.add_argument("google")
    p = sub.add_parser("bars")
    p.add_argument("png")
    p.add_argument("--tolerance", type=int, default=3)
    p.add_argument("--min-pixels", type=int, default=10000)
    p = sub.add_parser("fps")
    p.add_argument("a")
    p.add_argument("b")
    p.add_argument("--min", type=float, default=20)
    p.add_argument("--host", nargs=2)
    p = sub.add_parser("photo")
    p.add_argument("jpeg")
    p.add_argument("--lat", type=float)
    p.add_argument("--lon", type=float)
    p = sub.add_parser("sensors")
    p.add_argument("dumpsys")
    p.add_argument("probe")
    p = sub.add_parser("location")
    p.add_argument("dumpsys")
    p.add_argument("--lat", type=float, required=True)
    p.add_argument("--lon", type=float, required=True)
    p = sub.add_parser("battery")
    p.add_argument("samples", nargs="+")
    p = sub.add_parser("modem")
    p.add_argument("logcat")
    p.add_argument("crash")
    p.add_argument("props0")
    p.add_argument("props1")
    p.add_argument("--sim", choices=("on", "off"), default="off")
    p = sub.add_parser("cellular-default")
    p.add_argument("dumpsys")
    p = sub.add_parser("cellular")
    for name in ("--props", "--registry", "--addr", "--connectivity", "--dns", "--local", "--blob", "--dial",
                 "--radio", "--sms", "--logcat", "--crash", "--props-before"):
        p.add_argument(name, required=True)
    p.add_argument("--external")
    p.add_argument("--validated")
    p.add_argument("--captive-mode")
    p.add_argument("--runtime")
    p = sub.add_parser("calls")
    for name in ("--telecom", "--radio", "--host", "--runtime", "--logcat", "--crash", "--props-before", "--props",
                 "--number", "--emergency"):
        p.add_argument(name, required=True)
    p.add_argument("--after", type=int, required=True)
    p = sub.add_parser("uwb")
    p.add_argument("logcat")
    p.add_argument("crash")
    p.add_argument("props")
    p = sub.add_parser("health")
    p.add_argument("logcat")
    p.add_argument("crash")
    p.add_argument("windows")
    p.add_argument("props")
    p.add_argument("--busy", nargs=2)
    p = sub.add_parser("audio-out")
    p.add_argument("play")
    p.add_argument("speaker")
    p.add_argument("--flinger")
    p.add_argument("--logcat")
    p = sub.add_parser("audio-in")
    p.add_argument("record")
    p.add_argument("--flinger")
    p.add_argument("--logcat")
    p.add_argument("--host")
    p = sub.add_parser("wifi")
    p.add_argument("--status", required=True)
    p.add_argument("--addr", required=True)
    p.add_argument("--connectivity", required=True)
    p.add_argument("--dns", required=True)
    p.add_argument("--dns-want", default="any")
    p.add_argument("--local", required=True)
    p.add_argument("--blob", required=True)
    p.add_argument("--external")
    p.add_argument("--want-validated", action="store_true")
    p.add_argument("--captive-mode")
    p = sub.add_parser("validated")
    p.add_argument("dumpsys")
    p.add_argument("--cellular", action="store_true")
    p = sub.add_parser("offs")
    p.add_argument("runtime_log")
    p.add_argument("--at-end", action="append", default=[])
    p = sub.add_parser("evdev")
    p.add_argument("getevent")
    p.add_argument("name")
    p = sub.add_parser("ime")
    p.add_argument("dumpsys")
    g = p.add_mutually_exclusive_group(required=True)
    g.add_argument("--shown", action="store_true")
    g.add_argument("--hidden", action="store_true")
    p.add_argument("--ime", default=LATIN)
    p = sub.add_parser("imekey")
    p.add_argument("windows")
    p.add_argument("--column", type=float, default=0.5)
    p.add_argument("--row", type=float, default=0.47)
    p = sub.add_parser("setting")
    p.add_argument("dumpsys")
    p.add_argument("name")
    p.add_argument("--value", required=True)
    g = p.add_mutually_exclusive_group()
    g.add_argument("--by")
    g.add_argument("--not-by")
    p = sub.add_parser("vibrate")
    p.add_argument("dumpsys")
    p.add_argument("host")
    p.add_argument("probe")
    p.add_argument("getevent")
    p.add_argument("--before")
    p.add_argument("--zone", required=True)
    p.add_argument("--year", type=int)
    p.add_argument("--duration", type=int, default=300)
    p.add_argument("--count", type=int, default=3)
    p.add_argument("--within", type=int, default=100)
    p.add_argument("--amplitude", type=int)
    p = sub.add_parser("ime-frame")
    p.add_argument("dumpsys")
    p = sub.add_parser("keyboard-haptics")
    p.add_argument("dumpsys")
    p.add_argument("host")
    p.add_argument("--before", required=True)
    p.add_argument("--count", type=int, default=4)
    p.add_argument("--duration", type=int, default=12)
    p = sub.add_parser("ime-writes")
    p.add_argument("dumpsys")
    p.add_argument("--since", type=int, required=True)
    p.add_argument("--now", type=int, required=True)
    p.add_argument("--uptime", type=float, required=True)
    p.add_argument("--zone", required=True)
    p.add_argument("--history-records-selection", action="store_true")
    p.add_argument("--history-before")
    p = sub.add_parser("notification")
    p.add_argument("log")
    p.add_argument("kind")
    p.add_argument("--key")
    p.add_argument("--field", action="append", default=[])
    p.add_argument("--after", type=int, default=0)
    p = sub.add_parser("notification-count")
    p.add_argument("log")
    p = sub.add_parser("notification-value")
    p.add_argument("log")
    p.add_argument("kind")
    p.add_argument("--key", required=True)
    p.add_argument("--name", required=True)
    p = sub.add_parser("png")
    p.add_argument("width", type=int)
    p.add_argument("height", type=int)
    p = sub.add_parser("listener")
    p.add_argument("dumpsys")
    p.add_argument("--allowed", choices=["yes", "no"], required=True)
    p.add_argument("--user-set", choices=["yes", "no"], required=True)
    p = sub.add_parser("recents")
    p.add_argument("dumpsys")
    p.add_argument("--absent", required=True)
    p = sub.add_parser("launcher")
    p.add_argument("xmls", nargs="+")
    p.add_argument("--present", required=True)
    p.add_argument("--absent", required=True)
    p = sub.add_parser("bluetooth-on")
    p.add_argument("dumpsys")
    p = sub.add_parser("bluetooth-enable")
    p.add_argument("logcat")
    p.add_argument("props")
    p = sub.add_parser("bluetooth-scan")
    p.add_argument("logcat")
    p = sub.add_parser("bluetooth-counts")
    p.add_argument("runtime_log")
    p = sub.add_parser("ble-probe")
    p.add_argument("output")
    p.add_argument("--mode", choices=("scan", "gatt"), required=True)
    p.add_argument("--devices", type=int, default=1)
    p.add_argument("--connectable", type=int, default=0)
    p = sub.add_parser("ble-host")
    p.add_argument("kernel_log")
    p.add_argument("runtime_log")
    p = sub.add_parser("bluetooth-le-counts")
    p.add_argument("runtime_log")
    p = sub.add_parser("bluetooth-end")
    p.add_argument("dumpsys")
    p.add_argument("logcat")
    p.add_argument("crash")
    p.add_argument("windows")
    p.add_argument("props")
    p.add_argument("runtime_log")
    p.add_argument("--pids", nargs=2, required=True)
    a = ap.parse_args()
    try:
        if a.op == "ui":
            return check_ui(a.xml, a.what, a.nav_top)
        if a.op == "providers":
            return check_providers(a.dumpsys, a.ranchu, a.google)
        if a.op == "bars":
            return check_bars(a.png, a.tolerance, a.min_pixels)
        if a.op == "fps":
            return check_fps(a.a, a.b, a.min, a.host)
        if a.op == "photo":
            return check_photo(a.jpeg, a.lat, a.lon)
        if a.op == "sensors":
            return check_sensors(a.dumpsys, a.probe)
        if a.op == "location":
            return check_location(a.dumpsys, a.lat, a.lon)
        if a.op == "battery":
            return check_battery(a.samples)
        if a.op == "audio-out":
            return check_audio_out(a.play, a.speaker, a.flinger, a.logcat)
        if a.op == "audio-in":
            return check_audio_in(a.record, a.flinger, a.logcat, a.host)
        if a.op == "offs":
            return check_offs(a.runtime_log, a.at_end)
        if a.op == "evdev":
            return check_evdev(a.getevent, a.name)
        if a.op == "ime":
            return check_ime(a.dumpsys, a.shown, a.ime)
        if a.op == "imekey":
            return check_imekey(a.windows, a.column, a.row)
        if a.op == "setting":
            return check_setting(a.dumpsys, a.name, a.value, a.by, a.not_by)
        if a.op == "vibrate":
            return check_vibrate(a.dumpsys, a.host, a.probe, a.getevent, a.before, a.zone, a.duration, a.count,
                                 a.within, a.year, a.amplitude)
        if a.op == "ime-frame":
            return check_ime_frame(a.dumpsys)
        if a.op == "keyboard-haptics":
            return check_keyboard_haptics(a.dumpsys, a.host, a.before, a.count, a.duration)
        if a.op == "ime-writes":
            return check_ime_writes(a.dumpsys, a.since, a.now, a.uptime, a.zone, a.history_records_selection,
                                    a.history_before)
        if a.op == "modem":
            return check_modem(a.logcat, a.crash, a.props0, a.props1, a.sim)
        if a.op == "cellular-default":
            return check_cellular_default(a.dumpsys)
        if a.op == "cellular":
            return check_cellular(a)
        if a.op == "calls":
            return check_calls(a)
        if a.op == "uwb":
            return check_uwb(a.logcat, a.crash, a.props)
        if a.op == "notification":
            return check_notification(a.log, a.kind, a.key, a.field, a.after)
        if a.op == "notification-count":
            print(len(host_notifications(a.log)))
            return 0
        if a.op == "notification-value":
            return notification_value(a.log, a.kind, a.key, a.name)
        if a.op == "png":
            print(base64.b64encode(png(a.width, a.height)).decode("ascii"))
            return 0
        if a.op == "listener":
            return check_listener(a.dumpsys, a.allowed, a.user_set)
        if a.op == "recents":
            return check_recents(a.dumpsys, a.absent)
        if a.op == "launcher":
            return check_launcher(a.xmls, a.present, a.absent)
        if a.op == "bluetooth-on":
            return check_bluetooth_on(a.dumpsys)
        if a.op == "bluetooth-enable":
            return check_bluetooth_enable(a.logcat, a.props)
        if a.op == "bluetooth-scan":
            return check_bluetooth_scan(a.logcat)
        if a.op == "bluetooth-counts":
            return check_bluetooth_counts(a.runtime_log)
        if a.op == "ble-probe":
            return check_ble_probe(a.output, a.mode, a.devices, a.connectable)
        if a.op == "ble-host":
            return check_ble_host(a.kernel_log, a.runtime_log)
        if a.op == "bluetooth-le-counts":
            return check_bluetooth_le_counts(a.runtime_log)
        if a.op == "bluetooth-end":
            return check_bluetooth_end(a.dumpsys, a.logcat, a.crash, a.windows, a.props, a.runtime_log, a.pids)
        if a.op == "wifi":
            return check_wifi(a)
        if a.op == "validated":
            return check_validated(a.dumpsys, a.cellular)
        return check_health(a.logcat, a.crash, a.windows, a.props, a.busy)
    except Usage as e:
        print(f"bridges-check: {e}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())

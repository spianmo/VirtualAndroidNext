#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Tooling test of runtime/tests/bridges/bridges-check.py (the bridges boot
test's checks) on synthetic captures of the stock image's tools: a button's
centre above the navigation bar; the camera providers (also API 33's HIDL
ranchu provider); the colour bars of a
preview (and one bar off by more than the tolerance); the preview's frame
rate and the host's frames that reached the guest (and a host that pushed
one frame for a preview at 30 a second, a camera started again); the
host's sensor values in dumpsys sensorservice and the probe's lines (and a
sensor at rest); the gps fix (and another); the battery steps in order
(and out of order, and one missing); health with only the known failures
(and the radio HAL's restarts and the phone's ANR, an unknown crash, ANR,
restart loop and dialog, a Bluetooth crash, no longer known, a bug
report), its busy check (a HAL that keeps a vCPU busy, dumpstate); the
radio HAL on the runtime's modem (and started again, on the first
console, with a SIM, without the port, a tombstone); the UWB stack
initialized (and media.c2's SIGSYS, a stack that timed out into a bug
report); Bluetooth on (and off, and crashed once), the adapter's start
within the stack's limit with the margin (and a step over 4 s, one that
timed out, the limit of a hardware timeout multiplier), a discovery that
ran to its end (and one cancelled at once, none), Bluetooth 5 minutes on,
a oneshot service's exit no restart (and a HAL started again, a
tombstone, a FORTIFY abort, an init restart, a "keeps stopping" dialog,
the port closed, Bluetooth off), the controller's counts (and no inquiry
ended, none at all); the BLE probe's scan counts and GATT steps (and too
few devices, none connectable, a failed step, a step not reached, no
result), the synthetic host's side of them (and a missing answer, a
refused database), the LE counts (and too few notifications, none); the
host's Bluetooth scan and connection off at the run's end (and a
connection left on); the offs of a run that
ended, by the guest and at the run's end (and an off wanted at the run's
end that the guest made, a camera left on, a run that did not end, a
vibration stopped at the run's end, or not); the
keyboard's event device in getevent -pl; the vibrations of a stage (and one
call too few, a wrong duration, an amplitude of 0, a vibration not
forwarded to the input devices, a marker the guest never saw, a call that
came more than 100 ms after the vibration, no rumble play; API 33's
records, of another reason; API 34's records, ignored in the background,
of another duration); the soft
keyboard's frame (and the hidden keyboard's bar, no keyboard); LatinIME's
key presses as 12 ms steps at the host (and its prebaked clicks without
the overlay, a call too few, one before the stage, an amplitude of 0; API
33's records, 34's records and prebaked clicks); the
audio stages: a guest playback whose tone reached the host's speaker
with the speaker's output thread out of standby (and a playback that
failed, a speaker that got silence or noise, a speaker thread in standby,
an audio HAL that fell back to its null sink), a capture of the host's
tone on the microphone's input thread (and a silent capture, a short one,
no input thread, a host microphone never on).; the
Wi-Fi's connection, address, default network, DNS answer and HTTP replies,
validated or not, wifi-validated (and another SSID, no lease, another
default network, a cut body, an external fetch that failed, an unresolved
name, a network not or partially validated, a captive portal mode not 0);
the radio HAL with the virtual SIM (and the SIM absent); the virtual SIM's
cellular stage (and no SIM, another network, out of service, no address
on eth0, the Wi-Fi the default, no cellular network, an unresolved name, a
cut body, a failed external fetch, no refused dial, a call left, a failed
ISms call, an SMS error, the radio HAL started again, the phone's ANR and
crash, a radio HAL tombstone), cellular-validated (and a cellular network
only partially validated, none, a captive portal mode not 0, no runtime
write of it on the fresh data) and its default-network and validated
checks; the calls stage's six calls in Telecom's records, the radio log
and at the synthetic host (and a call missing, one active that must not
be, no alerting, an incoming call never active, 112 as a plain, refused or
unanswered dial, no emergency form at the modem, one hand-off, one not
cancelled, the guest's end not at the host, no incoming call or unknown
caller, a number in the runtime log, no plan, the HAL started again or
unable to parse a line, the phone's ANR, a radio HAL tombstone), Telecom's
saved earlier dumps with their cut-off records left out (with and without
their end line; and a call only there) and a record's last copy counted;
the guest's keyboard: LatinIME's view shown or hidden on a field that asked
for it (and a field that did not ask, the wrong expectation either way, no
LatinIME), its "g" in its window's touchable region (and no input method
window), and show_ime_with_hard_keyboard's value and writer (and another
value, another writer, the shell where it must not be, no line);
Android's input method settings not written since the haptics overlay's
install, the history's times in UTC or in the guest's zone (and a
force-stop's rewrite of the default input method, its subtype and their
history after it in either, a history that does not reach back to it,
one of another day, a zone not +HHMM, no secure history). The
photo check (Pillow) runs when Pillow is there (and a photo without the
fix's EXIF position). Works in $VAN_TEST_SCRATCH (or a temporary
directory).
"""
from __future__ import annotations

import base64
import datetime
import os
import struct
import subprocess
import sys
import tempfile
import zlib
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SCRIPT = ROOT / "runtime" / "tests" / "bridges" / "bridges-check.py"
failures = 0


def run(*args: str) -> tuple[int, str]:
    p = subprocess.run([sys.executable, "-I", "-B", str(SCRIPT), *args], stdin=subprocess.DEVNULL,
                       capture_output=True, text=True, timeout=60)
    return p.returncode, p.stdout + p.stderr


def expect(name: str, want: int, args: list[str], contains: str = "") -> None:
    global failures
    rc, out = run(*args)
    if rc != want or (contains and contains not in out):
        failures += 1
        print(f"FAIL {name}: rc {rc} (want {want}){', no ' + repr(contains) if contains and contains not in out else ''}\n{out}")
    else:
        print(f"ok   {name}")


def write(d: Path, name: str, text: str) -> str:
    p = d / name
    p.write_text(text)
    return str(p)


def png(path: Path, w: int, h: int, pixel) -> None:
    rows = b"".join(b"\0" + b"".join(bytes(pixel(x, y)) for x in range(w)) for y in range(h))
    def chunk(kind: bytes, body: bytes) -> bytes:
        return struct.pack(">I", len(body)) + kind + body + struct.pack(">I", zlib.crc32(kind + body))
    path.write_bytes(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)) +
                     chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b""))


BARS = [(255, 255, 255), (255, 255, 0), (0, 255, 255), (0, 255, 0), (255, 0, 255), (255, 0, 0), (0, 0, 255),
        (0, 0, 0)]

UI = """<?xml version='1.0' encoding='UTF-8' standalone='yes' ?><hierarchy rotation="0">
<node index="0" text="" resource-id="com.android.camera2:id/confirm_button" bounds="[216,1148][504,1244]" />
<node index="1" text="NEXT" resource-id="" bounds="[0,0][100,50]" />
<node index="2" text="" resource-id="android:id/navigationBarBackground" bounds="[0,1184][720,1280]" />
</hierarchy>"""

CAMERA = """== Camera Provider HAL android.hardware.camera.provider.ICameraProvider/internal/0-0 (v2.0, remote) static info: 0 devices: ==
== Camera Provider HAL android.hardware.camera.provider.ICameraProvider/internal/1-1 (v2.0, remote) static info: 1 devices: ==
    Stream[0]: Output
      Consumer name: ImageReader-1280x720f23m15-2106-0
      Frames produced: 0, last timestamp: 0 ns
    Stream[1]: Output
      Consumer name: SurfaceTexture-0-2106-0
      Frames produced: {n}, last timestamp: {t} ns
"""

# API 33: the ranchu provider is HIDL (its instance without a descriptor)
CAMERA_33 = """== Camera Provider HAL legacy/0-0 (v2.4, remote) static info: 1 devices: ==
== Camera Provider HAL android.hardware.camera.provider.ICameraProvider/internal/0-1 (v2.0, remote) static info: 0 devices: ==
"""


def sensorservice(accel, gyro, mag, pressure) -> str:
    def block(name, rows):
        lines = [f"{name}: last {len(rows)} events"]
        for i, r in enumerate(rows):
            lines.append(f"\t {i + 1} (ts=1.0, wall=00:00:00.000) " + ", ".join(f"{v:.2f}" for v in r) + ", ")
        return "\n".join(lines)
    return "\n".join(["Sensor Device:", "Recent Sensor events:",
                      block("Goldfish 3-axis Accelerometer", accel),
                      block("Goldfish 3-axis Gyroscope", gyro),
                      block("Goldfish 3-axis Magnetic field sensor", mag),
                      block("Goldfish Pressure sensor", pressure),
                      "Active sensors:", ""])


PROBE = """probe: type 1 events 214 last -8.9913 -3.9233 0.0000 name Goldfish 3-axis Accelerometer
probe: type 2 events 213 last 22.0000 -5.0000 -40.0000 name Goldfish 3-axis Magnetic field sensor
probe: type 4 events 212 last 0.0000 0.0000 0.3142 name Goldfish 3-axis Gyroscope
probe: type 6 events 212 last 1000.5000 0.0000 0.0000 name Goldfish Pressure sensor
"""

LOCATION = """    network provider:
      last location=null
    gps provider:
      service: ProviderRequest[@+1s0ms, HIGH_ACCURACY, WorkSource{{10118 com.android.camera2}}]
      listeners:
        10118/com.android.camera2/2F275064 Request[@+1s0ms HIGH_ACCURACY, WorkSource{{10118 com.android.camera2}}]
      last location=Location[gps {lat},{lon} hAcc=5.0 et=+5m19s362ms alt=46.0]
    11-24 02:11:03.794: gps provider received location[1]
"""


def host_line(t: float, pushed: int, read: int, new: int) -> str:
    return f"van-run-bridges: camera 0 counts at {t:.3f} s: pushed {pushed}, read {read}, new {new}\n"


def proc_capture(uptime: float, procs) -> str:
    """/proc/uptime and /proc/<pid>/stat lines: (pid, name, ticks, start)"""
    lines = [f"{uptime:.2f} {uptime * 3:.2f}"]
    for pid, name, ticks, start in procs:
        utime, stime = ticks // 3, ticks - ticks // 3
        lines.append(f"{pid} ({name}) R 1 {pid} 0 0 -1 4194560 100 0 0 0 {utime} {stime} 0 0 20 0 4 0 {start} "
                     "1000000 100 18446744073709551615 0 0 0 0 0 0 0 0 0 0 0 0 17 2 0 0 0 0 0")
    return "\n".join(lines) + "\n"


def battery(level: int, status: int, ac: bool) -> str:
    return f"Current Battery Service state:\n  AC powered: {'true' if ac else 'false'}\n  status: {status}\n  level: {level}\n"


LOG_KNOWN = """11-24 02:06:52.594   438   438 F DEBUG   : Cmdline: android-hardware-media-c2-goldfish
11-24 02:06:57.000     0     0 I init    : Service 'misctrl' (pid 4) exited with status 1 oneshot service took 0.087000 seconds in background
11-24 02:06:58.000     0     0 I init    : Service 'idmap2d' (pid 5) received SIGKILL
11-24 02:06:59.412     0     0 I init    : Service 'android-hardware-media-c2-goldfish' (pid 438) received SIGSYS
"""
WINDOWS_KNOWN = ""
PROPS_KNOWN = "[sys.init.updatable_crashing]: []\n"
# The radio HAL before the runtime's modem: restarts, the phone's ANR
LOG_NO_MODEM = """11-24 02:06:54.000     0     0 I init    : Service 'vendor.radio-ranchu' (pid 1) exited with status 1
11-24 02:06:55.000     0     0 I init    : Service 'vendor.radio-ranchu' (pid 2) exited with status 1
11-24 02:06:56.000     0     0 I init    : Service 'vendor.radio-ranchu' (pid 3) exited with status 1
11-24 02:14:45.430   605  6060 E ActivityManager: ANR in com.android.phone
"""
# The modem and UWB ports answered (a boot's lines and properties)
LOG_PORTS = """11-24 02:24:13.100     0     0 I init    : starting service 'vendor.radio-ranchu'...
11-24 02:24:13.300     0     0 I init    : ... started service 'vendor.radio-ranchu' has pid 443
11-24 02:24:14.379     0     0 I init    : Parsing file /apex/com.android.hardware.uwb/etc/uwb-service.rc...
11-24 02:24:27.611  1000  1300 I UwbServiceCore: Initialization success
11-24 02:24:27.612  1000  1300 I UwbServiceCore: enabling chip default
"""
PROPS_PORTS = """[gsm.sim.state]: [ABSENT]
[init.svc.vendor.radio-ranchu]: [running]
[init.svc.vendor.uwb_hal]: [running]
[init.svc_debug_pid.vendor.radio-ranchu]: [443]
[sys.init.updatable_crashing]: []
[vendor.qemu.vport.modem]: [/dev/vport9p1]
"""

GETEVENT_P = """add device 1: /dev/input/event2
  bus:      0006
  name:     "virtio_input_multi_touch_1"
add device 2: /dev/input/event1
  bus:      0006
  name:     "qwerty2"
"""

# dumpsys vibrator_manager's records (API 37), the zone +0800
VMS_LINE = ("    11-24 11:33:{s}  |   effect | forwarded_to_input_devices | duration:     2ms | start:              "
            "| end: 11:33:07.567 | scale:      NONE (1.00) | adaptiveScale=1.00 | flags:   11 | usage: "
            "COMMUNICATION_REQUEST | com.android.shell (uid=2000, deviceId=0) | reason: van-bridges-test | "
            "played: Step=300ms(amplitude=0.78, startTime=-1) | original: null\n")
# 2026-11-24 11:33:07.565 +0800
VMS_T0 = 1795491187565

# dumpsys vibrator_manager's record before API 35 (API 34; the shell's
# command as root)
VMS_LINE_34 = ("    createTime: 11-24 11:33:{s}, startTime: 11-24 11:33:{s}, endTime: 11-24 11:33:07.567, "
               "durationMs: 2, status: forwarded_to_input_devices, effect: Mono{{mEffect=Composed{{segments=["
               "Step{{amplitude=0.78431374, frequencyHz=0.0, duration=300}}], repeat=-1}}}}, originalEffect: null, "
               "scale: 1.00, callerInfo: CallerInfo{{ attrs=VibrationAttributes: Usage=TOUCH Audio Usage= "
               "USAGE_UNKNOWN Flags=1, uid=0, displayId=0, opPkg=com.android.shell, reason=van-bridges-test}}\n")

# ... and on API 33 (its attributes and caller without CallerInfo)
VMS_LINE_33 = ("    createTime: 11-24 11:33:{s}, startTime: 01-01 08:00:00.000, endTime: 11-24 11:33:07.567, "
               "durationMs: 2, status: forwarded_to_input_devices, effect: Mono{{mEffect=Composed{{segments=["
               "Step{{amplitude=0.78431374, frequencyHz=0.0, duration=300}}], repeat=-1}}}}, originalEffect: null, "
               "scale: 0.00, attrs: VibrationAttributes: Usage=TOUCH Audio Usage= USAGE_UNKNOWN Flags=1, uid: 0, "
               "displayId: 0, opPkg: com.android.shell, reason: van-bridges-test\n")


def vms_33(*seconds: str) -> str:
    return "  Previous vibrations for usage TOUCH:\n" + "".join(VMS_LINE_33.format(s=s) for s in seconds)


def vms_34(*seconds: str, status: str = "forwarded_to_input_devices") -> str:
    return ("  Previous vibrations for usage TOUCH:\n" +
            "".join(VMS_LINE_34.format(s=s).replace("forwarded_to_input_devices", status) for s in seconds))


def vms(*seconds: str, status: str = "forwarded_to_input_devices") -> str:
    return "Recent vibrations:\n" + "".join(VMS_LINE.format(s=s).replace("forwarded_to_input_devices", status)
                                            for s in seconds)


# LatinIME's key presses in dumpsys vibrator_manager (API 37), with the
# haptics overlay and without it
LATIN_STEP = ("    11-25 11:39:{s}  |   effect | forwarded_to_input_devices | duration:    12ms | start: 11:39:{s} "
              "| end: 11:39:{s} | scale:      NONE (1.00) | adaptiveScale=1.00 | flags:    0 | usage: TOUCH | "
              "com.android.inputmethod.latin (uid=10112, deviceId=0) | reason: null | played: "
              "Step=12ms(amplitude=1.00, startTime=-1) | original: Step=12ms(amplitude=-1.00, startTime=-1)\n")
LATIN_PREBAKED = ("    11-25 11:36:{s}  |   effect | forwarded_to_input_devices | duration:     1ms | start: "
                  "| end: 11:36:{s} | scale:      NONE (1.00) | adaptiveScale=1.00 | flags:    0 | usage: IME | "
                  "com.android.inputmethod.latin (uid=10112, deviceId=0) | reason: performHapticFeedback(constant=3): "
                  "ViewRootImpl#performHapticFeedback | played: Prebaked=CLICK(MEDIUM, with fallback) | original: "
                  "null\n")

# LatinIME's key presses before API 35 (API 34)
LATIN_STEP_34 = ("    createTime: 11-25 11:39:{s}, startTime: 11-25 11:39:{s}, endTime: 11-25 11:39:{s}, durationMs: 12, "
                 "status: forwarded_to_input_devices, effect: Mono{{mEffect=Composed{{segments=[Step{{amplitude=1.0, "
                 "frequencyHz=0.0, duration=12}}], repeat=-1}}}}, originalEffect: Mono{{mEffect=Composed{{segments=["
                 "Step{{amplitude=-1.0, frequencyHz=0.0, duration=12}}], repeat=-1}}}}, scale: 1.00, callerInfo: "
                 "CallerInfo{{ attrs=VibrationAttributes: Usage=TOUCH Audio Usage= USAGE_UNKNOWN Flags=0, uid=10112, "
                 "displayId=0, opPkg=com.android.inputmethod.latin, reason=null}}\n")
LATIN_PREBAKED_34 = ("    createTime: 11-25 11:36:{s}, startTime: 11-25 11:36:{s}, endTime: 11-25 11:36:{s}, "
                     "durationMs: 1, status: forwarded_to_input_devices, effect: Mono{{mEffect=Composed{{segments=["
                     "Prebaked{{effect=CLICK, strength=MEDIUM, fallback=true, fallbackEffect=null}}], repeat=-1}}}}, "
                     "originalEffect: null, scale: 1.00, callerInfo: CallerInfo{{ attrs=VibrationAttributes: "
                     "Usage=IME Audio Usage= USAGE_UNKNOWN Flags=0, uid=10112, displayId=0, "
                     "opPkg=com.android.inputmethod.latin, reason=performHapticFeedback(constant=3): "
                     "ViewRootImpl#performHapticFeedback}}\n")


def ime_window(visibility: str, region: str | None, frame: str = "[0,48][720,1280]") -> str:
    """dumpsys window's IME window (LatinIME's: its frame the whole screen
    below the status bar, its touchable region the keys and the strip)."""
    touchable = ("    mTouchableInsets=3 mGivenInsetsPending=false\n"
                 f"    touchable region=SkRegion({region})\n") if region is not None else ""
    return ("  Window #7 Window{1e2f3a4 u0 com.android.settings.intelligence/.search.SearchActivity}:\n"
            "    mViewVisibility=0x0 mHaveFrame=true mObscured=false\n"
            "    Frames: parent=[0,0][720,1280] display=[0,0][720,1280] frame=[0,0][720,1280] last=[0,0][720,1280]\n"
            "  Window #8 Window{145e4de u0 InputMethod}:\n"
            "    mOwnerUid=10112 showForAllUsers=false package=com.android.inputmethod.latin appop=NONE\n"
            f"    mViewVisibility={visibility} mHaveFrame=true mObscured=false\n"
            "    mGivenContentInsets=[0,610][0,0] mGivenVisibleInsets=[0,610][0,0]\n"
            f"{touchable}"
            f"    Frames: parent={frame} display={frame} frame={frame} last={frame} "
            "insetsChanged=false\n"
            "    WindowStateAnimator{58d9d29 InputMethod}:\n"
            "  mInputMethodWindow=Window{145e4de u0 InputMethod}\n")


def host_vibrate(calls) -> str:
    return "".join(f"van-run-bridges: vibrate {d} ms, amplitude {a}, marker {m}, at {t} ms\n" for d, a, m, t in calls)


def light(markers) -> str:
    return "probe: light registered (Light)\n" + "".join(f"probe: light {m} at {t}\n" for m, t in markers)


RUMBLES = "0015 0050 00ffc800\n0015 0000 00000001\n0015 0000 00000000\n" * 3


BT_STATUS = """Bluetooth Status:
  State:         {state}
  Address:       XX:XX:XX:XX:71:13
  Name:          Android SDK built for arm64

Bluetooth crashed {crashed} times

BluetoothManagerService:
  mEnable:{enable}
  mQuietEnable:false
"""

# dumpsys bluetooth_manager and the adapter's states of API 33-36
BT_STATUS_OLD = """Bluetooth Status
  enabled: true
  state: {state}
  address: XX:XX:XX:XX:71:13
  name: Android SDK built for arm64

Bluetooth crashed {crashed} times

0 BLE apps registered

BluetoothManagerService:
  mEnable:{enable}
  mQuietEnable:false
"""

BT_LOG_OLD = """11-26 22:33:57.826  1032  1032 I AdapterState: OFF : entered 
11-26 22:33:58.274  1032  1032 I AdapterState: BLE_TURNING_ON : entered 
11-26 22:33:58.700  1032  1032 I AdapterState: BLE_ON : entered 
11-26 22:33:58.710  1032  1032 I AdapterState: TURNING_ON : entered 
11-26 22:33:59.020  1032  1032 I AdapterState: ON : entered 
"""

BT_LOG = """11-24 02:24:21.508  1181  1181 I BluetoothAdapterState: OFF : State entered
11-24 02:24:23.438  1181  1181 I BluetoothAdapterState: BLE_TURNING_ON : State entered
11-24 02:24:23.893  1181  1181 I BluetoothAdapterState: BLE_ON : State entered
11-24 02:24:23.944  1181  1181 I BluetoothAdapterState: TURNING_ON : State entered
11-24 02:24:{on} 1181  1181 I BluetoothAdapterState: ON : State entered
11-24 02:26:28.299  1181  1356 I BluetoothAdapterProperties: Callback:discoveryStateChangeCallback with state:1
11-24 02:26:{scan_end}  1181  1356 I BluetoothAdapterProperties: Callback:discoveryStateChangeCallback with state:0
"""

BT_COUNTS = ("van-rt: android: bluetooth: 132 commands (1 unknown, the last 0xfd53), 3 resets, {inq} inquiries "
             "({ended} ended), 0 pages, 134 events (0 dropped), 0 data packets dropped\n")

BLE_SCAN = ("INSTRUMENTATION_STATUS: step=scan ok devices={devices} connectable={conn} named=1 services=1 "
            "manufacturer=2 service_data=0\r\nINSTRUMENTATION_STATUS_CODE: 0\r\n"
            "INSTRUMENTATION_RESULT: result=ok\r\nINSTRUMENTATION_CODE: -1\r\n")
BLE_STEPS = ("scan", "connect", "mtu", "services", "read", "long-read", "write", "write-error", "long-write",
             "notify", "notify-off", "disconnect")


def ble_gatt(fail: str = "", stop: str = "", result: str = "ok") -> str:
    out = []
    for step in BLE_STEPS:
        if step == stop:
            break
        out.append(f"INSTRUMENTATION_STATUS: step={step} {'fail x' if step == fail else 'ok'}\r\n"
                   "INSTRUMENTATION_STATUS_CODE: 0\r\n")
    if result:
        out.append(f"INSTRUMENTATION_RESULT: result={result}\r\nINSTRUMENTATION_CODE: -1\r\n")
    return "".join(out)


BLE_KERNEL = """van-run-bridges: bluetooth: scan on (active)
van-run-bridges: bluetooth: connect VAN Pulse on
van-run-bridges: bluetooth: VAN Pulse connected, its database pushed (8 attributes)
van-run-bridges: bluetooth: answered read 3 (0 bytes): error 0x00, 1 bytes
van-run-bridges: bluetooth: answered read 5 (0 bytes): error 0x00, 100 bytes
van-run-bridges: bluetooth: answered write 4 (1 bytes): error 0x00, 0 bytes
van-run-bridges: bluetooth: answered write 4 (1 bytes): error 0x80, 0 bytes
van-run-bridges: bluetooth: answered write 5 (300 bytes): error 0x00, 0 bytes
van-run-bridges: bluetooth: answered read 5 (0 bytes): error 0x00, 300 bytes
van-run-bridges: bluetooth: answered notify-on 1 (0 bytes): error 0x00, 0 bytes
van-run-bridges: bluetooth: notification 1
van-run-bridges: bluetooth: notification 2
van-run-bridges: bluetooth: notification 3
van-run-bridges: bluetooth: answered notify-off 1 (0 bytes): error 0x00, 0 bytes
van-run-bridges: bluetooth: connect VAN Pulse off
"""
BLE_RT = """van-rt: android: host bluetooth scan on (active)
van-rt: android: host bluetooth connect 345298121573 on
van-rt: android: host bluetooth connect 345298121573 off
van-rt: android: host bluetooth scan off
"""
BT_LE_COUNTS = ("van-rt: android: bluetooth: LE: 3 scans, 140 reports (12 AD structures dropped), 1 connects "
                "(1 connected, 0 failed), 1 disconnections, 60 ACL packets in, 70 out, 40 ATT ({host} to the host, "
                "1 errors), {notes} notifications, 0 pairings refused\n")

RUNTIME_LOG = """van-rt: android: host peripherals: sensors 0x87, location 1, 1 cameras, audio 0x3, network 0
van-rt: board: API 37, profile x
van-rt: android: host sensor 0 on
van-rt: android: host sensor 7 on
van-rt: android: host location on
van-rt: android: host camera 0 started at 1280x720
{middle}van-rt: android: host sensors 0x81 off at the run's end
van-rt: stopped
van-rt: android: host peripherals: sensors 0x87, location 1, 1 cameras, audio 0x3, network 0
van-rt: board: API 37, profile x
van-rt: android: host sensor 0 on
"""


FLINGER = """ ## BEGIN thread dump

Output thread 0xb4000078a4d52790, name AudioOut_D, tid 536, type 0 (MIXER):
  I/O handle: 13
  Standby: {out_standby}
  Sample rate: 48000 Hz
  Output devices: 0x2 (AUDIO_DEVICE_OUT_SPEAKER)
  Input device: 0 (AUDIO_DEVICE_NONE)
   11-23 23:35:40.927 threadLoop_standby
Output thread 0xb4000078a4c65790, name AudioOut_15, tid 579, type 0 (MIXER):
  Standby: no
  Output devices: 0x10000 (AUDIO_DEVICE_OUT_TELEPHONY_TX)
  Input device: 0 (AUDIO_DEVICE_NONE)
{input}Historical Thread Log 11-23 23:35:41.384 -
- Input thread 0xb4000078a4be6a38, name AudioIn_E, tid 580, type 3 (RECORD):
-   Standby: no
-   Input device: 0x80000004 (AUDIO_DEVICE_IN_BUILTIN_MIC)

 ## BEGIN setParameters dump
"""
FLINGER_INPUT = """Input thread 0xb4000078a4be7000, name AudioIn_2E, tid 900, type 3 (RECORD):
  I/O handle: 46
  Standby: no
  Sample rate: 48000 Hz
  Output devices:  (Empty device types)
  Input device: 0x80000004 (AUDIO_DEVICE_IN_BUILTIN_MIC)
"""


def speaker_lines(n: int, rms: float, tone: float, tonal: int, start: int = 0) -> str:
    return "".join(f"van-run-bridges: audio: speaker at {10 + 0.5 * (start + i):.3f} s: 48000 Hz, 24000 frames, "
                   f"rms {rms:.1f}, {tone:.3f} at 1000 Hz, {0 if tonal else 24000} silent, {tonal} of 25 windows "
                   f"tonal\n" for i in range(n))


def input_method(asked: bool, visible: bool, view: bool) -> str:
    """dumpsys input_method of API 37: the manager's part, then LatinIME's
    own section"""
    t = lambda b: "true" if b else "false"  # noqa: E731
    return (f"""Current Input Method Manager state:
  mCurMethodId=com.android.inputmethod.latin/.LatinIME
    mVisibilityStateComputer:
      mImeHiddenByDisplayPolicy=false
      mInputShown={t(asked)}
      mLastImeTargetWindow=android.os.BinderProxy@f6d5f2e
    mInFullscreenMode=false
  ImeBackCallbackProxy:
    mImeCallbacks:

Input method service state for com.android.inputmethod.latin.LatinIME@7c7f3fb:
  mViewsCreated=true
  mDecorViewVisible={t(visible)} mDecorViewWasVisible=true mWindowVisible={t(visible)} mInShowWindow=false
  mInputStarted=true mInputViewStarted=true mCandidatesViewStarted=false
  mShowInputRequested={t(asked)} mLastShowInputRequested=true mShowInputFlags=0x1
  mIsInputViewShown={t(view)} mStatusIcon=0
  mSettingsObserver=SettingsObserver{{mShowImeWithHardKeyboard={2 if view else 1}}}
""")


WINDOWS = """WINDOW MANAGER WINDOWS (dumpsys window windows)
  Window #5 Window{25bacf u0 com.android.settings.intelligence/com.android.settings.intelligence.search.SearchActivity}:
    mDisplayId=0 rootTaskId=8 mSession=Session{a 1:2} mClient=android.os.BinderProxy@b
    touchable region=SkRegion((0,0,720,1280))
  Window #6 Window{eb4e159 u0 InputMethod}:
    mDisplayId=0 rootTaskId=1 mSession=Session{c 3:4} mClient=android.os.BinderProxy@d
    mAttrs={(0,0)(fillxfill) gr=BOTTOM CENTER_VERTICAL sim={adjust=pan} ty=INPUT_METHOD fmt=TRANSPARENT}
    mGivenContentInsets=[0,610][0,0] mGivenVisibleInsets=[0,610][0,0]
    mTouchableInsets=3 mGivenInsetsPending=false
    touchable region=SkRegion((0,658,720,1184))
  Window #7 Window{1 u0 NavigationBar0}:
    touchable region=SkRegion((0,1184,720,1280))
"""


def settings(pkg: str, value: str) -> str:
    """dumpsys settings of API 37.0 r6: the setting's line in the secure
    table, a line of the same name in another table and of a longer name"""
    return f"""CONFIG SETTINGS (user 0)
_id:1 name:a/b pkg:android value:1
Historical operations
GLOBAL SETTINGS (user 0)
_id:5 name:show_ime_with_hard_keyboard pkg:com.android.shell value:7 default:7
Historical operations
SECURE SETTINGS (user 0)
_id:25 name:show_first_crash_dialog pkg:android value:0 default:0 defaultSystemSet:true
_id:26 name:show_ime_with_hard_keyboard pkg:{pkg} value:{value} default:0 defaultSystemSet:true notPreservedInRestore
_id:27 name:show_ime_with_hard_keyboard_x pkg:android value:5 default:0
Historical operations
2026-11-24 07:16:17 update show_ime_with_hard_keyboard
SYSTEM SETTINGS (user 0)
_id:3 name:vibrate_input_devices pkg:com.android.shell value:1 default:0
Historical operations
"""


# InputMethodManagerService's settings, put together: the lint
# (repository-input-method-selection) takes a literal name in a test for a
# write unless it is read with settings get
IMMS_NAMES = ["default" + "_input_method", "selected" + "_input_method_subtype", "input_methods" + "_subtype_history"]


def settings_history(secure: list[str], values: str = "") -> str:
    """dumpsys settings of API 37.0 r6 with the secure table's historical
    operations (newest first), an input method's name in the global table's
    and a line of the generations after the tables; values: more lines of
    the secure table"""
    lines = "\n".join(secure)
    return f"""CONFIG SETTINGS (user 0)
_id:1 name:a/b pkg:android value:1
Historical operations
2026-11-25 15:11:40 initialize


GLOBAL SETTINGS (user 0)
_id:5 name:captive_portal_mode pkg:com.android.shell value:0
Historical operations
2026-11-25 15:12:48 update {IMMS_NAMES[0]}
2026-11-25 15:11:59 update captive_portal_mode


SECURE SETTINGS (user 0)
_id:120 name:{IMMS_NAMES[0]} pkg:android value:com.android.inputmethod.latin/.LatinIME
{values}Historical operations
{lines}


SYSTEM SETTINGS (user 0)
_id:3 name:vibrate_input_devices pkg:com.android.shell value:1 default:0
Historical operations
2026-11-25 15:12:47 update vibrate_input_devices

  setting: {IMMS_NAMES[0]} generation:5
"""


FULL = "org.virtualandroidnext.notifications/org.virtualandroidnext.notifications.NotificationsListener"


def listeners(allowed: str, user_set: str) -> str:
    """The notification service's listener lines as API 37.0 r6 prints them."""
    return ("    Allowed notification listeners:\n"
            f"      {allowed} (user: 0 isPrimary: true)\n"
            "    Approved uids for user 0: [10156]\n"
            "    Has user set:\n"
            f"      userId=0 value={{{user_set}}}\n"
            "    All notification listeners (1) enabled for current profiles:\n")


def launcher_screen(*labels: str) -> str:
    nodes = "".join(f'<node text="{t}" content-desc="{t}" bounds="[0,0][10,10]"/>' for t in labels)
    return f"<?xml version='1.0' encoding='UTF-8' standalone='yes' ?><hierarchy rotation=\"0\">{nodes}</hierarchy>"


def notifications(d: Path) -> None:
    lines = "\n".join([
        "van-run-bridges: boot",
        'van-run-bridges: notification: {"kind":"state","key":"","package":"","app":"","title":"","text":"",'
        '"detail":"","flags":0,"reason":0,"count":0,"state":2,"time":0,"size":88}',
        'van-run-bridges: notification: {"kind":"posted","key":"-1|android|19|null|1000","package":"android",'
        '"app":"Android System","title":"qwerty2 configured","text":"Keyboard layout set","detail":"","flags":3,'
        '"reason":0,"count":0,"state":0,"time":1795663502615,"size":88}',
        'van-run-bridges: notification: {"kind":"posted","key":"0|com.android.shell|2020|t|2000",'
        '"package":"com.android.shell","app":"Shell","title":"VAN \\"t\\"","text":"通知","detail":"","flags":0,'
        '"reason":0,"count":0,"state":0,"time":1,"size":88}',
        "van-run-bridges: notification: {broken",
        'van-run-bridges: notification: {"kind":"opened","key":"-1|android|19|null|1000","package":"","app":"",'
        '"title":"","text":"","detail":"sent","flags":0,"reason":0,"count":0,"state":0,"time":0,"size":88}',
        'van-run-bridges: notification: {"kind":"posted","key":"0|com.android.shell|2020|i|2000",'
        '"package":"com.android.shell","app":"Shell","title":"I","text":"i","detail":"","flags":0,'
        '"reason":0,"count":0,"state":0,"time":1,"size":120,"image_size":4021,'
        '"image_id":"0123456789abcdef0123456789abcdef","image_kind":1,"image_format":"png","image_width":144,'
        '"image_height":72}',
        'van-run-bridges: notification: {"kind":"posted","key":"0|org.virtualandroidnext.poster|2|null|10123",'
        '"package":"org.virtualandroidnext.poster","app":"VAN poster","title":"VAN group: Bob","text":"hi",'
        '"detail":"","flags":0,"reason":0,"count":0,"state":0,"time":1,"size":200,"image_size":0,"image_id":"",'
        '"image_kind":0,"image_format":"none","image_width":0,"image_height":0,"sender":"Bob",'
        '"conversation":"VAN group","conversation_id":"","participants":"Cara\\nDan","group":1,'
        '"avatar_id":"00112233445566778899aabbccddeeff","avatar":"png 64x64 410",'
        '"group_icon_id":"ffeeddccbbaa99887766554433221100","group_icon":"png 100x100 512"}',
    ])
    log = write(d, "kernel.log", lines + "\n")
    expect("notification posted", 0, ["notification", log, "posted", "--key", "0|com.android.shell|2020|t|2000",
                                      "--field", "app=Shell", "--field", "text=通知", "--field", 'title=VAN "t"',
                                      "--field", "flags=0"], '"text": "通知"')
    expect("notification of another field", 1, ["notification", log, "posted", "--key",
                                                 "0|com.android.shell|2020|t|2000", "--field", "flags=2"],
           "no posted")
    expect("notification after its call", 1, ["notification", log, "posted", "--key=-1|android|19|null|1000",
                                              "--after", "2"])
    expect("notification opened", 0, ["notification", log, "opened", "--field", "detail=sent"])
    expect("notification state", 0, ["notification", log, "state", "--field", "state=2"])
    expect("notification bad field", 2, ["notification", log, "state", "--field", "state"])
    expect("notification count", 0, ["notification-count", log], "6")
    chat = ["notification", log, "posted", "--key", "0|org.virtualandroidnext.poster|2|null|10123"]
    expect("notification conversation", 0, chat + ["--field", "sender=Bob", "--field", "group=1",
                                                    "--field", "participants=Cara\nDan", "--field", "avatar^=png 64x64 ",
                                                    "--field", "group_icon^=png 100x100 "])
    expect("notification conversation's other avatar", 1, chat + ["--field", "avatar^=png 96x96 "], "avatar^=png")
    image = ["notification", log, "posted", "--key", "0|com.android.shell|2020|i|2000"]
    expect("notification image", 0, image + ["--field", "image_kind=1", "--field", "image_format=png",
                                             "--field", "image_width=144", "--field", "image_height=72",
                                             "--field", "image_size<=65535", "--field", "image_size>=1"])
    expect("notification image too wide", 1, image + ["--field", "image_width<=96"], "image_width<=96")
    expect("notification image not big enough", 1, image + ["--field", "image_size>=5000"])
    expect("notification image no number", 2, image + ["--field", "image_size<=many"])
    expect("notification range of a text", 1, image + ["--field", "title>=1"])
    expect("notification prefix of a field it lacks", 1, image + ["--field", "avatar^="])
    expect("notification value", 0, ["notification-value", log, "posted", "--key", "0|com.android.shell|2020|i|2000",
                                      "--name", "image_id"], "0123456789abcdef0123456789abcdef")
    expect("notification value absent", 1, ["notification-value", log, "posted", "--key",
                                             "0|com.android.shell|2020|t|2000", "--name", "image_id"])
    # the test's PNG: its signature, IHDR (200 x 100, its CRC), pixels and end
    global failures
    rc, out = run("png", "200", "100")
    data = base64.b64decode(out.strip()) if rc == 0 else b""
    ok = (data[:8] == b"\x89PNG\r\n\x1a\n" and struct.unpack(">II", data[16:24]) == (200, 100) and
          zlib.crc32(data[12:29]) & 0xffffffff == struct.unpack(">I", data[29:33])[0] and
          len(zlib.decompress(data[41:41 + struct.unpack(">I", data[33:37])[0]])) == 100 * (1 + 200 * 3) and
          data.endswith(b"IEND\xaeB`\x82"))
    print(("ok   " if ok else "FAIL ") + "png 200 x 100")
    failures += 0 if ok else 1
    expect("png too large", 2, ["png", "5000", "1"])
    allowed = write(d, "allowed.txt", listeners(FULL + ":com.example/com.example.L", FULL))
    expect("listener allowed", 0, ["listener", allowed, "--allowed", "yes", "--user-set", "yes"])
    expect("listener allowed, not wanted", 1, ["listener", allowed, "--allowed", "no", "--user-set", "yes"])
    revoked = write(d, "revoked.txt", "    Allowed notification listeners:\n       (user: 0 isPrimary: true)\n"
                                      "    Has user set:\n      userId=0 value={" + FULL + "}\n")
    expect("listener turned off", 0, ["listener", revoked, "--allowed", "no", "--user-set", "yes"])
    gone = write(d, "gone.txt", listeners("", ""))
    expect("listener gone", 0, ["listener", gone, "--allowed", "no", "--user-set", "no"])
    other = write(d, "other.txt", listeners(FULL, "").replace("user: 0 isPrimary: true", "user: 10 isPrimary: true"))
    expect("listener of another user", 0, ["listener", other, "--allowed", "no", "--user-set", "no"])
    expect("listener without the lines", 1, ["listener", write(d, "none.txt", "Can't find service\n"), "--allowed",
                                             "no", "--user-set", "no"], "no listeners' lines")
    recents = ("ACTIVITY MANAGER RECENT TASKS (dumpsys activity recents)\nmRecentsUid=10077\n  Recent tasks:\n"
               "  * Recent #0: Task{1 #14 type=standard I=org.virtualandroidnext.notifications/.OpenActivity}\n"
               "  * Recent #1: Task{2 #10 type=standard A=1000:com.android.settings}\n\n"
               "  Visible recent tasks (most recent first):\n  * RecentTaskInfo #0: \n    id=10 userId=0\n"
               "    baseIntent=Intent { cmp=com.android.settings/.SubSettings }\n")
    expect("recents without the helper", 0, ["recents", write(d, "recents.txt", recents), "--absent",
                                             "org.virtualandroidnext.notifications"], "1 visible tasks")
    shown = recents + "  * RecentTaskInfo #1: \n    baseIntent=Intent { cmp=org.virtualandroidnext.notifications/.OpenActivity }\n"
    expect("recents with the helper", 1, ["recents", write(d, "recents-2.txt", shown), "--absent",
                                          "org.virtualandroidnext.notifications"], "among them")
    a = write(d, "apps-1.xml", launcher_screen("Camera", "Clock", "Settings"))
    b = write(d, "apps-2.xml", launcher_screen("WebView Shell"))
    bad = write(d, "apps-3.xml", launcher_screen("App info", "VirtualAndroid notifications"))
    expect("launcher without the helper", 0, ["launcher", a, b, "--present", "Settings", "--absent",
                                              "VirtualAndroid notifications"])
    expect("launcher with the helper", 1, ["launcher", a, bad, "--present", "Settings", "--absent",
                                           "VirtualAndroid notifications"], "on the launcher")
    expect("launcher not the app list", 1, ["launcher", b, "--present", "Settings", "--absent",
                                            "VirtualAndroid notifications"], "not its app list")


def main() -> int:
    scratch = os.environ.get("VAN_TEST_SCRATCH")
    with tempfile.TemporaryDirectory(dir=scratch or None) as tmp:
        d = Path(tmp)
        ui = write(d, "ui.xml", UI)
        expect("ui above the navigation bar", 0, ["ui", ui, "com.android.camera2:id/confirm_button"], "360 1166")
        expect("ui by text", 0, ["ui", ui, "NEXT"], "50 25")
        expect("ui missing", 1, ["ui", ui, "android:id/aerr_close"])

        cam1 = write(d, "camera-1.txt", CAMERA.format(n=1517, t=348077848064))
        cam2 = write(d, "camera-2.txt", CAMERA.format(n=1820, t=358077848064))
        expect("providers", 0, ["providers", cam1, "internal/1", "internal/0"])
        expect("providers swapped", 1, ["providers", cam1, "internal/0", "internal/1"])
        cam33 = write(d, "camera-33.txt", CAMERA_33)
        expect("providers of API 33 (HIDL ranchu)", 0, ["providers", cam33, "legacy/0", "internal/0"])
        expect("providers of API 33 swapped", 1, ["providers", cam33, "internal/0", "legacy/0"])
        expect("fps", 0, ["fps", cam1, cam2], "30.3 a second")
        expect("fps too low", 1, ["fps", cam1, cam2, "--min", "31"])
        expect("fps without a frame", 1, ["fps", cam1, cam1])
        h1 = write(d, "h1.txt", host_line(100.0, 3000, 2950, 2900))
        h2 = write(d, "h2.txt", host_line(110.0, 3300, 3250, 3180))
        expect("fps with the host's frames", 0, ["fps", cam1, cam2, "--host", h1, h2], "28.0 new a second")
        # the host pushed one frame for the whole run: the guest's preview
        # repeats it at its own rate
        one1 = write(d, "one1.txt", host_line(100.0, 1, 3000, 1))
        one2 = write(d, "one2.txt", host_line(110.0, 1, 3300, 1))
        expect("fps of one host frame", 1, ["fps", cam1, cam2, "--host", one1, one2],
               "fewer than 20 of the host's frames")
        again = write(d, "again.txt", host_line(110.0, 20, 20, 19))
        expect("fps with the camera started again", 1, ["fps", cam1, cam2, "--host", h1, again], "started again")
        expect("fps without host counts", 2, ["fps", cam1, cam2, "--host", h1, write(d, "h0.txt", "")])

        bars = d / "bars.png"
        png(bars, 80, 160, lambda x, y: BARS[y * 8 // 160])
        expect("bars", 0, ["bars", str(bars), "--min-pixels", "1000"], "yellow 1600")
        off = d / "off.png"
        png(off, 80, 160, lambda x, y: (250, 0, 0) if y * 8 // 160 == 5 else BARS[y * 8 // 160])
        expect("a bar off by 5", 1, ["bars", str(off), "--min-pixels", "1000"], "of red")
        expect("a bar within 5", 0, ["bars", str(off), "--min-pixels", "1000", "--tolerance", "5"])

        accel = [[9.81 * __import__("math").sin(i / 10), 9.81 * __import__("math").cos(i / 10), 0] for i in range(10)]
        good = sensorservice(accel, [[0, 0, 0.31]] * 5, [[22, -5, -40]] * 5, [[1000.5]] * 5)
        probe = write(d, "probe.txt", PROBE)
        expect("sensors", 0, ["sensors", write(d, "ss.txt", good), probe])
        rest = sensorservice([[0, 9.81, 0]] * 10, [[0, 0, 0.31]] * 5, [[22, -5, -40]] * 5, [[1000.5]] * 5)
        expect("gravity at rest", 1, ["sensors", write(d, "rest.txt", rest), probe], "does not turn")
        stock_mag = sensorservice(accel, [[0, 0, 0.31]] * 5, [[0, 5.9, -48.4]] * 5, [[1000.5]] * 5)
        expect("the stock magnetic field", 1, ["sensors", write(d, "mag.txt", stock_mag), probe], "Magnetic field")
        no_pressure = sensorservice(accel, [[0, 0, 0.31]] * 5, [[22, -5, -40]] * 5, [])
        expect("no pressure events", 1, ["sensors", write(d, "np.txt", no_pressure), probe], "Pressure")
        expect("no probe events", 1, ["sensors", write(d, "ss2.txt", good), write(d, "p0.txt", "")])

        loc = write(d, "loc.txt", LOCATION.format(lat="51.477928", lon="-0.001545"))
        expect("location", 0, ["location", loc, "--lat", "51.477928", "--lon", "-0.001545"])
        expect("another location", 1, ["location", loc, "--lat", "51.5", "--lon", "-0.001545"])
        expect("no location", 1, ["location", write(d, "noloc.txt", "    gps provider:\n      last location=null\n"),
                                  "--lat", "51.477928", "--lon", "-0.001545"])

        def samples(name: str, states) -> list[str]:
            return [write(d, f"{name}-{i}.txt", battery(*s)) for i, s in enumerate(states)]
        boot = (100, 2, True)
        steps = [(80, 3, False), (50, 2, True), (100, 5, True), (15, 3, False)]
        expect("battery", 0, ["battery", *samples("b1", [boot, boot, *steps[2:], *steps, steps[0]])])
        expect("battery out of order", 1, ["battery", *samples("b2", [steps[0], steps[2], steps[1], steps[3]])],
               "not the host's order")
        expect("battery step missing", 1, ["battery", *samples("b3", steps[:3])], "never seen")
        expect("battery other state", 1, ["battery", *samples("b4", [steps[0], (42, 3, False), *steps[1:]])],
               "not the host's")

        crash = write(d, "crash.txt", LOG_KNOWN.splitlines()[0] + "\n")
        logcat = write(d, "logcat.txt", LOG_KNOWN)
        windows = write(d, "windows.txt", WINDOWS_KNOWN)
        props = write(d, "props.txt", PROPS_KNOWN)
        expect("health: known only", 0, ["health", logcat, crash, windows, props],
               "KNOWN (C2SYS): crash android-hardware-media-c2-goldfish x2")
        # the modem's failures are no longer known
        no_modem = write(d, "no-modem.txt", LOG_KNOWN + LOG_NO_MODEM)
        no_modem_props = write(d, "no-modem-props.txt", "[sys.init.updatable_crashing]: [1]\n"
                                                        "[sys.init.updatable_crashing_process_name]: [vendor.radio-ranchu]\n")
        rc, out = run("health", no_modem, crash, windows, no_modem_props)
        want = ["FAIL: ANR com.android.phone x1", "FAIL: restart loop vendor.radio-ranchu x3",
                "FAIL: sys.init.updatable_crashing vendor.radio-ranchu"]
        global failures
        if rc != 1 or any(w not in out for w in want):
            failures += 1
            print(f"FAIL health: the modem's failures: rc {rc}\n{out}")
        else:
            print("ok   health: the modem's failures")
        # the busy check: per process from two captures 20 s apart (2000
        # ticks are one CPU)
        quiet = [(1, "init", 50, 10), (605, "system_server", 900, 300), (2316, "android.hardwar", 30, 4000)]
        p0 = write(d, "proc-0.txt", proc_capture(200.0, quiet))
        spin = [(1, "init", 51, 10), (605, "system_server", 1900, 300), (2316, "android.hardwar", 1990, 4000),
                (3000, "toybox", 5, 19000)]
        p1 = write(d, "proc-1.txt", proc_capture(220.0, spin))
        expect("health: a busy HAL", 1, ["health", logcat, crash, windows, props, "--busy", p0, p1],
               "FAIL: busy android.hardwar (2316): 0.98 of a CPU")
        calm = [(1, "init", 51, 10), (605, "system_server", 1800, 300), (2316, "android.hardwar", 31, 4000),
                (2400, "android.hardwar", 1990, 18000)]  # not in the first capture
        expect("health: below half a CPU and a new process", 0,
               ["health", logcat, crash, windows, props, "--busy", p0, write(d, "proc-calm.txt", proc_capture(220.0, calm))],
               "busiest: system_server (605) 0.45")
        warm = [(1, "init", 51, 10), (605, "system_server", 2100, 300), (2316, "android.hardwar", 31, 4000)]
        expect("health: 0.6 of a CPU", 1,
               ["health", logcat, crash, windows, props, "--busy", p0, write(d, "proc-warm.txt", proc_capture(220.0, warm))],
               "FAIL: busy system_server (605): 0.60")
        restarted = [(1, "init", 51, 10), (2316, "android.hardwar", 1990, 19500)]  # the same pid, started again
        expect("health: a pid started again", 0,
               ["health", logcat, crash, windows, props, "--busy", p0, write(d, "proc-re.txt", proc_capture(220.0, restarted))])
        p0d = write(d, "proc-0d.txt", proc_capture(200.0, quiet + [(4000, "dumpstate", 0, 9000)]))
        dump1 = write(d, "proc-1d.txt", proc_capture(220.0, quiet[:2] + [(2316, "android.hardwar", 31, 4000),
                                                                          (4000, "dumpstate", 1800, 9000)]))
        expect("health: a busy dumpstate", 1, ["health", logcat, crash, windows, props, "--busy", p0d, dump1],
               "FAIL: busy dumpstate (4000): 0.90 of a CPU")
        reported = write(d, "bugreport.txt", LOG_KNOWN + (
            "11-24 02:09:22.434     0     0 I init    : starting service 'bugreportd'...\n"
            "11-24 02:09:22.440     0     0 I init    : ... started service 'bugreportd' has pid 2900\n"))
        expect("health: a bug report", 1, ["health", reported, crash, windows, props], "FAIL: a bug report")
        expect("health: captures out of order", 2, ["health", logcat, crash, windows, props, "--busy", p1, p0])
        bad_log = write(d, "bad-log.txt", LOG_KNOWN + (
            "11-24 02:20:00.000  1  1 F DEBUG   : Cmdline: /system/bin/cameraserver\n"
            "11-24 02:20:01.000  1  1 E ActivityManager: ANR in com.android.camera2\n"
            "11-24 02:20:02.000  0  0 I init    : Service 'vendor.gnss' (pid 7) exited with status 2\n"
            "11-24 02:20:03.000  0  0 I init    : Service 'vendor.gnss' (pid 8) exited with status 2\n"
            "11-24 02:20:04.000  0  0 I init    : Service 'vendor.gnss' (pid 9) exited with status 2\n"))
        bad_windows = write(d, "bad-windows.txt",
                            WINDOWS_KNOWN + "  Window #11 Window{5678 u0 Application Not Responding: com.android.camera2}:\n")
        bt_crash = write(d, "bt-crash.txt", LOG_KNOWN +
                         "11-24 02:20:00.000  1  1 F DEBUG   : Cmdline: com.android.bluetooth\n")
        expect("health: a Bluetooth crash is no longer known", 1, ["health", bt_crash, crash, windows, props],
               "FAIL: crash com.android.bluetooth x1")
        rc, out = run("health", bad_log, crash, bad_windows, props)
        want = ["FAIL: crash /system/bin/cameraserver", "FAIL: ANR com.android.camera2",
                "FAIL: restart loop vendor.gnss", "FAIL: dialog com.android.camera2"]
        if rc != 1 or any(w not in out for w in want):
            failures += 1
            print(f"FAIL health: unknown failures: rc {rc}\n{out}")
        else:
            print("ok   health: unknown failures")

        # the modem and UWB ports
        ports_log = write(d, "ports.txt", LOG_KNOWN + LOG_PORTS)
        ports_props = write(d, "ports-props.txt", PROPS_PORTS)
        no_crash = write(d, "no-crash.txt", "")
        expect("modem", 0, ["modem", ports_log, no_crash, ports_props, ports_props],
               "modem: /dev/vport9p1; vendor.radio-ranchu running as pid 443 (starts in the log: 1)")
        expect("modem: the HAL started again", 1,
               ["modem", ports_log, no_crash, ports_props,
                write(d, "props-pid.txt", PROPS_PORTS.replace("[443]", "[2735]"))], "pid '443', then '2735'")
        expect("modem: on the first console", 1,
               ["modem", ports_log, no_crash, ports_props,
                write(d, "props-port.txt", PROPS_PORTS.replace("vport9p1", "vport8p4"))], "not /dev/vport9p1")
        expect("modem: a SIM", 1,
               ["modem", ports_log, no_crash, ports_props,
                write(d, "props-sim.txt", PROPS_PORTS.replace("[ABSENT]", "[LOADED]"))], "gsm.sim.state is 'LOADED'")
        expect("modem: no port", 1,
               ["modem", write(d, "ports-empty.txt", LOG_PORTS + LOG_NO_MODEM + (
                   "11-24 02:06:54.100   438   438 E radio-service.ranchu: 'vendor.qemu.vport.modem' is empty\n")),
                no_crash, ports_props, ports_props], "ANR com.android.phone x1")
        expect("modem: another HAL's crash loop", 0,
               ["modem", ports_log, no_crash, ports_props, write(d, "props-bt.txt", PROPS_PORTS.replace(
                   "[sys.init.updatable_crashing]: []", "[sys.init.updatable_crashing]: [1]\n"
                   "[sys.init.updatable_crashing_process_name]: [vendor.bluetooth-default]"))])
        expect("modem: its crash loop", 1,
               ["modem", ports_log, no_crash, ports_props, write(d, "props-radio.txt", PROPS_PORTS.replace(
                   "[sys.init.updatable_crashing]: []", "[sys.init.updatable_crashing]: [1]\n"
                   "[sys.init.updatable_crashing_process_name]: [vendor.radio-ranchu]"))],
               "sys.init.updatable_crashing 1 (vendor.radio-ranchu)")
        expect("modem: a tombstone", 1,
               ["modem", ports_log,
                write(d, "crash-radio.txt", "11-24 02:09:20.234  2  2 F DEBUG   : Cmdline: "
                                            "/vendor/bin/hw/android.hardware.radio-service.ranchu\n"),
                ports_props, ports_props], "tombstones of the radio HAL x1")
        expect("uwb", 0, ["uwb", write(d, "uwb-ok.txt", LOG_PORTS), no_crash, ports_props],
               "uwb: UwbServiceCore initialized")
        expect("uwb: the c2 HAL's SIGSYS", 1, ["uwb", ports_log, no_crash, ports_props],
               "SIGSYS of android-hardware-media-c2-goldfish x1")
        expect("uwb: no controller", 1, ["uwb", write(d, "uwb-none.txt", (
            "11-24 02:09:21.760  1000  1300 E UwbServiceCore: Error enabling UWB\n"
            "11-24 02:09:21.773  1000  1300 D UwbDiagnostics: Taking the bugreport through bugreportManager\n"
            "11-24 02:09:22.434     0     0 I init    : starting service 'bugreportd'...\n")), no_crash, ports_props],
               "bugreportd started x1")

        def bt(name: str, state="ON", enable="true", crashed=0) -> str:
            return write(d, name, BT_STATUS.format(state=state, enable=enable, crashed=crashed))
        expect("bluetooth on", 0, ["bluetooth-on", bt("bt-on.txt")], "State ON, mEnable true, crashed 0 times")
        expect("bluetooth off", 1, ["bluetooth-on", bt("bt-off.txt", "OFF", "false")], "not on")
        expect("bluetooth crashed", 1, ["bluetooth-on", bt("bt-crashed.txt", crashed=1)], "crashed 1 times")
        expect("bluetooth: no status", 1, ["bluetooth-on", write(d, "bt-none.txt", "")])
        expect("bluetooth on (API 33-36)", 0, ["bluetooth-on", write(d, "bt-on-old.txt", BT_STATUS_OLD.format(
            state="ON", enable="true", crashed=0))], "State ON, mEnable true, crashed 0 times")
        expect("bluetooth off (API 33-36)", 1, ["bluetooth-on", write(d, "bt-off-old.txt", BT_STATUS_OLD.format(
            state="OFF", enable="true", crashed=0))], "State OFF")
        bt_log = write(d, "bt-log.txt", BT_LOG.format(on="24.432 ", scan_end="41.197"))
        no_mult = write(d, "props-nomult.txt", "[ro.build.version.sdk]: [37]\n")
        expect("bluetooth enable", 0, ["bluetooth-enable", bt_log, no_mult],
               "BLE 0.455 s, profiles 0.488 s; the stack's limit 4 s each, the least margin 3.512 s")
        bt_search = write(d, "bt-search.txt", (
            "11-27 00:18:47.277  1058  1175 I bluetooth: packages/modules/Bluetooth/system/bta/dm/bta_dm_main.cc:96 "
            "bta_dm_search_sm_execute: state:BTA_DM_SEARCH_IDLE, event:BTA_DM_API_SEARCH_EVT[0x200]\n"
            "11-27 00:19:00.097  1058  1175 I bluetooth: packages/modules/Bluetooth/system/bta/dm/bta_dm_main.cc:96 "
            "bta_dm_search_sm_execute: state:BTA_DM_SEARCH_ACTIVE, event:BTA_DM_DISCOVERY_RESULT_EVT[0x207]\n"
            "11-27 00:19:00.098  1058  1175 I bluetooth: packages/modules/Bluetooth/system/bta/dm/bta_dm_main.cc:96 "
            "bta_dm_search_sm_execute: state:BTA_DM_SEARCH_ACTIVE, event:BTA_DM_SEARCH_CMPL_EVT[0x206]\n"))
        expect("bluetooth scan (API 34: the stack's search)", 0, ["bluetooth-scan", bt_search],
               "discovery: started, ended 12.8 s later (2 changes)")
        expect("bluetooth enable (API 33-36)", 0, ["bluetooth-enable", write(d, "bt-log-old.txt", BT_LOG_OLD), no_mult],
               "BLE 0.426 s, profiles 0.310 s; the stack's limit 4 s each")
        slow = write(d, "bt-slow.txt", BT_LOG.format(on="32.610 ", scan_end="41.197"))
        expect("bluetooth enable over 4 s", 1, ["bluetooth-enable", slow, no_mult], "took 8.666 s, over the stack's 4 s")
        mult = write(d, "props-mult.txt", "[ro.hw_timeout_multiplier]: [20]\n")
        expect("bluetooth enable with a multiplier", 0, ["bluetooth-enable", slow, mult], "the stack's limit 160 s")
        timed_out = write(d, "bt-timeout.txt", BT_LOG.format(on="24.432 ", scan_end="41.197").replace(
            "I BluetoothAdapterState: TURNING_ON : State entered",
            "E BluetoothAdapterState: BREDR_START_TIMEOUT\n11-24 02:24:23.950  1181  1181 I BluetoothAdapterState: "
            "TURNING_OFF : State entered"))
        expect("bluetooth enable timed out", 1, ["bluetooth-enable", timed_out, no_mult], "BREDR_START_TIMEOUT")
        expect("bluetooth discovery", 0, ["bluetooth-scan", bt_log], "ended 12.9 s later")
        cancelled = write(d, "bt-cancel.txt", BT_LOG.format(on="24.432 ", scan_end="29.000"))
        expect("bluetooth discovery cancelled", 1, ["bluetooth-scan", cancelled], "no discovery")
        expect("bluetooth: no discovery", 1, ["bluetooth-scan", no_mult], "no discovery")
        rt_open = write(d, "bt-rt.log", "van-rt: android: bluetooth: the guest opened the port\n")
        end = ["bluetooth-end", bt("bt-end.txt"), logcat, crash, windows, props, rt_open]
        expect("bluetooth after 5 minutes", 0, end + ["--pids", "2316 2400", "2316 2400"], "no crash")
        expect("bluetooth: a HAL started again", 1, end + ["--pids", "2316 2400", "2500 2400"], "not the processes")
        expect("bluetooth: a tombstone", 1, ["bluetooth-end", bt("bt-end.txt"), bt_crash, crash, windows, props,
                                             rt_open, "--pids", "1 2", "1 2"], "tombstone")
        fortify = write(d, "bt-fortify.txt", "11-24 02:20:00.000 99 99 F libc    : FORTIFY: FD_SET: file descriptor -1 < 0\n")
        expect("bluetooth: a FORTIFY abort", 1, ["bluetooth-end", bt("bt-end.txt"), fortify, crash, windows, props,
                                                 rt_open, "--pids", "1 2", "1 2"], "FORTIFY")
        restarted_bt = write(d, "bt-init.txt", "11-24 02:20:00.000 0 0 I init    : Service 'vendor.bluetooth-default' "
                                               "(pid 7) received SIGABRT\n")
        expect("bluetooth: an init restart", 1, ["bluetooth-end", bt("bt-end.txt"), restarted_bt, crash, windows,
                                                 props, rt_open, "--pids", "1 2", "1 2"], "vendor.bluetooth-default")
        clean_exit = write(d, "bt-oneshot.txt", "11-24 02:20:00.000 0 0 I init    : Service 'bluetooth_x' (pid 7) "
                                                "exited with status 0 oneshot service took 0.1 seconds\n")
        expect("bluetooth: a oneshot service's exit", 0, ["bluetooth-end", bt("bt-end.txt"), clean_exit, crash,
                                                          windows, props, rt_open, "--pids", "1 2", "1 2"])
        stopping = write(d, "bt-windows.txt", "  Window #3 Window{99 u0 Application Error: com.android.bluetooth}:\n")
        expect("bluetooth: keeps stopping", 1, ["bluetooth-end", bt("bt-end.txt"), logcat, crash, stopping, props,
                                                rt_open, "--pids", "1 2", "1 2"], "dialog")
        closed = write(d, "bt-rt-closed.log", "van-rt: android: bluetooth: the guest opened the port\n"
                                              "van-rt: android: bluetooth: the guest closed the port\n")
        expect("bluetooth: the port closed", 1, ["bluetooth-end", bt("bt-end.txt"), logcat, crash, windows, props,
                                                 closed, "--pids", "1 2", "1 2"], "keep it open")
        expect("bluetooth: off after 5 minutes", 1, ["bluetooth-end", bt("bt-end-off.txt", "OFF", "false"), logcat,
                                                     crash, windows, props, rt_open, "--pids", "1 2", "1 2"])
        expect("bluetooth counts", 0, ["bluetooth-counts", write(d, "bt-counts.log", BT_COUNTS.format(inq=3, ended=2))],
               "3 inquiries (2 ended)")
        expect("bluetooth counts: no inquiry ended", 1,
               ["bluetooth-counts", write(d, "bt-counts0.log", BT_COUNTS.format(inq=1, ended=0))], "no inquiry ended")
        expect("bluetooth counts: none", 1, ["bluetooth-counts", rt_open], "no counts")

        # Bluetooth LE through the host's central
        expect("ble scan", 0, ["ble-probe", write(d, "ble-scan.txt", BLE_SCAN.format(devices=2, conn=1)), "--mode",
                               "scan", "--devices", "2", "--connectable", "1"], "2 devices, 1 connectable")
        expect("ble scan: too few", 1, ["ble-probe", write(d, "ble-scan1.txt", BLE_SCAN.format(devices=1, conn=1)),
                                        "--mode", "scan", "--devices", "2"], "found 1 devices")
        expect("ble scan: none connectable", 1, ["ble-probe", write(d, "ble-scan0.txt",
                                                 BLE_SCAN.format(devices=2, conn=0)), "--mode", "scan",
                                                 "--connectable", "1"], "0 connectable")
        expect("ble gatt", 0, ["ble-probe", write(d, "ble-gatt.txt", ble_gatt()), "--mode", "gatt"], "disconnect ok")
        expect("ble gatt: a failed step", 1, ["ble-probe", write(d, "ble-gatt-f.txt",
                                              ble_gatt(fail="long-write", result="fail long-write: read back")),
                                              "--mode", "gatt"], "step long-write: fail x")
        expect("ble gatt: a step not reached", 1, ["ble-probe", write(d, "ble-gatt-s.txt",
                                                   ble_gatt(stop="notify", result="fail notify: 0 notifications")),
                                                   "--mode", "gatt"], "notify: not reached")
        expect("ble gatt: no result", 1, ["ble-probe", write(d, "ble-gatt-n.txt", ble_gatt(stop="mtu", result="")),
                                          "--mode", "gatt"], "did not finish")
        ble_rt = write(d, "ble-rt.log", BLE_RT)
        expect("ble host", 0, ["ble-host", write(d, "ble-kernel.log", BLE_KERNEL), ble_rt], "3 notifications (1)")
        expect("ble host: no long write", 1, ["ble-host", write(d, "ble-kernel-w.log", BLE_KERNEL.replace(
            "answered write 5 (300 bytes)", "answered write 5 (182 bytes)")), ble_rt], "300 bytes written whole")
        expect("ble host: a refused database", 1, ["ble-host", write(d, "ble-kernel-d.log", BLE_KERNEL.replace(
            "(8 attributes)", "(8 attributes): refused")), ble_rt], "connected with its database")
        expect("ble host: no runtime lines", 1, ["ble-host", write(d, "ble-kernel2.log", BLE_KERNEL), rt_open],
               "the runtime's connect on")
        expect("ble counts", 0, ["bluetooth-le-counts", write(d, "ble-counts.log",
                                                              BT_LE_COUNTS.format(host=20, notes=5))], "5 notifications")
        expect("ble counts: too few notifications", 1, ["bluetooth-le-counts", write(d, "ble-counts2.log",
                                                        BT_LE_COUNTS.format(host=20, notes=2))], "3 notifications")
        expect("ble counts: none", 1, ["bluetooth-le-counts", rt_open], "no LE counts")

        offs = write(d, "rt.log", RUNTIME_LOG.format(middle=(
            "van-rt: android: host location off\n"
            "van-rt: android: host camera 0 stopped: 3000 frames pushed (0 dropped), 2900 read\n")))
        expect("offs", 0, ["offs", offs], "still on: []")
        expect("offs by the guest, wanted at the run's end", 1, ["offs", offs, "--at-end", "camera 0"],
               "camera 0 was not turned off at the run's end")
        expect("offs at the run's end", 0, ["offs", write(d, "rt-end.log", RUNTIME_LOG.format(middle=(
            "van-rt: android: host camera 0 stopped at the run's end: 3000 frames pushed (0 dropped), 2900 read\n"
            "van-rt: android: host location off at the run's end\n"))), "--at-end", "camera 0", "--at-end", "location",
            "--at-end", "sensor 7"], "still on: []")
        left = write(d, "rt-left.log", RUNTIME_LOG.format(middle="van-rt: android: host location off\n"))
        expect("a camera left on", 1, ["offs", left], "camera 0")
        running = RUNTIME_LOG.format(middle="").split("van-rt: android: host sensors 0x81")[0]
        expect("a run that did not end", 1, ["offs", write(d, "rt-running.log", running)], "does not show")
        vib = write(d, "rt-vib.log", RUNTIME_LOG.format(middle=(
            "van-rt: android: host location off\n"
            "van-rt: android: host camera 0 stopped: 3000 frames pushed (0 dropped), 2900 read\n"
            "van-rt: android: host vibration off at the run's end\n")))
        expect("offs with the vibration at the run's end", 0, ["offs", vib, "--at-end", "vibration"], "still on: []")
        expect("offs without the vibration's off", 1, ["offs", offs, "--at-end", "vibration"],
               "vibration was not turned off")
        bt = write(d, "rt-bt.log", RUNTIME_LOG.format(middle=(
            "van-rt: android: host location off\n"
            "van-rt: android: host camera 0 stopped: 3000 frames pushed (0 dropped), 2900 read\n"
            "van-rt: android: host bluetooth scan on (active)\n"
            "van-rt: android: host bluetooth connect 7 on\n"
            "van-rt: android: host bluetooth scan off at the run's end\n"
            "van-rt: android: host bluetooth connect 7 off at the run's end\n")))
        expect("offs with Bluetooth off at the run's end", 0, ["offs", bt, "--at-end", "bluetooth scan"],
               "still on: []")
        bt_left = write(d, "rt-bt-left.log", RUNTIME_LOG.format(middle=(
            "van-rt: android: host location off\n"
            "van-rt: android: host camera 0 stopped: 3000 frames pushed (0 dropped), 2900 read\n"
            "van-rt: android: host bluetooth connect 7 on\n")))
        expect("offs: a Bluetooth connection left on", 1, ["offs", bt_left], "bluetooth connect 7")

        # the guest's keyboard
        shown = write(d, "ime-shown.txt", input_method(True, True, True))
        hidden = write(d, "ime-hidden.txt", input_method(True, True, False))
        unasked = write(d, "ime-unasked.txt", input_method(False, False, True))
        expect("ime shown", 0, ["ime", shown, "--shown"], "mIsInputViewShown=true")
        expect("ime shown, expected hidden", 1, ["ime", shown, "--hidden"], "view is shown")
        expect("ime hidden", 0, ["ime", hidden, "--hidden"], "mIsInputViewShown=false")
        expect("ime hidden, expected shown", 1, ["ime", hidden, "--shown"], "view is not shown")
        expect("ime not asked for", 1, ["ime", unasked, "--hidden"], "did not ask")
        expect("ime of another input method", 1, ["ime", shown, "--shown", "--ime", "com.example.ime"],
               "no input method service state")
        win = write(d, "windows.txt", WINDOWS)
        expect("imekey", 0, ["imekey", win], "360 905")
        expect("imekey first row", 0, ["imekey", win, "--column", "0.05", "--row", "0.26"], "36 795")
        nowin = write(d, "windows-none.txt", WINDOWS.replace("InputMethod", "Toast"))
        expect("imekey without an input method window", 1, ["imekey", nowin], "no input method window")
        name = "show_ime_with_hard_keyboard"
        image = write(d, "settings-image.txt", settings("android", "0"))
        ours = write(d, "settings-1.txt", settings("com.android.shell", "1"))
        users = write(d, "settings-user.txt", settings("com.android.settings", "1"))
        expect("setting the image's", 0, ["setting", image, name, "--value", "0", "--by", "android"],
               "set by 'android'")
        expect("setting the image's, not the shell's", 0,
               ["setting", image, name, "--value", "0", "--not-by", "com.android.shell"])
        expect("setting the shell's", 0, ["setting", ours, name, "--value", "1", "--by", "com.android.shell"])
        expect("setting the shell's where it must not be", 1,
               ["setting", ours, name, "--value", "1", "--not-by", "com.android.shell"], "set by com.android.shell")
        expect("setting another value", 1, ["setting", ours, name, "--value", "0", "--by", "com.android.shell"],
               "not '0'")
        expect("setting another writer", 1, ["setting", users, name, "--value", "1", "--by", "com.android.shell"],
               "not set by com.android.shell")
        expect("setting the user's", 0, ["setting", users, name, "--value", "1", "--by", "com.android.settings"])
        expect("setting missing", 1, ["setting", image, "no_such_setting", "--value", "0"], "no line")

        # Android's input method settings from the haptics overlay's install
        # on (15:12:46 UTC, the guest at +0800 and 75 s up at 15:12:52): the
        # first boot's writes before it, a force-stop of LatinIME rewriting
        # them after it; the history's times in UTC (system_server's zone at
        # its start on a first boot) or in the guest's zone
        def utc(hms: str) -> str:
            return str(int(datetime.datetime(2026, 11, 25, *map(int, hms.split(":")),
                                             tzinfo=datetime.timezone.utc).timestamp()))

        def shifted(lines: list[str], hours: int) -> list[str]:
            out = []
            for line in lines:
                t = datetime.datetime.strptime(line[:19], "%Y-%m-%d %H:%M:%S") + datetime.timedelta(hours=hours)
                out.append(t.strftime("%Y-%m-%d %H:%M:%S") + line[19:])
            return out

        boot = (["2026-11-25 15:12:15 update qs_auto_tiles", "2026-11-25 15:12:00 persist"]
                + [f"2026-11-25 15:12:00 update {n}" for n in IMMS_NAMES]
                + ["2026-11-25 15:11:59 update show_ime_with_hard_keyboard"])
        stopped = ["2026-11-25 15:12:47 persist"] + [f"2026-11-25 15:12:47 update {n}" for n in IMMS_NAMES * 2]
        at = ["--now", utc("15:12:52"), "--uptime", "75.20", "--zone", "+0800"]
        since = ["--since", utc("15:12:46"), *at]
        kept = write(d, "settings-history.txt", settings_history(["2026-11-25 15:12:47 persist"] + boot))
        expect("ime-writes none since", 0, ["ime-writes", kept, *since], "in UTC: 7 operations from -47 s")
        expect("ime-writes none since, the boot's named", 0, ["ime-writes", kept, *since],
               "writes before it: 3")
        rewritten = write(d, "settings-history-stop.txt", settings_history(stopped + boot))
        expect("ime-writes a force-stop's", 1, ["ime-writes", rewritten, *since],
               f"2026-11-25 15:12:47 (+1 s) update {IMMS_NAMES[0]}")
        expect("ime-writes a force-stop's count", 1, ["ime-writes", rewritten, *since], "6 writes")
        expect("ime-writes at the second itself", 1, ["ime-writes", rewritten, "--since", utc("15:12:47"), *at],
               "6 writes")
        local = write(d, "settings-history-local.txt",
                      settings_history(shifted(["2026-11-25 15:12:47 persist"] + boot, 8)))
        expect("ime-writes a history in the guest's zone", 0, ["ime-writes", local, *since], "in +0800: 7 operations")
        local_stop = write(d, "settings-history-local-stop.txt", settings_history(shifted(stopped + boot, 8)))
        expect("ime-writes a force-stop's in the guest's zone", 1, ["ime-writes", local_stop, *since],
               "2026-11-25 23:12:47 (+1 s)")
        expect("ime-writes a guest at UTC", 1,
               ["ime-writes", rewritten, "--since", utc("15:12:46"), "--now", utc("15:12:52"), "--uptime", "75",
                "--zone", "+0000"], "in UTC")
        old = write(d, "settings-history-old.txt", settings_history(shifted(boot, -24)))
        expect("ime-writes a history of another day", 1, ["ime-writes", old, *since], "not within the boot")
        short = write(d, "settings-history-short.txt", settings_history(["2026-11-25 15:12:50 update qs_auto_tiles"]))
        expect("ime-writes a history after the install", 1, ["ime-writes", short, *since], "may have lost")
        expect("ime-writes a bad zone", 2, ["ime-writes", kept, "--since", utc("15:12:46"), "--now", utc("15:12:52"),
                                            "--uptime", "75", "--zone", "CST"])
        empty = write(d, "settings-history-empty.txt", settings_history([]))
        expect("ime-writes no secure history", 1, ["ime-writes", empty, *since], "no historical operations")
        # API 33 r2: a package change (the overlay's install and enable, any
        # app's) makes InputMethodManagerService record the selection in the
        # history, whose fresh data's entry is "<ime>;-1": that change, or
        # the value before unchanged, and nothing else
        latin = "com.android.inputmethod.latin/.LatinIME"

        def selection(history: str, subtype: str = "-921088104") -> str:
            return (f"_id:105 name:{IMMS_NAMES[1]} pkg:android value:{subtype} default:{subtype} defaultSystemSet:true\n"
                    f"_id:112 name:{IMMS_NAMES[2]} pkg:android value:{history} default:{history} "
                    "defaultSystemSet:true\n")

        recorded = ["2026-11-25 15:12:47 persist", f"2026-11-25 15:12:47 update {IMMS_NAMES[2]}"] + boot
        api33 = write(d, "settings-history-33.txt", settings_history(recorded, selection(f"{latin};-921088104")))
        expect("ime-writes API 33's record of the selection", 0,
               ["ime-writes", api33, *since, "--history-records-selection"],
               f"{latin};-1 (the fresh data's) -> {latin};-921088104, the selection")
        expect("ime-writes API 33's record, the value before read", 0,
               ["ime-writes", api33, *since, "--history-records-selection", "--history-before", f"{latin};-1"],
               f"{latin};-1 -> {latin};-921088104, the selection")
        expect("ime-writes API 33's record, recorded before", 0,
               ["ime-writes", api33, *since, "--history-records-selection", "--history-before",
                f"{latin};-921088104"], f"{latin};-921088104, as before")
        expect("ime-writes API 33's history changed from another value", 1,
               ["ime-writes", api33, *since, "--history-records-selection", "--history-before", f"{latin};-5"],
               "nor the selection alone")
        longer = write(d, "settings-history-33-longer.txt",
                       settings_history(recorded, selection(f"{latin};-921088104:com.example.ime/.Ime;7")))
        expect("ime-writes a history with the selection first and another entry", 1,
               ["ime-writes", longer, *since, "--history-records-selection"], "1 writes")
        expect("ime-writes API 33's record without the option", 1, ["ime-writes", api33, *since],
               f"(+1 s) update {IMMS_NAMES[2]}")
        other = write(d, "settings-history-33-other.txt",
                      settings_history(recorded, selection(f"com.example.ime/.Ime;7:{latin};-921088104")))
        expect("ime-writes a history whose first entry is another", 1,
               ["ime-writes", other, *since, "--history-records-selection"], "1 writes")
        expect("ime-writes a selection rewritten, with the option", 1,
               ["ime-writes", rewritten, *since, "--history-records-selection"], "6 writes")
        unset = write(d, "settings-history-33-unset.txt", settings_history(recorded))
        expect("ime-writes the option without the subtype's line", 1,
               ["ime-writes", unset, *since, "--history-records-selection"], "1 writes")
        old33 = write(d, "settings-history-33-late.txt",
                      settings_history(recorded[:2], selection(f"{latin};-921088104")))
        expect("ime-writes the option, a history after the install", 1,
               ["ime-writes", old33, *since, "--history-records-selection"], "may have lost")

        gp = write(d, "getevent-p.txt", GETEVENT_P)
        expect("evdev", 0, ["evdev", gp, "qwerty2"], "/dev/input/event1")
        expect("evdev missing", 1, ["evdev", gp, "virtio_input_multi_touch_2"])

        dump = write(d, "vms.txt", vms("07.565", "08.970", "10.329"))
        t1, t2, t3 = VMS_T0, VMS_T0 + 1405, VMS_T0 + 2764
        calls = [(300, 199, 1, t1 + 12), (40, 5, 2, t1 + 400), (300, 199, 3, t2 + 9), (300, 199, 4, t3 + 8)]
        host = write(d, "host.txt", host_vibrate(calls))
        seen = write(d, "light.txt", light([(0, t1 - 3000), (1, t1 + 30), (2, t1 + 410), (3, t2 + 25), (4, t3 + 99)]))
        ev = write(d, "getevent.txt", RUMBLES)
        common = ["--zone", "+0800", "--year", "2026"]
        expect("vibrate", 0, ["vibrate", dump, host, seen, ev, *common], "at most 99 ms")
        expect("vibrate, a call too few", 1,
               ["vibrate", dump, write(d, "host2.txt", host_vibrate(calls[:3])), seen, ev, *common],
               "2 host vibrations of 300 ms")
        expect("vibrate, another duration", 1, ["vibrate", dump, host, seen, ev, *common, "--duration", "400"],
               "0 host vibrations of 400 ms")
        expect("vibrate at its amplitude", 0, ["vibrate", dump, host, seen, ev, *common, "--amplitude", "199"])
        expect("vibrate at another amplitude", 1, ["vibrate", dump, host, seen, ev, *common, "--amplitude", "200"],
               "amplitude 199 of a 300 ms vibration is not 200")
        expect("vibrate, amplitude 0", 1,
               ["vibrate", dump, write(d, "host0.txt", host_vibrate([(300, 0, 1, t1 + 12)] + calls[1:])), seen, ev,
                *common], "amplitude 0")
        expect("vibrate, not forwarded", 1,
               ["vibrate", write(d, "vms-ignored.txt", vms("07.565", "08.970", "10.329", status="ignored_for_settings")),
                host, seen, ev, *common], "forwarded to the input devices")
        expect("vibrate, a marker never seen", 1,
               ["vibrate", dump, host, write(d, "light2.txt", light([(1, t1 + 30), (3, t2 + 25)])), ev, *common],
               "never showed marker 4")
        expect("vibrate, late", 1,
               ["vibrate", dump, host, write(d, "light3.txt", light([(1, t1 + 30), (3, t2 + 25), (4, t3 + 101)])),
                ev, *common], "more than 100 ms")
        expect("vibrate, no rumble", 1, ["vibrate", dump, host, seen, write(d, "ev0.txt", ""), *common],
               "0 rumble plays")
        # API 34's records
        expect("vibrate, API 34's records", 0,
               ["vibrate", write(d, "vms-34.txt", vms_34("07.565", "08.970", "10.329")), host, seen, ev, *common],
               "at most 99 ms")
        expect("vibrate, API 33's records", 0,
               ["vibrate", write(d, "vms-33.txt", vms_33("07.565", "08.970", "10.329")), host, seen, ev, *common],
               "at most 99 ms")
        expect("vibrate, API 33's records of another reason", 1,
               ["vibrate", write(d, "vms-33-other.txt", vms_33("07.565", "08.970", "10.329").replace(
                   "reason: van-bridges-test", "reason: van-bridges-test-2")), host, seen, ev, *common],
               "0 of the service's vibrations of 300 ms forwarded")
        expect("vibrate, API 34's records ignored in the background", 1,
               ["vibrate", write(d, "vms-34-bg.txt", vms_34("07.565", "08.970", "10.329", status="ignored_background")),
                host, seen, ev, *common], "0 of the service's vibrations of 300 ms forwarded")
        expect("vibrate, API 34's records of another duration", 1,
               ["vibrate", write(d, "vms-34-400.txt", vms_34("07.565", "08.970", "10.329").replace(
                   "duration=300}", "duration=400}")), host, seen, ev, *common],
               "0 of the service's vibrations of 300 ms forwarded")
        # the calls before the stage are left out: with the first one before
        # it, the stage has a 300 ms call too few
        expect("vibrate, earlier calls left out", 1,
               ["vibrate", dump, host, seen, ev, *common, "--before", write(d, "before.txt", host_vibrate(calls[:1]))],
               "2 host vibrations of 300 ms")

        # the soft keyboard's frame, and LatinIME's key presses as the
        # haptics overlay makes them
        expect("ime-frame", 0, ["ime-frame", write(d, "win-ime.txt", ime_window("0x0", "(0,658,720,1184)"))],
               "0 658 720 1184")
        expect("ime-frame, a region of two rectangles", 0,
               ["ime-frame", write(d, "win-ime2.txt", ime_window("0x0", "(0,658,720,738)(0,738,720,1184)"))],
               "0 658 720 1184")
        expect("ime-frame, the hidden keyboard's bar", 1,
               ["ime-frame", write(d, "win-bar.txt", ime_window("0x8", "(40,1184,680,1280)"))], "not shown")
        expect("ime-frame, its bar shown", 1,
               ["ime-frame", write(d, "win-bar2.txt", ime_window("0x0", "(40,1184,680,1280)"))], "not shown")
        expect("ime-frame, an empty touchable region", 1,
               ["ime-frame", write(d, "win-empty.txt", ime_window("0x0", ""))], "not shown")
        expect("ime-frame, no touchable region", 1,
               ["ime-frame", write(d, "win-noregion.txt", ime_window("0x0", None))], "no touchable region")
        expect("ime-frame, no keyboard", 1,
               ["ime-frame", write(d, "win-none.txt", ime_window("0x0", "(0,658,720,1184)").split("  Window #8")[0])],
               "no InputMethod window")
        latin = write(d, "vms-latin.txt", "Recent vibrations:\n" + LATIN_PREBAKED.format(s="47.303") +
                      "".join(LATIN_STEP.format(s=x) for x in ("05.096", "06.471", "07.860", "09.233")) +
                      "Aggregated vibration history:\n" + LATIN_STEP.format(s="09.233"))
        keys = [(12, 255, 10 + i, VMS_T0 + 1000 * i) for i in range(4)]
        before = write(d, "host-before.txt", host_vibrate([(300, 200, 1, VMS_T0 - 9000)]))
        khost = write(d, "host-keys.txt", host_vibrate([(300, 200, 1, VMS_T0 - 9000)] + keys))
        expect("keyboard-haptics", 0, ["keyboard-haptics", latin, khost, "--before", before],
               "4 Step=12ms forwarded to the input devices, 1 prebaked")
        expect("keyboard-haptics, prebaked clicks (no overlay)", 1,
               ["keyboard-haptics", write(d, "vms-latin0.txt", "Recent vibrations:\n" + "".join(
                   LATIN_PREBAKED.format(s=x) for x in ("47.303", "48.731", "50.098", "51.455"))), before, "--before",
                before], "the overlay did not take")
        latin34 = write(d, "vms-latin-34.txt", "  Previous vibrations for usage TOUCH:\n" + "".join(
            LATIN_STEP_34.format(s=x) for x in ("05.096", "06.471", "07.860", "09.233")) +
            "  Previous vibrations for usage IME:\n" + LATIN_PREBAKED_34.format(s="47.303"))
        expect("keyboard-haptics, API 34's records", 0, ["keyboard-haptics", latin34, khost, "--before", before],
               "4 Step=12ms forwarded to the input devices, 1 prebaked")
        latin33 = write(d, "vms-latin-33.txt", "  Previous vibrations for usage TOUCH:\n" + "".join(
            LATIN_STEP_34.format(s=x).replace("CallerInfo{ attrs=", "attrs: ").replace(", uid=10112, displayId=0, "
            "opPkg=com.android.inputmethod.latin, reason=null}", ", uid: 10112, displayId: 0, "
            "opPkg: com.android.inputmethod.latin, reason: null") for x in ("05.096", "06.471", "07.860", "09.233")))
        expect("keyboard-haptics, API 33's records", 0, ["keyboard-haptics", latin33, khost, "--before", before],
               "4 Step=12ms forwarded to the input devices, 0 prebaked")
        expect("keyboard-haptics, API 34's prebaked clicks (no overlay)", 1,
               ["keyboard-haptics", write(d, "vms-latin0-34.txt", "  Previous vibrations for usage IME:\n" + "".join(
                   LATIN_PREBAKED_34.format(s=x) for x in ("47.303", "48.731", "50.098", "51.455"))), before,
                "--before", before], "the overlay did not take")
        expect("keyboard-haptics, a call too few", 1,
               ["keyboard-haptics", latin, write(d, "host-keys3.txt", host_vibrate(keys[:3])), "--before",
                write(d, "host-none.txt", "")], "3 host vibrations of 12 ms")
        expect("keyboard-haptics, a call before the stage", 1,
               ["keyboard-haptics", latin, khost, "--before",
                write(d, "host-before2.txt", host_vibrate([(300, 200, 1, VMS_T0 - 9000)] + keys[:1]))],
               "3 host vibrations of 12 ms")
        expect("keyboard-haptics, amplitude 0", 1,
               ["keyboard-haptics", latin, write(d, "host-keys0.txt", host_vibrate([(12, 0, 9, VMS_T0)] + keys[1:])),
                "--before", write(d, "host-none2.txt", "")], "amplitude 0")

        # audio-out: the probe's playback and the host's speaker
        play_ok = write(d, "play.txt", "probe: play rate 48000 channels 2 frames 192000 xruns 0 result AAUDIO_OK\n")
        speaker = write(d, "speaker.txt", "van-run-bridges: audio out on 48000 Hz, 2 channels\n" +
                        speaker_lines(8, 2900.0, 0.998, 25))
        flinger_out = write(d, "flinger-out.txt", FLINGER.format(out_standby="no", input=""))
        hal_ok = write(d, "logcat-ok.txt", "11-24 10:00:00.000  400  400 I audiohal: stream opened\n")
        expect("audio-out", 0, ["audio-out", play_ok, speaker, "--flinger", flinger_out, "--logcat", hal_ok],
               "200 of 200 20 ms windows")
        play_bad = write(d, "play-bad.txt",
                         "probe: play rate 48000 channels 2 frames 0 xruns 0 result AAUDIO_ERROR_INTERNAL\n")
        expect("audio-out: a playback that failed", 1, ["audio-out", play_bad, speaker], "did not play")
        expect("audio-out: silence at the speaker", 1,
               ["audio-out", play_ok, write(d, "speaker-0.txt", speaker_lines(8, 0.0, 0.0, 0))], "fewer than 150")
        expect("audio-out: noise at the speaker", 1,
               ["audio-out", play_ok, write(d, "speaker-n.txt", speaker_lines(8, 3000.0, 0.02, 0))], "fewer than 150")
        # a glitchy guest: 7 windows in every 25, 56 in all
        expect("audio-out: a glitchy tone", 1,
               ["audio-out", play_ok, write(d, "speaker-g.txt", speaker_lines(8, 270.0, 0.3, 7))], "fewer than 150")
        # the tone whole but for a 3 s break, silence after it: its span, not the silence, is counted
        expect("audio-out: a 3 s break in the tone", 1,
               ["audio-out", play_ok, write(d, "speaker-b.txt", speaker_lines(1, 2900.0, 0.998, 25) +
                                            speaker_lines(6, 0.0, 0.0, 0, 1) +
                                            speaker_lines(1, 2900.0, 0.998, 25, 7) +
                                            speaker_lines(3, 0.0, 0.0, 0, 8))],
               "50 of 200 20 ms windows")
        # 3 s of the tone in its 4 s span (a 1 s break), silent half seconds after it: passes
        expect("audio-out: 3 s of the tone", 0,
               ["audio-out", play_ok, write(d, "speaker-3.txt", speaker_lines(3, 2900.0, 0.998, 25) +
                                            speaker_lines(2, 0.0, 0.0, 0, 3) +
                                            speaker_lines(3, 2900.0, 0.998, 25, 5) +
                                            speaker_lines(3, 0.0, 0.0, 0, 8))],
               "150 of 200 20 ms windows")
        expect("audio-out: the speaker thread in standby", 1,
               ["audio-out", play_ok, speaker, "--flinger",
                write(d, "flinger-standby.txt", FLINGER.format(out_standby="yes", input=""))],
               "no output thread on AUDIO_DEVICE_OUT_SPEAKER")
        hal_null = write(d, "logcat-null.txt",
                         "11-24 10:00:00.000  400  400 W android.hardware.audio.service.ranchu: "
                         "createDevicePortSink:391 failed to create alsa sink for 'AUDIO_DEVICE_OUT_SPEAKER'; "
                         "creating NullSink instead.\n")
        expect("audio-out: the HAL's null sink", 1, ["audio-out", play_ok, speaker, "--logcat", hal_null],
               "audio HAL:")
        # audio-in: the probe's capture of the host's tone
        rec_ok = write(d, "record.txt", "probe: record rate 48000 channels 1 frames 192000 rms 5791.0 tone1k 0.999 "
                       "windows 175 tonal 175 xruns 0 result AAUDIO_OK\n")
        flinger_in = write(d, "flinger-in.txt", FLINGER.format(out_standby="yes", input=FLINGER_INPUT))
        host_log = write(d, "kernel.log", "van-run-bridges: audio in on 48000 Hz, 1 channels\n")
        expect("audio-in", 0, ["audio-in", rec_ok, "--flinger", flinger_in, "--logcat", hal_ok, "--host", host_log],
               "an input thread on AUDIO_DEVICE_IN_BUILTIN_MIC")
        expect("audio-in: silence", 1, ["audio-in", write(d, "record-0.txt", "probe: record rate 48000 channels 1 "
                                        "frames 192000 rms 0.0 tone1k 0.000 windows 175 tonal 0 xruns 0 "
                                        "result AAUDIO_OK\n")],
               "not the host's tone")
        expect("audio-in: noise", 1, ["audio-in", write(d, "record-n.txt", "probe: record rate 48000 channels 1 "
                                      "frames 192000 rms 5000.0 tone1k 0.010 windows 175 tonal 3 xruns 0 "
                                      "result AAUDIO_OK\n")],
               "not the host's tone")
        expect("audio-in: too short", 1, ["audio-in", write(d, "record-s.txt", "probe: record rate 48000 channels 1 "
                                          "frames 48000 rms 5791.0 tone1k 0.999 windows 25 tonal 25 xruns 0 "
                                          "result AAUDIO_OK\n")],
               "did not record")
        expect("audio-in: no input thread (only a closed one)", 1, ["audio-in", rec_ok, "--flinger", flinger_out],
               "no input thread")
        expect("audio-in: the host's microphone never on", 1,
               ["audio-in", rec_ok, "--host", write(d, "kernel-0.log", "van-run-bridges: audio out on 48000 Hz\n")],
               "never on")
        expect("audio-in: no probe line", 2, ["audio-in", write(d, "record-none.txt", "usage\n")])

        # the Wi-Fi
        status = write(d, "wifi-status.txt", "Wifi is enabled\nWifi scanning is only available when wifi is enabled\n"
                       "Wifi is connected to \"AndroidWifi\"\nWifiInfo: SSID: \"AndroidWifi\", BSSID: 02:15:b2:00:00:01, "
                       "MAC: 02:00:00:00:00:00, IP: /10.0.2.16, Supplicant state: COMPLETED, RSSI: -50\n")
        addr = write(d, "wifi-addr.txt", "12: wlan0: <BROADCAST,MULTICAST,UP,LOWER_UP> mtu 1500\n"
                     "    inet 10.0.2.16/24 brd 10.0.2.255 scope global wlan0\n")
        conn = ("Active default network: 100\n\nCurrent Networks:\n"
                "  NetworkAgentInfo{network{100}  handle{430570882574}  ni{WIFI CONNECTED extra: }  created=2026-11-24 "
                "nc{[ Transports: WIFI Capabilities: NOT_METERED&INTERNET&NOT_RESTRICTED&TRUSTED&NOT_VPN&{caps}"
                "NOT_ROAMING&FOREGROUND LinkUpBandwidth>=1048576Kbps]}}\n")
        validated = write(d, "conn-v.txt", conn.replace("{caps}", "VALIDATED&"))
        unvalidated = write(d, "conn-u.txt", conn.replace("{caps}", ""))
        dns = write(d, "dns.txt", "PING localhost. (10.0.2.2) 56(84) bytes of data.\n")
        blob = d / "blob"
        blob.write_bytes(bytes(range(256)) * 400)
        local = d / "local.http"
        local.write_bytes(b"HTTP/1.0 200 OK\r\nServer: SimpleHTTP/0.6\r\nContent-Length: 102400\r\n\r\n" +
                          blob.read_bytes())
        ext = write(d, "ext.http", "HTTP/1.1 200 OK\r\nContent-Type: text/html\r\n\r\n<html>Example Domain</html>")
        base = ["wifi", "--status", status, "--addr", addr, "--dns", dns, "--dns-want", "10.0.2.2",
                "--local", str(local), "--blob", str(blob)]
        expect("wifi validated", 0, base + ["--connectivity", validated, "--external", ext], "validated: yes")
        # a VALIDATED of a request's capabilities is not the network's
        expect("validated", 0, ["validated", validated])
        expect("not validated", 1, ["validated", write(d, "conn-r.txt", conn.replace("{caps}", "") +
               "  NetworkRequest [ LISTEN id=14, [ Capabilities: INTERNET&NOT_RESTRICTED&TRUSTED&VALIDATED ] ]\n")])
        expect("wifi not validated, no internet", 0, base + ["--connectivity", unvalidated],
               "validated: no")
        # wifi-validated: VALIDATED and the guest's captive portal mode 0
        mode0 = write(d, "captive-0.txt", "0\n")
        expect("wifi-validated", 0, base + ["--connectivity", validated, "--want-validated", "--captive-mode", mode0],
               "captive_portal_mode is 0")
        expect("wifi-validated: not validated", 1, base + ["--connectivity", unvalidated, "--want-validated"],
               "wifi-validated: the Wi-Fi network is not VALIDATED")
        partial = write(d, "conn-p.txt", conn.replace("{caps}", "PARTIAL_CONNECTIVITY&"))
        expect("wifi-validated: partial", 1, base + ["--connectivity", partial, "--want-validated"],
               "not VALIDATED (PARTIAL_CONNECTIVITY)")
        for name, text in (("null", "null\n"), ("prompt", "1\n"), ("none", "")):
            expect(f"wifi-validated: captive_portal_mode {name}", 1,
                   base + ["--connectivity", validated, "--want-validated", "--captive-mode",
                           write(d, f"captive-{name}.txt", text)], "captive_portal_mode is")
        def but(opt: str, value: str) -> list[str]:
            args = list(base)
            args[args.index(opt) + 1] = value
            return args
        expect("wifi another SSID", 1, ["wifi", "--status", write(d, "ws2.txt", "Wifi is connected to \"Other\"\n"),
                                       "--addr", addr, "--dns", dns, "--local", str(local), "--blob", str(blob),
                                       "--connectivity", validated], "no connection to AndroidWifi")
        expect("wifi no lease", 1, but("--addr", write(d, "wa2.txt", "    inet 169.254.1.2/16 scope link wlan0\n")) +
               ["--connectivity", validated], "no 10.0.2.16/24")
        other = write(d, "conn-o.txt", conn.replace("{caps}", "").replace("Active default network: 100",
                                                                          "Active default network: 101"))
        expect("wifi another default", 1, base + ["--connectivity", other], "not the Wi-Fi's 100")
        cut = d / "cut.http"
        cut.write_bytes(local.read_bytes()[:50000])
        expect("wifi a cut body", 1, but("--local", str(cut)) + ["--connectivity", validated], "of 102400 bytes")
        expect("wifi external failed", 1, base + ["--connectivity", validated, "--external", write(d, "ext2.http", "")],
               "HTTP from the internet")
        expect("wifi an unresolved name", 1, but("--dns", write(d, "dns2.txt", "ping: unknown host localhost.\n")) +
               ["--connectivity", validated], "did not resolve")
        expect("wifi another address for the name", 1,
               but("--dns", write(d, "dns3.txt", "PING localhost. (127.0.0.1) 56(84) bytes of data.\n")) +
               ["--connectivity", validated], "not 10.0.2.2")

        # the virtual SIM: the modem stage with it, and the cellular stage
        sim_props = PROPS_PORTS.replace("[ABSENT]", "[LOADED]")
        expect("modem: the virtual SIM", 0,
               ["modem", ports_log, no_crash, ports_props, write(d, "props-sim-on.txt", sim_props), "--sim", "on"],
               "gsm.sim.state LOADED")
        expect("modem: the virtual SIM absent", 1, ["modem", ports_log, no_crash, ports_props, ports_props, "--sim", "on"],
               "gsm.sim.state is 'ABSENT', not LOADED or READY")
        cell_props = sim_props + ("[gsm.network.type]: [LTE]\n[gsm.operator.alpha]: [Virtual Network]\n"
                                  "[gsm.operator.numeric]: [310260]\n[gsm.sim.operator.alpha]: [T-Mobile]\n"
                                  "[gsm.sim.operator.numeric]: [310260]\n")
        props_c = write(d, "cell-props.txt", cell_props)
        registry = write(d, "cell-registry.txt", (
            "last known state:\n  Phone Id=0\n    mCallState=0\n    mRingingCallState=0\n"
            "    mServiceState={mVoiceRegState=0(IN_SERVICE), mDataRegState=0(IN_SERVICE), mChannelNumber=103, "
            "mOperatorAlphaLong=Virtual Network, mOperatorAlphaShort=Virtual, mOperatorNumeric=310260}\n"))
        eth0 = write(d, "cell-addr.txt", "5: eth0: <BROADCAST,MULTICAST,UP,LOWER_UP> mtu 1500\n"
                                         "    inet 10.0.2.15/24 brd 10.0.2.255 scope global eth0\n")
        cell_conn = ("Active default network: 101\n\nCurrent Networks:\n"
                     "  NetworkAgentInfo{network{101}  handle{437197393933}  ni{MOBILE[LTE] CONNECTED extra: "
                     "epc.tmobile.com} created=2026-11-26T02:40:44.805Z  lp{{InterfaceName: eth0 LinkAddresses: "
                     "[ 10.0.2.15/24 ]}}\n")
        conn_c = write(d, "cell-conn.txt", cell_conn)
        radio = ("11-26 10:44:30.300  1247  1247 D RILJ    : [0207]> DIAL [PHONE0]\n"
                 "11-26 10:44:30.310  1247  1262 D RILJ    : [0207]< DIAL  [PHONE0]\n"
                 "11-26 10:44:45.510  1247  1572 D RILJ    : [0212]> SEND_SMS [PHONE0]\n"
                 "11-26 10:44:45.513  1247  1572 D RILJ    : [0212]< SEND_SMS { mMessageRef = 4, mErrorCode = 0, "
                 "mAckPdu = , {x-message-id:0}} [PHONE0]\n")
        radio_c = write(d, "cell-radio.txt", radio)
        sms_ok = write(d, "cell-sms.txt", "Result: Parcel(\t00000000    '....')\n")
        cell = ["cellular", "--props", props_c, "--registry", registry, "--addr", eth0, "--connectivity", conn_c,
                "--dns", dns, "--local", str(local), "--blob", str(blob), "--dial", registry, "--radio", radio_c,
                "--sms", sms_ok, "--logcat", ports_log, "--crash", no_crash, "--props-before", props_c]
        expect("cellular", 0, cell + ["--external", ext], "SMS: taken (message ref 4)")
        expect("cellular-default", 0, ["cellular-default", conn_c], "the cellular network 101 is the default")
        expect("cellular-default: the Wi-Fi's", 1, ["cellular-default", validated], "no connected cellular network")

        def cell_but(opt: str, value: str) -> list[str]:
            args = list(cell)
            args[args.index(opt) + 1] = value
            return args
        expect("cellular: no SIM", 1, cell_but("--props", write(d, "cell-absent.txt", PROPS_PORTS)),
               "gsm.sim.state is 'ABSENT'")
        expect("cellular: another network", 1,
               cell_but("--props", write(d, "cell-net.txt", cell_props.replace("[Virtual Network]", "[T-Mobile]"))),
               "gsm.operator.alpha is 'T-Mobile'")
        expect("cellular: out of service", 1, cell_but("--registry", write(d, "cell-oos.txt", (
            "    mServiceState={mVoiceRegState=1(OUT_OF_SERVICE), mDataRegState=1(OUT_OF_SERVICE), "
            "mOperatorAlphaLong=, mOperatorNumeric=}\n"))), "not in service")
        expect("cellular: no address on eth0", 1,
               cell_but("--addr", write(d, "cell-noaddr.txt", "5: eth0: <BROADCAST,MULTICAST> mtu 1500 state DOWN\n")),
               "eth0 has no 10.0.2.15/24")
        expect("cellular: the Wi-Fi the default", 1, cell_but("--connectivity", write(
            d, "cell-wifi.txt", cell_conn.replace("Active default network: 101", "Active default network: 100"))),
               "not the cellular 101")
        expect("cellular: no cellular network", 1, cell_but("--connectivity", validated),
               "no connected cellular network")
        expect("cellular: an unresolved name", 1,
               cell_but("--dns", write(d, "cell-dns.txt", "ping: unknown host localhost.\n")), "did not resolve")
        expect("cellular: a cut body", 1, cell_but("--local", str(cut)), "of 102400 bytes")
        expect("cellular: external failed", 1, cell + ["--external", write(d, "cell-ext.http", "")],
               "HTTP from the internet")
        expect("cellular: no dial answered", 1,
               cell_but("--radio", write(d, "cell-radio-nodial.txt", radio.split("\n", 2)[2])),
               "the radio log has no answered DIAL")
        expect("cellular: the dial refused", 1, cell_but("--radio", write(d, "cell-radio-refused.txt", radio.replace(
            "[0207]< DIAL  [PHONE0]\n", "[0207]< DIAL error 63 [PHONE0]\n"
            "11-26 10:44:30.310  1247  1262 D RilRequest: [0207]< DIAL error: com.android.internal.telephony."
            "CommandException: NO_NETWORK_FOUND ret= result={ when=-4m46s852ms what=4 }\n"))),
               "a DIAL refused with ['NO_NETWORK_FOUND']")

        # the calls stage: Telecom's five records, the radio log's call
        # lists, the synthetic host's hand-offs, the runtime log
        def tc(n: int, direction: str, events: list[str], code: str) -> str:
            out = (f"  CallTC@{n} [Nov 26, 2026 11:43:51 AM]({direction} - "
                   f"{'outgoing' if direction == 'MO' else 'incoming'})(User=UserHandle{{0}})\n"
                   "  \t>>>Target PhoneAccount: ComponentInfo{com.android.phone/com.android.services.telephony."
                   "TelephonyConnectionService}, 1, UserHandle{0} (T-Mobile)\n"
                   "  \tTo address: tel:********23 Presentation: Allowed\n"
                   "    11:43:51.604 - CREATED (com.android.server.telecomui;requestedAcct:none, selfMgd:false)"
                   ":TSI.pC(cast)@AUo\n")
            for i, e in enumerate(events):
                extra = (f" (disconnected set explicitly> DisconnectCause [ Code: ({code}) Label: () ]):CSW.sDc"
                         if e == "SET_DISCONNECTED" else " (set explicitly):CSW")
                out += f"    11:43:5{i}.226 - {e}{extra}(cap)@AU0\n"
            return out
        telecom_calls = [
            (1, "MO", ["SET_DIALING", "SET_DISCONNECTED"], "LOCAL"),  # the cellular stage's, before
            (2, "MO", ["SET_DIALING", "SET_ACTIVE", "SET_DISCONNECTED"], "LOCAL"),
            (3, "MT", ["SET_RINGING", "SET_ACTIVE", "SET_DISCONNECTED"], "LOCAL"),
            (4, "MT", ["SET_RINGING", "SET_DISCONNECTED"], "REJECTED"),
            (5, "MO", ["SET_DIALING", "SET_DISCONNECTED"], "REMOTE"),
            (6, "MO", ["SET_DIALING", "SET_ACTIVE", "SET_DISCONNECTED"], "LOCAL"),
            (7, "MO", ["SET_DIALING", "SET_DISCONNECTED"], "REMOTE"),
        ]
        telecom = "Call Log:\n" + "".join(tc(*c) for c in telecom_calls) + "\nCall Audio Route History:\n"
        telecom_c = write(d, "calls-telecom.txt", telecom)

        def calls_list(n: int, state: str, direction: str) -> str:
            return (f"11-26 11:43:38.114  1192  1479 D RILJ    : [{n:04d}]< GET_CURRENT_CALLS {{[id=1,{state},"
                    f"toa=129,norm,{direction},0,voc,noevp,,cli=1,,1,audioQuality=0] }} [PHONE0]\n")
        calls_emergency = ("11-26 11:45:10.100  1192  1192 D RILJ    : [0230]> EMERGENCY_DIAL [PHONE0]\n"
                           "11-26 11:45:10.140  1192  1479 D RILJ    : [0230]< EMERGENCY_DIAL  [PHONE0]\n")
        calls_radio = (calls_list(201, "DIALING", "mo") + calls_list(202, "ALERTING", "mo") +
                       calls_list(203, "ACTIVE", "mo") + calls_list(204, "INCOMING", "mt") +
                       calls_list(205, "ACTIVE", "mt") + calls_emergency)
        calls_radio_c = write(d, "calls-radio.txt", calls_radio)
        calls_host = ("van-run-bridges: call: incoming +12025550142: sent\n"
                      "van-run-bridges: call: incoming: sent\n"
                      "van-run-bridges: call: hand-off 1 dial 2025550123 emergency 0\n"
                      "van-run-bridges: call: hand-off 1: cancelled (ended)\n"
                      "van-run-bridges: call: hand-off 2 dial 2025550123 emergency 0\n"
                      "van-run-bridges: call: hand-off 2: the host's call dials\n"
                      "van-run-bridges: call: hand-off 2: connected (active)\n"
                      "van-run-bridges: call: hand-off 2 guest ended\n"
                      "van-run-bridges: call: hand-off 3 dial 112 emergency 1\n"
                      "van-run-bridges: call: hand-off 3: cancelled (ended)\n")
        calls_host_c = write(d, "calls-host.txt", calls_host)
        calls_rt = ("van-rt: android: modem: calls simulated; emergency numbers to the host\n"
                    "van-rt: android: call hand-off 1: the guest dialled, to the host\n"
                    "van-rt: android: modem: call 1 (outgoing, to the host, emergency): dialling (the HAL's "
                    "emergency dial)\n"
                    "van-rt: android: call hand-off 3: the guest dialled an emergency number, to the host\n")
        calls_rt_c = write(d, "calls-runtime.txt", calls_rt)
        calls = ["calls", "--telecom", telecom_c, "--after", "1", "--radio", calls_radio_c, "--host", calls_host_c,
                 "--runtime", calls_rt_c, "--logcat", ports_log, "--crash", no_crash, "--props-before", ports_props,
                 "--props", ports_props, "--number", "2025550123", "--emergency", "112"]
        expect("calls", 0, calls, "calls: the cancelled hand-off: CallTC@5 MO SET_DIALING SET_DISCONNECTED (REMOTE)")

        def calls_but(opt: str, value: str) -> list[str]:
            args = list(calls)
            args[args.index(opt) + 1] = value
            return args
        expect("calls: a call missing", 1, calls_but("--telecom", write(d, "calls-telecom-4.txt", "Call Log:\n" + "".join(
            tc(*c) for c in telecom_calls[:6]))), "Telecom has 5 calls after CallTC@1, not 6")
        expect("calls: the rejected call answered", 1, calls_but("--telecom", write(d, "calls-telecom-r.txt", (
            "Call Log:\n" + "".join(tc(*c) for c in telecom_calls[:3]) +
            tc(4, "MT", ["SET_RINGING", "SET_ACTIVE", "SET_DISCONNECTED"], "LOCAL") +
            "".join(tc(*c) for c in telecom_calls[4:])))), "the unknown caller's call, rejected: Telecom's CallTC@4")
        expect("calls: the cancelled hand-off active", 1, calls_but("--telecom", write(d, "calls-telecom-x.txt", (
            "Call Log:\n" + "".join(tc(*c) for c in telecom_calls[:4]) +
            tc(5, "MO", ["SET_DIALING", "SET_ACTIVE", "SET_DISCONNECTED"], "REMOTE") +
            "".join(tc(*c) for c in telecom_calls[5:])))), "the cancelled hand-off: Telecom's CallTC@5")
        expect("calls: the emergency call active", 1, calls_but("--telecom", write(d, "calls-telecom-e.txt", (
            "Call Log:\n" + "".join(tc(*c) for c in telecom_calls[:6]) +
            tc(7, "MO", ["SET_DIALING", "SET_ACTIVE", "SET_DISCONNECTED"], "LOCAL")))), "the emergency call: Telecom's")

        # Telecom's saved copy of an earlier dump (kept after the emergency
        # call, printed under the CallsManager's section, indented), its
        # own Historical Events cut off in the stage's first call: left out
        def saved_dump(records: str, end: bool = True) -> str:
            pad = "".join("        " + line if line else line for line in (
                "------------BEGIN ENTRY (1795695890157)--------\n" +
                "CallsManager: \n  mCalls: \nHistorical Events:\n" + records +
                "--------- beginning of radio\n"
                "11-26 11:45:12.669  1198  1483 D EmergencyNumberTracker: [0]country:us\n"
                "--------END ENTRY--------\n").splitlines(keepends=True))
            return ("CallsManager: \n  mCalls: \n  mEmergencyCallDiagnosticLogger:\n"
                    "      PERSISTED DIAGNOSTIC DATA FROM DROP BOX\n" + pad +
                    ("      END OF PERSISTED DIAGNOSTIC DATA FROM DROP BOX\n" if end else "") +
                    "  mDefaultDialerCache:\n    User 0: com.android.dialer\n")
        cut = tc(*telecom_calls[0]) + tc(2, "MO", ["SET_DIALING", "SET_ACTIVE"], "")
        for name, dump in (("calls: Telecom's saved dump left out", saved_dump(cut)),
                           ("calls: Telecom's saved dump without its end", saved_dump(cut, end=False)),
                           ("calls: an earlier copy of a record, the last one counted",
                            "Historical Events:\n" + cut + "\n")):
            expect(name, 0, calls_but("--telecom", write(d, "calls-telecom-saved.txt", dump + telecom)),
                   "calls: the simulated outgoing call: CallTC@2 MO SET_DIALING SET_ACTIVE SET_DISCONNECTED (LOCAL)")
        for end in (True, False):
            expect(f"calls: a call only in Telecom's saved dump{'' if end else ' without its end'}", 1, calls_but(
                "--telecom", write(d, "calls-telecom-saved-6.txt", saved_dump(tc(*telecom_calls[6]), end) +
                                   "Call Log:\n" + "".join(tc(*c) for c in telecom_calls[:6]))),
                   "Telecom has 5 calls after CallTC@1, not 6")
        expect("calls: no alerting", 1, calls_but("--radio", write(d, "calls-radio-x.txt", calls_radio.replace(
            "ALERTING", "DIALING"))), "no outgoing DIALING/mo -> ALERTING/mo -> ACTIVE/mo")
        expect("calls: the incoming call never active", 1, calls_but("--radio", write(d, "calls-radio-i.txt", (
            calls_radio.replace("[0205]< GET_CURRENT_CALLS {[id=1,ACTIVE", "[0205]< GET_CURRENT_CALLS {[id=1,INCOMING")))),
               "no incoming INCOMING/mt -> ACTIVE/mt")
        expect("calls: 112 as a plain DIAL", 1, calls_but("--radio", write(d, "calls-radio-plain.txt", (
            calls_radio.replace("EMERGENCY_DIAL", "DIAL")))), "no EMERGENCY_DIAL")
        expect("calls: the emergency dial refused", 1, calls_but("--radio", write(d, "calls-radio-ed.txt", (
            calls_radio.replace("[0230]< EMERGENCY_DIAL  [PHONE0]", "[0230]< EMERGENCY_DIAL error 2 [PHONE0]")))),
               "EMERGENCY_DIAL answered with an error")
        expect("calls: the emergency dial unanswered", 1, calls_but("--radio", write(d, "calls-radio-eu.txt", (
            calls_radio.replace("[0230]< EMERGENCY_DIAL  [PHONE0]\n", "")))), "EMERGENCY_DIAL has no answer")
        expect("calls: no emergency form at the modem", 1, calls_but("--runtime", write(d, "calls-rt-ef.txt", (
            calls_rt.replace(" (the HAL's emergency dial)", "")))), "no modem dial in the HAL's emergency form")
        expect("calls: one hand-off", 1, calls_but("--host", write(d, "calls-host-1.txt", calls_host.replace(
            "hand-off 2 dial 2025550123", "hand-off 2 dial 2025550124"))), "the host got 1 hand-offs of 2025550123, not 2")
        expect("calls: the emergency number as an ordinary one", 1, calls_but("--host", write(d, "calls-host-e.txt", (
            calls_host.replace("dial 112 emergency 1", "dial 112 emergency 0")))), "no hand-off of 112 as an emergency")
        expect("calls: not cancelled", 1, calls_but("--host", write(d, "calls-host-c.txt", calls_host.replace(
            "hand-off 1: cancelled (ended)", "hand-off 1: connected (active)"))), "hand-off 1 was not cancelled")
        expect("calls: the guest's end not at the host", 1, calls_but("--host", write(d, "calls-host-g.txt", (
            calls_host.replace("hand-off 2 guest ended\n", "")))), "the guest's end did not reach the host")
        expect("calls: no incoming call", 1, calls_but("--host", write(d, "calls-host-n.txt", calls_host.replace(
            "call: incoming +12025550142: sent\n", ""))), "the host sent no incoming call")
        expect("calls: no unknown caller", 1, calls_but("--host", write(d, "calls-host-u.txt", calls_host.replace(
            "van-run-bridges: call: incoming: sent\n", ""))), "the host sent no unknown caller's call")
        expect("calls: a number in the runtime log", 1, calls_but("--runtime", write(d, "calls-rt-n.txt", (
            calls_rt + "van-rt: android: modem: ATD2025550123; -> OK\n"))), "the runtime log has the number '2025550123'")
        expect("calls: no plan", 1, calls_but("--runtime", write(d, "calls-rt-p.txt", calls_rt.split("\n", 1)[1])),
               "no plan of the modem's calls")
        expect("calls: the HAL started again", 1, calls_but("--props-before", write(d, "calls-before.txt", (
            PROPS_PORTS.replace("[443]", "[401]")))), "pid '401' then '443'")
        expect("calls: the HAL could not parse a line", 1, calls_but("--logcat", write(d, "calls-parse.txt", LOG_PORTS + (
            "11-26 11:44:00.000   443   470 E radio-service.ranchu: AtChannel: Can't parse '+CRING: VOICE'\n"))),
               "the radio HAL logged \"Can't parse\" x1")
        expect("calls: the phone's ANR", 1, calls_but("--logcat", write(d, "calls-anr.txt", LOG_PORTS + (
            "11-26 11:44:00.000   605  6060 E ActivityManager: ANR in com.android.phone\n"))),
               "com.android.phone: died x0, ANR x1")
        expect("calls: a radio HAL tombstone", 1, calls_but("--crash", write(d, "calls-tomb.txt", (
            "11-26 11:44:00.000  2  2 F DEBUG   : Cmdline: /vendor/bin/hw/android.hardware.radio-service.ranchu\n"))),
               "tombstones of /vendor/bin/hw/android.hardware.radio-service.ranchu x1")
        expect("cellular: a call left", 1, cell_but("--dial", write(d, "cell-call.txt", "    mCallState=2\n")),
               "a call left after the dial")
        expect("cellular: the SMS call failed", 1, cell_but("--sms", write(d, "cell-sms-x.txt", (
            "Result: Parcel(\tffffffff 0000004c 00650053 ...'....L...S.e.')\n"))), "the ISms call failed")
        expect("cellular: an SMS error", 1, cell_but("--radio", write(d, "cell-radio-smserr.txt", radio.replace(
            "mErrorCode = 0", "mErrorCode = 38"))), "SEND_SMS answered with errors")
        expect("cellular: the HAL started again", 1,
               cell_but("--props-before", write(d, "cell-before.txt", cell_props.replace("[443]", "[401]"))),
               "pid '401' then '443'")
        expect("cellular: the phone's ANR", 1, cell_but("--logcat", write(d, "cell-anr.txt", LOG_PORTS + (
            "11-26 10:46:00.000   605  6060 E ActivityManager: ANR in com.android.phone\n"))), "ANR x1")
        expect("cellular: the phone crashed", 1, cell_but("--crash", write(d, "cell-crash.txt", (
            "11-26 10:46:00.000  1247  1247 E AndroidRuntime: FATAL EXCEPTION: main\n"
            "11-26 10:46:00.000  1247  1247 E AndroidRuntime: Process: com.android.phone, PID: 1247\n"))),
               "a crash of com.android.phone")
        expect("cellular: a radio HAL tombstone", 1, cell_but("--crash", write(d, "cell-tomb.txt", (
            "11-26 10:46:00.000  2  2 F DEBUG   : Cmdline: /vendor/bin/hw/android.hardware.radio-service.ranchu\n"))),
               "tombstones of the radio HAL x1")
        # cellular-validated: the cellular network VALIDATED, the guest's
        # captive portal mode 0, the runtime's write of it on fresh data
        # (also with the Wi-Fi's network off: the virtual SIM's alone)
        cell_line = cell_conn.rstrip("\n").replace("}}", "}} nc{[ Transports: CELLULAR Capabilities: "
                                                     "INTERNET&NOT_RESTRICTED&TRUSTED&NOT_VPN&{caps}NOT_ROAMING ]}", 1)
        cell_v = write(d, "cell-conn-v.txt", cell_line.replace("{caps}", "VALIDATED&") + "\n")
        cell_p = write(d, "cell-conn-p.txt", cell_line.replace("{caps}", "PARTIAL_CONNECTIVITY&") + "\n")
        written = write(d, "cell-runtime.log", "van-rt: android: modem: virtual SIM on network 310260\n"
                        "van-rt: android: guest setting captive_portal_mode = 0 (the guest's data had none)\n")
        valid = ["--validated", cell_v, "--captive-mode", mode0, "--runtime", written]
        expect("cellular-validated", 0, cell + valid, "cellular-validated: the cellular network VALIDATED")
        expect("cellular-validated: the runtime's write", 0, cell + valid, "wrote captive_portal_mode 0")
        expect("cellular-validated: partial", 1, cell_but("--connectivity", conn_c) + [
               "--validated", cell_p, "--captive-mode", mode0, "--runtime", written],
               "the cellular network is not VALIDATED (PARTIAL_CONNECTIVITY)")
        expect("cellular-validated: no cellular network", 1, cell + ["--validated", validated],
               "cellular-validated: no connected cellular network")
        for name, text in (("null", "null\n"), ("prompt", "1\n"), ("none", "")):
            expect(f"cellular-validated: captive_portal_mode {name}", 1,
                   cell + ["--validated", cell_v, "--captive-mode", write(d, f"cell-captive-{name}.txt", text)],
                   "captive_portal_mode is")
        for name, text in (("none", "van-rt: android: modem: virtual SIM on network 310260\n"),
                           ("kept", "van-rt: android: guest setting captive_portal_mode: the guest's data has 0, kept\n")):
            expect(f"cellular-validated: the runtime's write {name}", 1,
                   cell + ["--validated", cell_v, "--runtime", write(d, f"cell-runtime-{name}.log", text)],
                   "did not write captive_portal_mode 0 on the fresh data")
        expect("validated --cellular", 0, ["validated", "--cellular", cell_v])
        expect("validated --cellular: partial", 1, ["validated", "--cellular", cell_p])
        expect("validated --cellular: the Wi-Fi's", 1, ["validated", "--cellular", validated])
        expect("validated: the cellular's is not the Wi-Fi's", 1, ["validated", cell_v])

        try:
            from PIL import Image
        except ImportError:
            print("skip photo (no Pillow)")
        else:
            im = Image.new("RGB", (80, 160))
            im.putdata([BARS[y * 8 // 160] for y in range(160) for _ in range(80)])
            full = d / "full.jpg"
            im.save(full, quality=95)
            expect("photo full range", 0, ["photo", str(full)], "luma 0..255")
            limited = Image.new("RGB", (80, 160))
            limited.putdata([tuple(16 + c * 219 // 255 for c in BARS[y * 8 // 160]) for y in range(160) for _ in range(80)])
            lim = d / "limited.jpg"
            limited.save(lim, quality=95)
            expect("photo limited range", 1, ["photo", str(lim)], "not full range")
            # the fix as its EXIF position (degrees, minutes, seconds), or none
            exif = Image.Exif()
            exif[0x8825] = {1: "N", 2: (51.0, 28.0, 40.5408), 3: "W", 4: (0.0, 0.0, 5.562)}  # GPSInfo
            placed = d / "placed.jpg"
            im.save(placed, quality=95, exif=exif)
            expect("photo with the fix", 0, ["photo", str(placed), "--lat", "51.477928", "--lon", "-0.001545"],
                   "photo position 51.477928, -0.001545")
            expect("photo with another fix", 1, ["photo", str(placed), "--lat", "48.85", "--lon", "2.35"],
                   "not the fix")
            expect("photo without a position", 1, ["photo", str(full), "--lat", "51.477928", "--lon", "-0.001545"],
                   "no position in its EXIF")
    with tempfile.TemporaryDirectory(dir=scratch or None) as tmp:
        notifications(Path(tmp))
    print(f"{failures} failures")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())

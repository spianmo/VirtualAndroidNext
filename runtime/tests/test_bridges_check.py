#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Tooling test of runtime/tests/bridges/bridges-check.py (the bridges boot
test's checks) on synthetic captures of the stock image's tools: a button's
centre above the navigation bar; the camera providers; the colour bars of a
preview (and one bar off by more than the tolerance); the preview's frame
rate; the host's sensor values in dumpsys sensorservice and the probe's
lines (and a sensor at rest); the gps fix (and another); the battery steps
in order (and out of order, and one missing); health with only the known
failures (and an unknown crash, ANR, restart loop and dialog); the offs of
a run that ended, by the guest and at the run's end (and an off wanted at
the run's end that the guest made, a camera left on, a run that did not
end). The photo check (Pillow) runs when Pillow is there. Works in
$VAN_TEST_SCRATCH (or a temporary directory).
"""
from __future__ import annotations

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


def battery(level: int, status: int, ac: bool) -> str:
    return f"Current Battery Service state:\n  AC powered: {'true' if ac else 'false'}\n  status: {status}\n  level: {level}\n"


LOG_KNOWN = """11-24 02:06:52.594  2316  2316 F DEBUG   : Cmdline: /vendor/bin/hw/android.hardware.bluetooth-service.default
11-24 02:06:52.039  2222  2222 F DEBUG   : Cmdline: com.android.bluetooth
11-24 02:06:53.000     0     0 I init    : Service 'vendor.bluetooth-default' (pid 2316) received SIGABRT
11-24 02:06:54.000     0     0 I init    : Service 'vendor.radio-ranchu' (pid 1) exited with status 1
11-24 02:06:55.000     0     0 I init    : Service 'vendor.radio-ranchu' (pid 2) exited with status 1
11-24 02:06:56.000     0     0 I init    : Service 'vendor.radio-ranchu' (pid 3) exited with status 1
11-24 02:06:57.000     0     0 I init    : Service 'misctrl' (pid 4) exited with status 1 oneshot service took 0.087000 seconds in background
11-24 02:06:58.000     0     0 I init    : Service 'idmap2d' (pid 5) received SIGKILL
11-24 02:06:59.412     0     0 I init    : Service 'android-hardware-media-c2-goldfish' (pid 438) received SIGSYS
11-24 02:14:45.430   605  6060 E ActivityManager: ANR in com.android.phone
"""
WINDOWS_KNOWN = "  Window #10 Window{1234 u0 Application Error: com.android.bluetooth}:\n"
PROPS_KNOWN = "[sys.init.updatable_crashing]: [1]\n[sys.init.updatable_crashing_process_name]: [vendor.radio-ranchu]\n"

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
        expect("fps", 0, ["fps", cam1, cam2], "30.3 a second")
        expect("fps too low", 1, ["fps", cam1, cam2, "--min", "31"])
        expect("fps without a frame", 1, ["fps", cam1, cam1])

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
        expect("health: known only", 0, ["health", logcat, crash, windows, props], "KNOWN (MDM): ANR com.android.phone x1")
        bad_log = write(d, "bad-log.txt", LOG_KNOWN + (
            "11-24 02:20:00.000  1  1 F DEBUG   : Cmdline: /system/bin/cameraserver\n"
            "11-24 02:20:01.000  1  1 E ActivityManager: ANR in com.android.camera2\n"
            "11-24 02:20:02.000  0  0 I init    : Service 'vendor.gnss' (pid 7) exited with status 2\n"
            "11-24 02:20:03.000  0  0 I init    : Service 'vendor.gnss' (pid 8) exited with status 2\n"
            "11-24 02:20:04.000  0  0 I init    : Service 'vendor.gnss' (pid 9) exited with status 2\n"))
        bad_windows = write(d, "bad-windows.txt",
                            WINDOWS_KNOWN + "  Window #11 Window{5678 u0 Application Not Responding: com.android.camera2}:\n")
        rc, out = run("health", bad_log, crash, bad_windows, props)
        want = ["FAIL: crash /system/bin/cameraserver", "FAIL: ANR com.android.camera2",
                "FAIL: restart loop vendor.gnss", "FAIL: dialog com.android.camera2"]
        global failures
        if rc != 1 or any(w not in out for w in want):
            failures += 1
            print(f"FAIL health: unknown failures: rc {rc}\n{out}")
        else:
            print("ok   health: unknown failures")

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
    print(f"{failures} failures")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())

#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Tooling test of runtime/tests/android-boot-test.sh (--kernel --launcher)
with stand-ins: a launcher in van-run's place, a vanimg, and an adbd that
answers sys.boot_completed with 1 and `dumpsys activity activities` with
1 MiB whose first line names the launcher as the resumed activity, and
drops every other command, as a guest that stopped answering would fail
adb.

The stand-in launcher records its arguments, logs a watchdog stall line,
the runtime's boot-completed line, the launcher's "Displayed" line and a
screenshot line every second, starts a stand-in kernel process with
van-run's arguments under another executable name (/proc/self/exe, as
van-run's on Linux) and, when the script stops it, exits without stopping
that process. Checked, with SIGPIPE at its default and ignored (as under
ctest): the large answer read by `grep -q` passes the launcher stage (a
writer ended by the reader's early exit must not fail it), and the script
then fails at once with "the guest is unresponsive" at the next command
(not at its deadline with an empty answer), shows the stall line, passes
--host-page 16384 to the launcher, and stops the kernel process the
launcher left behind. A second stand-in launcher exits with status 139 a
few seconds after its adb forward came up, with nothing answering adb (a
kernel that crashed): the script fails at once with "the kernel exited
before sys.boot_completed" and the launcher's last line, not at its
deadline. Runs on
an aarch64 Linux host with Mesa's EGL vendor file or an arm64 Mac (the
script's own requirements); skipped (77) elsewhere. Works in
$VAN_TEST_SCRATCH (or a temporary directory).
"""
from __future__ import annotations

import os
import platform
import shutil
import signal
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SCRIPT = ROOT / "runtime" / "tests" / "android-boot-test.sh"
MESA = Path("/usr/share/glvnd/egl_vendor.d/50_mesa.json")
SKIP = 77
failures = 0

LAUNCHER = r"""#!/bin/bash
# The stand-in van-run (see test_android_boot_script.py)
set -eu
printf '%s\n' "$@" >"$STUB_DIR/launcher.args"
logs=
while [ $# -gt 0 ]; do case $1 in --logs) logs=$2; shift 2 ;; *) shift ;; esac; done
mkdir -p "$logs"
for f in console.log logcat.log; do : >"$logs/$f"; done
echo "van-kernel: stall: interrupts 0x1 pending, not taken for 10000 ms" >"$logs/kernel.log"
: >"$logs/vanrt.conf"
(exec -a /proc/self/exe bash -c 'trap "exit 0" TERM; while :; do sleep 1; done' \
	--kernel-process 16384 4096 1 0 kernel "vanrt=$logs/vanrt.conf") &
echo $! >"$STUB_DIR/kernel.pid"
{
	echo "van-rt: adb: listening on 127.0.0.1:$STUB_ADB_PORT -> vsock:5555"
	echo "van-rt: android: guest boot completed"
} >"$logs/runtime.log"
echo "11-22 00:00:00.000  1  1 I ActivityTaskManager: Displayed com.android.launcher3/.Launcher" >"$logs/logcat.log"
trap 'exit 143' TERM
while :; do
	echo "van-rt: android: screenshot $logs/screen.png" >>"$logs/runtime.log"
	sleep 1
done
"""

# The stand-in van-run of a kernel that crashes: the adb forward's line
# (a port nothing listens on), then van-run's end line and status 139
CRASHING_LAUNCHER = r"""#!/bin/bash
set -eu
logs=
while [ $# -gt 0 ]; do case $1 in --logs) logs=$2; shift 2 ;; *) shift ;; esac; done
mkdir -p "$logs"
for f in console.log logcat.log kernel.log vanrt.conf; do : >"$logs/$f"; done
echo "van-rt: adb: listening on 127.0.0.1:$STUB_ADB_PORT -> vsock:5555" >"$logs/runtime.log"
sleep 3
echo "van-run: kernel exited with status 139 after 3 s"
exit 139
"""

VANIMG = r"""#!/bin/bash
# The stand-in vanimg: prepare <image> --out <dir> ... makes an empty instance
out=
while [ $# -gt 0 ]; do case $1 in --out) out=$2; shift 2 ;; *) shift ;; esac; done
mkdir -p "$out"
"""

# GNU timeout's interface without the limit: [-k N] SECONDS COMMAND...
TIMEOUT = """#!/bin/sh
[ "$1" = -k ] && shift 2
shift
exec "$@"
"""

A_CNXN, A_OPEN, A_OKAY, A_CLSE, A_WRTE = 0x4E584E43, 0x4E45504F, 0x59414B4F, 0x45534C43, 0x45545257


def check(case: str, ok: bool, detail: str = "") -> None:
    global failures
    print(f"{'ok' if ok else 'FAIL'}: {case}")
    if not ok:
        failures += 1
        if detail:
            print("  " + detail.strip().replace("\n", "\n  "))


def adb_message(command: int, arg0: int, arg1: int, data: bytes = b"") -> bytes:
    return struct.pack("<6I", command, arg0, arg1, len(data), sum(data) & 0xFFFFFFFF,
                       command ^ 0xFFFFFFFF) + data


def recv_message(conn: socket.socket) -> tuple[int, int, int, bytes]:
    def exact(n: int) -> bytes:
        out = b""
        while len(out) < n:
            chunk = conn.recv(n - len(out))
            if not chunk:
                raise ConnectionError("closed")
            out += chunk
        return out
    command, arg0, arg1, length, _sum, _magic = struct.unpack("<6I", exact(24))
    return command, arg0, arg1, exact(length) if length else b""


# The resumed activity first, then enough to outlast any pipe buffer
DUMPSYS = b"  topResumedActivity=ActivityRecord{1 u0 com.android.launcher3/.Launcher t1}\n" + (b"y" * 1023 + b"\n") * 1024
ANSWERS = {b"shell:getprop sys.boot_completed": b"1\n", b"shell:dumpsys activity activities": DUMPSYS}


class Adbd(threading.Thread):
    """sys.boot_completed is 1, dumpsys a large answer; any other command:
    the connection drops."""

    def __init__(self) -> None:
        super().__init__(daemon=True)
        self.sock = socket.socket()
        self.sock.bind(("127.0.0.1", 0))
        self.sock.listen(8)
        self.sock.settimeout(0.5)
        self.port = self.sock.getsockname()[1]
        self.stop = False

    def run(self) -> None:
        while not self.stop:
            try:
                conn, _ = self.sock.accept()
            except OSError:
                continue
            with conn:
                conn.settimeout(10)
                try:
                    self.serve(conn)
                except (OSError, ConnectionError, struct.error):
                    pass

    def serve(self, conn: socket.socket) -> None:
        command, _a0, _a1, _data = recv_message(conn)
        if command != A_CNXN:
            return
        conn.sendall(adb_message(A_CNXN, 0x01000001, 256 * 1024, b"device::stand-in\0"))
        command, local, _a1, data = recv_message(conn)
        answer = ANSWERS.get(data.rstrip(b"\0")) if command == A_OPEN else None
        if answer is None:
            return
        out = adb_message(A_OKAY, 7, local)
        for i in range(0, len(answer), 64 * 1024):
            out += adb_message(A_WRTE, 7, local, answer[i:i + 64 * 1024])
        conn.sendall(out + adb_message(A_CLSE, 7, local))
        time.sleep(0.2)


def alive(pid: int) -> bool:
    try:
        os.kill(pid, 0)
    except ProcessLookupError:
        return False
    except PermissionError:
        return True
    return True


def run_case(base: str | None, host: tuple[str, str], port: int, ignore_sigpipe: bool) -> None:
    label = "SIGPIPE ignored" if ignore_sigpipe else "SIGPIPE default"
    kernel_pid = 0
    with tempfile.TemporaryDirectory(dir=base) as d:
        tmp = Path(d)
        stub = tmp / "stub"
        stub.mkdir()
        for name, text in (("van-run", LAUNCHER), ("vanimg", VANIMG)):
            (stub / name).write_text(text, encoding="utf-8")
            (stub / name).chmod(0o755)
        (stub / "kernel").write_bytes(b"not an ELF image")
        (stub / "libvan_gfx").write_bytes(b"")
        (stub / "image").mkdir()
        env = dict(os.environ)
        env.update(STUB_DIR=str(stub), STUB_ADB_PORT=str(port), LC_ALL="C")
        if shutil.which("timeout") is None and host[0] == "Linux":
            (stub / "bin").mkdir()
            (stub / "bin" / "timeout").write_text(TIMEOUT, encoding="utf-8")
            (stub / "bin" / "timeout").chmod(0o755)
            env["PATH"] = f"{stub / 'bin'}{os.pathsep}{env.get('PATH', '')}"

        def child_signals() -> None:
            signal.signal(signal.SIGPIPE, signal.SIG_IGN if ignore_sigpipe else signal.SIG_DFL)

        start = time.monotonic()
        try:
            p = subprocess.run(["bash", str(SCRIPT), "--kernel", str(stub / "kernel"), "--launcher",
                                str(stub / "van-run"), "--image", str(stub / "image"), "--vanimg",
                                str(stub / "vanimg"), "--gfx", str(stub / "libvan_gfx"), "--timeout", "150",
                                "--scratch", str(tmp / "scratch")],
                               stdin=subprocess.DEVNULL, capture_output=True, env=env, timeout=280,
                               preexec_fn=child_signals)
            out = p.stdout.decode(errors="replace") + p.stderr.decode(errors="replace")
            took = time.monotonic() - start
            if (stub / "kernel.pid").exists():
                kernel_pid = int((stub / "kernel.pid").read_text().strip())
            check(f"{label}: a large answer read by grep -q passes the launcher stage, and the unresponsive "
                  f"guest fails the next one at once",
                  p.returncode == 1 and "FAIL: the guest is unresponsive: adb shell 'getprop "
                  "init.svc.surfaceflinger'" in out and took < 120,
                  f"status {p.returncode} after {took:.0f} s\n{out}")
            check(f"{label}: no write error", "write error" not in out, out)
            check(f"{label}: the failure shows the host's stall report",
                  "van-kernel: stall: interrupts 0x1 pending" in p.stderr.decode(errors="replace"), out)
            args = (stub / "launcher.args").read_text().split("\n") if (stub / "launcher.args").exists() else []
            check(f"{label}: --host-page 16384 reaches van-run",
                  "--host-page" in args and args[args.index("--host-page") + 1] == "16384", repr(args))
            deadline = time.monotonic() + 10
            while kernel_pid and alive(kernel_pid) and time.monotonic() < deadline:
                time.sleep(0.2)
            check(f"{label}: the kernel process the launcher left behind is stopped",
                  kernel_pid != 0 and not alive(kernel_pid), f"kernel pid {kernel_pid}")
        finally:
            if kernel_pid and alive(kernel_pid):
                os.kill(kernel_pid, signal.SIGKILL)


def run_crash_case(base: str | None, host: tuple[str, str]) -> None:
    # a port nothing listens on: adb is refused
    s = socket.socket()
    s.bind(("127.0.0.1", 0))
    port = s.getsockname()[1]
    s.close()
    with tempfile.TemporaryDirectory(dir=base) as d:
        tmp = Path(d)
        stub = tmp / "stub"
        stub.mkdir()
        for name, text in (("van-run", CRASHING_LAUNCHER), ("vanimg", VANIMG)):
            (stub / name).write_text(text, encoding="utf-8")
            (stub / name).chmod(0o755)
        (stub / "kernel").write_bytes(b"not an ELF image")
        (stub / "libvan_gfx").write_bytes(b"")
        (stub / "image").mkdir()
        env = dict(os.environ)
        env.update(STUB_DIR=str(stub), STUB_ADB_PORT=str(port), LC_ALL="C")
        if shutil.which("timeout") is None and host[0] == "Linux":
            (stub / "bin").mkdir()
            (stub / "bin" / "timeout").write_text(TIMEOUT, encoding="utf-8")
            (stub / "bin" / "timeout").chmod(0o755)
            env["PATH"] = f"{stub / 'bin'}{os.pathsep}{env.get('PATH', '')}"
        start = time.monotonic()
        p = subprocess.run(["bash", str(SCRIPT), "--kernel", str(stub / "kernel"), "--launcher",
                            str(stub / "van-run"), "--image", str(stub / "image"), "--vanimg",
                            str(stub / "vanimg"), "--gfx", str(stub / "libvan_gfx"), "--timeout", "150",
                            "--scratch", str(tmp / "scratch")],
                           stdin=subprocess.DEVNULL, capture_output=True, env=env, timeout=280)
        out = p.stdout.decode(errors="replace") + p.stderr.decode(errors="replace")
        took = time.monotonic() - start
        check("a kernel that exits before boot completion fails the test at once, with van-run's last line",
              p.returncode == 1 and "FAIL: the kernel exited before sys.boot_completed: van-run: kernel "
              "exited with status 139" in out and took < 60,
              f"status {p.returncode} after {took:.0f} s\n{out}")


def main() -> int:
    host = (platform.system(), platform.machine())
    if host not in (("Linux", "aarch64"), ("Darwin", "arm64")) or (host[0] == "Linux" and not MESA.exists()):
        print(f"skipped: the script needs an aarch64 Linux host with {MESA} or an arm64 Mac")
        return SKIP
    base = os.environ.get("VAN_TEST_SCRATCH")
    adbd = Adbd()
    adbd.start()
    try:
        for ignore_sigpipe in (False, True):
            run_case(base, host, adbd.port, ignore_sigpipe)
        run_crash_case(base, host)
    finally:
        adbd.stop = True
    print(f"{failures} failures")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())

#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Tooling test of runtime/tests/android-boot-test.sh (--kernel --launcher)
with stand-ins: a launcher in van-run's place, a vanimg, and an adbd that
answers sys.boot_completed with 1 and drops every other command, as a
guest that stopped answering would fail adb.

The stand-in launcher records its arguments, logs a watchdog stall line,
starts a stand-in kernel process with van-run's arguments under another
executable name (/proc/self/exe, as van-run's on Linux) and, when the
script stops it, exits without stopping that process. Checked: the script
fails at once with "the guest is unresponsive" (not at its deadline with
an empty answer), shows the stall line, passes --host-page 16384 to the
launcher, and stops the kernel process the launcher left behind. Runs on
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
	--kernel-process 16384 4096 kernel "vanrt=$logs/vanrt.conf") &
echo $! >"$STUB_DIR/kernel.pid"
echo "van-rt: adb: listening on 127.0.0.1:$STUB_ADB_PORT -> vsock:5555" >"$logs/runtime.log"
trap 'exit 143' TERM
while :; do sleep 1; done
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


class Adbd(threading.Thread):
    """sys.boot_completed is 1; any other command: the connection drops."""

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
        if command != A_OPEN or data.rstrip(b"\0") != b"shell:getprop sys.boot_completed":
            return
        conn.sendall(adb_message(A_OKAY, 7, local) + adb_message(A_WRTE, 7, local, b"1\n") +
                     adb_message(A_CLSE, 7, local))
        time.sleep(0.2)


def alive(pid: int) -> bool:
    try:
        os.kill(pid, 0)
    except ProcessLookupError:
        return False
    except PermissionError:
        return True
    return True


def main() -> int:
    host = (platform.system(), platform.machine())
    if host not in (("Linux", "aarch64"), ("Darwin", "arm64")) or (host[0] == "Linux" and not MESA.exists()):
        print(f"skipped: the script needs an aarch64 Linux host with {MESA} or an arm64 Mac")
        return SKIP
    base = os.environ.get("VAN_TEST_SCRATCH")
    adbd = Adbd()
    adbd.start()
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
        env = {k: v for k, v in os.environ.items()}
        env.update(STUB_DIR=str(stub), STUB_ADB_PORT=str(adbd.port), LC_ALL="C")
        if shutil.which("timeout") is None and host[0] == "Linux":
            (stub / "bin").mkdir()
            (stub / "bin" / "timeout").write_text(TIMEOUT, encoding="utf-8")
            (stub / "bin" / "timeout").chmod(0o755)
            env["PATH"] = f"{stub / 'bin'}{os.pathsep}{env.get('PATH', '')}"
        start = time.monotonic()
        try:
            p = subprocess.run(["bash", str(SCRIPT), "--kernel", str(stub / "kernel"), "--launcher",
                                str(stub / "van-run"), "--image", str(stub / "image"), "--vanimg",
                                str(stub / "vanimg"), "--gfx", str(stub / "libvan_gfx"), "--timeout", "90",
                                "--scratch", str(tmp / "scratch")],
                               stdin=subprocess.DEVNULL, capture_output=True, env=env, timeout=240)
            out = p.stdout.decode(errors="replace") + p.stderr.decode(errors="replace")
            took = time.monotonic() - start
            if (stub / "kernel.pid").exists():
                kernel_pid = int((stub / "kernel.pid").read_text().strip())
            check("an unresponsive guest fails the test at once",
                  p.returncode == 1 and "FAIL: the guest is unresponsive: adb shell" in out and took < 60,
                  f"status {p.returncode} after {took:.0f} s\n{out}")
            check("the failure shows the host's stall report",
                  "van-kernel: stall: interrupts 0x1 pending" in p.stderr.decode(errors="replace"), out)
            args = (stub / "launcher.args").read_text().split("\n") if (stub / "launcher.args").exists() else []
            check("--host-page 16384 reaches van-run",
                  "--host-page" in args and args[args.index("--host-page") + 1] == "16384", repr(args))
            deadline = time.monotonic() + 10
            while kernel_pid and alive(kernel_pid) and time.monotonic() < deadline:
                time.sleep(0.2)
            check("the kernel process the launcher left behind is stopped",
                  kernel_pid != 0 and not alive(kernel_pid), f"kernel pid {kernel_pid}")
        finally:
            if kernel_pid and alive(kernel_pid):
                os.kill(kernel_pid, signal.SIGKILL)
            adbd.stop = True
    print(f"{failures} failures")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())

#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Tooling test of runtime/scripts/run-android.sh with a stand-in kernel.

The stand-in reads the option file the script writes (vanrt=<path>), logs
the runtime's board line, and then either copies its stdin to
<logs>/stdin.txt or sleeps until it is signalled. Checked: --stdin gives the
kernel the script's stdin and without it the kernel reads nothing; SIGTERM,
SIGINT and SIGHUP to the script stop the kernel, remove <logs>/scratch and
exit 128 + the signal. Uses GNU timeout when installed, else a stand-in
without a limit (macOS). Works in $VAN_TEST_SCRATCH (or a temporary
directory).
"""
from __future__ import annotations

import json
import os
import shutil
import signal
import subprocess
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SCRIPT = ROOT / "runtime" / "scripts" / "run-android.sh"
failures = 0

KERNEL = r"""#!/bin/bash
# The stand-in kernel: the runtime's log from the option file, then $STUB_MODE.
set -eu
conf=
for a in "$@"; do case $a in vanrt=*) conf=${a#vanrt=} ;; esac; done
logs=$(dirname "$conf")
log=$(sed -n 's/^log = append://p' "$conf")
echo "van-rt: board: stand-in" >>"$log"
case ${STUB_MODE:-stdin} in
stdin) cat >"$logs/stdin.txt" ;;
hang) echo $$ >"$logs/kernel.pid.tmp"; mv "$logs/kernel.pid.tmp" "$logs/kernel.pid"; exec sleep 60 ;;
esac
"""

# GNU timeout's interface without the limit: [-k N] SECONDS COMMAND...
TIMEOUT = """#!/bin/sh
[ "$1" = -k ] && shift 2
shift
exec "$@"
"""


def check(case: str, ok: bool, detail: str = "") -> None:
    global failures
    print(f"{'ok' if ok else 'FAIL'}: {case}")
    if not ok:
        failures += 1
        if detail:
            print("  " + detail.strip().replace("\n", "\n  "))


def alive(pid: int) -> bool:
    try:
        os.kill(pid, 0)
    except ProcessLookupError:
        return False
    except PermissionError:
        return True
    return True


def setup(tmp: Path) -> tuple[Path, Path, dict]:
    vm = tmp / "vm"
    vm.mkdir()
    (vm / "boot.json").write_text(json.dumps(
        {"format": 2, "ram_mib": 64, "kernel_cmdline": "quiet", "initrd": {}}), encoding="utf-8")
    kernel = tmp / "linux"
    kernel.write_text(KERNEL, encoding="utf-8")
    kernel.chmod(0o755)
    env = {k: v for k, v in os.environ.items() if k != "STUB_MODE"}
    env["LC_ALL"] = "C"
    if shutil.which("timeout") is None:
        bin_dir = tmp / "bin"
        bin_dir.mkdir()
        (bin_dir / "timeout").write_text(TIMEOUT, encoding="utf-8")
        (bin_dir / "timeout").chmod(0o755)
        env["PATH"] = f"{bin_dir}{os.pathsep}{env.get('PATH', '')}"
    return vm, kernel, env


def run(kernel: Path, vm: Path, logs: Path, env: dict, extra: list[str], stdin: bytes,
        mode: str = "stdin") -> subprocess.CompletedProcess:
    return subprocess.run(["bash", str(SCRIPT), "--kernel", str(kernel), "--vm", str(vm),
                           "--logs", str(logs), "--timeout", "30", *extra],
                          input=stdin, capture_output=True, env={**env, "STUB_MODE": mode},
                          timeout=60)


def stdin_cases(tmp: Path, vm: Path, kernel: Path, env: dict) -> None:
    logs = tmp / "logs-stdin"
    p = run(kernel, vm, logs, env, ["--stdin"], b"hello-console\n")
    got = (logs / "stdin.txt").read_bytes() if (logs / "stdin.txt").exists() else None
    check("--stdin: the kernel reads the script's stdin", p.returncode == 0 and got == b"hello-console\n",
          f"status {p.returncode}, kernel read {got!r}\n{p.stdout.decode()}{p.stderr.decode()}")
    check("--stdin: scratch removed", not (logs / "scratch").exists())
    logs = tmp / "logs-nostdin"
    p = run(kernel, vm, logs, env, [], b"not-for-the-kernel\n")
    got = (logs / "stdin.txt").read_bytes() if (logs / "stdin.txt").exists() else None
    check("without --stdin: the kernel reads nothing", p.returncode == 0 and got == b"",
          f"status {p.returncode}, kernel read {got!r}\n{p.stdout.decode()}{p.stderr.decode()}")


def signal_case(tmp: Path, vm: Path, kernel: Path, env: dict, sig: signal.Signals, status: int) -> None:
    logs = tmp / f"logs-{sig.name.lower()}"
    proc = subprocess.Popen(["bash", str(SCRIPT), "--kernel", str(kernel), "--vm", str(vm),
                             "--logs", str(logs), "--timeout", "30"],
                            stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                            env={**env, "STUB_MODE": "hang"})
    pid_file = logs / "kernel.pid"
    kernel_pid = 0
    try:
        deadline = time.monotonic() + 30
        while not pid_file.exists() and time.monotonic() < deadline and proc.poll() is None:
            time.sleep(0.1)
        if not pid_file.exists():
            check(f"{sig.name}: the kernel started", False, proc.communicate(timeout=30)[0].decode())
            return
        kernel_pid = int(pid_file.read_text().strip())
        time.sleep(0.5)  # in the script's wait loop
        proc.send_signal(sig)
        try:
            out = proc.communicate(timeout=45)[0].decode()
        except subprocess.TimeoutExpired:
            proc.kill()
            out = proc.communicate(timeout=10)[0].decode()
            check(f"{sig.name}: the script exits", False, out)
            return
        check(f"{sig.name}: the script exits {status}", proc.returncode == status,
              f"status {proc.returncode}\n{out}")
        check(f"{sig.name}: the kernel is stopped", not alive(kernel_pid))
        check(f"{sig.name}: scratch removed", not (logs / "scratch").exists())
    finally:
        if proc.poll() is None:
            proc.kill()
            proc.wait(timeout=10)
        if kernel_pid and alive(kernel_pid):
            os.kill(kernel_pid, signal.SIGKILL)


def main() -> int:
    base = os.environ.get("VAN_TEST_SCRATCH")
    with tempfile.TemporaryDirectory(dir=base) as d:
        tmp = Path(d)
        vm, kernel, env = setup(tmp)
        stdin_cases(tmp, vm, kernel, env)
        for sig, status in ((signal.SIGTERM, 143), (signal.SIGINT, 130), (signal.SIGHUP, 129)):
            signal_case(tmp, vm, kernel, env, sig, status)
    print(f"{failures} failures")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())

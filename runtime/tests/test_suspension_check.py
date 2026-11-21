#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Tooling test of runtime/tests/suspension-check.py (android-boot-test.sh
--suspend S) on synthetic logs: only what the logs gained since the stop
counts (an earlier suspension's lines, from a tool that suspended the
process during the boot, neither pass the report check nor give the time
added); an ANR of another process (com.android.phone's failed startup, as
boots without a suspension have) is information, an ANR, watchdog kill or
fatal exception of the system process fails; the monotonic clock and the
time added are bounded. Works in $VAN_TEST_SCRATCH (or a temporary
directory).
"""
from __future__ import annotations

import os
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SCRIPT = ROOT / "runtime" / "tests" / "suspension-check.py"
SS = 575
failures = 0

# logcat before the stop: a system_server ANR long before it
LOGCAT_BEFORE = """\
11-22 06:20:00.000   575   600 E ActivityManager: ANR in system
11-22 06:20:00.000   575   600 E ActivityManager: PID: 575
11-22 06:20:00.000   575   600 E ActivityManager: Reason: an earlier one
"""
PHONE_ANR = """\
11-22 06:27:44.450   575  3886 E ActivityManager: ANR in com.android.phone
11-22 06:27:44.450   575  3886 E ActivityManager: PID: 3405
11-22 06:27:44.450   575  3886 E ActivityManager: Reason: Process ProcessRecord{1 3405:com.android.phone/1001} failed to complete startup
"""
SYSTEM_ANR_BY_NAME = """\
11-22 06:27:50.000   575  3886 E ActivityManager: ANR in system
11-22 06:27:50.000   575  3886 E ActivityManager: PID: 575
"""
SYSTEM_ANR_BY_PID = """\
11-22 06:27:50.000   575  3886 E ActivityManager: ANR in system_server_alias
11-22 06:27:50.000   575  3886 E ActivityManager: PID: 575
"""
WATCHDOG = "11-22 06:28:00.000   575   700 W Watchdog: *** WATCHDOG KILLING SYSTEM PROCESS: Blocked in handler\n"
FATAL = "11-22 06:28:00.000   575   575 E AndroidRuntime: *** FATAL EXCEPTION IN SYSTEM PROCESS: main\n"

# the kernel log before the stop: a 1 s suspension during the boot
# (footprint -p suspends the task)
KLOG_BEFORE = """\
[   80.120000] init: something
van-kernel: the host was suspended for 1038 ms (1038 ms in all)
[   80.130000] host suspended for 1.038 s: the boot and real-time clocks gained it
[  150.000000] binder: the last line before the stop
"""
KLOG_AFTER = """\
van-kernel: the host was suspended for 599933 ms (600971 ms in all)
[  151.220000] host suspended for 599.933 s: the boot and real-time clocks gained it
[  152.000000] later
"""


def run(work: Path, name: str, logcat: tuple[str, str], klog: tuple[str, str], suspend: int = 600,
        mono_before: int = 150) -> tuple[int, str, str]:
    d = work / name
    d.mkdir(parents=True, exist_ok=True)
    lc, kl = d / "logcat.log", d / "kernel.log"
    lc.write_text(logcat[0] + logcat[1])
    kl.write_text(klog[0] + klog[1])
    p = subprocess.run(
        [sys.executable, "-I", "-B", str(SCRIPT), "--logcat", str(lc), "--logcat-from",
         str(len(logcat[0].encode())), "--kernel-log", str(kl), "--kernel-log-from", str(len(klog[0].encode())),
         "--system-server", str(SS), "--suspend", str(suspend), "--mono-before", str(mono_before)],
        stdin=subprocess.DEVNULL, capture_output=True, text=True, timeout=60)
    return p.returncode, p.stdout.strip(), p.stderr


def expect(name: str, got: tuple[int, str, str], code: int, out: str, err: str | None = None) -> None:
    global failures
    rc, stdout, stderr = got
    if rc != code or (out not in stdout) or (err is not None and err not in stderr):
        failures += 1
        print(f"FAIL {name}: exit {rc} (want {code}), stdout {stdout!r} (want {out!r}), stderr {stderr!r}"
              + (f" (want {err!r})" if err is not None else ""), file=sys.stderr)
    else:
        print(f"ok   {name}")


def main() -> int:
    base = os.environ.get("VAN_TEST_SCRATCH")
    with tempfile.TemporaryDirectory(dir=base) as tmp:
        w = Path(tmp)
        # the stop's own lines, after an earlier suspension's and an ANR of
        # another process: passes with the stop's figures
        expect("other-anr-and-earlier-suspension",
               run(w, "a", (LOGCAT_BEFORE, PHONE_ANR), (KLOG_BEFORE, KLOG_AFTER)), 0, "151 599",
               "an ANR of com.android.phone (pid 3405) since the stop, not of the system process")
        # the system process: by name, by pid, its watchdog, a fatal exception
        for name, text in (("system-anr-by-name", SYSTEM_ANR_BY_NAME), ("system-anr-by-pid", SYSTEM_ANR_BY_PID),
                           ("watchdog", WATCHDOG), ("fatal", FATAL)):
            expect(name, run(w, name, (LOGCAT_BEFORE, PHONE_ANR + text), (KLOG_BEFORE, KLOG_AFTER)), 1,
                   "of the system process after the suspension", text.splitlines()[0])
        # the earlier suspension's lines are not the stop's
        expect("no-report-since-the-stop", run(w, "b", (LOGCAT_BEFORE, ""), (KLOG_BEFORE, "[  152.0] x\n")), 1,
               "the host did not report the suspension")
        expect("no-clock-line-since-the-stop",
               run(w, "c", (LOGCAT_BEFORE, ""), (KLOG_BEFORE, KLOG_AFTER.splitlines(True)[0])), 1,
               "the kernel did not add the suspension to its clocks")
        # the bounds
        expect("monotonic-moved", run(w, "d", ("", ""), (KLOG_BEFORE, KLOG_AFTER), mono_before=100), 1,
               "the monotonic clock moved from 100 to 151 s")
        expect("too-little-added", run(w, "e", ("", ""), (KLOG_BEFORE, KLOG_AFTER), suspend=700), 1,
               "the kernel added 599 s for a suspension of 700 s")
    if failures:
        print(f"test_suspension_check: {failures} failures", file=sys.stderr)
        return 1
    print("test_suspension_check: PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())

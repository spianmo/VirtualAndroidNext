#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""The log checks of android-boot-test.sh --suspend S, on what the logs
gained since the stop (the byte sizes the script took just before it):

- logcat: no watchdog kill, no fatal exception of the system process and
  no ANR of the system process (system_server: its pid, or the name
  "system"); other processes' ANRs are listed as information (an ANR's
  timeout runs on the guest's monotonic clock, which leaves out the
  suspension, so they are the ones a boot without one has);
- the kernel log: the host's report of the suspension, and the kernel's
  first line since the stop that it added it to its boot and real-time
  clocks, with its timestamp (monotonic) less than 30 s after the last
  one before the stop and the time it added between S - 2 and S + 30 s.

Prints "<monotonic s of that line> <s added>" and exits 0, or prints the
reason and exits 1; evidence and information go to standard error.

  suspension-check.py --logcat <file> --logcat-from <bytes>
      --kernel-log <file> --kernel-log-from <bytes>
      --system-server <pid> --suspend <s> --mono-before <s>
"""
from __future__ import annotations

import argparse
import re
import sys
from pathlib import Path

SYSTEM_EVENTS = re.compile(
    r"WATCHDOG KILLING SYSTEM PROCESS|Watchdog: .*(Blocked in|Kill)|FATAL EXCEPTION IN SYSTEM PROCESS")
ANR = re.compile(r"\bANR in (\S+)")
PID = re.compile(r"\bPID: (\d+)")
HOST_REPORT = re.compile(r"^van-kernel: the host was suspended for ", re.M)
GAINED = re.compile(r"^\[ *(\d+)\.\d+\].*host suspended for (\d+)\.\d+ s: the boot and real-time clocks gained it",
                    re.M)
SYSTEM_NAMES = {"system", "system_server"}
# the lines of an ANR report after its first (PID, Reason, ...)
ANR_LINES = 6


def since(path: Path, offset: int) -> str:
    with path.open("rb") as f:
        f.seek(offset)
        return f.read().decode("utf-8", errors="replace")


def anrs(lines: list[str]) -> list[tuple[str, int | None, str]]:
    """Each ANR report: process name, pid (None when not found), first line"""
    found = []
    for i, line in enumerate(lines):
        m = ANR.search(line)
        if not m:
            continue
        pid = None
        for later in lines[i + 1:i + 1 + ANR_LINES]:
            p = PID.search(later)
            if p:
                pid = int(p.group(1))
                break
        found.append((m.group(1), pid, line))
    return found


def check(a: argparse.Namespace) -> tuple[str | None, str]:
    lines = since(a.logcat, a.logcat_from).splitlines()
    system = [line for line in lines if SYSTEM_EVENTS.search(line)]
    for name, pid, line in anrs(lines):
        if name in SYSTEM_NAMES or pid == a.system_server:
            system.append(line)
        else:
            print(f"android-boot-test: an ANR of {name} (pid {pid if pid is not None else '?'}) since the stop, "
                  f"not of the system process: {line.strip()}", file=sys.stderr)
    if system:
        for line in system:
            print(line, file=sys.stderr)
        return None, "a watchdog kill, an ANR or a fatal exception of the system process after the suspension"
    klog = since(a.kernel_log, a.kernel_log_from)
    if not HOST_REPORT.search(klog):
        return None, "the host did not report the suspension"
    m = GAINED.search(klog)
    if not m:
        return None, "the kernel did not add the suspension to its clocks"
    mono_at, gained = int(m.group(1)), int(m.group(2))
    if mono_at - a.mono_before >= 30:
        return None, f"the monotonic clock moved from {a.mono_before} to {mono_at} s over the suspension"
    if not a.suspend - 2 <= gained <= a.suspend + 30:
        return None, f"the kernel added {gained} s for a suspension of {a.suspend} s"
    return f"{mono_at} {gained}", ""


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--logcat", type=Path, required=True)
    ap.add_argument("--logcat-from", type=int, required=True)
    ap.add_argument("--kernel-log", type=Path, required=True)
    ap.add_argument("--kernel-log-from", type=int, required=True)
    ap.add_argument("--system-server", type=int, required=True)
    ap.add_argument("--suspend", type=int, required=True)
    ap.add_argument("--mono-before", type=int, required=True)
    result, why = check(ap.parse_args())
    if result is None:
        print(why)
        return 1
    print(result)
    return 0


if __name__ == "__main__":
    sys.exit(main())

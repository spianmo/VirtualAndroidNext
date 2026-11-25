#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""No tracked source changes Android's input method selection.

The runtime and the app never write Settings.Secure default_input_method,
enabled_input_methods or the input method subtypes, never run the guest's
`ime` command (enable, disable, set, reset) and never force-stop an input
method's package (`am force-stop`: InputMethodManagerService takes that of
the selected input method for its loss and chooses a default input method
and subtype anew; `am stop-app` ends a process without it): an input
method the user installs and picks in Android stays theirs
(runtime/README.md, Guest settings; app/README.md, Keyboard). Production
sources (everything outside a tests/ or Tests/ directory) do not name those
settings at all; tests may read them (`settings get`) to check that they
did not change, and force-stop no input method either. C, C++,
Objective-C and Swift sources are scanned with their comments removed,
Python and shell scripts with their # comments removed. A self-test of the
rules on made-up lines runs first.
"""
from __future__ import annotations

import argparse
import re
import subprocess
import sys
from pathlib import Path

C_LIKE = {".c", ".cc", ".cpp", ".h", ".hpp", ".ipp", ".inc", ".m", ".mm", ".swift", ".java", ".kt"}
HASH = {".py", ".sh", ".bash"}
SETTINGS = re.compile(
    r"(?<![A-Za-z0-9_])(default_input_method|enabled_input_methods|selected_input_method_subtype"
    r"|input_methods_subtype_history)(?![A-Za-z0-9_])")
# a write of a setting: settings put/delete/reset, or a content provider call
WRITE = re.compile(r"(?<![A-Za-z0-9_])(put|delete|reset|insert|update|putString|putInt)(?![A-Za-z0-9_])")
READ = re.compile(r"(?<![A-Za-z0-9_])settings\s+get(?![A-Za-z0-9_])")
IME = re.compile(r"(?<![A-Za-z0-9_])ime\s+(enable|disable|set|reset)(?![A-Za-z0-9_])")
# a force-stop on a line that names an input method's package (LatinIME,
# the images' keyboard, by its package or the runtime's constant for it)
FORCE_STOP = re.compile(r"(?<![A-Za-z0-9_-])force-stop(?![A-Za-z0-9_-])")
IME_PACKAGE = re.compile(r"inputmethod|latinime", re.I)
EXEMPT_PREFIXES = ("third_party/", "kernel/patches/")
SELF = "tools/lint/check_input_method.py"
BLOCK = re.compile(r"/\*.*?\*/", re.S)
LINE = re.compile(r"//[^\n]*")
HASH_LINE = re.compile(r"(?m)(^|\s)#[^\n]*")


def strip(text: str, suffix: str) -> str:
    def blank(m: re.Match) -> str:
        return re.sub(r"[^\n]", " ", m.group(0))
    if suffix in C_LIKE:
        return LINE.sub(blank, BLOCK.sub(blank, text))
    return HASH_LINE.sub(blank, text)


def is_test(rel: str) -> bool:
    return any(part in ("tests", "Tests") for part in Path(rel).parts[:-1])


def problems(rel: str, text: str, suffix: str) -> list[str]:
    out = []
    test = is_test(rel)
    for n, line in enumerate(strip(text, suffix).splitlines(), 1):
        if IME.search(line):
            out.append(f"{rel}:{n}: runs the guest's ime command")
        if FORCE_STOP.search(line) and IME_PACKAGE.search(line):
            out.append(f"{rel}:{n}: force-stops an input method (Android then chooses the input method anew)")
        m = SETTINGS.search(line)
        if not m:
            continue
        if not test:
            out.append(f"{rel}:{n}: names {m.group(1)} (production sources leave the input method alone)")
        elif WRITE.search(line) or not READ.search(line):
            out.append(f"{rel}:{n}: {m.group(1)} other than read with settings get")
    return out


def self_test() -> list[str]:
    cases = [
        ("runtime/android/x.cpp", '"settings put secure default_input_method a/.B"', ".cpp", 1),
        ("runtime/android/x.cpp", "// never writes default_input_method", ".cpp", 0),
        ("runtime/android/x.cpp", 'cmd = "ime set " + id;', ".cpp", 1),
        ("runtime/android/x.cpp", 'cmd = "cmd input_method ime enable " + id;', ".cpp", 1),
        ("runtime/android/x.cpp", 'name = "enabled_input_methods";', ".cpp", 1),
        ("app/VirtualAndroidNext/X.swift", 'let s = "settings get secure default_input_method"', ".swift", 1),
        ("runtime/tests/x.sh", "adb 'settings get secure default_input_method'", ".sh", 0),
        ("runtime/tests/x.sh", "adb 'settings put secure enabled_input_methods x'", ".sh", 1),
        ("runtime/tests/x.sh", "adb 'settings delete secure default_input_method'", ".sh", 1),
        ("runtime/tests/x.sh", "# the runtime never runs ime set", ".sh", 0),
        ("app/Tests/UI/X.swift", 'GuestAdb.shell(port: p, "ime reset")', ".swift", 1),
        ("runtime/scripts/x.py", "run('settings get secure default_input_method')", ".py", 1),
        ("runtime/android/x.cpp", '"settings put secure show_ime_with_hard_keyboard 1"', ".cpp", 0),
        ("runtime/android/x.cpp", "bool time_set = true; // lifetime", ".cpp", 0),
        ("runtime/android/x.cpp", '" 2>&1 && am force-stop " + kLatinIme + " 2>&1"', ".cpp", 1),
        ("runtime/android/x.cpp", '" 2>&1 && am stop-app " + kLatinIme + " 2>&1"', ".cpp", 0),
        ("runtime/android/x.cpp", "// never a force-stop of kLatinIme", ".cpp", 0),
        ("runtime/tests/x.sh", "adb 'am force-stop com.android.inputmethod.latin'", ".sh", 1),
        ("runtime/tests/x.sh", "adb 'am force-stop com.android.dialer'", ".sh", 0),
        ("app/Tests/UI/X.swift", 'GuestAdb.shell(port: p, "am force-stop com.android.inputmethod.latin")', ".swift", 1),
    ]
    bad = []
    for rel, line, suffix, want in cases:
        got = len(problems(rel, line + "\n", suffix))
        if got != want:
            bad.append(f"self-test: {rel}: {line!r}: {got} problems, want {want}")
    return bad


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--root", type=Path, default=Path(__file__).resolve().parents[2])
    root = ap.parse_args().root.resolve()
    bad = self_test()
    files = subprocess.run(
        ["git", "ls-files", "--cached", "--others", "--exclude-standard"],
        cwd=root, check=True, capture_output=True, text=True, stdin=subprocess.DEVNULL,
    ).stdout.splitlines()
    scanned = 0
    for rel in files:
        path = root / rel
        if rel == SELF or rel.startswith(EXEMPT_PREFIXES) or path.suffix not in C_LIKE | HASH:
            continue
        if not path.is_file():
            continue
        scanned += 1
        bad += problems(rel, path.read_text(encoding="utf-8", errors="replace"), path.suffix)
    for b in bad:
        print(b, file=sys.stderr)
    print(f"scanned {scanned} files, {len(bad)} changes of the input method selection")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())

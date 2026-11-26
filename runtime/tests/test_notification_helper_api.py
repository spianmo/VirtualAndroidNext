#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""runtime-notification-helper-api: the notification helper's API levels
(runtime/android/helpers/build-helper.py, api_problems()) on the helper's
own sources: compiled with a JDK's javac (JAVA_HOME or PATH) against the
Android SDK's platform 36 or later (build-helper.py's search: --sdk is
not taken, ANDROID_HOME, ANDROID_SDK_ROOT, the usual places), no
reference to an API above the minimum (28) without its SDK_INT check, and
none to a removed or non-public one. The check also fails what it is for,
each a probe compiled the same way: a conversation's
getMessagesFromBundleArray (API 30) unchecked, as the helper once called it,
or checked against 29; a newer class made, a newer field read, a newer
method as a method reference and one inherited from the listener's
service, each unchecked; and passes the checked call, the call in a lambda
made under the check, and API 28's. ImageRules' Icon types and system
uid are android.jar's (TYPE_URI, TYPE_URI_ADAPTIVE_BITMAP,
Process.SYSTEM_UID: constants javac inlines, run on the host's JVM).
Skipped (77) without a JDK or the SDK's platform (the build server has
neither).
"""
from __future__ import annotations

import importlib.util
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
HELPERS = ROOT / "runtime/android/helpers"
JAVA = HELPERS / "notifications/java/org/virtualandroidnext/notifications"
TIMEOUT = 120

failures: list[str] = []

PROBES = {
    # name: (source, the problem's text expected; None: no problem)
    "Unchecked": ("""
import android.app.Notification;
import android.os.Parcelable;
import java.util.List;
final class Unchecked {
    static List<Notification.MessagingStyle.Message> of(Parcelable[] m) {
        return Notification.MessagingStyle.Message.getMessagesFromBundleArray(m);
    }
}""", "getMessagesFromBundleArray([Landroid/os/Parcelable;)Ljava/util/List; is API 30"),
    "TooLow": ("""
import android.app.Notification;
import android.os.Build;
import android.os.Parcelable;
import java.util.List;
final class TooLow {
    static List<Notification.MessagingStyle.Message> of(Parcelable[] m) {
        if (Build.VERSION.SDK_INT < 29) return null;
        return Notification.MessagingStyle.Message.getMessagesFromBundleArray(m);
    }
}""", "getMessagesFromBundleArray([Landroid/os/Parcelable;)Ljava/util/List; is API 30"),
    "Checked": ("""
import android.app.Notification;
import android.os.Build;
import android.os.Parcelable;
import java.util.List;
final class Checked {
    static List<Notification.MessagingStyle.Message> of(Parcelable[] m) {
        if (m == null || Build.VERSION.SDK_INT < 30) return null;
        return Notification.MessagingStyle.Message.getMessagesFromBundleArray(m);
    }
}""", None),
    "InLambda": ("""
import android.app.Notification;
import android.os.Build;
import android.os.Parcelable;
final class InLambda {
    static Runnable of(Parcelable[] m) {
        if (Build.VERSION.SDK_INT >= 30) {
            return () -> Notification.MessagingStyle.Message.getMessagesFromBundleArray(m);
        }
        return null;
    }
}""", None),
    "MinimumApi": ("""
import android.app.Person;
import android.graphics.drawable.Icon;
final class MinimumApi {
    static int of(Person p, Icon i) {
        return p.getIcon() == null ? i.getType() : 0;
    }
}""", None),
    "NewClass": ("""
import android.app.Notification;
final class NewClass {
    static Object of() {
        return new Notification.ProgressStyle();
    }
}""", "android.app.Notification$ProgressStyle is API 36"),
    "NewField": ("""
import android.os.Build;
final class NewField {
    static int of() {
        return Build.VERSION.MEDIA_PERFORMANCE_CLASS;
    }
}""", "MEDIA_PERFORMANCE_CLASS is API 31"),
    "MethodRef": ("""
import android.app.Notification;
import android.os.Parcelable;
import java.util.List;
import java.util.function.Function;
final class MethodRef {
    static Function<Parcelable[], List<Notification.MessagingStyle.Message>> of() {
        return Notification.MessagingStyle.Message::getMessagesFromBundleArray;
    }
}""", "getMessagesFromBundleArray([Landroid/os/Parcelable;)Ljava/util/List; is API 30"),
    "Inherited": ("""
import android.service.notification.NotificationListenerService;
public final class Inherited extends NotificationListenerService {
    void of() {
        migrateNotificationFilter(0, null);
    }
}""", "migrateNotificationFilter(ILjava/util/List;)V is API 31"),
}


def check(ok: bool, what: str) -> None:
    print(("ok   " if ok else "FAIL ") + what)
    if not ok:
        failures.append(what)


def load(name: str, path: Path):
    spec = importlib.util.spec_from_file_location(name, path)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def tool(name: str) -> str | None:
    home = os.environ.get("JAVA_HOME")
    if home and (Path(home) / "bin" / name).is_file():
        return str(Path(home) / "bin" / name)
    found = shutil.which(name)
    if not found:
        return None
    # macOS's stubs without a JDK
    r = subprocess.run([found, "-version"], stdin=subprocess.DEVNULL, capture_output=True, text=True,
                       timeout=TIMEOUT)
    return found if r.returncode == 0 else None


def run(cmd: list[str]) -> subprocess.CompletedProcess:
    return subprocess.run(cmd, stdin=subprocess.DEVNULL, capture_output=True, text=True, timeout=TIMEOUT)


def main() -> int:
    gen = load("build_helper", HELPERS / "build-helper.py")
    javac, java = tool("javac"), tool("java")
    try:
        # the pinned platform, else the newest from 36 on (the check's rules hold for each)
        jar = gen.find_platform(gen.find_sdk(None), any_toolchain=True)
    except gen.Failure as e:
        jar = None
        print(f"no SDK platform: {e}")
    levels = jar.parent / "data/api-versions.xml" if jar else None
    if not javac or not java or not levels or not levels.is_file():
        print("skipped: no JDK (javac and java) or no SDK platform 36 or later with data/api-versions.xml")
        return 77
    print(f"platform {jar.parent.name}")
    with tempfile.TemporaryDirectory(prefix="van-helper-api-") as t:
        work = Path(t)
        # the helper's own sources, as build-helper.py compiles them
        helper = work / "helper"
        helper.mkdir()
        sources = sorted(str(p) for p in JAVA.glob("*.java"))
        c = run([javac, "--release", str(gen.JAVA_RELEASE), "-encoding", "UTF-8", "-Xlint:all,-options", "-Werror",
                 "-classpath", str(jar), "-d", str(helper)] + sources)
        if c.returncode != 0:
            print(f"FAIL javac ({c.returncode}):\n{c.stdout}{c.stderr}")
            return 1
        got = gen.api_problems(helper, levels)
        check(not got and len(list(helper.rglob("*.class"))) >= len(sources),
              "the helper calls no API above 28 without its SDK_INT check" + "".join(f"\n       {p}" for p in got))
        # the probes
        for name, (source, want) in PROBES.items():
            d = work / name
            d.mkdir()
            (d / f"{name}.java").write_text(source, encoding="utf-8")
            out = d / "classes"
            out.mkdir()
            c = run([javac, "--release", str(gen.JAVA_RELEASE), "-encoding", "UTF-8", "-classpath", str(jar), "-d",
                     str(out), str(d / f"{name}.java")])
            if c.returncode != 0:
                check(False, f"probe {name} compiles: {c.stdout}{c.stderr}")
                continue
            got = gen.api_problems(out, levels)
            if want is None:
                check(not got, f"probe {name}: no problem {got}")
            else:
                hit = [g for g in got if want in g]
                check(bool(hit), f"probe {name}: {hit[0] if hit else got or 'no problem'}")
        # ImageRules' Icon types are android.jar's
        d = work / "icon-types"
        d.mkdir()
        (d / "IconTypes.java").write_text(
            "final class IconTypes { public static void main(String[] a) { System.out.println("
            "android.graphics.drawable.Icon.TYPE_URI + \" \" + "
            "android.graphics.drawable.Icon.TYPE_URI_ADAPTIVE_BITMAP + \" \" + "
            "android.os.Process.SYSTEM_UID); } }\n", encoding="utf-8")
        c = run([javac, "--release", str(gen.JAVA_RELEASE), "-classpath", str(jar), "-d", str(d),
                 str(d / "IconTypes.java")])
        r = run([java, "-cp", str(d), "IconTypes"]) if c.returncode == 0 else c
        rules = (JAVA / "ImageRules.java").read_text(encoding="utf-8")
        mine = [re.search(rf"\b{n} = (\d+);", rules) for n in ("ICON_URI", "ICON_URI_ADAPTIVE", "SYSTEM_UID")]
        mine_text = " ".join(m.group(1) if m else "?" for m in mine)
        check(r.returncode == 0 and r.stdout.strip() == mine_text,
              f"ImageRules' Icon types and system uid ({mine_text}) are android.jar's "
              f"({r.stdout.strip() or r.stderr.strip()})")
    print(f"{len(failures)} failures")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())

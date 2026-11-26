#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""runtime-notification-images: the notification helper's image rules
(runtime/android/helpers/notifications/.../ImageRules.java; the protocol's
image, guest_notifications.h), its writer's queue (Outbox.java) and a
conversation's rules (ConversationRules.java) on a host's JVM: the
helper's Wire.java, ImageRules.java, Outbox.java and ConversationRules.java
(no Android class in them) compiled with a JDK's javac (JAVA_HOME or PATH)
with notification_images/ImageRulesCheck.java and run (its checks: the
sizes, the fit, the bound, the id, the ids sent against the host's cache,
one to three a post, an image's frame, the icons drawn, the queue's
bounds, a key's log label, a conversation's sender, participants, group
and images' sources);
the id's oracle is
hashlib's SHA-256 here. Skipped (77) without a JDK. Its limits agree with
guest_notifications.h's (kMaxImage, kImageCache, the sizes).
"""
from __future__ import annotations

import hashlib
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
JAVA = ROOT / "runtime/android/helpers/notifications/java/org/virtualandroidnext/notifications"
CHECK = Path(__file__).resolve().parent / "notification_images/ImageRulesCheck.java"
HEADER = ROOT / "runtime/android/guest_notifications.h"
TIMEOUT = 120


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


def main() -> int:
    header = HEADER.read_text(encoding="utf-8")
    rules = (JAVA / "ImageRules.java").read_text(encoding="utf-8")
    failures = []

    def number(pattern: str, text: str) -> int:
        m = re.search(pattern, text)
        return int(m.group(1)) if m else -1

    max_image = number(r"\bkMaxImage = (\d+);", header)
    if re.search(r"\bkMaxImage = kMaxField;", header):
        max_image = number(r"\bkMaxField = (\d+);", header)
    cache = number(r"\bkImageCache = (\d+);", header)
    participants = number(r"\bkMaxParticipants = (\d+);", header)
    conversation = (JAVA / "ConversationRules.java").read_text(encoding="utf-8")
    sent = number(r"\bSENT = (\d+);", rules)
    for ok, what in ((max_image == 65535, f"kMaxImage {max_image} is one field (ImageRules.MAX_BYTES)"),
                     (sent > 0 and cache >= 2 * sent, f"the host keeps {cache}, at least twice the helper's {sent}"),
                     (participants > 0 and number(r"\bMAX_PARTICIPANTS = (\d+);", conversation) == participants,
                      f"kMaxParticipants {participants} is ConversationRules.MAX_PARTICIPANTS")):
        print(("ok   " if ok else "FAIL ") + what)
        if not ok:
            failures.append(what)
    javac, java = tool("javac"), tool("java")
    if not javac or not java:
        print("skipped: no JDK (javac and java: JAVA_HOME or PATH)")
        return 77
    data = bytes(range(256)) * 3 + "通知".encode()
    want = hashlib.sha256(data).hexdigest()[:32]
    with tempfile.TemporaryDirectory(prefix="van-images-") as t:
        out = Path(t)
        try:
            c = subprocess.run([javac, "--release", "11", "-encoding", "UTF-8", "-Xlint:all,-options", "-Werror",
                                "-d", str(out), str(JAVA / "Wire.java"), str(JAVA / "ImageRules.java"),
                                str(JAVA / "Outbox.java"), str(JAVA / "ConversationRules.java"), str(CHECK)],
                               stdin=subprocess.DEVNULL, capture_output=True, text=True, timeout=TIMEOUT)
        except subprocess.TimeoutExpired:
            print(f"FAIL javac did not finish within {TIMEOUT} s")
            return 1
        if c.returncode != 0:
            print(f"FAIL javac ({c.returncode}):\n{c.stdout}{c.stderr}")
            return 1
        try:
            r = subprocess.run([java, "-cp", str(out), "org.virtualandroidnext.notifications.ImageRulesCheck",
                                data.hex(), want], stdin=subprocess.DEVNULL, capture_output=True, text=True,
                               timeout=TIMEOUT)
        except subprocess.TimeoutExpired:
            print(f"FAIL the checks did not finish within {TIMEOUT} s")
            return 1
    sys.stdout.write(r.stdout + r.stderr)
    if r.returncode != 0 or failures:
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())

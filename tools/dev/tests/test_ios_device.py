# SPDX-License-Identifier: GPL-2.0-or-later
"""tools-ios-device: tools/dev/ios-device with a stub xcrun (no device).

The stub's devicectl lists one paired iPhone (and one unavailable one),
logs every call, copies a made-up data container for `device copy from`
(keeping the files' times, as devicectl does) and records uninstalls.
Checked: `uninstall` hands the bundle id to devicectl for the one available
iPhone; `pull` copies a directory into the local directory and a file
into it under its name (devicectl takes a file as a file's destination); `pull-logs` passes when every named log was written since the run
began, and exits 1 for a missing log and for one older than the run (with
2 minutes' slack), listing each in logs.txt; a stale log and files no
name covers (an earlier run's) leave Documents for stale/, also in a
subdirectory (the app's logs/<image>/), where the named logs stay and the
others keep their path below stale/; the device's identifier and name are
in no output.

usage: test_ios_device.py --script <tools/dev/ios-device>
"""
import argparse
import json
import os
import shutil
import stat
import subprocess
import sys
import tempfile
import time

DEVICE_ID = "00000000-1111-2222-3333-444444444444"
DEVICE_NAME = "Stub Phone"

# xcrun devicectl ...: the subset ios-device uses
XCRUN = r'''#!/usr/bin/env python3
import json, os, shutil, sys
args = sys.argv[1:]
with open(os.environ["STUB_LOG"], "a") as log:
    log.write(" ".join(args) + "\n")
if args[:3] == ["devicectl", "list", "devices"]:
    out = args[args.index("--json-output") + 1]
    devices = [
        {"identifier": "%(id)s", "deviceProperties": {"name": "%(name)s"},
         "hardwareProperties": {"deviceType": "iPhone"},
         "connectionProperties": {"pairingState": "paired", "tunnelState": "disconnected"}},
        {"identifier": "99999999-0000-0000-0000-000000000000", "deviceProperties": {"name": "Other"},
         "hardwareProperties": {"deviceType": "iPhone"},
         "connectionProperties": {"pairingState": "paired", "tunnelState": "unavailable"}},
    ]
    json.dump({"result": {"devices": devices}}, open(out, "w"))
    sys.exit(0)
if args[:4] == ["devicectl", "device", "uninstall", "app"]:
    print("App uninstalled from %(id)s (%(name)s).")
    sys.exit(0)
if args[:4] == ["devicectl", "device", "copy", "from"]:
    src = os.path.join(os.environ["STUB_CONTAINER"], args[args.index("--source") + 1])
    dst = args[args.index("--destination") + 1]
    if os.path.isfile(src):
        # a file's destination is a file, as devicectl's
        if os.path.isdir(dst):
            print("Cannot open destination file %%s: Is a directory (on %(id)s)" %% dst)
            sys.exit(1)
        shutil.copy2(src, dst)
        print("Copied from %(id)s (%(name)s).")
        sys.exit(0)
    if not os.path.isdir(src):
        print("no such directory on %(id)s")
        sys.exit(1)
    shutil.copytree(src, dst, dirs_exist_ok=True)
    print("Copied from %(id)s (%(name)s).")
    sys.exit(0)
print("unexpected: " + " ".join(args))
sys.exit(3)
''' % {"id": DEVICE_ID, "name": DEVICE_NAME}

failures = 0


def text_of(path):
    return open(path).read() if os.path.exists(path) else ""


def names_in(path):
    return sorted(os.listdir(path)) if os.path.isdir(path) else []


def check(what, ok):
    global failures
    print(("ok: " if ok else "FAIL: ") + what)
    if not ok:
        failures += 1


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--script", required=True)
    script = ap.parse_args().script
    scratch = os.environ.get("VAN_TEST_SCRATCH") or tempfile.mkdtemp()
    work = os.path.join(scratch, "ios-device")
    shutil.rmtree(work, ignore_errors=True)
    os.makedirs(os.path.join(work, "bin"))
    xcrun = os.path.join(work, "bin", "xcrun")
    with open(xcrun, "w") as f:
        f.write(XCRUN)
    os.chmod(xcrun, os.stat(xcrun).st_mode | stat.S_IXUSR)
    container = os.path.join(work, "container")
    docs = os.path.join(container, "Documents")
    os.makedirs(docs)
    log = os.path.join(work, "devicectl.log")
    env = dict(os.environ, PATH=os.path.join(work, "bin") + os.pathsep + os.environ["PATH"],
               STUB_LOG=log, STUB_CONTAINER=container)
    env.pop("VAN_IOS_DEVICE", None)

    def run(*args):
        p = subprocess.run([script, *args], env=env, stdin=subprocess.DEVNULL,
                           capture_output=True, text=True, timeout=120)
        return p.returncode, p.stdout + p.stderr

    def put(name, age):
        path = os.path.join(docs, name)
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "w") as f:
            f.write(name + "\n")
        t = time.time() - age
        os.utime(path, (t, t))

    outputs = []
    rc, out = run("uninstall", "dev.example.spike")
    outputs.append(out)
    calls = text_of(log)
    check("uninstall exits 0", rc == 0)
    check("uninstall names the bundle id and the available iPhone",
          f"devicectl device uninstall app --device {DEVICE_ID} dev.example.spike" in calls)

    started = int(time.time())
    put("a.log", 5)
    put("b.sync.log", 5)
    res = os.path.join(work, "results-fresh")
    rc, out = run("pull-logs", "dev.example.spike", res, str(started), "a.log", "b.sync.log")
    outputs.append(out)
    check("pull-logs: fresh logs pass", rc == 0)
    check("pull-logs: logs.txt says fresh",
          text_of(os.path.join(res, "logs.txt")) == "a.log fresh\nb.sync.log fresh\n")
    check("pull-logs: the logs are in Documents",
          names_in(os.path.join(res, "Documents")) == ["a.log", "b.sync.log"])
    check("pull-logs: nothing set aside", not os.path.exists(os.path.join(res, "stale")))

    # an earlier run's logs: one this plan names (older than the slack), one
    # it does not ('--.log'), and one step that wrote nothing
    shutil.rmtree(docs)
    os.makedirs(docs)
    put("a.log", 3600)
    put("--.log", 3600)
    put("c.log", 30)  # within the slack: this run's
    res = os.path.join(work, "results-stale")
    rc, out = run("pull-logs", "dev.example.spike", res, str(int(time.time())), "a.log", "c.log", "d.log")
    outputs.append(out)
    check("pull-logs: a stale or missing log exits 1", rc == 1)
    check("pull-logs: logs.txt says stale, fresh, missing",
          text_of(os.path.join(res, "logs.txt")) == "a.log stale\nc.log fresh\nd.log missing\n")
    check("pull-logs: the stale log and the unnamed one are set aside",
          names_in(os.path.join(res, "stale")) == ["--.log", "a.log"])
    check("pull-logs: Documents keeps only this run's logs",
          names_in(os.path.join(res, "Documents")) == ["c.log"])
    check("pull-logs: says what is stale and missing",
          "a.log is stale" in out and "d.log is missing" in out and "--.log is not this run's" in out)

    # a recent log no name covers (another plan's) is not this plan's either
    res = os.path.join(work, "results-other")
    shutil.rmtree(docs)
    os.makedirs(docs)
    put("a.log", 1)
    put("other.log", 1)
    rc, out = run("pull-logs", "dev.example.spike", res, str(int(time.time())), "a.log")
    outputs.append(out)
    check("pull-logs: a fresh plan passes beside another file", rc == 0)
    check("pull-logs: a file no name covers is set aside",
          names_in(os.path.join(res, "stale")) == ["other.log"])

    # logs in a subdirectory (the app's Documents/logs/<image>/): the named
    # ones stay where they are, the others leave for the same path below
    # stale/
    res = os.path.join(work, "results-nested")
    shutil.rmtree(docs)
    os.makedirs(docs)
    put("logs/img a/session.log", 1)
    put("logs/img a/kernel.log", 1)
    put("logs/img a/screen.png", 1)
    put("logs/img a/old.log", 3600)
    put("top.log", 1)
    rc, out = run("pull-logs", "dev.example.spike", res, str(int(time.time())), "logs/img a/session.log",
                  "logs/img a/kernel.log")
    outputs.append(out)
    check("pull-logs: logs in a subdirectory pass",
          rc == 0 and text_of(os.path.join(res, "logs.txt"))
          == "logs/img a/session.log fresh\nlogs/img a/kernel.log fresh\n")
    check("pull-logs: the named logs in a subdirectory stay in Documents",
          names_in(os.path.join(res, "Documents")) == ["logs"]
          and names_in(os.path.join(res, "Documents", "logs", "img a")) == ["kernel.log", "session.log"])
    check("pull-logs: the files beside them leave for their path below stale/",
          names_in(os.path.join(res, "stale")) == ["logs", "top.log"]
          and names_in(os.path.join(res, "stale", "logs", "img a")) == ["old.log", "screen.png"])
    check("pull-logs: says which file in a subdirectory is not this run's",
          "logs/img a/screen.png is not this run's" in out)

    # pull: a directory into <local dir>, a file into <local dir>/<its name>
    shutil.rmtree(docs)
    put("sub/a.txt", 1)
    put("settings.json", 1)
    res = os.path.join(work, "pulled-dir")
    rc, out = run("pull", "dev.example.spike", "Documents/sub", res)
    outputs.append(out)
    check("pull: a directory", rc == 0 and names_in(res) == ["a.txt"])
    res = os.path.join(work, "pulled-file")
    rc, out = run("pull", "dev.example.spike", "Documents/settings.json", res)
    outputs.append(out)
    check("pull: a file lands in the directory under its name",
          rc == 0 and text_of(os.path.join(res, "settings.json")) == "settings.json\n")
    rc, out = run("pull", "dev.example.spike", "Documents/none", os.path.join(work, "pulled-none"))
    outputs.append(out)
    check("pull: a path that is not there fails", rc != 0)

    # no Documents at all: every log missing
    shutil.rmtree(docs)
    res = os.path.join(work, "results-none")
    rc, out = run("pull-logs", "dev.example.spike", res, str(int(time.time())), "a.log")
    outputs.append(out)
    check("pull-logs: no Documents: exit 1, the log missing",
          rc == 1 and text_of(os.path.join(res, "logs.txt")) == "a.log missing\n")

    text = "".join(outputs)
    for root, _, files in os.walk(work):
        if root.startswith(os.path.join(work, "bin")):
            continue
        for name in files:
            if name == "devicectl.log":
                continue
            with open(os.path.join(root, name), errors="replace") as f:
                text += f.read()
    check("no output names the device", DEVICE_ID not in text and DEVICE_NAME not in text)
    print(f"{failures} failure(s)")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())

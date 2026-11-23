# SPDX-License-Identifier: GPL-2.0-or-later
"""app-ui-results: scripts/check-ui-results.py on made-up xcresulttool JSON.

A passed test with its attachments and no note passes; the same test
skipped (xcodebuild still exits 0), failed, missing from the bundle, without
an attachment, or with the note that it left the composition out fails;
two test cases of one name pass only when both passed; bad arguments and an
unreadable file exit 2.

usage: test_ui_results.py --source <checkout>
"""
import argparse
import json
import os
import subprocess
import sys
import tempfile

failures = 0
GUEST = "GuestUITests/testBootShowsTheLauncherAndATapOpensPhone()"


def check(what, ok):
    global failures
    print(("ok: " if ok else "FAIL: ") + what)
    if not ok:
        failures += 1


def case(identifier, result):
    return {"nodeType": "Test Case", "name": identifier.split("/")[-1], "nodeIdentifier": identifier,
            "result": result}


def tests(*cases):
    return {"devices": [], "testNodes": [{"nodeType": "Test Plan", "name": "VirtualAndroidNext", "children": [
        {"nodeType": "UI test bundle", "name": "VirtualAndroidNextUITests", "children": [
            {"nodeType": "Test Suite", "name": "GuestUITests", "children": list(cases)}]}]}]}


def activities(attachments, notes=()):
    acts = [{"title": "Start Test at 2026-01-01 00:00:00.000"}]
    for n in notes:
        acts.append({"title": n})
    for name in attachments:
        acts.append({"title": "Added attachment named '%s'" % name,
                     "childActivities": [{"title": "inner", "attachments": [{"name": name + "_0_ABC.png"}]}]})
    acts.append({"title": "Tear Down"})
    return {"testIdentifier": GUEST, "testRuns": [{"activities": acts}]}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--source", required=True)
    source = os.path.abspath(ap.parse_args().source)
    script = os.path.join(source, "app", "scripts", "check-ui-results.py")
    scratch = os.environ.get("VAN_TEST_SCRATCH") or tempfile.mkdtemp()
    work = os.path.join(scratch, "ui-results")
    os.makedirs(work, exist_ok=True)

    def run(tree, acts, *args, extra=()):
        t, ac = os.path.join(work, "tests.json"), os.path.join(work, "activities.json")
        with open(t, "w", encoding="utf-8") as f:
            json.dump(tree, f)
        with open(ac, "w", encoding="utf-8") as f:
            json.dump(acts, f)
        p = subprocess.run([sys.executable, "-I", "-B", script, "--tests-json", t,
                            "--activities-json", GUEST + "=" + ac, *args, *extra],
                           stdin=subprocess.DEVNULL, capture_output=True, text=True, timeout=60)
        return p.returncode, p.stdout + p.stderr

    full = ["launcher", "after the tap on Phone", "composition committed"]
    args = ["--passed", GUEST] + sum((["--attached", GUEST + "=" + n] for n in full), []) + \
        ["--not-noted", GUEST + "=no composition checked"]
    note = "no composition checked: VAN_UI_PINYIN is not 1"

    rc, out = run(tests(case(GUEST, "Passed")), activities(full), *args)
    check("a passed test with its attachments passes (%d: %s)" % (rc, out.strip()), rc == 0)
    rc, out = run(tests(case(GUEST, "Skipped")), activities([]), *args)
    check("a skipped test fails (%d)" % rc, rc == 1 and "did not pass: Skipped" in out)
    rc, out = run(tests(case(GUEST, "Failed")), activities(full), *args)
    check("a failed test fails (%d)" % rc, rc == 1 and "did not pass: Failed" in out)
    rc, out = run(tests(case("GuestUITests/other()", "Passed")), activities(full), *args)
    check("a test missing from the bundle fails (%d)" % rc, rc == 1 and "did not run" in out)
    rc, out = run(tests(case(GUEST, "Passed")), activities(full[:2]), *args)
    check("a missing attachment fails (%d)" % rc, rc == 1 and "attached no 'composition committed'" in out)
    rc, out = run(tests(case(GUEST, "Passed")), activities(full[:2], [note]), *args)
    check("the note that the composition was left out fails (%d)" % rc,
          rc == 1 and "noted: no composition checked" in out)
    rc, out = run(tests(case(GUEST, "Passed")), activities(full[:2], [note]), "--passed", GUEST)
    check("without the composition's checks the note is allowed (%d)" % rc, rc == 0)
    rc, out = run(tests(case(GUEST, "Passed"), case(GUEST, "Skipped")), activities(full), *args)
    check("a test run twice passes only when both passed (%d)" % rc, rc == 1)
    rc, out = run(tests(case(GUEST, "Passed")), activities(full))
    check("no --passed is a usage error (%d)" % rc, rc == 2)
    p = subprocess.run([sys.executable, "-I", "-B", script, "--tests-json", os.path.join(work, "missing.json"),
                        "--passed", GUEST], stdin=subprocess.DEVNULL, capture_output=True, text=True, timeout=60)
    check("an unreadable file exits 2 (%d)" % p.returncode, p.returncode == 2)
    print("%d failures" % failures)
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())

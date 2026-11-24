# SPDX-License-Identifier: GPL-2.0-or-later
"""What a UI-test run's result bundle must show beyond xcodebuild's exit
status, which counts a skipped test (XCTSkip) as a success: scripts/test.sh
with a guest image and scripts/device-ui-test.sh check the guest's test with
it.

  check-ui-results.py --result <xcresult> --passed <test id>
      [--attached <test id>=<name>]... [--not-noted <test id>=<title prefix>]...

  --passed     the test case (its identifier, as "GuestUITests/testX()")
               ran and passed: not skipped, not failed, not missing
  --attached   that test added an attachment of that name
  --not-noted  no activity of that test has a title that starts so (the
               test's note that it left a check out)

The bundle is read with `xcrun xcresulttool get test-results tests` and
`... activities --test-id <id>`; --tests-json <file> and --activities-json
<test id>=<file> read their JSON from files instead (the tooling test).
Exit status 0 when every check holds, 1 otherwise (each failed check on
standard error), 2 for bad arguments or an unreadable bundle.
"""
import argparse
import json
import subprocess
import sys


def xcresulttool(*args):
    p = subprocess.run(["xcrun", "xcresulttool", "get", "test-results", *args], stdin=subprocess.DEVNULL,
                       capture_output=True, text=True, timeout=300)
    if p.returncode != 0:
        raise RuntimeError("xcresulttool %s: %s" % (" ".join(args), (p.stderr or p.stdout).strip()))
    return json.loads(p.stdout)


def test_cases(node, out):
    if node.get("nodeType") == "Test Case" and node.get("nodeIdentifier"):
        out.setdefault(node["nodeIdentifier"], []).append(node.get("result", "unknown"))
    for child in node.get("children", []):
        test_cases(child, out)
    return out


def activities(tree):
    """Every activity's title and attachment names, depth first"""
    titles, attachments = [], []

    def walk(a):
        titles.append(a.get("title", ""))
        attachments.extend(x.get("name", "") for x in a.get("attachments", []))
        for c in a.get("childActivities", []):
            walk(c)

    for run in tree.get("testRuns", []):
        for a in run.get("activities", []):
            walk(a)
    return titles, attachments


def pair(text):
    if "=" not in text:
        raise argparse.ArgumentTypeError("expected <test id>=<value>: %s" % text)
    return tuple(text.split("=", 1))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--result")
    ap.add_argument("--tests-json")
    ap.add_argument("--activities-json", type=pair, action="append", default=[])
    ap.add_argument("--passed", action="append", default=[])
    ap.add_argument("--attached", type=pair, action="append", default=[])
    ap.add_argument("--not-noted", type=pair, action="append", default=[])
    a = ap.parse_args()
    if bool(a.result) == bool(a.tests_json) or not a.passed:
        ap.error("--result or --tests-json, and at least one --passed")
    files = dict(a.activities_json)
    try:
        if a.tests_json:
            with open(a.tests_json, encoding="utf-8") as f:
                tests = json.load(f)
        else:
            tests = xcresulttool("tests", "--path", a.result)
        cases = {}
        for node in tests.get("testNodes", []):
            test_cases(node, cases)
        cache = {}

        def of(test):
            if test not in cache:
                if a.tests_json:
                    if test not in files:
                        raise RuntimeError("no --activities-json for %s" % test)
                    with open(files[test], encoding="utf-8") as f:
                        cache[test] = activities(json.load(f))
                else:
                    cache[test] = activities(xcresulttool("activities", "--test-id", test, "--path", a.result))
            return cache[test]

        failures = []
        for test in a.passed:
            results = cases.get(test)
            if not results:
                failures.append("%s did not run (not in the result bundle)" % test)
            elif any(r != "Passed" for r in results):
                failures.append("%s did not pass: %s" % (test, ", ".join(results)))
        for test, name in a.attached:
            if cases.get(test) and name not in [n.rsplit("_", 2)[0] for n in of(test)[1]] \
                    and "Added attachment named '%s'" % name not in of(test)[0]:
                failures.append("%s attached no %r" % (test, name))
        for test, prefix in a.not_noted:
            if cases.get(test):
                noted = [t for t in of(test)[0] if t.startswith(prefix)]
                if noted:
                    failures.append("%s noted: %s" % (test, noted[0]))
    except (OSError, ValueError, RuntimeError, subprocess.TimeoutExpired) as e:
        print("check-ui-results: %s" % e, file=sys.stderr)
        return 2
    for f in failures:
        print("check-ui-results: FAIL: %s" % f, file=sys.stderr)
    if not failures:
        print("check-ui-results: %s passed%s" % (", ".join(a.passed),
                                                 "; attachments " + ", ".join(n for _, n in a.attached)
                                                 if a.attached else ""))
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())

# SPDX-License-Identifier: GPL-2.0-or-later
"""app-localization: scripts/check-localization.py on the checkout and on
made-up catalogs, Swift sources and .stringsdata files.

The checkout's catalogs and sources pass. A made-up app passes, and each of
these fails it: a zh-Hans value missing, one not translated (state new), one
with other format specifiers, one that is the English copied, one without a
Chinese character, an English plural variation with other specifiers, a
literal joined with +, one in a ternary, one in no localizing call, one
passed as verbatim: without the mark, a key the compiler extracted that the
catalog lacks, and a catalog entry no source has (stale), also one of the
guest screen's files, also when an earlier build's .stringsdata of a
removed source still has it; a usage string of Info.plist that
InfoPlist.xcstrings lacks, an InfoPlist.xcstrings entry Info.plist does not
have, an English value of InfoPlist.xcstrings other than Info.plist's, and
a document type's name that InfoPlist.xcstrings lacks (a document type's
name and an imported type's description in it, keyed by their text,
pass);
in the files the user sees (the guest screen's and the guest session's
among them): a state's English text set in GuestSession.swift, an alert's
English assigned in the guest screen's file, a verbatim text with an
interpolation and English words, a verbatim accessibility label,
String(describing:) in a Text, a literal of a String property of the
guest screen's, an enum's natural-language raw value. A literal on a
line marked i18n-verbatim, one to an app function that takes a
LocalizedStringKey, one to a struct's memberwise
initialiser of a LocalizedStringKey property, a localized function's or
property's case arms, the words a text is matched against (hasPrefix,
contains, ==, a case pattern), an error's english: words, a verbatim text
of units, symbols, names, paths and numbers, a literal of the bridges'
files (left to them: the session log's lines), a missing key of a test
target's source, a technical key's English value in zh-Hans and an
Info.plist value naming a build setting pass. Bad arguments exit 2.

usage: test_localization.py --source <checkout>
"""
import argparse
import json
import os
import plistlib
import shutil
import subprocess
import sys
import tempfile

failures = 0


def check(what, ok, detail=""):
    global failures
    print(("ok: " if ok else "FAIL: ") + what + ("" if ok else "\n" + detail))
    if not ok:
        failures += 1


def unit(value, state="translated"):
    return {"stringUnit": {"state": state, "value": value}}


def catalog(strings):
    return {"sourceLanguage": "en", "version": "1.0", "strings": strings}


GOOD = {
    "Start": {"localizations": {"zh-Hans": unit("启动")}},
    "Erase this device now": {"localizations": {"zh-Hans": unit("立即抹掉此设备")}},
    "%@ of %@ used": {"localizations": {"zh-Hans": unit("%1$@ / %2$@ 已用")}},
    "%lld vCPUs": {"localizations": {
        "en": {"variations": {"plural": {"one": unit("%lld vCPU"), "other": unit("%lld vCPUs")}}},
        "zh-Hans": unit("%lld 个 vCPU")}},
    "Back up device data": {"localizations": {"zh-Hans": unit("备份设备数据")}},
    "ABI": {"localizations": {"zh-Hans": unit("ABI")}},
}

INFO = {"CFBundleDisplayName": "VirtualAndroid", "CFBundleName": "$(PRODUCT_NAME)",
        "NSCameraUsageDescription": "Android sees this camera.", "CFBundleVersion": "1"}
INFO_STRINGS = {
    "CFBundleDisplayName": {"localizations": {"en": unit("VirtualAndroid"), "zh-Hans": unit("VirtualAndroid")}},
    "CFBundleName": {"localizations": {"en": unit("VirtualAndroidNext"), "zh-Hans": unit("VirtualAndroidNext")}},
    "NSCameraUsageDescription": {"localizations": {"en": unit("Android sees this camera."),
                                                   "zh-Hans": unit("Android 可以使用这个摄像头。")}},
}

SWIFT = '''import SwiftUI

struct Probe: View {
    let used = ""
    let size = ""
    let n = 1
    var body: some View {
        VStack {
            Text("Start")
            Text("Erase this device now")
            Text("\\\\(used) of \\\\(size) used")
            Text("\\\\(n) vCPUs")
            Row(title: "Back up device data")
            Text("ABI")
            Text(verbatim: "Some data shown as it is")  // i18n-verbatim
        }
    }
}

struct Row: View {
    init(title: LocalizedStringKey) {}
    var body: some View { EmptyView() }
}
'''


def stringsdata(source, keys):
    return {"source": source, "version": 1, "tables": {"Localizable": [{"key": k, "comment": ""} for k in keys]}}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--source", required=True)
    source = os.path.abspath(ap.parse_args().source)
    script = os.path.join(source, "app", "scripts", "check-localization.py")
    scratch = os.environ.get("VAN_TEST_SCRATCH") or tempfile.mkdtemp()
    work = os.path.join(scratch, "localization")
    shutil.rmtree(work, ignore_errors=True)

    def run(*args):
        p = subprocess.run([sys.executable, "-I", "-B", script, *args], stdin=subprocess.DEVNULL,
                           capture_output=True, text=True, timeout=120)
        return p.returncode, p.stdout + p.stderr

    rc, out = run("--source", source)
    check("the checkout's catalogs and sources pass", rc == 0, out)

    def app(name, strings=None, swift=SWIFT, extra_swift=None, objects=None, files=None, info=None,
            info_strings=None):
        """A made-up checkout; returns its arguments for the script"""
        root = os.path.join(work, name)
        support = os.path.join(root, "app", "VirtualAndroidNext", "Support")
        ui = os.path.join(root, "app", "VirtualAndroidNext", "UI")
        os.makedirs(support)
        os.makedirs(ui)
        with open(os.path.join(support, "Localizable.xcstrings"), "w", encoding="utf-8") as f:
            json.dump(catalog(GOOD if strings is None else strings), f, ensure_ascii=False)
        with open(os.path.join(support, "InfoPlist.xcstrings"), "w", encoding="utf-8") as f:
            json.dump(catalog(INFO_STRINGS if info_strings is None else info_strings), f, ensure_ascii=False)
        with open(os.path.join(support, "Info.plist"), "wb") as f:
            plistlib.dump(INFO if info is None else info, f)
        with open(os.path.join(ui, "Probe.swift"), "w", encoding="utf-8") as f:
            f.write(swift + (extra_swift or ""))
        for rel, text in (files or {}).items():
            path = os.path.join(root, "app", "VirtualAndroidNext", rel)
            os.makedirs(os.path.dirname(path), exist_ok=True)
            with open(path, "w", encoding="utf-8") as f:
                f.write(text)
        args = ["--source", root]
        if objects is not None:
            obj = os.path.join(root, "obj")
            os.makedirs(obj)
            for i, (rel, keys) in enumerate(objects):
                path = rel if os.path.isabs(rel) else os.path.join(root, "app", "VirtualAndroidNext", rel)
                with open(os.path.join(obj, "f%d.stringsdata" % i), "w", encoding="utf-8") as f:
                    json.dump(stringsdata(path, keys), f, ensure_ascii=False)
            args += ["--stringsdata", obj]
        return args

    def problems(name, want, **kw):
        rc, out = run(*app(name, **kw))
        return rc == (1 if want else 0) and (not want or want in out), out

    all_keys = list(GOOD)
    ok, out = problems("good", None, objects=[("UI/Probe.swift", all_keys)])
    check("a made-up app with its extracted keys passes", ok, out)

    strings = json.loads(json.dumps(GOOD))
    del strings["Start"]["localizations"]["zh-Hans"]
    check("a zh-Hans value missing fails", *problems("no-zh", "'Start': no zh-Hans value", strings=strings))
    strings = json.loads(json.dumps(GOOD))
    strings["Start"]["localizations"]["zh-Hans"]["stringUnit"]["state"] = "new"
    check("a zh-Hans value not translated fails", *problems("new", "zh-Hans value not translated", strings=strings))
    strings = json.loads(json.dumps(GOOD))
    strings["%@ of %@ used"]["localizations"]["zh-Hans"] = unit("%1$@ / %2$lld 已用")
    check("other specifiers in zh-Hans fail", *problems("spec", "has the specifiers", strings=strings))
    strings = json.loads(json.dumps(GOOD))
    strings["Back up device data"]["localizations"]["zh-Hans"] = unit("Back up device data")
    check("a zh-Hans value copied from the English fails",
          *problems("copied", "is not Chinese (the English copied)", strings=strings))
    strings = json.loads(json.dumps(GOOD))
    strings["Start"]["localizations"]["zh-Hans"] = unit("Go")
    check("a zh-Hans value without a Chinese character fails",
          *problems("latin", "is not Chinese (no Chinese character)", strings=strings))
    strings = json.loads(json.dumps(GOOD))
    strings["%lld vCPUs"]["localizations"]["en"]["variations"]["plural"]["one"] = unit("one vCPU")
    check("an English plural variation without the specifier fails",
          *problems("plural", "en plural.one/ has the specifiers", strings=strings))

    check("a literal joined with + fails", *problems(
        "joined", "joined with +", extra_swift='let a = Text("Hello there " + "friend")\n'))
    check("a literal in a ternary fails", *problems(
        "ternary", "in a ternary", extra_swift='func t(_ f: Bool) -> Text { Text(f ? "Yes please" : "No thanks") }\n'))
    check("a verbatim literal without the mark fails", *problems(
        "verbatim", "shows English words verbatim (Words", extra_swift='let v = Text(verbatim: "Words shown as they are")\n'))
    check("a literal in no localizing call fails", *problems(
        "plain", "is not localized", extra_swift='func p() { show("Some words to show") }\nfunc show(_ s: String) {}\n'))

    check("an extracted key the catalog lacks fails", *problems(
        "missing", "'Delete everything now' (from UI/Probe.swift) is not in the catalog",
        objects=[("UI/Probe.swift", all_keys + ["Delete everything now"])]))
    check("a stale catalog entry fails", *problems(
        "stale", "'Back up device data' is stale",
        objects=[("UI/Probe.swift", [k for k in all_keys if k != "Back up device data"])]))
    check("a missing key of the guest screen's files fails", *problems(
        "guest-key", "'Export log bundle' (from UI/GuestScreen.swift) is not in the catalog",
        objects=[("UI/Probe.swift", all_keys), ("UI/GuestScreen.swift", ["Export log bundle"])],
        files={"UI/GuestScreen.swift": "// the guest screen\n"}))
    check("a stale entry fails beside an earlier build's .stringsdata of a removed source", *problems(
        "removed", "'Back up device data' is stale",
        objects=[("UI/Probe.swift", [k for k in all_keys if k != "Back up device data"]),
                 ("UI/Removed.swift", ["Back up device data"])]))

    info = dict(INFO, NSMicrophoneUsageDescription="Android records from this microphone.")
    check("a usage string of Info.plist missing from InfoPlist.xcstrings fails", *problems(
        "plist-missing", "'NSMicrophoneUsageDescription' of Info.plist is not in the catalog", info=info))
    info = {k: v for k, v in INFO.items() if k != "NSCameraUsageDescription"}
    check("an InfoPlist.xcstrings entry Info.plist does not have fails", *problems(
        "plist-stale", "'NSCameraUsageDescription' is not a localizable key of Info.plist", info=info))
    info = dict(INFO, NSCameraUsageDescription="A changed camera prompt.")
    check("an InfoPlist.xcstrings English value other than Info.plist's fails", *problems(
        "plist-changed", "is not Info.plist's 'A changed camera prompt.'", info=info))
    # a document type's name and an imported type's description, keyed by their own text
    types = dict(INFO, CFBundleDocumentTypes=[{"CFBundleTypeName": "Android app", "CFBundleTypeRole": "Viewer"}],
                 UTImportedTypeDeclarations=[{"UTTypeIdentifier": "com.android.package-archive",
                                              "UTTypeDescription": "Android package"}])
    check("a document type's name missing from InfoPlist.xcstrings fails", *problems(
        "plist-type-missing", "'Android app' of Info.plist is not in the catalog", info=types))
    type_strings = dict(INFO_STRINGS)
    type_strings["Android app"] = {"localizations": {"en": unit("Android app"), "zh-Hans": unit("安卓应用")}}
    type_strings["Android package"] = {"localizations": {"en": unit("Android package"), "zh-Hans": unit("安卓安装包")}}
    ok, out = problems("plist-types", None, info=types, info_strings=type_strings)
    check("a document type's name and an imported type's description in InfoPlist.xcstrings pass", ok, out)
    ok, out = problems("test-key", None, objects=[("UI/Probe.swift", all_keys),
                                                  ("/elsewhere/Tests/UI/HomeUITests.swift", ["Not the app's"])])
    check("a missing key of a test's source passes", ok, out)
    log_line = 'func l(_ on: Bool) -> String { on ? "The speaker is on" : "The speaker is off" }\n'
    ok, out = problems("left", None, files={"Bridges/Probe.swift": log_line,
                                            "GuestVM/GuestAdbNetwork.swift": log_line})
    check("a literal of the bridges' files passes", ok, out)
    check("the same literal elsewhere fails", *problems("not-left", "is not localized", extra_swift=log_line))
    check("the same literal in the guest screen's file fails", *problems(
        "guest-screen", "UI/GuestScreen.swift:1: 'The speaker is on' is not localized",
        files={"UI/GuestScreen.swift": log_line}))

    # the files the user sees: the guest session's states, the guest
    # screen's alerts and texts
    session = ('final class GuestSession {\n    var detail = ""\n'
               '    func boot() { detail = "Loading the kernel" }\n}\n')
    check("a state's English text in GuestSession.swift fails", *problems(
        "session-state", "GuestVM/GuestSession.swift:3: 'Loading the kernel' is not localized",
        files={"GuestVM/GuestSession.swift": session}))
    alert = ('extension AppModel {\n    func start() {\n'
             '        alert = "This build has no guest: its core has no frameworks"\n    }\n}\n')
    check("an alert's English assigned in the guest screen's file fails", *problems(
        "guest-alert", "UI/GuestScreen.swift:3: 'This build has no guest", files={"UI/GuestScreen.swift": alert}))
    check("a verbatim text with an interpolation and English words fails", *problems(
        "verbatim-words", "shows English words verbatim (frames)",
        extra_swift='func f(_ n: Int) -> Text { Text(verbatim: "\\(n) frames") }\n'))
    check("a verbatim accessibility label fails", *problems(
        "verbatim-label", "shows English words verbatim (Power)",
        extra_swift='let a = EmptyView().accessibilityLabel(Text(verbatim: "Power"))\n'))
    check("String(describing:) in a Text fails", *problems(
        "describing", "String(describing:) shows a value's English description",
        extra_swift='func d(_ e: Error) -> Text { Text(verbatim: String(describing: e)) }\n'))
    check("an enum's natural-language raw value fails (not a case pattern)", *problems(
        "raw-value", "UI/SettingsView.swift:2: 'Home screen of the device' is not localized",
        files={"UI/SettingsView.swift": 'enum Probe: String {\n    case home = "Home screen of the device"\n}\n'}))
    check("a literal of a String property of the guest screen's file fails", *problems(
        "guest-title", "UI/GuestScreen.swift:1: 'Rebooting in this process' is not localized",
        files={"UI/GuestScreen.swift": 'enum S { static var title: String { "Rebooting in this process" } }\n'}))
    passing = (
        '// a memberwise initialiser of a localized property\n'
        'struct PanelAction {\n    var label: LocalizedStringKey\n    var action: () -> Void\n}\n'
        'let action = PanelAction(label: "Touch and hold", action: {})\n'
        "// a localized function's and property's arms\n"
        'enum Phase {\n    case on, off\n'
        '    func title() -> LocalizedStringKey {\n        switch self {\n'
        '        case .on: "Running now"\n        case .off: "Stopped for good"\n        }\n    }\n'
        '    var name: LocalizedStringResource {\n        switch self {\n'
        '        case .on: return "Turned on"\n        default: "Turned off"\n        }\n    }\n}\n'
        '// the words a text is matched against, an error\'s English\n'
        'func kind(_ r: String) -> Int {\n'
        '    if r.hasPrefix("the kernel panicked") || r.contains("too little for a guest") { return 1 }\n'
        '    if r == "no such image" { return 2 }\n'
        '    switch r {\n    case "the guest runs", "a guest exists": return 3\n    default: return 0\n    }\n}\n'
        'struct E: Error { var english: String }\n'
        'let e = E(english: "the renderer has no frame to read back")\n'
        '// verbatim units, symbols, names, paths and numbers\n'
        'func v(_ n: Int, _ w: Int) -> some View {\n'
        '    VStack {\n        Text(verbatim: "\\(w) × \\(n) · API \\(n) · \\(n) MiB")\n'
        '        Text(verbatim: "\\(n) (/dev/goldfish_pipe) 0x1f")\n'
        '        Text(verbatim: "https://mirror.example.org/AndroidSDK/")\n    }\n}\n')
    ok, out = problems("visible-pass", None, files={"UI/GuestScreen.swift": passing})
    check("localized arms, matched words, an error's English and verbatim units in the guest screen's file pass",
          ok, out)

    rc, out = run("--source", os.path.join(work, "none"))
    check("a checkout without the app exits 2", rc == 2, out)
    args = app("baddir")
    rc, out = run(*args, "--stringsdata", os.path.join(work, "baddir", "no-such-dir"))
    check("--stringsdata that is not a directory exits 2", rc == 2, out)
    args = app("empty-obj", objects=[])
    rc, out = run(*args)
    check("--stringsdata without the app's .stringsdata exits 2", rc == 2, out)

    shutil.rmtree(work, ignore_errors=True)
    print("%d failures" % failures)
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())

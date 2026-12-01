#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""The app's localization (README.md, Localization), four checks:

catalogs  every key of the String Catalogs (Support/Localizable.xcstrings,
          Support/InfoPlist.xcstrings) has a translated zh-Hans value (each
          plural variation translated) with the key's format specifiers (the
          same types in the same argument order; positional %1$@ allowed),
          a value in Chinese: not the English source copied, and with a
          Chinese character, unless the key is a technical token of
          UNTRANSLATED or marked shouldTranslate false; English plural
          variations, where a key has them, are translated and keep its
          specifiers.
infoplist InfoPlist.xcstrings has exactly the localizable keys of
          Support/Info.plist (NS...UsageDescription, CFBundleDisplayName,
          CFBundleName, and each document type's CFBundleTypeName and
          imported type's UTTypeDescription, keyed by their own text),
          each with an English value equal to the plist's
          (a value naming a build setting, $(...), is not compared): the
          catalog's English is what iOS shows, so a usage string changed in
          one place alone fails.
swift     no Swift file of the app outside the host bridges', the guest's
          models (Guest/) and the guest session's helpers (GuestVM/ but
          GuestSession.swift and GuestStatus.swift: their literals are
          mostly the session log's, shared with the macOS viewer) has a
          natural-language string literal where SwiftUI or Foundation would
          not localize it: a literal counts when it is the unlabeled
          argument (or one of a few title labels) of a localizing call
          (Text, Button, Label, String(localized:), LocalizedStringResource,
          the app's components and the memberwise initialisers of its
          structs with a localized property, ...), or the value of a
          function or a property declared to return a localized type (a
          `case` arm or a `return`); a literal joined with `+`, in a
          ternary or passed as `verbatim:` does not. Never shown, so left
          alone: a log call's, the words a text is matched against
          (hasPrefix, contains, the app's `has` and `starts`, a comparison,
          a case pattern, not an enum's raw value) and an error's
          `english:` words. In the files
          the user sees (UI/, App/, GuestVM/GuestSession.swift,
          GuestVM/GuestStatus.swift) a `verbatim:` literal fails as soon as
          it has an English word outside VERBATIM_WORDS (units, symbols and
          names; paths and URLs left out), interpolations or not, and so
          does `String(describing:)`. A line marked `// i18n-verbatim`
          keeps its literals (data, technical names, the session log's
          lines). Best effort: it parses no types.
keys      with --stringsdata (a build's object directory): every key of the
          Localizable table the compiler extracted from the app's Swift
          files (the .stringsdata of sources below app/VirtualAndroidNext,
          the guest screen's and the bridges' among them) is in
          Localizable.xcstrings, and every entry of the catalog is a key
          some source of the app has (none stale). A .stringsdata whose
          source no longer exists is left out (an earlier build's). Pass
          one configuration's directory (Debug-iphonesimulator): another
          one's older files would hide a stale key. This is the check of
          the types the literal check cannot see.

usage: check-localization.py --source <checkout> [--catalog FILE ...] [--swift-root DIR]
                             [--stringsdata DIR]
Exit status 0 clean, 1 problems (listed), 2 bad arguments.
"""
from __future__ import annotations

import argparse
import json
import plistlib
import re
import sys
from pathlib import Path

LANGUAGE = "zh-Hans"
# keys whose zh-Hans value is the English one, rightly: units, file and
# protocol names, product names
UNTRANSLATED = {
    "%@ of %@", "%@ · %u dpi", "%lld Hz", "%lld dpi", "%lld fps", "%u dpi", "%u dpi · %@", "ABI", "Android",
    "Binder", "Bootconfig", "CPU", "Initrd", "RAM", "SHA-1", "URL", "VirtualAndroidNext", "adb", "boot.json",
    "vsock CIDs", "CFBundleDisplayName", "CFBundleName",
}
CJK = re.compile(r"[\u3000-\u303f\u3400-\u4dbf\u4e00-\u9fff\uff00-\uffef]")
# Info.plist's keys that InfoPlist.xcstrings localizes
PLIST_LOCALIZED = re.compile(r"^(NS\w+UsageDescription|CFBundleDisplayName|CFBundleName)$")
SPEC = re.compile(r"%(?:(\d+)\$)?([-+ #0]*\d*(?:\.\d+)?)(hh|h|ll|l|q|z|t|j)?([@dDuUxXoOfeEgGcCsSpaA%])")

# Files the literal check leaves out (the keys they localize are checked):
# the host bridges, the guest's models and the guest session's helpers
# (the session log's lines, the runtime's words they match; shared with the
# macOS viewer; GuestPause.swift's texts go only to the session log and a
# background task's name, GuestGpuGate.swift's only to the session log),
# the embedded runtime's check and the native-code probe (their output for
# a script and a log; no UI)
LITERALS_EXCLUDED = (
    "Guest/", "GuestVM/GuestAdbNetwork.swift", "GuestVM/GuestStorage.swift", "GuestVM/GuestPause.swift",
    "GuestVM/GuestGpuGate.swift", "Bridges/",
    "App/EmbeddedRuntimeCheck.swift", "App/NativeProbe.swift",
)
# Files whose texts the user sees: their verbatim literals have no English
# words outside VERBATIM_WORDS
VISIBLE = ("UI/", "App/", "GuestVM/GuestSession.swift", "GuestVM/GuestStatus.swift")
# Words a verbatim text may show as they are: units, symbols, protocol and
# product names
VERBATIM_WORDS = {
    "ABI", "API", "adb", "Android", "CPU", "dpi", "fps", "GB", "GiB", "GPU", "Hz", "iOS", "iPad", "iPhone",
    "KB", "KiB", "MB", "MiB", "ms", "OK", "RAM", "SDK", "SELinux", "SHA", "TB", "TiB", "URL", "USB", "vCPU",
    "vCPUs", "VirtualAndroidNext",
}
# paths, URLs and hexadecimal numbers in a verbatim text: data
VERBATIM_DATA = re.compile(r"[a-z]+://\S*|(?:\S*/)+\S*|\b0x[0-9a-fA-F]*")
LOCALIZED_BODY = re.compile(
    r"(?:\bfunc\s+\w+\s*(?:<[^>]*>)?\s*\([^{]*\)\s*->\s*|\bvar\s+\w+\s*:\s*)"
    r"(?:LocalizedStringKey|LocalizedStringResource|String\.LocalizationValue)\s*\{")
# a literal as an arm's or a return's whole expression
ARM = re.compile(r"(?:^|[{;])\s*(?:(?:case\b[^\n]*|default\s*):)?\s*(?:return)?\s*$")
# SwiftUI's and Foundation's calls whose unlabeled literal (or one of a few
# title labels) is a localized key; the app's own come from its
# declarations (parameters of type LocalizedStringKey, LocalizedStringResource
# or String.LocalizationValue: `declared`)
LOCALIZING = {
    "Text", "Button", "Label", "Toggle", "Picker", "LabeledContent", "Section", "Menu", "Link", "TextField",
    "SecureField", "ProgressView", "DisclosureGroup", "ContentUnavailableView", "NavigationLink", "Stepper",
    "navigationTitle", "confirmationDialog", "alert", "accessibilityLabel", "accessibilityHint",
    "accessibilityValue", "help", "badge", "LocalizedStringResource", "LocalizedStringKey", "String",
}
LABELS = {None, "localized", "title", "label", "titleKey", "message"}
# literals that are never shown: a translator's comment, resource names,
# keys, identifiers, symbols, an error's English words for the session log
# (`english:`), logs and traps, and the words another text is matched
# against (hasPrefix, contains, ...; the app's matching helpers `has` and
# `starts`), as are a comparison's and a case pattern's
SKIP_LABELS = {"comment", "forResource", "withExtension", "forKey", "forHTTPHeaderField", "identifier",
               "systemImage", "valueIdentifier", "named", "english"}
SKIP_CALLEES = {"fatalError", "precondition", "preconditionFailure", "assert", "assertionFailure", "print",
                "debugPrint", "NSLog", "log", "accessibilityIdentifier", "url", "appendingPathComponent",
                "NSPredicate", "DispatchQueue", "Image", "Color", "hasPrefix", "hasSuffix", "contains", "starts",
                "has", "range", "firstRange"}
# a comparison's operand (before or after it) and a case pattern's literal:
# `case` with no `=` before it (an enum's raw value, `case x = "..."`, is
# not a pattern) and a `:` or a `,` after it
COMPARED = re.compile(r"[=!]=\s*$")
CASE_PATTERN = re.compile(r"(?:^|\n)\s*case\b[^:=\n]*$")
LOCALIZED_TYPE = r"(?:LocalizedStringKey|LocalizedStringResource|String\.LocalizationValue)\??"
DECL = re.compile(r"\b(?:struct|class|enum|extension)\s+(\w+)|\bfunc\s+(\w+)\s*(?:<[^>]*>)?\s*\(|"
                  r"\binit\s*(?:<[^>]*>)?\s*\(")
PARAM = re.compile(r"^\s*(?:(\w+)\s+)?(\w+)\s*:\s*" + LOCALIZED_TYPE + r"\s*(?:=.*)?$")
MARK = "i18n-verbatim"
WORDS = re.compile(r"[A-Za-z]{2,}")


def specifiers(text: str) -> list[str]:
    """The argument types of a format string, in argument order."""
    found = []
    pos = 0
    for m in SPEC.finditer(text):
        if m.group(4) == "%":
            continue
        pos += 1
        index = int(m.group(1)) if m.group(1) else pos
        found.append((index, (m.group(3) or "") + m.group(4)))
    return [t for _, t in sorted(found)]


def leaves(node, path=""):
    """(path, stringUnit) of a localization: its unit or its variations'."""
    if "stringUnit" in node:
        yield path or "value", node["stringUnit"]
    for kind, cases in node.get("variations", {}).items():
        for name, sub in cases.items():
            yield from leaves(sub, f"{path}{kind}.{name}/")


def check_catalog(path: Path) -> list[str]:
    problems = []
    try:
        doc = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, ValueError) as e:
        return [f"{path}: cannot read: {e}"]
    if doc.get("sourceLanguage") != "en":
        problems.append(f"{path}: the source language is not en")
    for key, entry in sorted(doc.get("strings", {}).items()):
        if entry.get("shouldTranslate") is False:
            continue
        want = specifiers(key)
        locs = entry.get("localizations", {})
        zh = locs.get(LANGUAGE)
        if not zh:
            problems.append(f"{path.name}: {key!r}: no {LANGUAGE} value")
            continue
        units = list(leaves(zh))
        if not units:
            problems.append(f"{path.name}: {key!r}: {LANGUAGE} has no value")
        english = {key} | {u.get("value", "") for _, u in leaves(locs.get("en", {}))}
        for where, unit in units:
            value = unit.get("value", "")
            if unit.get("state") != "translated" or not value.strip():
                problems.append(f"{path.name}: {key!r}: {LANGUAGE} {where} not translated")
            elif specifiers(value) != want:
                problems.append(f"{path.name}: {key!r}: {LANGUAGE} {where} has the specifiers "
                                f"{specifiers(value)}, the key {want}")
            elif key not in UNTRANSLATED and (value in english or not CJK.search(value)):
                why = "the English copied" if value in english else "no Chinese character"
                problems.append(f"{path.name}: {key!r}: {LANGUAGE} {where} is not Chinese ({why}): {value[:60]!r}")
        if "en" in locs:
            for where, unit in leaves(locs["en"]):
                value = unit.get("value", "")
                if unit.get("state") != "translated" or not value:
                    problems.append(f"{path.name}: {key!r}: en {where} not translated")
                elif specifiers(value) != want:
                    problems.append(f"{path.name}: {key!r}: en {where} has the specifiers {specifiers(value)}, "
                                    f"the key {want}")
    return problems


def check_infoplist(plist: Path, catalog: Path) -> list[str]:
    """InfoPlist.xcstrings against Info.plist: the same localizable keys,
    the catalog's English the plist's"""
    try:
        with plist.open("rb") as f:
            info = plistlib.load(f)
    except (OSError, ValueError, plistlib.InvalidFileException) as e:
        return [f"{plist}: cannot read: {e}"]
    try:
        strings = json.loads(catalog.read_text(encoding="utf-8")).get("strings", {})
    except (OSError, ValueError) as e:
        return [f"{catalog}: cannot read: {e}"]
    problems = []
    wanted = {k: v for k, v in info.items() if PLIST_LOCALIZED.match(k) and isinstance(v, str)}
    # a document type's name and an imported type's description: iOS looks
    # them up with their own text as the key
    for array, field in (("CFBundleDocumentTypes", "CFBundleTypeName"), ("UTImportedTypeDeclarations", "UTTypeDescription")):
        entries = info.get(array)
        for t in entries if isinstance(entries, list) else []:
            text = t.get(field) if isinstance(t, dict) else None
            if isinstance(text, str) and text:
                wanted[text] = text
    for key in sorted(wanted):
        if key not in strings:
            problems.append(f"{catalog.name}: {key!r} of Info.plist is not in the catalog")
    for key, entry in sorted(strings.items()):
        if key not in wanted:
            problems.append(f"{catalog.name}: {key!r} is not a localizable key of Info.plist")
            continue
        plain = wanted[key]
        unit = entry.get("localizations", {}).get("en", {}).get("stringUnit", {})
        if "$(" in plain:
            continue
        if unit.get("value") != plain:
            problems.append(f"{catalog.name}: {key!r}: the English value {unit.get('value')!r} is not "
                            f"Info.plist's {plain!r}")
    return problems


# ---- Swift literals -------------------------------------------------------------------------------------

def scan(text: str):
    """The string literals outside comments, as (start, end, content with
    each interpolation a NUL, line), interpolations scanned for literals
    too; and the text with comments, literal contents and interpolations
    blanked (the quotes and newlines kept), for finding the call around a
    literal."""
    out = []
    masked = list(text)
    n = len(text)

    def blank(a, b):
        for k in range(a, b):
            if masked[k] != "\n":
                masked[k] = " "

    def string(i, line):
        """i at the opening quote (after any #); returns (end, line)."""
        hashes = 0
        while i - hashes - 1 >= 0 and text[i - hashes - 1] == "#":
            hashes += 1
        multi = text.startswith('"""', i)
        close = ('"""' if multi else '"') + "#" * hashes
        escape = "\\" + "#" * hashes
        first, start = line, i - hashes
        i += 3 if multi else 1
        content = []
        while i < n:
            if text.startswith(close, i):
                i += len(close)
                break
            if text.startswith(escape + "(", i):
                j, depth = i + len(escape) + 1, 1
                while j < n and depth:
                    c = text[j]
                    if c == '"':
                        j, line = string(j, line)
                        continue
                    depth += c == "("
                    depth -= c == ")"
                    line += c == "\n"
                    j += 1
                blank(i, j)
                content.append("\0")
                i = j
                continue
            if text.startswith(escape, i):
                # an escape; a line continuation ("\" at the end of a line) keeps the line count
                escaped = text[i + len(escape):i + len(escape) + 1]
                line += escaped == "\n"
                content.append(" " if escaped == "\n" else text[i:i + len(escape) + 1])
                blank(i, i + len(escape) + 1)
                i += len(escape) + 1
                continue
            if text[i] == "\n":
                line += 1
                if not multi:
                    break
            content.append(text[i])
            blank(i, i + 1)
            i += 1
        out.append((start, i, "".join(content), first))
        return i, line

    i, line = 0, 1
    while i < n:
        if text.startswith("//", i):
            j = text.find("\n", i)
            j = n if j < 0 else j
            blank(i, j)
            i = j
            continue
        if text.startswith("/*", i):
            j = text.find("*/", i + 2)
            j = n if j < 0 else j + 2
            line += text.count("\n", i, j)
            blank(i, j)
            i = j
            continue
        if text[i] == '"':
            i, line = string(i, line)
            continue
        line += text[i] == "\n"
        i += 1
    return out, "".join(masked)


IDENT = re.compile(r"([A-Za-z_][A-Za-z0-9_]*)\s*$")
LABEL = re.compile(r"([A-Za-z_][A-Za-z0-9_]*)\s*:\s*$")


def context(text: str, start: int):
    """The innermost call around a literal: (callee, label, prefix of the
    argument before the literal); callee None outside any parenthesis."""
    depth = 0
    i = start - 1
    while i >= 0:
        c = text[i]
        if c in ")]}":
            depth += 1
        elif c in "([{":
            if depth == 0:
                if c != "(":
                    return None, None, ""
                arg_start = i + 1
                # the argument's own start: after the last top-level comma
                j, d = start - 1, 0
                while j > i:
                    cj = text[j]
                    if cj in ")]}":
                        d += 1
                    elif cj in "([{":
                        d -= 1
                    elif cj == "," and d == 0:
                        arg_start = j + 1
                        break
                    j -= 1
                prefix = text[arg_start:start]
                m = IDENT.search(text[:i])
                callee = m.group(1) if m else None
                lm = LABEL.search(prefix)
                label = lm.group(1) if lm else None
                return callee, label, prefix
            depth -= 1
        i -= 1
    return None, None, ""


def natural(content: str) -> bool:
    words = WORDS.findall(content)
    if not words:
        return False
    if len(words) >= 2 and re.search(r"[A-Za-z]{2,}[^A-Za-z]*\s+\S*[A-Za-z]", content):
        return True
    # one capitalised word ("Cancel"), not an identifier
    return bool(re.fullmatch(r"\s*[A-Z][a-z]+[.…:?!]?\s*", content))


def declared(texts: list[str]) -> set[tuple[str, str | None]]:
    """(callee, label) of the app's functions and initialisers that take a
    localized key: a func by its name, an init by its type's name (the
    nearest type declaration before it), and a struct's memberwise
    initialiser by its stored properties of a localized type"""
    found = set()
    for text in texts:
        _, masked = scan(text)
        owner = None
        kind = None
        for m in DECL.finditer(masked):
            if m.group(1):
                owner = m.group(1)
                kind = masked[m.start():m.start() + 6]
                continue
            name = m.group(2) or owner
            # the parameter list, up to the matching parenthesis
            i, depth = m.end(), 1
            while i < len(masked) and depth:
                depth += masked[i] == "("
                depth -= masked[i] == ")"
                i += 1
            params = re.sub(r"\s+", " ", masked[m.end():i - 1])
            # top-level commas only (closure types hold their own)
            parts, d, cur = [], 0, ""
            for c in params:
                d += c in "([<"
                d -= c in ")]>"
                if c == "," and d == 0:
                    parts.append(cur)
                    cur = ""
                else:
                    cur += c
            parts.append(cur)
            for part in parts:
                pm = PARAM.search(part)
                if pm and name:
                    label = pm.group(1) or pm.group(2)
                    found.add((name, None if label == "_" else label))
        # stored properties of a struct: its memberwise initialiser's labels
        owner = None
        for m in re.finditer(r"\bstruct\s+(\w+)|^\s*(?:(?:private|fileprivate|internal|public)\s+)?"
                             r"(?:var|let)\s+(\w+)\s*:\s*" + LOCALIZED_TYPE + r"\s*(?:=[^\n{]*)?$",
                             masked, re.M):
            if m.group(1):
                owner = m.group(1)
            elif owner:
                found.add((owner, m.group(2)))
    return found


def localized_bodies(masked: str) -> list[tuple[int, int]]:
    """The bodies of the functions and computed properties declared to
    return a localized type: (start, end) of each, braces matched"""
    out = []
    for m in LOCALIZED_BODY.finditer(masked):
        i, depth = m.end(), 1
        while i < len(masked) and depth:
            depth += masked[i] == "{"
            depth -= masked[i] == "}"
            i += 1
        out.append((m.end(), i))
    return out


def visible(rel: str) -> bool:
    return any(rel == e or (e.endswith("/") and rel.startswith(e)) for e in VISIBLE)


def english_words(content: str) -> list[str]:
    """The words of a verbatim text outside VERBATIM_WORDS (its paths, URLs
    and hexadecimal numbers left out)"""
    return [w for w in WORDS.findall(VERBATIM_DATA.sub(" ", content)) if w not in VERBATIM_WORDS]


def check_swift(root: Path, files: list[Path]) -> list[str]:
    problems = []
    texts = {f: f.read_text(encoding="utf-8") for f in files}
    own = declared(list(texts.values()))
    for f in files:
        rel = f.relative_to(root).as_posix()
        if excluded(rel):
            continue
        shown = visible(rel)
        text = texts[f]
        lines = text.split("\n")
        found, masked = scan(text)
        bodies = localized_bodies(masked)
        for start, end, content, line in found:
            if MARK in lines[line - 1]:
                continue
            callee, label, prefix = context(masked, start)
            if label in SKIP_LABELS or callee in SKIP_CALLEES:
                continue
            line_start = masked.rfind("\n", 0, start) + 1
            if COMPARED.search(masked[line_start:start]) or re.match(r"\s*[=!]=", masked[end:end + 8]):
                continue
            if CASE_PATTERN.search(masked[line_start:start]) and re.match(r"\s*[:,]", masked[end:end + 8]):
                continue
            if shown and label == "verbatim":
                words = english_words(content)
                if words:
                    problems.append(f"{rel}:{line}: {content.strip()[:70]!r} shows English words verbatim "
                                    f"({', '.join(words[:4])})")
                continue
            if not natural(content):
                continue
            after = masked[end:end + 40].lstrip()
            joined = after.startswith("+") or prefix.rstrip().endswith("+")
            ternary = "?" in prefix.replace("??", "") or after.startswith(":") and "?" in prefix
            localizing = (callee in LOCALIZING and label in LABELS) or (callee, label) in own
            if callee is None and not localizing:
                # a localized function's or property's value: an arm's or a return's literal
                in_body = any(a <= start < b for a, b in bodies)
                localizing = in_body and bool(ARM.search(masked[line_start:start]))
            ok = localizing and not joined and not ternary
            if callee == "String" and label != "localized":
                ok = False
            if not ok:
                why = ("joined with +" if joined else "in a ternary" if ternary
                       else f"in {callee or 'no call'}({label + ':' if label else ''}…)")
                problems.append(f"{rel}:{line}: {content.strip()[:70]!r} is not localized ({why})")
        if shown:
            for m in re.finditer(r"\bString\(\s*describing:", masked):
                line = masked.count("\n", 0, m.start()) + 1
                if MARK not in lines[line - 1]:
                    problems.append(f"{rel}:{line}: String(describing:) shows a value's English description")
    return problems


def extracted(objroot: Path, app: Path) -> dict[str, set[str]]:
    """The Localizable keys of the app's sources in a build's .stringsdata
    files: key -> the source files (relative to `app`) it comes from"""
    keys: dict[str, set[str]] = {}
    for f in sorted(objroot.rglob("*.stringsdata")):
        try:
            doc = json.loads(f.read_text(encoding="utf-8"))
        except (OSError, ValueError) as e:
            raise ValueError(f"{f}: cannot read: {e}") from e
        source = Path(doc.get("source", ""))
        try:
            rel = source.resolve().relative_to(app.resolve()).as_posix()
        except ValueError:
            continue  # a test target's own source
        if not source.is_file():
            continue  # an earlier build's, of a source since removed
        for entry in doc.get("tables", {}).get("Localizable", []):
            keys.setdefault(entry.get("key", ""), set()).add(rel)
    return keys


def excluded(rel: str) -> bool:
    return any(rel == e or (e.endswith("/") and rel.startswith(e)) for e in LITERALS_EXCLUDED)


def check_keys(catalog: Path, keys: dict[str, set[str]]) -> list[str]:
    try:
        strings = json.loads(catalog.read_text(encoding="utf-8")).get("strings", {})
    except (OSError, ValueError) as e:
        return [f"{catalog}: cannot read: {e}"]
    problems = []
    for key, files in sorted(keys.items()):
        if key and key not in strings:
            problems.append(f"{catalog.name}: {key!r} (from {', '.join(sorted(files))}) is not in the catalog")
    for key in sorted(strings):
        if key not in keys:
            problems.append(f"{catalog.name}: {key!r} is stale: no source of the app has it")
    return problems


def main() -> int:
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--source", required=True, type=Path)
    p.add_argument("--catalog", action="append", type=Path, help="default: the app's two catalogs")
    p.add_argument("--swift-root", type=Path, help="default: app/VirtualAndroidNext")
    p.add_argument("--stringsdata", type=Path, help="a build's object directory: check the extracted keys")
    a = p.parse_args()
    app = a.source / "app" / "VirtualAndroidNext"
    catalogs = a.catalog or [app / "Support" / "Localizable.xcstrings", app / "Support" / "InfoPlist.xcstrings"]
    root = a.swift_root or app
    if not root.is_dir():
        print(f"check-localization: {root} is not a directory", file=sys.stderr)
        return 2
    if a.stringsdata and not a.stringsdata.is_dir():
        print(f"check-localization: {a.stringsdata} is not a directory", file=sys.stderr)
        return 2
    problems = []
    for c in catalogs:
        problems += check_catalog(c)
        if c.name == "InfoPlist.xcstrings":
            problems += check_infoplist(app / "Support" / "Info.plist", c)
    problems += check_swift(root, sorted(root.rglob("*.swift")))
    what = "the Swift sources"
    if a.stringsdata:
        try:
            keys = extracted(a.stringsdata, root)
        except ValueError as e:
            print(f"check-localization: {e}", file=sys.stderr)
            return 2
        if not keys:
            print(f"check-localization: {a.stringsdata} has no .stringsdata of the app's sources", file=sys.stderr)
            return 2
        localizable = next((c for c in catalogs if c.name == "Localizable.xcstrings"), None)
        if localizable is None:
            print("check-localization: --stringsdata needs Localizable.xcstrings among the catalogs", file=sys.stderr)
            return 2
        problems += check_keys(localizable, keys)
        what += f" and {len(keys)} extracted keys"
    for line in problems:
        print(line)
    print(f"check-localization: {len(problems)} problems in {len(catalogs)} catalogs, {what}")
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())

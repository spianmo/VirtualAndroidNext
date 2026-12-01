#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# The Mac's inputs of the native-code probe (README.md, Native-code probe):
# iOS probe dylibs for Documents/native-probe/in, each with the JSON its
# expectation is in:
#
#   app/scripts/native-probe-inputs.sh --van-pack <van-pack> --out <dir> [--no-other-team]
#
#   <dir>/in/mac-team.dylib             expect load: signed by codesign with
#                                       this Mac's Apple Development identity
#                                       of the app's team (DEVELOPMENT_TEAM of
#                                       Config/Signing.local.xcconfig), as
#                                       Xcode signs the app's own libraries
#   <dir>/in/neg-other-team.dylib       expect refuse: signed by codesign with
#                                       an Apple Development identity of
#                                       another team (an Apple chain outside
#                                       the app's profile); only when this Mac
#                                       has one and codesign may use its key
#                                       (macOS may ask the user to allow it;
#                                       not within 120 s, or denied: a note);
#                                       --no-other-team: never tried
#   <dir>/in/neg-throwaway-team.dylib   expect refuse: signed by pack with a
#                                       throwaway CA and leaf (made now) whose
#                                       subject OU is the app's team
#   <dir>/in/neg-throwaway-other.dylib  expect refuse: the same with another
#                                       team
#   <dir>/in/neg-throwaway-noteam.dylib expect refuse: the same without an OU
#                                       (no Team ID: what macOS loads)
#   <dir>/in/neg-adhoc.dylib            expect refuse: codesign -s - (ad hoc)
#
# Not covered: a certificate of the app's team that the profile does not
# list (a renewed or revoked one); the Mac has none.
#
# <van-pack> is pack's tool of a host build (pack/README.md). The identities
# are found at run time (security find-identity); their names, hashes and
# teams are never printed or written outside the dylibs. The throwaway keys stay
# in <dir>/throwaway (delete <dir> after the check). Every step is bounded.
set -euo pipefail

usage="usage: $0 --van-pack <van-pack> --out <dir> [--no-other-team]"
vp= out= other_team=yes
while [ $# -gt 0 ]; do
    case "$1" in
        --van-pack) vp=$2; shift 2 ;;
        --out) out=$2; shift 2 ;;
        --no-other-team) other_team=no; shift ;;
        *) echo "$usage" >&2; exit 2 ;;
    esac
done
[ -x "$vp" ] && [ -n "$out" ] || { echo "$usage" >&2; exit 2; }
root=$(cd "$(dirname "$0")/../.." && pwd)
timeout="$root/tools/dev/timeout"
team=$(sed -n 's/^[[:space:]]*DEVELOPMENT_TEAM[[:space:]]*=[[:space:]]*\([A-Z0-9]\{10\}\).*/\1/p' \
    "$root/app/Config/Signing.local.xcconfig" 2>/dev/null | head -n 1)
[ -n "$team" ] || { echo "native-probe-inputs: no team in app/Config/Signing.local.xcconfig" >&2; exit 2; }
openssl=$(command -v openssl) || { echo "native-probe-inputs: no openssl" >&2; exit 2; }

mkdir -p "$out/in" "$out/throwaway"
in="$out/in" tmp="$out/throwaway"
chmod 700 "$tmp"

# probe <name> <seed> <text size>: an unsigned iOS probe dylib
probe() {
    "$timeout" 60 "$vp" probe --platform ios --seed "$2" --text-size "$3" \
        --install-name "@rpath/$1.dylib" --out "$in/$1.dylib" </dev/null
}
# expect <name> <load|refuse> <seed> <text size>
expect() {
    printf '{"expect": "%s", "seed": %s, "text_size": %s}\n' "$2" "$3" "$4" >"$in/$1.json"
}

# this Mac's Apple Development identities: the app's team's (its
# certificate's subject OU is the team) and one of another team, if any
identity= other=
while read -r hash; do
    "$timeout" 60 security find-certificate -a -Z -p </dev/null | awk -v h="$hash" \
        '/^SHA-1 hash:/ {cur=$3} /BEGIN CERT/ && cur==h {p=1} p {print} /END CERT/ && p {exit}' >"$tmp/cert.pem"
    [ -s "$tmp/cert.pem" ] || continue
    "$timeout" 60 "$openssl" x509 -in "$tmp/cert.pem" -outform der -out "$tmp/cert.der" </dev/null
    ou=$("$timeout" 60 "$vp" cert "$tmp/cert.der" </dev/null |
        python3 -I -c 'import json, sys; print(json.load(sys.stdin)["team_id"])')
    if [ "$ou" = "$team" ]; then
        [ -n "$identity" ] || identity=$hash
    elif [ "$other_team" = yes ] && [ -n "$ou" ] && [ -z "$other" ]; then
        other=$hash
    fi
done < <("$timeout" 60 security find-identity -v -p codesigning </dev/null | awk '/Apple Development/ {print $2}')
rm -f "$tmp/cert.pem" "$tmp/cert.der"
[ -n "$identity" ] || { echo "native-probe-inputs: no Apple Development identity of the app's team in the keychains" >&2; exit 1; }

probe mac-team 4097 16384
"$timeout" 120 codesign --force -s "$identity" --timestamp=none -i org.virtualandroidnext.pack.probe.mac-team \
    "$in/mac-team.dylib" </dev/null 2>/dev/null
expect mac-team load 4097 16384
echo "native-probe-inputs: $in/mac-team.dylib (codesign, the team's development identity)"

rm -f "$in/neg-other-team.dylib" "$in/neg-other-team.dylib.cstemp" "$in/neg-other-team.json"
if [ -n "$other" ]; then
    probe neg-other-team 5005 4096
    if "$timeout" 120 codesign --force -s "$other" --timestamp=none -i org.virtualandroidnext.pack.probe.neg-other-team \
        "$in/neg-other-team.dylib" </dev/null 2>/dev/null; then
        expect neg-other-team refuse 5005 4096
        echo "native-probe-inputs: $in/neg-other-team.dylib (codesign, an Apple Development identity of another team)"
    else
        rm -f "$in/neg-other-team.dylib" "$in/neg-other-team.dylib.cstemp"
        echo "native-probe-inputs: note: codesign could not use the other team's identity (denied, or not allowed within 120 s): no neg-other-team"
    fi
elif [ "$other_team" = yes ]; then
    echo "native-probe-inputs: note: no Apple Development identity of another team: no neg-other-team"
fi

# throwaway identities: a CA and a code-signing leaf of the given OU (none
# when empty)
throwaway() {
    local name=$1 ou=$2 d="$tmp/$1" ou_line=
    mkdir -p "$d"
    [ -z "$ou" ] || ou_line="OU = $ou\n"
    printf '[req]\ndistinguished_name = dn\nprompt = no\nx509_extensions = ext\n[dn]\nCN = Native Probe Throwaway CA\nO = Native Probe\nC = US\n[ext]\nbasicConstraints = critical,CA:true\nkeyUsage = critical,keyCertSign\nsubjectKeyIdentifier = hash\n' >"$d/ca.cnf"
    printf "[req]\\ndistinguished_name = dn\\nprompt = no\\n[dn]\\nCN = Native Probe Throwaway Development\\n${ou_line}O = Native Probe\\nC = US\\n[ext]\\nbasicConstraints = critical,CA:false\\nkeyUsage = critical,digitalSignature\\nextendedKeyUsage = critical,codeSigning\\nsubjectKeyIdentifier = hash\\n" >"$d/leaf.cnf"
    "$timeout" 60 "$openssl" req -x509 -newkey rsa:2048 -nodes -keyout "$d/ca.key" -out "$d/ca.pem" -days 30 \
        -config "$d/ca.cnf" </dev/null >/dev/null 2>&1
    "$timeout" 60 "$openssl" req -new -newkey rsa:2048 -nodes -keyout "$d/leaf.key" -out "$d/leaf.csr" \
        -config "$d/leaf.cnf" </dev/null >/dev/null 2>&1
    "$timeout" 60 "$openssl" x509 -req -in "$d/leaf.csr" -CA "$d/ca.pem" -CAkey "$d/ca.key" -CAcreateserial \
        -out "$d/leaf.pem" -days 30 -extfile "$d/leaf.cnf" -extensions ext </dev/null >/dev/null 2>&1
    "$timeout" 60 "$openssl" x509 -in "$d/ca.pem" -outform der -out "$d/ca.der" </dev/null
    "$timeout" 60 "$openssl" x509 -in "$d/leaf.pem" -outform der -out "$d/leaf.der" </dev/null
}
for variant in team other noteam; do
    name=neg-throwaway-$variant
    case $variant in team) ou=$team ;; other) ou=TESTTEAM01 ;; noteam) ou= ;; esac
    throwaway "$name" "$ou"
    probe "$name" 5003 4096
    "$timeout" 120 "$vp" sign --in "$in/$name.dylib" --out "$in/$name.dylib" \
        --identifier "org.virtualandroidnext.pack.probe.$name" --certificate "$tmp/$name/leaf.der" \
        --chain "$tmp/$name/ca.der" --sign-command "'$openssl' dgst -sha256 -sign '$tmp/$name/leaf.key'" </dev/null
    expect "$name" refuse 5003 4096
    echo "native-probe-inputs: $in/$name.dylib (pack, a throwaway identity)"
done

probe neg-adhoc 5004 4096
"$timeout" 120 codesign --force -s - -i org.virtualandroidnext.pack.probe.neg-adhoc "$in/neg-adhoc.dylib" </dev/null 2>/dev/null
expect neg-adhoc refuse 5004 4096
echo "native-probe-inputs: $in/neg-adhoc.dylib (codesign -s -)"

for f in "$in"/*.dylib; do
    "$timeout" 60 codesign -v "$f" </dev/null 2>/dev/null || { echo "native-probe-inputs: codesign -v failed for $f" >&2; exit 1; }
done
echo "native-probe-inputs: done ($(ls "$in"/*.dylib | wc -l | tr -d ' ') dylibs, codesign -v valid)"

#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Copies an installed image into the app's image store on the connected
# iPhone (the developer path; README.md, The guest on the iPhone):
#
#   app/scripts/push-image.sh <installed image directory> [<bundle id>]
#
# The image directory is a store entry of images/README.md (`vanimg
# install`'s, the macOS viewer's or the app's own on a Mac), named
# <store-id>-r<rev> with its manifest.json. The bundle id defaults to
# VAN_BUNDLE_ID of Config/Signing.local.xcconfig; the app must be installed
# (its data container exists). The directory goes to Library/Application
# Support/VirtualAndroidNext/images/<name> of the app's data container
# (tools/dev/ios-device push: devicectl, files that were not modified are
# skipped). The app lists it at its next launch and prepares the instance
# on the device at Start, so boot.json's paths are the device's. Bounded:
# VAN_PUSH_TIMEOUT seconds (default 1800).
set -euo pipefail

root=$(cd "$(dirname "$0")/../.." && pwd)
[ $# -ge 1 ] && [ $# -le 2 ] || { echo "usage: $0 <installed image directory> [<bundle id>]" >&2; exit 2; }
image=${1%/}
[ -f "$image/manifest.json" ] || { echo "push-image: $image has no manifest.json (not an installed image)" >&2; exit 2; }
name=$(basename "$image")
case "$name" in
    *-r[0-9]*) ;;
    *) echo "push-image: $name is not a store entry (<store-id>-r<rev>)" >&2; exit 2 ;;
esac
bid=${2:-}
if [ -z "$bid" ]; then
    bid=$(sed -n 's/^[[:space:]]*VAN_BUNDLE_ID[[:space:]]*=[[:space:]]*\([^[:space:]]*\).*/\1/p' \
        "$root/app/Config/Signing.local.xcconfig" 2>/dev/null | tail -1)
fi
[ -n "$bid" ] || { echo "push-image: no bundle id (argument or VAN_BUNDLE_ID in app/Config/Signing.local.xcconfig)" >&2; exit 2; }
dest="Library/Application Support/VirtualAndroidNext/images/$name"
size=$(du -sh "$image" | cut -f1)
echo "push-image: $name ($size) to the app's store"
start=$(date +%s)
"$root/tools/dev/ios-device" push --timeout "${VAN_PUSH_TIMEOUT:-1800}" "$bid" "$image" "$dest" >/dev/null
"$root/tools/dev/ios-device" files "$bid" "$dest" | grep -q 'manifest.json' ||
    { echo "push-image: manifest.json is not on the device after the copy" >&2; exit 1; }
echo "push-image: copied in $(($(date +%s) - start)) s; the app lists it at its next launch"

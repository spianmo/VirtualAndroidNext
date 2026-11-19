#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Create the kernel work repository: fetch and verify the pinned tarball, import
# it as the base commit (tag "base"), then apply kernel/patches/ as one commit
# per topic and check every tree hash against kernel/patches/series.tsv.
#
#   prepare-source.sh --work <dir> [--src <dir>] [--base-only] [--force]
#
#   --work       directory for downloads (<work>/dl) and the default source tree
#   --src        work repository to create (default <work>/kernel-src)
#   --base-only  stop after the base commit (used to start a new series)
#   --force      replace an existing work repository
#
# KERNEL_MIRROR overrides the download base URL; the digest is always checked.
set -euo pipefail
export LC_ALL=C

here=$(cd "$(dirname "$0")" && pwd)
kroot=$(cd "$here/.." && pwd)
# shellcheck source=../source.env
. "$kroot/source.env"

work= src= base_only=0 force=0
while [ $# -gt 0 ]; do
	case $1 in
	--work) work=$2; shift 2 ;;
	--src) src=$2; shift 2 ;;
	--base-only) base_only=1; shift ;;
	--force) force=1; shift ;;
	*) echo "prepare-source: unknown argument $1" >&2; exit 2 ;;
	esac
done
[ -n "$work" ] || { echo "usage: prepare-source.sh --work <dir> [--src <dir>] [--base-only] [--force]" >&2; exit 2; }
mkdir -p "$work/dl"
work=$(cd "$work" && pwd)
src=${src:-$work/kernel-src}

export GIT_AUTHOR_NAME="$KERNEL_PATCH_AUTHOR_NAME" GIT_AUTHOR_EMAIL="$KERNEL_PATCH_AUTHOR_EMAIL"
export GIT_COMMITTER_NAME="$KERNEL_PATCH_AUTHOR_NAME" GIT_COMMITTER_EMAIL="$KERNEL_PATCH_AUTHOR_EMAIL"

tarball="$work/dl/$KERNEL_TARBALL"
if [ ! -f "$tarball" ]; then
	url="${KERNEL_MIRROR:-$KERNEL_MIRROR_DEFAULT}/$KERNEL_TARBALL"
	echo "prepare-source: downloading $url"
	curl -fL --connect-timeout 30 --max-time 3600 -o "$tarball.part" "$url" </dev/null
	mv "$tarball.part" "$tarball"
fi
echo "$KERNEL_SHA256  $tarball" | timeout 300 sha256sum -c --quiet - ||
	{ echo "prepare-source: $tarball does not match KERNEL_SHA256" >&2; exit 1; }

if [ -e "$src" ]; then
	if [ "$force" -ne 1 ]; then
		echo "prepare-source: $src exists (use --force to replace it)" >&2
		exit 1
	fi
	rm -rf "$src"
fi
mkdir -p "$src"
echo "prepare-source: extracting $KERNEL_TARBALL into $src"
timeout 900 tar -xJf "$tarball" -C "$src" --strip-components=1 </dev/null

cd "$src"
git init -q
git config user.name "$KERNEL_PATCH_AUTHOR_NAME"
git config user.email "$KERNEL_PATCH_AUTHOR_EMAIL"
git config core.autocrlf false
# No detached background gc: the repository is often removed right after use.
git config gc.auto 0
git config gc.autoDetach false
git config maintenance.auto false
# The tarball holds exactly the upstream tracked files, some of which match
# .gitignore patterns, so add everything.
timeout 900 git add -A -f . </dev/null
GIT_AUTHOR_DATE="2000-01-01T00:00:00Z" GIT_COMMITTER_DATE="2000-01-01T00:00:00Z" \
	timeout 900 git commit -q -m "Linux $KERNEL_TAG" \
	-m "Imported from $KERNEL_TARBALL, sha256 $KERNEL_SHA256." </dev/null
git tag -f base >/dev/null
tree=$(git rev-parse 'HEAD^{tree}')
if [ "$KERNEL_BASE_TREE" != "@BASE_TREE@" ] && [ "$tree" != "$KERNEL_BASE_TREE" ]; then
	echo "prepare-source: base tree $tree differs from KERNEL_BASE_TREE $KERNEL_BASE_TREE" >&2
	exit 1
fi
echo "prepare-source: base commit $(git rev-parse --short HEAD), tree $tree"
[ "$base_only" -eq 1 ] && exit 0

series="$kroot/patches/series.tsv"
[ -f "$series" ] || { echo "prepare-source: no $series; base only"; exit 0; }
n=0
while IFS=$'\t' read -r patch want subject; do
	case $patch in ''|'#'*|patch) continue ;; esac
	if [ "$patch" = "-" ]; then
		[ "$want" = "$tree" ] ||
			{ echo "prepare-source: series base tree $want differs from $tree" >&2; exit 1; }
		continue
	fi
	timeout 900 git am -q --keep-cr --committer-date-is-author-date \
		"$kroot/patches/$patch" </dev/null ||
		{ timeout 300 git am --abort </dev/null || true
		  echo "prepare-source: $patch does not apply" >&2; exit 1; }
	got=$(git rev-parse 'HEAD^{tree}')
	if [ "$got" != "$want" ]; then
		echo "prepare-source: $patch gives tree $got, series.tsv says $want" >&2
		exit 1
	fi
	n=$((n + 1))
done < "$series"
echo "prepare-source: applied $n patches; HEAD $(git rev-parse --short HEAD), tree $(git rev-parse 'HEAD^{tree}')"

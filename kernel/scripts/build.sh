#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Configure and build the UML/arm64 kernel (ARCH=um SUBARCH=arm64) on an
# aarch64 Linux host, out of tree.
#
#   build.sh --src <kernel work repo> --out <build dir>
#            [--fragment <file>]... [--jobs N] [--no-build] [--dev-tree]
#
# The source must be the series: a clean work tree whose HEAD tree is the
# final tree of kernel/patches/series.tsv. --dev-tree accepts any tree (work
# on new topic commits); the stamp then says so.
#
# The configuration is arm64_defconfig plus the fragments in order (default:
# kernel/config/common.fragment). check-config.py then compares the result
# with every fragment and fails on any option that did not take the
# requested value, except the "# pending:" options a fragment declares.
# The build identity is fixed (kernel@virtualandroidnext, version 1, the
# HEAD commit's date, no local version suffix), so the binary holds no site
# values. The binary is <out>/linux; <out>/build-stamp records the source
# tree and the fragments it was built from.
set -euo pipefail
export LC_ALL=C

here=$(cd "$(dirname "$0")" && pwd)
kroot=$(cd "$here/.." && pwd)

src= out= jobs=16 build=1 dev_tree=0
fragments=()
usage="usage: build.sh --src <dir> --out <dir> [--fragment <file>]... [--jobs N] [--no-build] [--dev-tree]"
while [ $# -gt 0 ]; do
	case $1 in
	--src) src=$2; shift 2 ;;
	--out) out=$2; shift 2 ;;
	--fragment) fragments+=("$2"); shift 2 ;;
	--jobs) jobs=$2; shift 2 ;;
	--no-build) build=0; shift ;;
	--dev-tree) dev_tree=1; shift ;;
	*) echo "build.sh: unknown argument $1" >&2; echo "$usage" >&2; exit 2 ;;
	esac
done
[ -n "$src" ] && [ -n "$out" ] || { echo "$usage" >&2; exit 2; }
[ ${#fragments[@]} -gt 0 ] || fragments=("$kroot/config/common.fragment")
case $jobs in ''|*[!0-9]*) echo "build.sh: --jobs takes a number" >&2; exit 2 ;; esac
[ "$jobs" -ge 1 ] && [ "$jobs" -le 16 ] ||
	{ echo "build.sh: --jobs is 1 to 16 on the shared server" >&2; exit 2; }
[ "$(uname -m)" = aarch64 ] || { echo "build.sh: needs an aarch64 Linux host" >&2; exit 2; }

src=$(cd "$src" && pwd)
mkdir -p "$out"
out=$(cd "$out" && pwd)
abs_fragments=()
for f in "${fragments[@]}"; do
	abs_fragments+=("$(cd "$(dirname "$f")" && pwd)/$(basename "$f")")
done

# The source tree: the series' final tree, unless --dev-tree
want_tree=$(sed -n 's/^# Final tree: //p' "$kroot/patches/series.tsv")
tree=$(timeout 300 git -C "$src" rev-parse 'HEAD^{tree}' </dev/null)
dirty=$(timeout 300 git -C "$src" status --porcelain </dev/null)
if [ "$dev_tree" -ne 1 ]; then
	if [ -n "$dirty" ]; then
		echo "build.sh: $src has uncommitted changes (--dev-tree builds them):" >&2
		printf '%s\n' "$dirty" | sed -n '1,20p' >&2
		exit 1
	fi
	if [ "$tree" != "$want_tree" ]; then
		echo "build.sh: $src has tree $tree, the series ends at $want_tree" >&2
		echo "build.sh: recreate it with prepare-source.sh --force, or pass --dev-tree" >&2
		exit 1
	fi
fi

# Fixed build identity (uname -v, the boot banner)
export KBUILD_BUILD_USER=kernel KBUILD_BUILD_HOST=virtualandroidnext KBUILD_BUILD_VERSION=1
KBUILD_BUILD_TIMESTAMP=$(TZ=UTC0 timeout 300 git -C "$src" log -1 \
	--date=format-local:'%a %b %e %H:%M:%S UTC %Y' --format=%ad </dev/null)
export KBUILD_BUILD_TIMESTAMP

kmake() {
	nice -n 10 timeout 3600 make -C "$src" O="$out" ARCH=um SUBARCH=arm64 \
		LOCALVERSION= "$@" </dev/null
}

kmake -s arm64_defconfig
timeout 300 "$src/scripts/kconfig/merge_config.sh" -m -O "$out" "$out/.config" \
	"${abs_fragments[@]}" >/dev/null </dev/null
kmake -s olddefconfig
timeout 600 python3 -I -B "$here/check-config.py" --src "$src" --config "$out/.config" \
	"${abs_fragments[@]}" </dev/null

[ "$build" -eq 1 ] || exit 0
rm -f "$out/build-stamp"
kmake -j"$jobs" linux
{
	echo "tree $tree"
	[ -z "$dirty" ] || echo "uncommitted changes"
	for f in "${abs_fragments[@]}"; do
		echo "fragment $(sha256sum "$f" | cut -d' ' -f1) $(basename "$f")"
	done
} >"$out/build-stamp"
echo "build.sh: $out/linux"

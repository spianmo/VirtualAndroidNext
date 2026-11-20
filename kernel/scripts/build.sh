#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Configure and build the UML/arm64 kernel (ARCH=um SUBARCH=arm64) on an
# aarch64 Linux host, out of tree.
#
#   build.sh --src <kernel work repo> --out <build dir>
#            [--fragment <file>]... [--jobs N] [--no-build] [--dev-tree]
#            [--engine-lib <libvan_engine.a>]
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
# tree, the fragments and the engine library it was built from.
#
# With CONFIG_UML_ENGINE the kernel links the userspace engine: the static
# library --engine-lib names, or one built here from engine/ of this
# checkout (CMake, Release, with the kernel's code generation: no outline
# atomics, stack protector or fortified string functions; in
# <out>/van-engine); its headers are always engine/include of this
# checkout.
set -euo pipefail
export LC_ALL=C

here=$(cd "$(dirname "$0")" && pwd)
kroot=$(cd "$here/.." && pwd)

src= out= jobs=16 build=1 dev_tree=0 engine_lib=
fragments=()
usage="usage: build.sh --src <dir> --out <dir> [--fragment <file>]... [--jobs N] [--no-build] [--dev-tree] [--engine-lib <file>]"
while [ $# -gt 0 ]; do
	case $1 in
	--src) src=$2; shift 2 ;;
	--out) out=$2; shift 2 ;;
	--fragment) fragments+=("$2"); shift 2 ;;
	--jobs) jobs=$2; shift 2 ;;
	--no-build) build=0; shift ;;
	--dev-tree) dev_tree=1; shift ;;
	--engine-lib) engine_lib=$2; shift 2 ;;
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
root=$(cd "$kroot/.." && pwd)
if [ -n "$engine_lib" ]; then
	[ -f "$engine_lib" ] || { echo "build.sh: no engine library at $engine_lib" >&2; exit 2; }
	engine_lib=$(cd "$(dirname "$engine_lib")" && pwd)/$(basename "$engine_lib")
fi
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
engine_args=()
if grep -q '^CONFIG_UML_ENGINE=y$' "$out/.config"; then
	if [ -z "$engine_lib" ]; then
		eng=$out/van-engine
		# a build tree of another checkout cannot be reused
		if [ -f "$eng/CMakeCache.txt" ] &&
		   ! grep -qxF "CMAKE_HOME_DIRECTORY:INTERNAL=$root" "$eng/CMakeCache.txt"; then
			rm -rf "$eng"
		fi
		echo "build.sh: building the userspace engine in $eng"
		# the kernel's code generation: no outline atomics (libgcc
		# helpers), no stack protector (__stack_chk_*), no fortified
		# string functions (__*_chk)
		cflags="-mno-outline-atomics -fno-stack-protector -U_FORTIFY_SOURCE"
		timeout 900 cmake -S "$root" -B "$eng" -G Ninja -DCMAKE_BUILD_TYPE=Release \
			-DVAN_ENABLE=engine -DCMAKE_C_FLAGS="$cflags" -DCMAKE_CXX_FLAGS="$cflags" \
			</dev/null >"$out/van-engine.log" 2>&1 ||
			{ tail -n 30 "$out/van-engine.log" >&2; exit 1; }
		nice -n 10 timeout 3600 cmake --build "$eng" --target van_engine -j "$jobs" \
			</dev/null >>"$out/van-engine.log" 2>&1 ||
			{ tail -n 30 "$out/van-engine.log" >&2; exit 1; }
		engine_lib=$eng/engine/libvan_engine.a
	fi
	engine_args=(UML_ENGINE_LIB="$engine_lib" UML_ENGINE_INCLUDE="$root/engine/include")
fi
kmake -j"$jobs" "${engine_args[@]}" linux
{
	echo "tree $tree"
	[ -z "$dirty" ] || echo "uncommitted changes"
	for f in "${abs_fragments[@]}"; do
		echo "fragment $(sha256sum "$f" | cut -d' ' -f1) $(basename "$f")"
	done
	[ ${#engine_args[@]} -eq 0 ] || echo "engine $(sha256sum "$engine_lib" | cut -d' ' -f1)"
} >"$out/build-stamp"
echo "build.sh: $out/linux"

#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Configure and build the UML/arm64 kernel (ARCH=um SUBARCH=arm64) on an
# aarch64 Linux host, out of tree.
#
#   build.sh --src <kernel work repo> --out <build dir>
#            [--fragment <file>]... [--jobs N] [--no-build] [--dev-tree]
#            [--engine-lib <libvan_engine.a>] [--test-extension | --android-extension]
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
# checkout. With CONFIG_UML_VAN_HOST it also links the device runtime
# (runtime/ and devices/, built in the same CMake tree; headers from
# runtime/include); --test-extension adds the runtime's test extension
# (runtime/tests/extension/), for the board boot test only, and
# --android-extension the Android extension (runtime/android/: the pipe
# services of services/ and the loader of the host renderer, which needs
# a dynamically linked kernel: kernel/config/renderer.fragment).
#
# With CONFIG_UML_FREESTANDING (kernel/config/freestanding.fragment) the
# kernel is a freestanding image that links no library: make gets only the
# runtime's headers (UML_RUNTIME_INCLUDE, for the bridge table), and the
# host that runs it, the runtime's launcher, is built instead (CMake,
# Release, <out>/van-host): van-kernel-test with --test-extension,
# van-kernel otherwise (with the Android extension with
# --android-extension), installed as <out>/van-kernel; --test-extension
# also installs the runtime's van-kernel-table-test there (the image's
# refusal of bridge tables it cannot use, which run-boot-test.sh runs). The
# image is checked with check-freestanding.py.
set -euo pipefail
export LC_ALL=C

here=$(cd "$(dirname "$0")" && pwd)
kroot=$(cd "$here/.." && pwd)

src= out= jobs=16 build=1 dev_tree=0 engine_lib= test_extension=0 android_extension=0
fragments=()
usage="usage: build.sh --src <dir> --out <dir> [--fragment <file>]... [--jobs N] [--no-build] [--dev-tree] [--engine-lib <file>] [--test-extension | --android-extension]"
while [ $# -gt 0 ]; do
	case $1 in
	--src) src=$2; shift 2 ;;
	--out) out=$2; shift 2 ;;
	--fragment) fragments+=("$2"); shift 2 ;;
	--jobs) jobs=$2; shift 2 ;;
	--no-build) build=0; shift ;;
	--dev-tree) dev_tree=1; shift ;;
	--engine-lib) engine_lib=$2; shift 2 ;;
	--test-extension) test_extension=1; shift ;;
	--android-extension) android_extension=1; shift ;;
	*) echo "build.sh: unknown argument $1" >&2; echo "$usage" >&2; exit 2 ;;
	esac
done
[ -n "$src" ] && [ -n "$out" ] || { echo "$usage" >&2; exit 2; }
[ ${#fragments[@]} -gt 0 ] || fragments=("$kroot/config/common.fragment")
# Each extension defines the build's extension list (van_runtime_extensions)
[ "$test_extension" -eq 0 ] || [ "$android_extension" -eq 0 ] ||
	{ echo "build.sh: --test-extension and --android-extension exclude each other" >&2; exit 2; }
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
want_engine=0 want_runtime=0 freestanding=0
grep -q '^CONFIG_UML_ENGINE=y$' "$out/.config" && want_engine=1
grep -q '^CONFIG_UML_VAN_HOST=y$' "$out/.config" && want_runtime=1
grep -q '^CONFIG_UML_FREESTANDING=y$' "$out/.config" && freestanding=1

if [ "$freestanding" -eq 1 ]; then
	[ -z "$engine_lib" ] || { echo "build.sh: --engine-lib does not apply to the freestanding kernel" >&2; exit 2; }
	host=$out/van-host
	if [ -f "$host/CMakeCache.txt" ] &&
	   ! grep -qxF "CMAKE_HOME_DIRECTORY:INTERNAL=$root" "$host/CMakeCache.txt"; then
		rm -rf "$host"
	fi
	components="engine;devices;runtime" launcher=van-kernel
	targets=()
	[ "$test_extension" -eq 0 ] || { launcher=van-kernel-test; targets=(van-kernel-table-test); }
	[ "$android_extension" -eq 0 ] || components="$components;services"
	echo "build.sh: building the host $launcher in $host"
	timeout 900 cmake -S "$root" -B "$host" -G Ninja -DCMAKE_BUILD_TYPE=Release \
		-DVAN_ENABLE="$components" </dev/null >"$out/van-host.log" 2>&1 ||
		{ tail -n 30 "$out/van-host.log" >&2; exit 1; }
	nice -n 10 timeout 3600 cmake --build "$host" --target "$launcher" ${targets[@]+"${targets[@]}"} \
		-j "$jobs" </dev/null >>"$out/van-host.log" 2>&1 ||
		{ tail -n 30 "$out/van-host.log" >&2; exit 1; }
	cp "$host/runtime/$launcher" "$out/van-kernel.tmp"
	mv -f "$out/van-kernel.tmp" "$out/van-kernel"
	rm -f "$out/van-kernel-table-test"
	for t in ${targets[@]+"${targets[@]}"}; do
		cp "$host/runtime/$t" "$out/$t.tmp"
		mv -f "$out/$t.tmp" "$out/$t"
	done
	kmake -j"$jobs" UML_RUNTIME_INCLUDE="$root/runtime/include" linux
	timeout 900 python3 -I -B "$here/check-freestanding.py" --tools \
		--bridge-header "$root/runtime/include/van/kernel_bridge.h" "$out/linux" </dev/null
	{
		echo "tree $tree"
		[ -z "$dirty" ] || echo "uncommitted changes"
		for f in "${abs_fragments[@]}"; do
			echo "fragment $(sha256sum "$f" | cut -d' ' -f1) $(basename "$f")"
		done
		echo "host $(sha256sum "$out/van-kernel" | cut -d' ' -f1) $launcher"
	} >"$out/build-stamp"
	echo "build.sh: $out/linux (run it with $out/van-kernel)"
	exit 0
fi
host_args=()
host_libs=()
if [ "$want_engine" -eq 1 ] && [ -z "$engine_lib" ] || [ "$want_runtime" -eq 1 ]; then
	eng=$out/van-engine
	# a build tree of another checkout cannot be reused
	if [ -f "$eng/CMakeCache.txt" ] &&
	   ! grep -qxF "CMAKE_HOME_DIRECTORY:INTERNAL=$root" "$eng/CMakeCache.txt"; then
		rm -rf "$eng"
	fi
	components= targets=()
	if [ "$want_engine" -eq 1 ] && [ -z "$engine_lib" ]; then
		components=engine
		targets+=(van_engine)
	fi
	if [ "$want_runtime" -eq 1 ]; then
		components="${components:+$components;}devices;runtime"
		targets+=(van_devices van_runtime)
		[ "$test_extension" -eq 0 ] || targets+=(van_runtime_test_extension)
		if [ "$android_extension" -eq 1 ]; then
			components="$components;services"
			targets+=(van_services van_runtime_android)
		fi
	fi
	echo "build.sh: building ${targets[*]} in $eng"
	# the kernel's code generation: no outline atomics (libgcc
	# helpers), no stack protector (__stack_chk_*), no fortified
	# string functions (__*_chk)
	cflags="-mno-outline-atomics -fno-stack-protector -U_FORTIFY_SOURCE"
	timeout 900 cmake -S "$root" -B "$eng" -G Ninja -DCMAKE_BUILD_TYPE=Release \
		-DVAN_ENABLE="$components" -DCMAKE_C_FLAGS="$cflags" -DCMAKE_CXX_FLAGS="$cflags" \
		</dev/null >"$out/van-engine.log" 2>&1 ||
		{ tail -n 30 "$out/van-engine.log" >&2; exit 1; }
	nice -n 10 timeout 3600 cmake --build "$eng" --target "${targets[@]}" -j "$jobs" \
		</dev/null >>"$out/van-engine.log" 2>&1 ||
		{ tail -n 30 "$out/van-engine.log" >&2; exit 1; }
	[ "$want_engine" -eq 0 ] || [ -n "$engine_lib" ] || engine_lib=$eng/engine/libvan_engine.a
	if [ "$want_runtime" -eq 1 ]; then
		host_libs=("$eng/runtime/libvan_runtime.a")
		[ "$test_extension" -eq 0 ] || host_libs+=("$eng/runtime/libvan_runtime_test_extension.a")
		[ "$android_extension" -eq 0 ] ||
			host_libs+=("$eng/runtime/libvan_runtime_android.a" "$eng/services/libvan_services.a")
		host_libs+=("$eng/devices/libvan_devices.a")
	fi
fi
[ "$want_engine" -eq 0 ] ||
	host_args+=(UML_ENGINE_LIB="$engine_lib" UML_ENGINE_INCLUDE="$root/engine/include")
[ "$want_runtime" -eq 0 ] ||
	host_args+=(UML_RUNTIME_LIBS="${host_libs[*]}" UML_RUNTIME_INCLUDE="$root/runtime/include")
kmake -j"$jobs" "${host_args[@]}" linux
{
	echo "tree $tree"
	[ -z "$dirty" ] || echo "uncommitted changes"
	for f in "${abs_fragments[@]}"; do
		echo "fragment $(sha256sum "$f" | cut -d' ' -f1) $(basename "$f")"
	done
	[ "$want_engine" -eq 0 ] || echo "engine $(sha256sum "$engine_lib" | cut -d' ' -f1)"
	for lib in "${host_libs[@]}"; do
		echo "runtime $(sha256sum "$lib" | cut -d' ' -f1) $(basename "$lib")"
	done
} >"$out/build-stamp"
echo "build.sh: $out/linux"

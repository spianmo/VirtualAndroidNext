#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# The Android boot test (runtime-android-boot-<mode>): boot an installed
# stock image (default API 37.0) with the board kernel, the Android
# extension and the host renderer to sys.boot_completed on an aarch64 Linux
# host (runtime/README.md, Running Android).
#
#   android-boot-test.sh --work <kernel work dir> --image <installed image dir>
#                        --vanimg <vanimg> --gfx <libvan_gfx.so> [--mode engine|ptrace]
#                        [--freestanding [--host-page N] [--vcpus N]]
#                        [--selinux enforcing|permissive] [--timeout S] [--scratch <dir>]
#                        [--hw-timeout-multiplier N] [--vkprobe <file>] [--vulkan] [--gpuprobe <file>]
#   android-boot-test.sh --kernel <freestanding image> --launcher <van-run>
#                        --image <installed image dir> --vanimg <vanimg> --gfx <libvan_gfx>
#                        [--host-page N] [--vcpus N] [--engine-profile <dir> [--profile-root <dir>]]
#                        [--engine-units <page set> [--engine-units-map pinned|state]]
#                        [--low-window] [--selinux enforcing|permissive] [--timeout S] [--scratch <dir>]
#                        [--hw-timeout-multiplier N] [--vkprobe <file>] [--vulkan] [--gpuprobe <file>]
#
# --kernel with --launcher boots a freestanding image built elsewhere (a
# kernel package on macOS, the ELF on Linux) with the runtime's van-run
# (runtime/README.md, Running Android with van-run), engine mode, host
# pages of --host-page (default 16384, the Apple hosts' page, which a Linux
# host then enforces as well); nothing is built, and it runs on macOS (the
# renderer on ANGLE Metal) as on an aarch64 Linux host.
#
# --freestanding boots the freestanding kernel instead (common, android,
# board and freestanding fragments, --android-extension; built in
# <work>/kernel-build/android-freestanding with the runtime's launcher
# beside it), engine mode only, the launcher's host page size --host-page
# (default 16384).
#
# <work> is the kernel boot test's work directory (kernel/README.md):
# kernel-src is made from the series when missing or not the series, and
# the kernel is built in <work>/kernel-build/android-run (common, android,
# board and renderer fragments, --android-extension). The instance is prepared in <scratch>/vm with fresh
# data (skin 720x1280, no boot animation, ro.hw_timeout_multiplier of
# --hw-timeout-multiplier, default 20; 0: none, as the application); the
# renderer runs on Mesa's llvmpipe with host composition off (HWC posts
# frames). The test passes when, within the timeout, sys.boot_completed is
# 1, the runtime logged the guest's QemuMiscPipe boot completion,
# init.svc.surfaceflinger is running, getenforce gives the requested mode,
# the launcher is the resumed activity and was displayed ("Displayed", or
# on API 33 its window drawn and ready for display: a launch joined by a
# second HOME start logs none), the renderer wrote
# a screenshot after that (<scratch>/logs/screen.png), odrefresh found the image's boot class path
# and system_server artifacts up to date (Android 13's compiles only the
# 32-bit boot class path, which the image lacks), the renderer offered read color
# buffer DMA (goldfish_address_space's shared slots) and the guest's
# `screencap -p` (SurfaceFlinger's screenshot, read by the CPU through
# mapper.ranchu's rcReadColorBufferDMA into a shared slot;
# <scratch>/logs/screencap.png) equals, pixel for pixel, the renderer's
# readback of the same screen (its screenshot 4 s after the capture, of a
# screen that had not changed for 4 s before it; a capture that differs
# while the screen changed is taken again, one that differs while it did
# not fails), and logcat has no tombstone of system_server,
# surfaceflinger, the composer, the allocator or screencap; it prints the
# boot time (kernel uptime at sys.boot_completed); logcat has no failed
# check of the vendor interface (VintfObject.verifyWithoutAvb() returning
# non-zero: system_server's "internal problem with your device" dialog);
# fs.verity.require_signatures, where su reads it, is 1 on API 33 (its
# init's lock) and 0 on the later levels; binder's pending_frozen is N on
# API 33 (its profile's binder.pending_frozen=0) and Y on the others.
# The webview stage then (once no bug report runs) requires
# ro.boot.hardware.vulkan empty (the renderer has no Vulkan, so the
# instance names no guest Vulkan driver) and ro.hardware.vulkan empty or,
# on API 33 and 34, whose vendor names its driver itself, ranchu with the
# probe below given, opens Settings' third-party licences
# (`am start -a android.settings.LICENSE`: HTML Viewer, a WebView), and
# requires its "Displayed com.android.htmlviewer" within 20 s, no ANR of
# HTML Viewer or WebView (am_anr) in the 15 s after, and, with --vkprobe
# (a guest build of tests/guest/vkprobe.c; default VAN_TEST_VKPROBE),
# vkEnumerateInstanceVersion answered within 1 s; until HTML Viewer's stop
# WebView's sandboxed renderer started, and logcat has no "Sanity checks
# are failing" (Chromium's seccomp Trap handler, kernel/README.md), no
# death of HTML Viewer or the renderer and no tombstone of either; it reports every check
# that failed (without --vkprobe it says the probe was skipped) and
# leaves HTML Viewer stopped. A hung WebView fails a different leg at
# each multiplier: Android's input ANR comes 5 s times the multiplier
# after it, so the ANR leg sees it within its 15 s only at a multiplier
# of 0 to 2 (HTML Viewer is then displayed all the same), and at the
# default 20 it shows as HTML Viewer not displayed within the 20 s; the
# probe and ro.hardware.vulkan catch it at any multiplier. --vulkan prepares
# the instance with the vulkan launch option (images/README.md: the guest's
# Vulkan driver and its ANGLE as every process's GLES) and then requires,
# instead of an instance without a driver: ro.boot.hardware.vulkan and
# ro.hardware.vulkan ranchu, ro.hardware.egl angle, the runtime's renderer
# line with its Vulkan device, and the guest program of --gpuprobe (a guest
# build of tests/guest/gpuprobe.c; default VAN_TEST_GPUPROBE) passing within
# 120 s: an OpenGL ES 3.1 context for Unreal Engine 4's attribute list
# (EGL_CONTEXT_FLAGS_KHR 0), its compute shader's result, flat shading by
# the last vertex (the provoking vertex: MoltenVK's private Metal API), a Vulkan device
# with its host-visible memory written by the CPU, copied by the GPU and
# read back, and mapped and freed again; and, with the host's video
# decoders (the host_codecs launch option too), an H.264 video decoded by
# the host's decoder and by the guest's software one into buffers that the
# guest's ANGLE draws as a SurfaceTexture's (an external texture): every
# frame of each as sent (gpuprobe video, as root). --gpuprobe without
# --vulkan runs the video alone, decoded by the guest's software decoder
# and drawn by the emulation GLES: every frame as sent. A bug report the guest
# asks for (bugreportd: UwbServiceCore requested one soon after boot while
# nothing answered the UWB HAL's port; any ANR may) redraws the status bar and
# holds SurfaceFlinger for minutes, so the screencap stage waits until no
# bug report is requested or running, before each capture, and takes a
# capture that failed or differed while one began again. The freestanding
# kernel's host must have refused no window call ("van-kernel: refused")
# and reported no stall ("van-kernel: stall", its watchdog: interrupts not
# taken; the kernel locations of the report are resolved with addr2line
# when it can read the image), and every vCPU of --vcpus (default 1, or
# VAN_TEST_VCPUS) ran at boot completion. A guest that does not answer adb twice in
# a row (adb.py failing: a timeout, a refused or closed connection) fails
# the test at once as unresponsive, and a kernel that exits before
# sys.boot_completed fails it at once with the launcher's last line.
#
# With --kernel and --launcher the read-only disks are in host windows
# (the host maps their files; the kernel maps file data from there), which
# the kernel must report for vda; --host-windows off boots without them.
# --working-set <file> gives van-run the boot's working set to read ahead
# and record (default none: every run starts alike). --suspend S then
# stops the kernel process (SIGSTOP) for S seconds once the checks above
# passed, continues it and requires: the guest answers adb within 60 s,
# system_server is the same process, sys.boot_completed is still 1 a
# minute later; in what the logs gained since the stop
# (suspension-check.py), no watchdog kill, ANR or fatal exception of the
# system process (other processes' ANRs are listed), the host's report of
# the suspension, the kernel's first line that it added S to S + 30 s to
# its boot and real-time clocks, at a monotonic time (its log's
# timestamps) less than 30 s after the last one before the stop; the
# guest's boot time grew by at least S, and its real time is within 10 s
# of the host's. --engine-profile <dir> boots with the engine profile
# (engine_profile, runtime/README.md) and requires the host's profile line
# at boot completion and its hot-set file in <dir>, which
# engine/tools/van_hotset.py check accepts, with blocks the kernel named
# by their files; --profile-root <dir> (a guest root of the image, such as
# engine/harness/tools/make_android_sysroot.py makes) checks their words
# against those files too. --engine-units <page set> boots with native
# units for the pages of a page set (engine_units, engine_units_map:
# --engine-units-map, default pinned; macOS and Linux only) and with
# engine_stats, and requires the host's line that it registered a unit for
# every page of the set and none was refused, and its region counters at boot
# completion with units entered. --low-window has van-run place the kernel's
# window below 2^39 as on an iPhone and requires the host's report of a
# user address space that ends there.
set -euo pipefail
export LC_ALL=C
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
usage="usage: android-boot-test.sh (--work <dir> [--mode engine|ptrace] [--freestanding [--host-page N] [--vcpus N]] | --kernel <image> --launcher <van-run> [--host-page N] [--vcpus N] [--host-windows on|off] [--working-set <file>] [--suspend S] [--engine-profile <dir> [--profile-root <dir>]] [--engine-units <page set> [--engine-units-map pinned|state]] [--low-window]) --image <dir> --vanimg <file> --gfx <file> [--selinux enforcing|permissive] [--timeout S] [--scratch <dir>] [--hw-timeout-multiplier N] [--vkprobe <file>] [--vulkan] [--gpuprobe <file>]"
work= image= vanimg= gfx= mode=engine selinux=enforcing timeout_s=1500 scratch=${VAN_TEST_SCRATCH:-}
freestanding=0 host_page=16384 kernel= launcher= host_windows=on working_set=none suspend_s=0 profile_dir=
profile_root= units_file= units_map=pinned low_window=0 hw_timeout_multiplier=20 vkprobe=${VAN_TEST_VKPROBE:-}
vulkan=0 gpuprobe=${VAN_TEST_GPUPROBE:-}
vcpus=${VAN_TEST_VCPUS:-1}
while [ $# -gt 0 ]; do
	case $1 in
	--work) work=$2; shift 2 ;;
	--image) image=$2; shift 2 ;;
	--vanimg) vanimg=$2; shift 2 ;;
	--gfx) gfx=$2; shift 2 ;;
	--mode) mode=$2; shift 2 ;;
	--selinux) selinux=$2; shift 2 ;;
	--timeout) timeout_s=$2; shift 2 ;;
	--scratch) scratch=$2; shift 2 ;;
	--freestanding) freestanding=1; shift ;;
	--host-page) host_page=$2; shift 2 ;;
	--vcpus) vcpus=$2; shift 2 ;;
	--kernel) kernel=$2; shift 2 ;;
	--launcher) launcher=$2; shift 2 ;;
	--host-windows) host_windows=$2; shift 2 ;;
	--working-set) working_set=$2; shift 2 ;;
	--suspend) suspend_s=$2; shift 2 ;;
	--engine-profile) profile_dir=$2; shift 2 ;;
	--engine-units) units_file=$2; shift 2 ;;
	--engine-units-map) units_map=$2; shift 2 ;;
	--profile-root) profile_root=$2; shift 2 ;;
	--low-window) low_window=1; shift ;;
	--hw-timeout-multiplier) hw_timeout_multiplier=$2; shift 2 ;;
	--vkprobe) vkprobe=$2; shift 2 ;;
	--vulkan) vulkan=1; shift ;;
	--gpuprobe) gpuprobe=$2; shift 2 ;;
	*) echo "$usage" >&2; exit 2 ;;
	esac
done
prebuilt=0
if [ -n "$kernel" ] || [ -n "$launcher" ]; then
	[ -n "$kernel" ] && [ -n "$launcher" ] && [ -z "$work" ] && [ "$freestanding" -eq 0 ] ||
		{ echo "$usage" >&2; exit 2; }
	prebuilt=1 freestanding=1
	[ -f "$kernel" ] && [ -x "$launcher" ] ||
		{ echo "android-boot-test: no kernel at $kernel or launcher at $launcher" >&2; exit 2; }
	kernel=$(cd "$(dirname "$kernel")" && pwd)/$(basename "$kernel")
	launcher=$(cd "$(dirname "$launcher")" && pwd)/$(basename "$launcher")
	# macOS has no timeout(1): the repository's (GNU interface)
	command -v timeout >/dev/null 2>&1 || PATH=$root/tools/dev:$PATH
else
	[ -n "$work" ] || { echo "$usage" >&2; exit 2; }
fi
[ -n "$image" ] && [ -n "$vanimg" ] && [ -n "$gfx" ] && [ -n "$scratch" ] ||
	{ echo "$usage" >&2; exit 2; }
case $mode in engine|ptrace) ;; *) echo "$usage" >&2; exit 2 ;; esac
[ "$freestanding" -eq 0 ] || [ "$mode" = engine ] || { echo "$usage" >&2; exit 2; }
case $host_page in ''|*[!0-9]*) echo "$usage" >&2; exit 2 ;; esac
case $vcpus in ''|*[!0-9]*|0) echo "$usage" >&2; exit 2 ;; esac
[ "$vcpus" -eq 1 ] || [ "$freestanding" -eq 1 ] || [ "$prebuilt" -eq 1 ] ||
	{ echo "android-boot-test: --vcpus needs the freestanding kernel" >&2; exit 2; }
case $selinux in enforcing|permissive) ;; *) echo "$usage" >&2; exit 2 ;; esac
case $timeout_s in ''|*[!0-9]*) echo "$usage" >&2; exit 2 ;; esac
case $suspend_s in ''|*[!0-9]*) echo "$usage" >&2; exit 2 ;; esac
case $host_windows in on|off) ;; *) echo "$usage" >&2; exit 2 ;; esac
case $hw_timeout_multiplier in ''|*[!0-9]*) echo "$usage" >&2; exit 2 ;; esac
case $units_map in pinned|state) ;; *) echo "$usage" >&2; exit 2 ;; esac
[ -z "$units_file" ] || [ -f "$units_file" ] || { echo "android-boot-test: no page set at $units_file" >&2; exit 2; }
[ -z "$vkprobe" ] || [ -f "$vkprobe" ] || { echo "android-boot-test: no guest probe at $vkprobe" >&2; exit 2; }
[ "$vulkan" -eq 0 ] || [ -n "$gpuprobe" ] ||
	{ echo "android-boot-test: --vulkan needs --gpuprobe <guest build of tests/guest/gpuprobe.c>" >&2; exit 2; }
[ -z "$gpuprobe" ] || [ -f "$gpuprobe" ] || { echo "android-boot-test: no guest probe at $gpuprobe" >&2; exit 2; }
[ "$prebuilt" -eq 1 ] || { [ "$suspend_s" -eq 0 ] && [ "$host_windows" = on ] && [ "$working_set" = none ] &&
	[ -z "$profile_dir" ] && [ -z "$units_file" ] && [ "$low_window" -eq 0 ]; } ||
	{ echo "android-boot-test: --suspend, --host-windows, --working-set, --engine-profile, --engine-units and --low-window need --kernel and --launcher" >&2; exit 2; }
case $(uname -s)/$(uname -m) in
Linux/aarch64) ;;
Darwin/arm64) [ "$prebuilt" -eq 1 ] || { echo "android-boot-test: on macOS only with --kernel and --launcher" >&2; exit 2; } ;;
*) echo "android-boot-test: needs an aarch64 Linux host or an arm64 Mac" >&2; exit 2 ;;
esac
[ -x "$vanimg" ] && [ -f "$gfx" ] || { echo "android-boot-test: no vanimg at $vanimg or renderer at $gfx" >&2; exit 2; }
mkdir -p "$scratch"
# physical: van-run names the option file by its real path
scratch=$(cd "$scratch" && pwd -P)

launch=()
# kimage: the kernel ELF the stall report's locations are in (none for the
# Linux-host kernel, which has no watchdog)
kimage=
if [ "$prebuilt" -eq 1 ]; then
	# van-run's kernel process: its own executable (on Linux /proc/self/exe)
	# with this first argument
	runner_cmd=--kernel-process
	kimage=$kernel
else
mkdir -p "$work"
work=$(cd "$work" && pwd)
# The kernel, from the series
ksrc=$work/kernel-src
want_tree=$(sed -n 's/^# Final tree: //p' "$root/kernel/patches/series.tsv")
if [ -d "$ksrc/.git" ]; then
	tree=$(timeout 300 git -C "$ksrc" rev-parse 'HEAD^{tree}' </dev/null || true)
	dirty=$(timeout 300 git -C "$ksrc" status --porcelain </dev/null || echo unknown)
	if [ "$tree" != "$want_tree" ] || [ -n "$dirty" ]; then
		"$root/kernel/scripts/prepare-source.sh" --work "$work" --force
	fi
else
	"$root/kernel/scripts/prepare-source.sh" --work "$work"
fi
if [ "$freestanding" -eq 1 ]; then
	kout=$work/kernel-build/android-freestanding
	"$root/kernel/scripts/build.sh" --src "$ksrc" --out "$kout" \
		--fragment "$root/kernel/config/common.fragment" --fragment "$root/kernel/config/android.fragment" \
		--fragment "$root/kernel/config/board.fragment" --fragment "$root/kernel/config/freestanding.fragment" \
		--android-extension
	launch=(--launcher "$kout/van-kernel" --host-page "$host_page" --vcpus "$vcpus")
	runner_cmd="^$kout/van-kernel"
	kimage=$kout/linux
else
	kout=$work/kernel-build/android-run
	"$root/kernel/scripts/build.sh" --src "$ksrc" --out "$kout" \
		--fragment "$root/kernel/config/common.fragment" --fragment "$root/kernel/config/android.fragment" \
		--fragment "$root/kernel/config/board.fragment" --fragment "$root/kernel/config/renderer.fragment" \
		--android-extension
	runner_cmd="^$kout/linux"
fi
fi

# The instance, with fresh data
vm=$scratch/vm logs=$scratch/logs
rm -rf "$logs"
multiplier=()
[ "$hw_timeout_multiplier" -eq 0 ] || multiplier=(--hw-timeout-multiplier "$hw_timeout_multiplier")
launch_options=()
# --vulkan: with the host's video decoders too (as the app where the
# iPhone decodes H.264 and HEVC in hardware), for the video probe
[ "$vulkan" -eq 0 ] || launch_options=(--vulkan --host-codecs)
timeout 600 "$vanimg" prepare "$image" --out "$vm" --skin 720x1280 --no-boot-anim \
	${multiplier[@]+"${multiplier[@]}"} ${launch_options[@]+"${launch_options[@]}"} --selinux "$selinux" --reset-data \
	</dev/null >"$scratch/prepare.log"

exts=(--extensions android --ext "android.gfx=$gfx" --ext "android.gfx_features=HostComposition:disabled"
      --ext "android.screenshot=$logs/screen.png" --ext android.screenshot_period=1)
if [ "$prebuilt" -eq 1 ]; then
	exts+=(--working-set "$working_set")
	[ "$host_windows" = on ] || exts+=(--option host_windows=false)
	[ "$low_window" -eq 0 ] || exts+=(--low-window)
	if [ -n "$profile_dir" ]; then
		mkdir -p "$profile_dir"
		profile_dir=$(cd "$profile_dir" && pwd -P)
		rm -f "$profile_dir"/boot.*.hotset "$profile_dir"/exit.*.hotset
		exts+=(--option "engine_profile=$profile_dir")
	fi
	if [ -n "$units_file" ]; then
		units_file=$(cd "$(dirname "$units_file")" && pwd -P)/$(basename "$units_file")
		exts+=(--option "engine_units=$units_file" --option "engine_units_map=$units_map")
		[ -n "$profile_dir" ] || exts+=(--option engine_stats=true)
	fi
fi
start=$(date +%s)
if [ "$(uname -s)" = Darwin ]; then
	# the renderer on ANGLE Metal, beside it in the gfxstream prefix
	"$launcher" --kernel "$kernel" --vm "$vm" --logs "$logs" --timeout "$timeout_s" --host-page "$host_page" \
		--vcpus "$vcpus" \
		"${exts[@]}" </dev/null >"$scratch/run-android.out" 2>&1 &
else
	mesa=/usr/share/glvnd/egl_vendor.d/50_mesa.json
	[ -f "$mesa" ] || { echo "android-boot-test: no Mesa EGL vendor file ($mesa)" >&2; exit 2; }
	if [ "$prebuilt" -eq 1 ]; then
		__EGL_VENDOR_LIBRARY_FILENAMES=$mesa "$launcher" --kernel "$kernel" --vm "$vm" --logs "$logs" \
			--timeout "$timeout_s" --host-page "$host_page" --vcpus "$vcpus" "${exts[@]}" \
			</dev/null >"$scratch/run-android.out" 2>&1 &
	else
		__EGL_VENDOR_LIBRARY_FILENAMES=$mesa "$root/runtime/scripts/run-android.sh" --kernel "$kout/linux" \
			--vm "$vm" --logs "$logs" --mode "$mode" --timeout "$timeout_s" "${exts[@]}" \
			${launch[@]+"${launch[@]}"} >"$scratch/run-android.out" 2>&1 &
	fi
fi
runner=$!
stop_kernel() {
	kill -TERM "$runner" 2>/dev/null || true
	pkill -TERM -f -- "$runner_cmd .*vanrt=$logs/vanrt.conf" 2>/dev/null || true
	wait "$runner" 2>/dev/null || true
}
trap stop_kernel EXIT

# A shell command in the guest: its output. adb.py failing twice in a row
# (5 s apart) prints nothing and records the guest as unresponsive (the
# callers run in subshells: a file), which responsive and fail report.
unresponsive=$scratch/unresponsive
rm -f "$unresponsive"
adb() {
	local try out
	for try in 1 2; do
		if out=$(timeout 60 python3 -I -B "$root/runtime/scripts/adb.py" --runtime-log "$logs/runtime.log" \
			--timeout 30 shell "$1" </dev/null 2>"$scratch/adb.err"); then
			# in a subshell of its own: a reader that stops early (grep
			# -q) ends the write with SIGPIPE or EPIPE, which must not
			# end this function's subshell or fail it under set -e
			(printf '%s' "$out") 2>/dev/null || true
			return 0
		fi
		[ "$try" -eq 2 ] || sleep 5
	done
	echo "adb shell '$1': $(tr '\n' ' ' <"$scratch/adb.err")" >"$unresponsive"
}
# The watchdog's stall reports of the freestanding kernel's host, with
# their kernel locations resolved when addr2line reads the image (an ELF)
show_stalls() {
	local lines a
	lines=$(grep -h '^van-kernel: stall' "$logs"/*.log "$scratch/run-android.out" 2>/dev/null || true)
	[ -n "$lines" ] || return 0
	printf '%s\n' "$lines" >&2
	if [ -n "$kimage" ] && command -v addr2line >/dev/null 2>&1 &&
		[ "$(head -c 4 "$kimage" | od -An -c | tr -d ' ')" = '177ELF' ]; then
		echo "android-boot-test: kernel locations of the stall report:" >&2
		for a in $(printf '%s\n' "$lines" | grep -o 'kernel+0x[0-9a-f]*' | sort -u | sed 's/^kernel+//'); do
			echo "  kernel+$a $(addr2line -f -i -e "$kimage" "$a" </dev/null | paste -sd ' ' -)" >&2
		done
	fi
}
fail() {
	if [ -s "$unresponsive" ]; then
		echo "android-boot-test: FAIL: the guest is unresponsive: $(cat "$unresponsive") (at: $*)" >&2
	else
		echo "android-boot-test: FAIL: $*" >&2
	fi
	show_stalls
	tail -n 20 "$logs/console.log" >&2 || true
	exit 1
}
# Fails at once when adb found the guest unresponsive
responsive() {
	[ ! -s "$unresponsive" ] || fail "waiting for the guest"
}
deadline=$((start + timeout_s))
until grep -q '^van-rt: adb: listening on ' "$logs/runtime.log" 2>/dev/null; do
	kill -0 "$runner" 2>/dev/null || fail "the kernel exited: $(cat "$scratch/run-android.out")"
	[ "$(date +%s)" -lt "$deadline" ] || fail "no adb forward"
	sleep 1
done
left=$((deadline - $(date +%s)))
# the wait ends early when the kernel exits (a crash: nothing answers adb)
timeout $((left + 60)) python3 -I -B "$root/runtime/scripts/adb.py" --runtime-log "$logs/runtime.log" \
	--timeout "$left" wait-boot --interval 10 </dev/null &
booting=$!
while kill -0 "$booting" 2>/dev/null; do
	if ! kill -0 "$runner" 2>/dev/null; then
		# adb.py, then its timeout (the macOS one does not pass the
		# signal on)
		pkill -TERM -P "$booting" 2>/dev/null || true
		kill -TERM "$booting" 2>/dev/null || true
		wait "$booting" 2>/dev/null || true
		fail "the kernel exited before sys.boot_completed: $(tail -n 1 "$scratch/run-android.out")"
	fi
	sleep 1
done
wait "$booting" || fail "sys.boot_completed is not 1"
uptime=$(sed -n 's/^\[ *\([0-9.]*\)\] init: processing action (sys.boot_completed=1).*/\1/p' "$logs/console.log" | head -n 1)
kind=$mode
[ "$freestanding" -eq 0 ] || kind="$mode, freestanding, host page $host_page, $vcpus vCPUs"
[ "$prebuilt" -eq 0 ] || kind="$mode, freestanding, host page $host_page ($(uname -s) page $(getconf PAGESIZE)), $vcpus vCPUs, van-run"
echo "android-boot-test: sys.boot_completed=1 at ${uptime:-?} s of kernel uptime, $(( $(date +%s) - start )) s after launch ($kind, $selinux)"

# The launcher, a frame, the boot-completed report
until adb 'dumpsys activity activities' | grep -q 'topResumedActivity=.*com.android.launcher3/' &&
      grep -q '^van-rt: android: guest boot completed' "$logs/runtime.log" &&
      grep -q '^van-rt: android: screenshot ' "$logs/runtime.log"; do
	responsive
	[ "$(date +%s)" -lt "$deadline" ] || fail "no launcher, boot-completed report or screenshot"
	sleep 10
done
# A frame drawn after the launcher's first draw (ActivityTaskManager's
# "Displayed"), once the screen has settled: the screenshot is rewritten
# only when the frame changes, so the last one is the screen as it is.
# A launch that a second HOME start joins before its first draw (Android
# 13 starts HOME twice within a second, at times) logs no "Displayed": on
# API 33 the launcher's window drawn and ready for display then counts as
# its draw.
launcher_drawn() {
	[ "$(adb 'getprop ro.build.version.sdk' | tr -d '\r\n')" = 33 ] || return 1
	adb 'dumpsys window windows' | tr -d '\r' | awk '
		/^  Window #/ { w = /com\.android\.launcher3\/[^ ]*Launcher\}/ }
		w && /isReadyForDisplay\(\)=true/ { r = 1 }
		w && /mDrawState=HAS_DRAWN/ { d = 1 }
		END { exit !(r && d) }'
}
until grep -aq 'ActivityTaskManager: Displayed com.android.launcher3/' "$logs/logcat.log" || launcher_drawn; do
	responsive
	[ "$(date +%s)" -lt "$deadline" ] || fail "the launcher was never displayed"
	sleep 5
done
shots=$(grep -c '^van-rt: android: screenshot ' "$logs/runtime.log")
sleep 30
until [ "$(grep -c '^van-rt: android: screenshot ' "$logs/runtime.log")" -gt "$shots" ]; do
	[ "$(date +%s)" -lt "$deadline" ] || fail "no frame after the launcher was displayed"
	sleep 5
done
[ "$(adb 'getprop init.svc.surfaceflinger' | tr -d '\r\n')" = running ] || fail "surfaceflinger is not running"
want=Enforcing
[ "$selinux" = enforcing ] || want=Permissive
[ "$(adb getenforce | tr -d '\r\n')" = "$want" ] || fail "getenforce is not $want"
# no "internal problem with your device" dialog: the framework found the
# vendor interface compatible (libvintf; API 33 and 34 boot with a
# -mainline release for it, kernel/README.md)
vintf=$(grep -a -m 1 -o 'VintfObject.verifyWithoutAvb() returns [1-9].*' "$logs/logcat.log" || true)
[ -z "$vintf" ] || fail "the framework found the vendor interface incompatible: ${vintf:0:300}"
# odrefresh: the image's boot class path and system_server artifacts up to
# date. Android 13's says so only of what it compiles: there, only the 32-bit
# boot class path (arm) that its zygote64_32 asks for and the 64-bit-only
# image does not ship
# the guest's level (the checks of the older levels here and in the webview stage)
sdk=$(adb 'getprop ro.build.version.sdk' | tr -d '\r\n')
if [ "$sdk" = 33 ]; then
	compiled=$(grep -a -o 'odrefresh: Compiling [a-z_ ]*([a-z0-9]*)\|odrefresh: Compiling system_server' \
		"$logs/logcat.log" | sort -u | tr '\n' '|' || true)
	grep -aq "odrefresh: Incomplete boot classpath artifacts on /system. Missing file: '/system/framework/arm/boot.oat'" \
		"$logs/logcat.log" && [ "$compiled" = "odrefresh: Compiling boot classpath (arm)|" ] ||
		fail "odrefresh compiled more than the 32-bit boot class path: ${compiled:-nothing}"
else
	grep -aq 'odrefresh: Boot images on /system OK' "$logs/logcat.log" &&
		grep -aq 'odrefresh: system_server artifacts on /system OK' "$logs/logcat.log" ||
		fail "odrefresh did not find the image's artifacts up to date"
fi
# binder (kernel/README.md): API 33's profile makes a oneway call to a
# frozen process complete as before Linux 6.7 (binder.pending_frozen=0)
f=/sys/module/binder/parameters/pending_frozen
frozen=$(adb "cat $f 2>/dev/null || su 0 cat $f 2>/dev/null; true" | tr -d '\r\n')
want_frozen=Y
[ "$sdk" != 33 ] || want_frozen=N
[ "$frozen" = "$want_frozen" ] || fail "binder's pending_frozen is '$frozen' on API $sdk, not $want_frozen"
echo "android-boot-test: binder.pending_frozen $frozen (API $sdk)"
# fs-verity (kernel/README.md): Android 13's and 14's init locks the
# .fs-verity keyring after odsign (fsverity_init --lock), which on 13
# also sets fs.verity.require_signatures to 1, as on a stock kernel; the
# later levels leave the kernel's 0. Read as root where the image has su.
verity=$(adb 'su 0 cat /proc/sys/fs/verity/require_signatures 2>/dev/null; true' | tr -d '\r\n')
case $sdk in 33) want_verity=1 ;; *) want_verity=0 ;; esac
if [ -n "$verity" ]; then
	[ "$verity" = "$want_verity" ] ||
		fail "fs.verity.require_signatures is $verity on API $sdk, not $want_verity"
	echo "android-boot-test: fs.verity.require_signatures $verity (API $sdk)"
else
	echo "android-boot-test: fs.verity.require_signatures not read (no su on this image)"
fi

# screencap: a CPU read of a GPU buffer, the renderer writing the guest's
# shared slot in place, against the renderer's own readback of the screen
grep -q '^van-rt: android: renderer .*read color buffer DMA on' "$logs/runtime.log" ||
	fail "the renderer did not offer read color buffer DMA"
# The renderer's screenshot is rewritten within a second of a change.
shots() { grep -c '^van-rt: android: screenshot ' "$logs/runtime.log"; }
# Bug reports: requested (ActivityManager), started and ended (init's
# bugreportd service, which runs dumpstate)
bugreports() {
	local requested started ended
	requested=$(grep -ac 'ActivityManager: bugreport[a-z]* requested by' "$logs/logcat.log" || true)
	started=$(grep -ac "init    : ... started service 'bugreportd'" "$logs/logcat.log" || true)
	ended=$(grep -ac "init    : Service 'bugreportd' (pid [0-9]*) exited" "$logs/logcat.log" || true)
	echo "$requested $started $ended"
}
# Waits (to the deadline) until no bug report runs and none was requested
# without starting in the last 60 s
wait_bugreports() {
	local t0 since= r s e state
	t0=$(date +%s)
	while :; do
		read -r r s e <<<"$(bugreports)"
		state=$(adb 'getprop init.svc.bugreportd' | tr -d '\r\n')
		responsive
		if [ "$state" = running ] || [ "$state" = restarting ] || [ "$s" -gt "$e" ]; then
			since=
		elif [ "$r" -gt "$s" ]; then
			# requested, not started yet: bugreportd starts within seconds
			since=${since:-$(date +%s)}
			[ $(($(date +%s) - since)) -lt 60 ] || break
		else
			break
		fi
		[ "$(date +%s)" -lt "$deadline" ] || fail "a bug report was still running or pending at the deadline"
		sleep 10
	done
	[ $(($(date +%s) - t0)) -lt 10 ] ||
		echo "android-boot-test: waited $(($(date +%s) - t0)) s for the guest's bug report (bugreportd) to end"
}
captured=0
for attempt in 1 2 3 4 5 6 7 8; do
	[ "$(date +%s)" -lt "$deadline" ] || break
	wait_bugreports
	before=$(bugreports)
	n=$(shots)
	sleep 4
	[ "$(shots)" -eq "$n" ] || continue
	if ! timeout 150 python3 -I -B "$root/runtime/scripts/adb.py" --runtime-log "$logs/runtime.log" \
		--timeout 120 shell 'screencap -p' </dev/null >"$logs/screencap.png" 2>"$scratch/screencap.err"; then
		[ "$(bugreports)" != "$before" ] || fail "screencap: $(cat "$scratch/screencap.err")"
		echo "android-boot-test: a bug report began during screencap $attempt, which failed: $(cat "$scratch/screencap.err")"
		continue
	fi
	sleep 4
	cp "$logs/screen.png" "$logs/screen-at-screencap.png"
	if python3 -I -B "$here/png-compare.py" "$logs/screencap.png" "$logs/screen-at-screencap.png"; then
		captured=1
		break
	fi
	if [ "$(bugreports)" != "$before" ]; then
		echo "android-boot-test: a bug report began during screencap $attempt"
		continue
	fi
	[ "$(shots)" -ne "$n" ] || fail "screencap differs from the renderer's readback of a screen that did not change"
	echo "android-boot-test: the screen changed during screencap $attempt"
done
[ "$captured" -eq 1 ] || fail "no screencap matched the renderer's readback (the screen kept changing)"
if grep -a 'F DEBUG   : Cmdline: ' "$logs/logcat.log" |
	grep -E 'system_server|surfaceflinger|composer|allocator|screencap' >&2; then
	fail "tombstones of system_server, surfaceflinger, the composer, the allocator or screencap"
fi
# The read-only disks in host windows: the system disk's DAX device
if [ "$prebuilt" -eq 1 ] && [ "$host_windows" = on ]; then
	grep -q '^van-rt: disk vda: host window at ' "$logs/runtime.log" || fail "no host window of vda"
	grep -aq '\[vda\] host window .*: DAX device' "$logs/kernel.log" "$logs/console.log" ||
		fail "the kernel has no DAX device for vda's host window"
fi

# WebView: Settings' third-party licences are an HTML Viewer activity, a
# WebView. The guest's Vulkan driver (ro.hardware.vulkan) would send its
# first call to a renderer without Vulkan and wait forever (WebView's GPU
# thread at startup, then an ANR of the app); images/README.md. Its
# renderer runs in Chromium's seccomp sandbox, whose Trap handler checks
# the SIGSYS it gets ("Sanity checks are failing after receiving SIGSYS"
# when the signal's address is not the system call's: kernel/README.md):
# until the app is stopped, the renderer starts, neither it nor HTML
# Viewer dies and no tombstone of either is written.
webview=()
# a bug report holds SurfaceFlinger: none may run while the app starts
wait_bugreports
vk=$(adb 'getprop ro.hardware.vulkan' | tr -d '\r\n')
bootvk=$(adb 'getprop ro.boot.hardware.vulkan' | tr -d '\r\n')
responsive
# the instance names no driver; the one the image's vendor names itself
# on API 33 and 34 (their build.prop: ranchu) must answer the probe, and
# no other level may name one; with --vulkan the instance's driver, on the
# renderer's Vulkan, and the guest's ANGLE as its EGL
if [ "$vulkan" -eq 1 ]; then
	egl=$(adb 'getprop ro.hardware.egl' | tr -d '\r\n')
	[ "$bootvk:$vk:$egl" = ranchu:ranchu:angle ] ||
		webview+=("--vulkan: ro.boot.hardware.vulkan '$bootvk', ro.hardware.vulkan '$vk', ro.hardware.egl '$egl'")
	grep -a -q -E '^van-rt: android: renderer .*, Vulkan [^,]+$' "$logs/runtime.log" &&
		! grep -a -q -E '^van-rt: android: renderer .*, Vulkan off$' "$logs/runtime.log" ||
		webview+=("--vulkan: the runtime's renderer line names no Vulkan device")
elif [ -n "$bootvk" ]; then
	webview+=("the instance names a Vulkan driver: ro.boot.hardware.vulkan is '$bootvk'")
fi
if [ -n "$vk" ] && [ "$vulkan" -eq 0 ]; then
	case $sdk:$vk in
	33:ranchu|34:ranchu)
		[ -n "$vkprobe" ] || webview+=("ro.hardware.vulkan is the image's '$vk': its driver needs the probe (--vkprobe)") ;;
	*)	webview+=("ro.hardware.vulkan is '$vk', not empty (API $sdk)") ;;
	esac
fi
from=$(wc -c <"$logs/logcat.log")
adb 'am start -a android.settings.LICENSE' >/dev/null
responsive
t0=$(date +%s)
displayed=
while :; do
	displayed=$(tail -c +$((from + 1)) "$logs/logcat.log" |
		grep -a -m 1 -o 'ActivityTaskManager: Displayed com\.android\.htmlviewer/.*' || true)
	[ -z "$displayed" ] && [ $(($(date +%s) - t0)) -lt 20 ] || break
	sleep 1
done
[ -n "$displayed" ] || webview+=("HTML Viewer was not displayed within 20 s of am start")
sleep 15
anrs=$(adb 'logcat -d -b events -s am_anr' | grep -a -E 'com\.android\.(htmlviewer|webview)' | tr -d '\r' || true)
responsive
[ -z "$anrs" ] || webview+=("an ANR within 15 s: $(printf '%s\n' "$anrs" | sed -n 1p)")
probe="skipped (no --vkprobe)"
if [ -n "$vkprobe" ]; then
	if ! err=$(timeout 90 python3 -I -B "$root/runtime/scripts/adb.py" --runtime-log "$logs/runtime.log" \
		--timeout 60 push "$vkprobe" /data/local/tmp/vkprobe </dev/null 2>&1); then
		webview+=("the guest probe was not copied: $err")
	else
		probe=$(adb '/data/local/tmp/vkprobe' | tr -d '\r' | sed -n 1p)
		responsive
		took=$(printf '%s\n' "$probe" | sed -n 's/^vkprobe: vkEnumerateInstanceVersion = 0, .*, \([0-9.]*\) s$/\1/p')
		[ -n "$took" ] && awk -v t="$took" 'BEGIN { exit !(t < 1) }' ||
			webview+=("vkEnumerateInstanceVersion did not answer within 1 s: ${probe:-no output}")
	fi
fi
# A video drawn as a SurfaceTexture's (gpuprobe video) by each decoder
# given: every frame as sent. As root (su): the goldfish decoder's service
# may not share memory with a shell process. Sets drawn to the count of
# decoders whose video was.
video_probe() {
	local decoder out why
	drawn=0
	for decoder in "$@"; do
		out=$scratch/video-$decoder.txt
		timeout 240 python3 -I -B "$root/runtime/scripts/adb.py" --runtime-log "$logs/runtime.log" --timeout 220 \
			shell "su 0 timeout 200 /data/local/tmp/gpuprobe video $decoder >/data/local/tmp/video.txt 2>&1; echo \"status \$?\"; cat /data/local/tmp/video.txt" \
			</dev/null | tr -d '\r' >"$out" || true
		responsive
		if grep -q '^status 0$' "$out" && grep -q "^gpuprobe: video: decoder $decoder " "$out" &&
			grep -q '^gpuprobe: video: 24 frames drawn through an external texture, each as sent$' "$out"; then
			drawn=$((drawn + 1))
		else
			# the probe's first failure, else its status line (a probe
			# killed or never run prints no FAIL or HANG line)
			why=$(grep -E 'FAIL|HANG' "$out" | head -n 1 || true)
			[ -n "$why" ] || why=$(grep -E '^status ' "$out" | head -n 1 || true)
			webview+=("the video of $decoder was not drawn as sent: ${why:-no output} ($out)")
		fi
	done
}
gpu="skipped (no --vulkan)"
[ -z "$gpuprobe" ] || [ "$vulkan" -eq 1 ] || gpu="skipped (no --vulkan; the video alone)"
if [ -n "$gpuprobe" ]; then
	if ! err=$(timeout 90 python3 -I -B "$root/runtime/scripts/adb.py" --runtime-log "$logs/runtime.log" \
		--timeout 60 push "$gpuprobe" /data/local/tmp/gpuprobe </dev/null 2>&1); then
		webview+=("the GPU probe was not copied: $err")
	elif [ "$vulkan" -eq 0 ]; then
		# The emulation GLES (no --vulkan, no host decoders): the guest's
		# software decoder
		video_probe c2.android.avc.decoder
		gpu="$gpu, a video drawn as sent from $drawn of 1 decoder"
	else
		# its output in a file, its status last (adb.py's shell gives no status)
		timeout 200 python3 -I -B "$root/runtime/scripts/adb.py" --runtime-log "$logs/runtime.log" --timeout 180 \
			shell 'timeout 120 /data/local/tmp/gpuprobe >/data/local/tmp/gpuprobe.txt 2>&1; echo "status $?"; cat /data/local/tmp/gpuprobe.txt' \
			</dev/null | tr -d '\r' >"$scratch/gpuprobe.txt" || true
		responsive
		for want in '^status 0$' '^gpuprobe: context khr3\.1\+flags0: OpenGL ES 3\.1 ' \
			'^gpuprobe: context khr3\.1\+flags0: compute ok' '^gpuprobe: context khr3\.1\+flags0: flat shading ok' \
			'^gpuprobe: vulkan device 0 create: 0$' \
			'^gpuprobe: vulkan memory: GPU copy and fill of 1 MiB read back ok$' \
			'^gpuprobe: vulkan memory: 64 MiB mapped, written and freed 8 times$' \
			'^gpuprobe: vulkan memory: 16 allocations each of 1 B to 68 KiB mapped and kept apart$'; do
			grep -q -E "$want" "$scratch/gpuprobe.txt" || webview+=("the GPU probe gave no line $want ($scratch/gpuprobe.txt)")
		done
		! grep -E 'FAIL|HANG' "$scratch/gpuprobe.txt" >&2 || webview+=("the GPU probe failed ($scratch/gpuprobe.txt)")
		gpu=$(sed -n 's/^gpuprobe: context khr3\.1+flags0: \([^|]*\)|.*/\1/p' "$scratch/gpuprobe.txt" | head -n 1)
		gpu="${gpu:-?}, $(sed -n 's/^gpuprobe: vulkan device 0: \([^|]*\)| api \([0-9.]*\).*/\1Vulkan \2/p' \
			"$scratch/gpuprobe.txt" | head -n 1)"
		# The video drawn by the guest's ANGLE on Vulkan, decoded by the
		# host's decoder and by the guest's software one
		video_probe c2.goldfish.h264.decoder c2.android.avc.decoder
		gpu="$gpu, a video drawn as sent from $drawn of 2 decoders"
	fi
fi
# the logcat of the app's run, before its stop (a file: grep -q's early
# exit must not end a writer)
tail -c +$((from + 1)) "$logs/logcat.log" | tr -d '\r' >"$scratch/webview-logcat.txt"
renderer='com\.(google\.)?android\.webview:sandboxed_process'
grep -a -q -E "ActivityManager: Start proc [0-9]+:$renderer" "$scratch/webview-logcat.txt" ||
	webview+=("WebView's sandboxed renderer did not start")
bad=$(grep -a -E "Sanity checks are failing|ActivityManager: Process (com\.android\.htmlviewer|$renderer)[^ ]* \(pid [0-9]+\) has died|F DEBUG   : Cmdline: .*(htmlviewer|webview|sandboxed_process)" \
	"$scratch/webview-logcat.txt" | sed -n 1,3p || true)
[ -z "$bad" ] || webview+=("the renderer or HTML Viewer failed: $(printf '%s' "$bad" | tr '\n' '|')")
adb 'am force-stop com.android.htmlviewer; am force-stop com.android.settings' >/dev/null
responsive
if [ ${#webview[@]} -gt 0 ]; then
	printf 'android-boot-test: webview: %s\n' "${webview[@]}" >&2
	fail "webview: ${#webview[@]} of the checks failed"
fi
vk_said="ro.hardware.vulkan empty"
[ -z "$vk" ] || vk_said="ro.hardware.vulkan the image's $vk"
echo "android-boot-test: webview: $vk_said, ${displayed#ActivityTaskManager: }, no ANR in 15 s," \
	"the sandboxed renderer started, no SIGSYS sanity failure, death or tombstone of it or HTML Viewer" \
	"(multiplier $hw_timeout_multiplier: the input ANR would come after $((5 * (hw_timeout_multiplier > 0 ? hw_timeout_multiplier : 1))) s);" \
	"vkprobe: ${probe#vkprobe: }; gpuprobe: $gpu"

# A suspension of the kernel process (an iOS application in the
# background): the guest's monotonic clock (and the kernel log's
# timestamps, which follow it) leaves it out, its boot and real-time clocks
# gain it
if [ "$suspend_s" -gt 0 ]; then
	kpid=$(pgrep -f -- "$runner_cmd .*vanrt=$logs/vanrt.conf" | head -n 1 || true)
	[ -n "$kpid" ] || fail "no kernel process to suspend"
	ss_before=$(adb 'pidof system_server' | tr -d '\r\n')
	up_before=$(adb 'cut -d " " -f 1 /proc/uptime' | tr -d '\r\n')
	responsive
	[ -n "$ss_before" ] && [ -n "$up_before" ] || fail "no system_server or uptime before the suspension"
	# what the logs hold before the stop: the checks read what follows
	log_at=$(wc -c <"$logs/logcat.log")
	klog_at=$(wc -c <"$logs/kernel.log")
	t0=$(date +%s)
	kill -STOP "$kpid"
	# the kernel log's last timestamp before the stop (monotonic)
	mono_before=$(sed -n 's/^\[ *\([0-9]*\)\.[0-9]*\].*/\1/p' "$logs/kernel.log" | tail -n 1)
	echo "android-boot-test: kernel process $kpid stopped for $suspend_s s (guest boot time $up_before s, kernel log at $mono_before s)"
	sleep "$suspend_s"
	kill -CONT "$kpid"
	resumed=$(date +%s)
	# answers again
	until [ "$(adb 'getprop sys.boot_completed' | tr -d '\r\n')" = 1 ]; do
		rm -f "$unresponsive"
		[ $(($(date +%s) - resumed)) -lt 60 ] || fail "the guest did not answer within 60 s of the resume"
		sleep 2
	done
	# a minute running: Android's watchdog checks every 30 s (or less
	# with the timeout multiplier), the ANR timers fire within seconds
	sleep 60
	ss_after=$(adb 'pidof system_server' | tr -d '\r\n')
	up_after=$(adb 'cut -d " " -f 1 /proc/uptime' | tr -d '\r\n')
	guest_now=$(adb 'date +%s' | tr -d '\r\n')
	host_now=$(date +%s)
	responsive
	[ "$ss_after" = "$ss_before" ] || fail "system_server is another process after the suspension ($ss_before, now $ss_after)"
	[ "$(adb 'getprop sys.boot_completed' | tr -d '\r\n')" = 1 ] || fail "sys.boot_completed is not 1 after the suspension"
	ran=$(($(date +%s) - t0 - suspend_s))
	# the logs since the stop: no watchdog kill, fatal exception or ANR of
	# the system process; the host's report, the kernel's line that it
	# added the suspension (its timestamp, monotonic, and the time added)
	[ -n "$mono_before" ] || fail "no kernel log timestamp before the suspension"
	if ! checked=$(python3 -I -B "$here/suspension-check.py" --logcat "$logs/logcat.log" --logcat-from "$log_at" \
		--kernel-log "$logs/kernel.log" --kernel-log-from "$klog_at" --system-server "$ss_before" \
		--suspend "$suspend_s" --mono-before "$mono_before" </dev/null); then
		fail "${checked:-the log checks of the suspension failed}"
	fi
	read -r mono_at gained <<<"$checked"
	grew=$(awk -v a="$up_before" -v b="$up_after" 'BEGIN { printf "%d", b - a }')
	[ "$grew" -ge $((suspend_s - 2)) ] && [ "$grew" -lt $((suspend_s + ran + 60)) ] ||
		fail "the guest's boot time grew by $grew s over a suspension of $suspend_s s and $ran s running"
	skew=$((guest_now > host_now ? guest_now - host_now : host_now - guest_now))
	[ "$skew" -le 10 ] || fail "the guest's clock is $skew s off the host's after the suspension"
	echo "android-boot-test: suspended $suspend_s s: system_server $ss_after unchanged, no watchdog kill or ANR," \
		"monotonic +$((mono_at - mono_before)) s, boot time +$grew s ($gained s added, $ran s running), real time within $skew s"
fi
if [ -n "$profile_dir" ]; then
	grep -h '^van-kernel: engine profile at boot: ' "$logs/kernel.log" ||
		fail "no engine profile line at boot completion"
	grep -q "^van-kernel: engine profile: wrote $profile_dir/boot.1.hotset\$" "$logs/kernel.log" ||
		fail "no hot-set file of the boot in $profile_dir"
	checked=$(timeout 600 python3 -I -B "$root/engine/tools/van_hotset.py" check ${profile_root:+--root "$profile_root"} \
		"$profile_dir/boot.1.hotset" </dev/null 2>&1) || fail "van_hotset.py check: $(echo "$checked" | tail -n 5)"
	# the kernel named the files of executable mappings (bridge engine_files)
	named=$(grep -c '^block [0-9]* [0-9a-f]* [0-9a-f]*[1-9a-f][0-9a-f]* ' "$profile_dir/boot.1.hotset" || true)
	files=$(grep -c '^file ' "$profile_dir/boot.1.hotset" || true)
	[ "$named" -gt 0 ] && [ "$files" -gt 0 ] || fail "no block of the hot set has a file"
	echo "android-boot-test: engine profile: $profile_dir/boot.1.hotset ($(echo "$checked" | tail -n 1);" \
		"$named of them in $files files${profile_root:+, checked against $profile_root})"
fi
if [ -n "$units_file" ]; then
	reg=$(grep -h 'van-kernel: engine units: ' "$logs/kernel.log" | sed 's/.*van-kernel: engine units: //' | head -n 1)
	pages=$(echo "$reg" | sed -n 's/^\([0-9]*\) units of \([0-9]*\) pages .* map \([a-z]*\)), \([0-9]*\) pages with other words, \([0-9]*\) refused$/\1 \2 \3 \4 \5/p')
	read -r n_units n_pages n_map n_other n_refused <<<"$pages" || true
	[ -n "${n_refused:-}" ] && [ "$n_units" -gt 0 ] && [ "$n_units" = "$n_pages" ] && [ "$n_map" = "$units_map" ] &&
		[ "$n_other" -eq 0 ] && [ "$n_refused" -eq 0 ] ||
		fail "the host registered no unit for every page of $units_file with map $units_map: ${reg:-no units line}"
	at_boot=$(grep -h '^van-kernel: engine units at boot: ' "$logs/kernel.log" | head -n 1)
	entries=$(echo "$at_boot" | sed -n 's/^van-kernel: engine units at boot: \([0-9]*\) entries,.*/\1/p')
	[ -n "$entries" ] && [ "$entries" -gt 0 ] || fail "no unit entered by boot completion: ${at_boot:-no units line at boot}"
	echo "android-boot-test: engine units: $reg; at boot: ${at_boot#van-kernel: engine units at boot: }"
	kind="$kind, units ($units_map)"
fi
if [ "$freestanding" -eq 1 ] && grep -h '^van-kernel: refused ' "$logs"/*.log "$scratch/run-android.out" >&2; then
	fail "the host refused window calls of the freestanding kernel"
fi
if [ "$low_window" -eq 1 ]; then
	top=$(sed -n "s/^van-kernel: window at 0x[0-9a-f]*, [0-9]* MiB; the kernel's user address space ends at 0x\([0-9a-f]*\)$/\1/p" \
		"$logs/kernel.log" | head -n 1)
	[ -n "$top" ] && [ $((0x$top)) -lt $((1 << 39)) ] && [ $((0x$top)) -ge $((1 << 38)) ] ||
		fail "no window below 2^39 (--low-window): ${top:+user address space ends at 0x$top}"
	kind="$kind, the user address space ends at 0x$top"
fi
if [ "$freestanding" -eq 1 ] && grep -qh '^van-kernel: stall' "$logs"/*.log "$scratch/run-android.out"; then
	fail "the freestanding kernel's host reported a stall"
fi
if [ "$freestanding" -eq 1 ] &&
   ! grep -qh "^van-kernel: boot completed: $vcpus of $vcpus vCPUs started;" "$logs"/*.log "$scratch/run-android.out"; then
	grep -h '^van-kernel: boot completed: ' "$logs"/*.log "$scratch/run-android.out" >&2 || true
	fail "the freestanding kernel did not run on its $vcpus vCPUs at boot completion"
fi
echo "android-boot-test: PASS ($kind, $selinux): launcher drawn ($logs/screen.png), screencap ($logs/screencap.png)"

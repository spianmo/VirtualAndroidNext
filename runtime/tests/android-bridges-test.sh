#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# The bridges boot test (runtime-android-bridges-freestanding-smp;
# runtime/README.md, Host bridges): an installed stock image (default API
# 37.0) booted by van-run-bridges, van-run with the synthetic host of
# tests/bridges/test_host.cpp (a camera, motion sensors, a fix, battery
# steps) and the Wi-Fi's access point on the slirp network (wifi.backend =
# slirp, as libvan_vm sets it for van_vm_host.network = 1), with the
# app's defaults (no hardware timeout multiplier, as
# GuestSession prepares an instance; --low-window and 4 vCPUs as on an
# iPhone are the caller's), SELinux enforcing; then stages, each checked
# with the guest's own tools over the adb forward (runtime/scripts/
# adb.py) and tests/bridges/bridges-check.py:
#
#   camera   vendor.qemu.sf.fake_camera is none; dumpsys media.camera: the
#            ranchu provider (its VINTF instance) has 1 device, Google's
#            emulated camera 0; Camera2 (the CAMERA and location
#            permissions granted, its first-run prompt answered with photo
#            locations on) shows the host's colour bars in its preview
#            (screencap: each bar within 3 per channel); the preview
#            stream makes at least 20 frames a second (its frame count
#            and timestamps) and at least 20 of the host's frames a second
#            reach the guest new (the synthetic host's counts of the
#            camera's latest-frame buffer: the preview repeats the latest
#            frame when none came), both in one of up to 6 windows of 10 s
#            (the young guest's own work may slow the first); a photo has
#            full-range levels (0..255), the bars within 8 and the fix as
#            its EXIF position
#   sensors  guest-probe (tests/bridges/guest_probe.c, built here with
#            clang --target=aarch64-linux-android30 and the system's ld
#            against the running guest's own libc.so and libandroid.so)
#            reads the accelerometer, gyroscope, magnetometer and
#            barometer; dumpsys sensorservice meanwhile has the host's
#            values in their recent events
#   gps      Camera2, the location client, has the GNSS HAL started (the
#            host's location on) and the gps provider's last location is
#            the host's fix (dumpsys location)
#   battery  dumpsys battery follows the host's steps (every 15 s) for 75 s
#   wifi     the guest's Wi-Fi (on and AndroidWifi saved by its first-boot
#            setup) joins the access point (runtime.log), wlan0 has
#            10.0.2.16/24 and cmd wifi status the connection; "localhost."
#            resolves through the guest's DNS (10.0.2.3, the host's
#            resolver) to the host's address 10.0.2.2; an HTTP fetch
#            of 100 KiB from a server on the host's 127.0.0.1 through
#            10.0.2.2 arrives whole (toybox nc); when the host itself
#            reaches http://example.com/, so does the guest, by name; dumpsys
#            connectivity has the Wi-Fi as the default network, and the
#            stage reports whether Android validated it and its probes'
#            results (not checked: its HTTPS probe needs www.google.com;
#            the stage reports whether the host reaches Google's probe
#            addresses; no setting changed)
#   health   no tombstone, ANR, crash or ANR dialog, restart loop or bug
#            report but the known failures of PLAN items not done yet
#            (Bluetooth: no controller, so no Bluetooth in the kernel and
#            the HAL fails and restarts; the modem, UWB, media.c2's
#            SIGSYS), which are listed, and no process that keeps more
#            than half a vCPU busy over 30 s (/proc/<pid>/stat), sampled
#            from 90 s after boot completion on (the boot's own work
#            settled), but UWB's bug report
#   offs     with the camera and location on, a stop request (the
#            synthetic host's VAN_BRIDGES_STOP_FILE: van_vm_stop()'s stop,
#            no guest shutdown) ends the run within 120 s; the runtime
#            turned both off at the run's end and nothing the run turned
#            on is left on (runtime.log); it ends the run, so it is last
#
#   android-bridges-test.sh (--work <kernel work dir> | --kernel <freestanding image>)
#                           --launcher <van-run-bridges> --image <installed image dir>
#                           --vanimg <vanimg> --gfx <libvan_gfx.so> [--vcpus N] [--low-window]
#                           [--selinux enforcing|permissive] [--timeout S] [--scratch <dir>]
#                           [--stages "<names>"]
#
# --work builds the freestanding kernel there as android-boot-test.sh
# --freestanding does (its kernel-src from the series). Aarch64 Linux with
# Mesa's EGL (the renderer on llvmpipe), clang and ld for the probe, and
# Python's Pillow for the photo. Every wait is bounded; a guest that does
# not answer adb twice in a row fails at once, and so does a kernel that
# exits before the offs stage. Exit status 0 on success, 1 on a failure,
# 2 on usage.
set -euo pipefail
export LC_ALL=C
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
check="$here/bridges/bridges-check.py"
usage="usage: android-bridges-test.sh (--work <dir> | --kernel <image>) --launcher <van-run-bridges> --image <dir> --vanimg <file> --gfx <file> [--vcpus N] [--low-window] [--selinux enforcing|permissive] [--timeout S] [--scratch <dir>] [--stages \"<names>\"]"
work= kernel= launcher= image= vanimg= gfx= selinux=enforcing timeout_s=2400 scratch=${VAN_TEST_SCRATCH:-}
vcpus=4 low_window=0 stages="camera sensors gps battery wifi health offs"
while [ $# -gt 0 ]; do
	case $1 in
	--work) work=$2; shift 2 ;;
	--kernel) kernel=$2; shift 2 ;;
	--launcher) launcher=$2; shift 2 ;;
	--image) image=$2; shift 2 ;;
	--vanimg) vanimg=$2; shift 2 ;;
	--gfx) gfx=$2; shift 2 ;;
	--vcpus) vcpus=$2; shift 2 ;;
	--low-window) low_window=1; shift ;;
	--selinux) selinux=$2; shift 2 ;;
	--timeout) timeout_s=$2; shift 2 ;;
	--scratch) scratch=$2; shift 2 ;;
	--stages) stages=$2; shift 2 ;;
	*) echo "$usage" >&2; exit 2 ;;
	esac
done
{ [ -n "$work" ] || [ -n "$kernel" ]; } && { [ -z "$work" ] || [ -z "$kernel" ]; } &&
	[ -n "$launcher" ] && [ -n "$image" ] && [ -n "$vanimg" ] && [ -n "$gfx" ] && [ -n "$scratch" ] ||
	{ echo "$usage" >&2; exit 2; }
case $vcpus in ''|*[!0-9]*|0) echo "$usage" >&2; exit 2 ;; esac
case $timeout_s in ''|*[!0-9]*) echo "$usage" >&2; exit 2 ;; esac
case $selinux in enforcing|permissive) ;; *) echo "$usage" >&2; exit 2 ;; esac
for s in $stages; do
	case $s in camera|sensors|gps|battery|wifi|health|offs) ;; *) echo "android-bridges-test: no stage $s" >&2; exit 2 ;; esac
done
# offs ends the run: the last stage
case " $stages " in *" offs "*) [ "${stages##* }" = offs ] ||
	{ echo "android-bridges-test: offs ends the run, so it is the last stage" >&2; exit 2; } ;; esac
[ "$(uname -s)/$(uname -m)" = Linux/aarch64 ] || { echo "android-bridges-test: needs an aarch64 Linux host" >&2; exit 2; }
[ -x "$launcher" ] && [ -x "$vanimg" ] && [ -f "$gfx" ] ||
	{ echo "android-bridges-test: no launcher at $launcher, vanimg at $vanimg or renderer at $gfx" >&2; exit 2; }
mesa=/usr/share/glvnd/egl_vendor.d/50_mesa.json
[ -f "$mesa" ] || { echo "android-bridges-test: no Mesa EGL vendor file ($mesa)" >&2; exit 2; }
mkdir -p "$scratch"
scratch=$(cd "$scratch" && pwd -P)
launcher=$(cd "$(dirname "$launcher")" && pwd)/$(basename "$launcher")
has() { case " $stages " in *" $1 "*) return 0 ;; esac; return 1; }

# The kernel: the freestanding image, from the series
if [ -n "$work" ]; then
	mkdir -p "$work"
	work=$(cd "$work" && pwd)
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
	kout=$work/kernel-build/android-freestanding
	"$root/kernel/scripts/build.sh" --src "$ksrc" --out "$kout" \
		--fragment "$root/kernel/config/common.fragment" --fragment "$root/kernel/config/android.fragment" \
		--fragment "$root/kernel/config/board.fragment" --fragment "$root/kernel/config/freestanding.fragment" \
		--android-extension
	kernel=$kout/linux
fi
[ -f "$kernel" ] || { echo "android-bridges-test: no kernel at $kernel" >&2; exit 2; }
kernel=$(cd "$(dirname "$kernel")" && pwd)/$(basename "$kernel")

# The instance, with fresh data and the app's defaults
vm=$scratch/vm logs=$scratch/logs
rm -rf "$logs" "$scratch/out"
mkdir -p "$scratch/out"
out=$scratch/out
timeout 600 "$vanimg" prepare "$image" --out "$vm" --skin 720x1280 --no-boot-anim --selinux "$selinux" \
	--reset-data </dev/null >"$scratch/prepare.log"
args=(--kernel "$kernel" --vm "$vm" --logs "$logs" --timeout "$timeout_s" --host-page 16384 --vcpus "$vcpus"
      --extensions android --ext "android.gfx=$gfx" --ext "android.gfx_features=HostComposition:disabled"
      --working-set none --option wifi.backend=slirp)
[ "$low_window" -eq 0 ] || args+=(--low-window)
stop_file=$scratch/stop-request
rm -f "$stop_file"
start=$(date +%s)
VAN_BRIDGES_STOP_FILE=$stop_file VAN_BRIDGES_STOP_WAIT=$timeout_s __EGL_VENDOR_LIBRARY_FILENAMES=$mesa \
	"$launcher" "${args[@]}" </dev/null >"$scratch/run.out" 2>&1 &
runner=$!
stop_kernel() {
	kill -TERM "$runner" 2>/dev/null || true
	pkill -TERM -f -- "--kernel-process .*vanrt=$logs/vanrt.conf" 2>/dev/null || true
	wait "$runner" 2>/dev/null || true
}
trap stop_kernel EXIT

unresponsive=$scratch/unresponsive
rm -f "$unresponsive"
# A guest shell command's output; adb.py failing twice in a row (5 s
# apart) records the guest as unresponsive
adb() {
	local try o
	for try in 1 2; do
		if o=$(timeout 90 python3 -I -B "$root/runtime/scripts/adb.py" --runtime-log "$logs/runtime.log" \
			--timeout 60 shell "$1" </dev/null 2>"$scratch/adb.err"); then
			(printf '%s' "$o") 2>/dev/null || true
			return 0
		fi
		[ "$try" -eq 2 ] || sleep 5
	done
	echo "adb shell '$1': $(tr '\n' ' ' <"$scratch/adb.err")" >"$unresponsive"
}
# ... its raw output into a file (binary: a screenshot, a photo, a library)
adb_to() {
	timeout 150 python3 -I -B "$root/runtime/scripts/adb.py" --runtime-log "$logs/runtime.log" --timeout 120 \
		shell "$1" </dev/null >"$2" 2>"$scratch/adb.err" ||
		fail "adb shell '$1': $(tr '\n' ' ' <"$scratch/adb.err")"
}
fail() {
	if [ -s "$unresponsive" ]; then
		echo "android-bridges-test: FAIL: the guest is unresponsive: $(cat "$unresponsive") (at: $*)" >&2
	else
		echo "android-bridges-test: FAIL: $*" >&2
	fi
	tail -n 10 "$logs/runtime.log" >&2 || true
	exit 1
}
say() { echo "android-bridges-test: $*"; }
alive() {
	[ ! -s "$unresponsive" ] || fail "waiting for the guest"
	kill -0 "$runner" 2>/dev/null || fail "the kernel exited: $(tail -n 1 "$scratch/run.out")"
}
deadline=$((start + timeout_s))
before() { [ "$(date +%s)" -lt "$1" ] && [ "$(date +%s)" -lt "$deadline" ]; }

until grep -q '^van-rt: adb: listening on ' "$logs/runtime.log" 2>/dev/null; do
	alive
	before "$deadline" || fail "no adb forward"
	sleep 1
done
left=$((deadline - $(date +%s)))
timeout $((left + 60)) python3 -I -B "$root/runtime/scripts/adb.py" --runtime-log "$logs/runtime.log" \
	--timeout "$left" wait-boot --interval 10 </dev/null >"$scratch/wait-boot.out" 2>&1 &
booting=$!
while kill -0 "$booting" 2>/dev/null; do
	if ! kill -0 "$runner" 2>/dev/null; then
		pkill -TERM -P "$booting" 2>/dev/null || true
		kill -TERM "$booting" 2>/dev/null || true
		wait "$booting" 2>/dev/null || true
		fail "the kernel exited before sys.boot_completed: $(tail -n 1 "$scratch/run.out")"
	fi
	sleep 1
done
wait "$booting" || fail "sys.boot_completed is not 1"
booted=$(date +%s)
say "sys.boot_completed=1 $(( $(date +%s) - start )) s after launch ($vcpus vCPUs$([ "$low_window" -eq 0 ] || echo ', low window'), $selinux)"
grep '^van-rt: android: host peripherals: ' "$logs/runtime.log" | head -n 1 | sed 's/^van-rt: /android-bridges-test: /' ||
	fail "the runtime took no host peripherals"
want=Enforcing
[ "$selinux" = enforcing ] || want=Permissive
[ "$(adb getenforce | tr -d '\r\n')" = "$want" ] || fail "getenforce is not $want"
# the launcher first
t=$(( $(date +%s) + 300 ))
until adb 'dumpsys activity activities' | grep -q 'topResumedActivity=.*com.android.launcher3/'; do
	alive
	before "$t" || fail "no launcher"
	sleep 5
done

# ---- the guest's screen ----

ui() { adb 'uiautomator dump /data/local/tmp/ui.xml >/dev/null 2>&1; cat /data/local/tmp/ui.xml' >"$out/ui.xml"; }
# Taps the node with this resource id or text (above the navigation bar)
tap() {
	local xy
	xy=$(python3 -I -B "$check" ui "$out/ui.xml" "$1") || return 1
	adb "input tap $xy" >/dev/null
}
# A crash or ANR dialog of the known failures (health counts them) out of
# the way: "Wait" for an ANR, "Close app" for a crash; true when it tapped
dismiss() { tap android:id/aerr_wait || tap android:id/aerr_close; }

camera_on=0
# Camera2 in front with its preview, the host camera started
start_camera2() {
	local p t
	[ "$camera_on" -eq 0 ] || return 0
	for p in CAMERA RECORD_AUDIO ACCESS_FINE_LOCATION ACCESS_COARSE_LOCATION; do
		adb "pm grant com.android.camera2 android.permission.$p" >/dev/null
	done
	adb 'am start -n com.android.camera2/com.android.camera.CameraLauncher' >/dev/null
	t=$(( $(date +%s) + 240 ))
	while :; do
		alive
		before "$t" || fail "no Camera2 preview with the host camera"
		sleep 3
		ui
		dismiss && continue
		# the first-run prompt: photo locations on (the gps stage's client)
		if grep -q 'resource-id="com.android.camera2:id/confirm_button"' "$out/ui.xml"; then
			if tr '>' '\n' <"$out/ui.xml" | grep 'resource-id="com.android.camera2:id/check_box"' | grep -q 'checked="false"'; then
				tap com.android.camera2:id/check_box
				continue
			fi
			tap com.android.camera2:id/confirm_button
			continue
		fi
		if grep -q 'resource-id="com.android.camera2:id/shutter_button"' "$out/ui.xml" &&
			grep -q '^van-rt: android: host camera 0 started at ' "$logs/runtime.log"; then
			break
		fi
		adb 'dumpsys window' | grep -q 'mCurrentFocus=.*com.android.camera2' ||
			adb 'am start -n com.android.camera2/com.android.camera.CameraLauncher' >/dev/null
	done
	camera_on=1
	say "Camera2: $(grep -m 1 '^van-rt: android: host camera 0 started at ' "$logs/runtime.log" | sed 's/^van-rt: android: //')"
}

lat=51.477928 lon=-0.001545  # test_host.cpp's fix
# The synthetic host's latest counts of camera 0 (one line a second while
# it is on)
host_counts() { grep -a '^van-run-bridges: camera 0 counts at ' "$logs/kernel.log" | tail -n 1 || true; }

stage_camera() {
	local fq_r fq_g n try pics xy t new
	[ "$(adb 'getprop vendor.qemu.sf.fake_camera' | tr -d '\r\n')" = none ] ||
		fail "vendor.qemu.sf.fake_camera is not none"
	fq_r=$(adb 'cat /vendor/etc/vintf/manifest/*camera.provider.ranchu*.xml' | sed -n 's|.*<fqname>ICameraProvider/\(.*\)</fqname>.*|\1|p')
	fq_g=$(adb 'cat /vendor/etc/vintf/manifest/*camera.provider*google*.xml' | sed -n 's|.*<fqname>ICameraProvider/\(.*\)</fqname>.*|\1|p')
	[ -n "$fq_r" ] && [ -n "$fq_g" ] || fail "no VINTF instances of the camera providers"
	adb 'dumpsys media.camera' >"$out/camera-0.txt"
	python3 -I -B "$check" providers "$out/camera-0.txt" "$fq_r" "$fq_g" || fail "camera providers"
	start_camera2
	# the preview: the bars, with no dialog in front
	n=0
	for try in 1 2 3 4 5; do
		sleep 5
		ui
		dismiss && continue
		adb_to 'screencap -p' "$out/preview.png"
		if python3 -I -B "$check" bars "$out/preview.png" --tolerance 3; then
			n=1
			break
		fi
	done
	[ "$n" -eq 1 ] || fail "the preview does not show the host's colour bars"
	# the frame rate in 10 s windows, up to 6 of them: the young guest's
	# own work (the known failures' restarts among it) may slow the first
	n=0
	adb 'dumpsys media.camera' >"$out/camera-1.txt"
	host_counts >"$out/camera-1.host"
	for try in 1 2 3 4 5 6; do
		sleep 10
		adb 'dumpsys media.camera' >"$out/camera-2.txt"
		host_counts >"$out/camera-2.host"
		if python3 -I -B "$check" fps "$out/camera-1.txt" "$out/camera-2.txt" --min 20 \
			--host "$out/camera-1.host" "$out/camera-2.host"; then
			n=1
			break
		fi
		mv "$out/camera-2.txt" "$out/camera-1.txt"
		mv "$out/camera-2.host" "$out/camera-1.host"
	done
	[ "$n" -eq 1 ] ||
		fail "the preview made fewer than 20 frames a second, or fewer of the host's reached it, in each of 6 windows of 10 s"
	# a photo
	pics=$(adb 'ls /sdcard/Pictures /sdcard/DCIM/Camera 2>/dev/null' | grep -c '\.jpg' || true)
	t=$(( $(date +%s) + 120 ))
	new=
	while [ -z "$new" ]; do
		alive
		before "$t" || fail "no photo"
		ui
		if ! dismiss; then
			xy=$(python3 -I -B "$check" ui "$out/ui.xml" com.android.camera2:id/shutter_button) ||
				fail "no shutter button"
			adb "input tap $xy" >/dev/null
			sleep 10
		fi
		if [ "$(adb 'ls /sdcard/Pictures /sdcard/DCIM/Camera 2>/dev/null' | grep -c '\.jpg' || true)" -gt "$pics" ]; then
			new=$(adb 'ls -t /sdcard/Pictures/*.jpg /sdcard/DCIM/Camera/*.jpg 2>/dev/null' | head -n 1 | tr -d '\r')
		fi
	done
	sleep 3
	adb_to "cat $new" "$out/photo.jpg"
	python3 -I -B "$check" photo "$out/photo.jpg" --lat "$lat" --lon "$lon" || fail "the photo"
	say "camera: PASS"
}

probe_built=0
# guest-probe (tests/bridges/guest_probe.c) in the guest's
# /data/local/tmp: built against the guest's own libraries, once
guest_probe() {
	local p=$scratch/probe cc ld size chunk
	[ "$probe_built" -eq 0 ] || return 0
	cc=${CC_ANDROID:-$(command -v clang-18 || command -v clang || true)}
	ld=${LD_ANDROID:-$(command -v ld || true)}
	[ -n "$cc" ] && [ -n "$ld" ] || fail "the guest probe needs clang and ld"
	rm -rf "$p"
	mkdir -p "$p"
	adb_to 'cat /apex/com.android.runtime/lib64/bionic/libc.so' "$p/libc.so"
	adb_to 'cat /system/lib64/libandroid.so' "$p/libandroid.so"
	"$cc" --target=aarch64-linux-android30 -O2 -fPIE -fno-stack-protector -fno-builtin -ffreestanding \
		-Wall -Wextra -Werror -c "$here/bridges/guest_probe.c" -o "$p/probe.o"
	"$ld" -pie -z now -z noexecstack --hash-style=both --dynamic-linker /system/bin/linker64 --allow-shlib-undefined \
		-s -o "$p/guest-probe" "$p/probe.o" "$p/libc.so" "$p/libandroid.so"
	# into the guest, base64 in pieces through the shell
	base64 -w0 "$p/guest-probe" >"$p/probe.b64"
	adb 'rm -f /data/local/tmp/guest-probe /data/local/tmp/guest-probe.b64' >/dev/null
	size=$(wc -c <"$p/probe.b64")
	for ((chunk = 0; chunk < size; chunk += 49152)); do
		adb "printf %s $(cut -c $((chunk + 1))-$((chunk + 49152)) "$p/probe.b64") >>/data/local/tmp/guest-probe.b64" >/dev/null
	done
	adb 'base64 -d /data/local/tmp/guest-probe.b64 >/data/local/tmp/guest-probe && chmod 755 /data/local/tmp/guest-probe' >/dev/null
	[ "$(adb 'md5sum /data/local/tmp/guest-probe' | cut -d' ' -f1)" = "$(md5sum "$p/guest-probe" | cut -d' ' -f1)" ] ||
		fail "the guest probe did not reach the guest whole"
	probe_built=1
}

stage_sensors() {
	guest_probe
	# the probe reads for 14 s; the sensor service's recent events halfway
	(adb '/data/local/tmp/guest-probe sensors 14' >"$out/probe.txt") &
	local probing=$!
	sleep 8
	adb 'dumpsys sensorservice' >"$out/sensorservice.txt"
	wait "$probing" || true
	alive
	python3 -I -B "$check" sensors "$out/sensorservice.txt" "$out/probe.txt" || fail "sensors"
	say "sensors: PASS"
}

stage_gps() {
	local t
	start_camera2
	t=$(( $(date +%s) + 180 ))
	until grep -q '^van-rt: android: host location on' "$logs/runtime.log"; do
		alive
		before "$t" || fail "the guest's GNSS HAL never turned the host's location on"
		sleep 3
	done
	until adb 'dumpsys location' >"$out/location.txt" && python3 -I -B "$check" location "$out/location.txt" \
		--lat "$lat" --lon "$lon" >"$out/location.check" 2>&1; do
		alive
		before "$t" || { cat "$out/location.check"; fail "no gps fix in the guest"; }
		sleep 5
	done
	cat "$out/location.check"
	say "gps: PASS"
}

stage_battery() {
	local i t
	t=$(( $(date +%s) + 75 ))
	i=0
	while before "$t"; do
		alive
		adb 'dumpsys battery' >"$out/battery-$(printf %03d "$i").txt"
		i=$((i + 1))
		sleep 3
	done
	python3 -I -B "$check" battery "$out"/battery-*.txt || fail "battery"
	say "battery: PASS"
}

# The host reaches url: its HTTP status, 000 when it does not
host_http() {
	local c
	c=$(timeout 20 curl -sS -o /dev/null -w '%{http_code}' --max-time 15 "$1" </dev/null 2>/dev/null) || true
	echo "${c:-000}"
}

stage_wifi() {
	local t port pid ext v
	t=$(( $(date +%s) + 300 ))
	until grep -q '^van-rt: wifi: station .* joined the access point' "$logs/runtime.log"; do
		alive
		before "$t" || fail "the guest's Wi-Fi never joined the access point"
		sleep 3
	done
	say "wifi: $(grep -m 1 '^van-rt: wifi: station .* joined' "$logs/runtime.log" | sed 's/^van-rt: wifi: //')"
	# the lease (Android's DHCP client) and the connection
	until adb 'ip -4 addr show wlan0' >"$out/wifi-addr.txt" && grep -q 'inet 10\.0\.2\.16/24' "$out/wifi-addr.txt" &&
		adb 'cmd wifi status' >"$out/wifi-status.txt" && grep -q 'AndroidWifi' "$out/wifi-status.txt"; do
		alive
		before "$t" || { cat "$out/wifi-addr.txt" "$out/wifi-status.txt" 2>/dev/null; fail "no lease of 10.0.2.16 on wlan0 or no connection"; }
		sleep 5
	done
	# DNS through 10.0.2.3, the host's resolver: "localhost." (absolute: not
	# the guest's hosts file) is the host's loopback, which the guest sees
	# as the host's address, 10.0.2.2
	adb 'ping -c 1 -W 3 localhost.' >"$out/wifi-dns.txt" || true
	# HTTP from a server on the host's 127.0.0.1, through 10.0.2.2
	mkdir -p "$scratch/www"
	head -c 102400 /dev/urandom >"$scratch/www/blob"
	timeout 900 python3 -I -B -u -m http.server 0 --bind 127.0.0.1 --directory "$scratch/www" \
		</dev/null >"$scratch/www.log" 2>&1 &
	pid=$!
	port=
	for _ in $(seq 1 50); do
		port=$(sed -n 's/^Serving HTTP on .* port \([0-9]*\) .*/\1/p' "$scratch/www.log" | head -n 1)
		[ -n "$port" ] && break
		sleep 0.2
	done
	[ -n "$port" ] || { kill "$pid" 2>/dev/null; fail "no HTTP server on the host"; }
	adb_to "(printf 'GET /blob HTTP/1.0\\r\\n\\r\\n'; sleep 5) | nc -w 20 10.0.2.2 $port" "$out/wifi-local.http"
	kill "$pid" 2>/dev/null || true
	wait "$pid" 2>/dev/null || true
	# the internet, when the host has it
	ext=()
	v=$(host_http http://example.com/)
	if [ "$v" = 200 ]; then
		adb_to "(printf 'GET / HTTP/1.1\\r\\nHost: example.com\\r\\nConnection: close\\r\\n\\r\\n'; sleep 10) | nc -w 20 example.com 80" \
			"$out/wifi-external.http"
		ext=(--external "$out/wifi-external.http")
	else
		say "wifi: the host does not reach http://example.com/ (HTTP $v): no external fetch"
	fi
	# validation: Android's probes (HTTP connectivitycheck.gstatic.com,
	# HTTPS www.google.com), waited for 120 s when the host reaches the first
	v=$(host_http http://connectivitycheck.gstatic.com/generate_204)
	say "wifi: the host's http://connectivitycheck.gstatic.com/generate_204: HTTP $v, https://www.google.com/generate_204: HTTP $(host_http https://www.google.com/generate_204)"
	t=$(( $(date +%s) + 120 ))
	while :; do
		adb 'dumpsys connectivity' >"$out/connectivity.txt"
		python3 -I -B "$check" validated "$out/connectivity.txt" && break
		[ "$v" = 204 ] || break
		before "$t" || break
		sleep 10
	done
	adb 'dumpsys wifi' >"$out/wifi-dumpsys.txt"
	# NetworkMonitor's probes of the network (their results, for the report)
	adb 'dumpsys network_stack' >"$out/network-stack.txt"
	grep -E 'PROBE_(DNS|HTTP|HTTPS|FALLBACK|PRIVDNS)|partial|PARTIAL' "$out/network-stack.txt" | tail -n 8 |
		sed 's/^ */android-bridges-test: wifi: network_stack: /' || true
	alive
	python3 -I -B "$check" wifi --status "$out/wifi-status.txt" --addr "$out/wifi-addr.txt" \
		--connectivity "$out/connectivity.txt" --dns "$out/wifi-dns.txt" --dns-want 10.0.2.2 \
		--local "$out/wifi-local.http" --blob "$scratch/www/blob" "${ext[@]}" || fail "wifi"
	say "wifi: PASS"
}

stage_health() {
	local t=$((booted + 90))
	# every process's CPU time, 30 s apart, once the boot's own work
	# settled: no busy loop
	while before "$t"; do
		alive
		sleep 5
	done
	adb 'cat /proc/uptime /proc/[0-9]*/stat 2>/dev/null' >"$out/proc-0.txt"
	sleep 30
	adb 'cat /proc/uptime /proc/[0-9]*/stat 2>/dev/null' >"$out/proc-1.txt"
	adb 'logcat -b crash -d' >"$out/crash.txt"
	adb 'dumpsys window windows' >"$out/windows.txt"
	adb 'getprop' >"$out/props.txt"
	alive
	python3 -I -B "$check" health "$logs/logcat.log" "$out/crash.txt" "$out/windows.txt" "$out/props.txt" \
		--busy "$out/proc-0.txt" "$out/proc-1.txt" || fail "health"
	say "health: PASS"
}

stage_offs() {
	local t
	start_camera2
	grep -q '^van-rt: android: host location on' "$logs/runtime.log" || fail "the host's location is not on"
	# a stop request (van_vm_stop()'s: no guest shutdown, the guest closes
	# nothing), so the run's end turns the camera and location off
	touch "$stop_file"
	t=$(( $(date +%s) + 120 ))
	while kill -0 "$runner" 2>/dev/null; do
		before "$t" || fail "the run did not end within 120 s of the stop request"
		sleep 2
	done
	say "the run ended: $(tail -n 1 "$scratch/run.out")"
	grep -q '^van-rt: stopped' "$logs/runtime.log" || fail "the runtime did not stop"
	python3 -I -B "$check" offs "$logs/runtime.log" --at-end "camera 0" --at-end location || fail "offs"
	grep -m 1 '^van-rt: wifi: [0-9]* frames from the radio' "$logs/runtime.log" | sed 's/^van-rt: /android-bridges-test: /' || true
	grep -h "van-run-bridges: \(stop requested\|camera 0 stop\|location off\|sensor [0-9]* off\)" "$logs/kernel.log" |
		sed 's/^/android-bridges-test: host: /' | head -n 8
	say "offs: PASS"
}

for s in $stages; do
	alive
	"stage_$s"
done
say "PASS ($stages; $vcpus vCPUs$([ "$low_window" -eq 0 ] || echo ', low window'), $selinux)"

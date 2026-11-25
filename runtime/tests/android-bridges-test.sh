#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# The bridges boot test (runtime-android-bridges-freestanding-smp;
# runtime/README.md, Host bridges): an installed stock image (default API
# 37.0) booted by van-run-bridges, van-run with the synthetic host of
# tests/bridges/test_host.cpp (a camera, motion sensors, a fix, battery
# steps, a speaker and a microphone) and the Wi-Fi's access point on the
# slirp network (wifi.backend = slirp, as libvan_vm sets it for
# van_vm_host.network = 1), with the app's defaults (no hardware timeout
# multiplier, as GuestSession prepares an instance; --low-window and 4
# vCPUs as on an iPhone are the caller's), SELinux enforcing; then stages,
# each checked with the guest's own tools over the adb forward
# (runtime/scripts/adb.py) and tests/bridges/bridges-check.py:
#
#   bluetooth  the runtime's controller on the console port "bluetooth"
#            (the first stage by default; it brings Settings to the front,
#            so a later stage starts Camera2 again): Bluetooth on after
#            boot by the stack's own enable (dumpsys bluetooth_manager:
#            State ON, mEnable true, crashed 0 times, within 120 s of boot
#            completion), each step of the adapter's start within the
#            stack's limit (4 s with the app's defaults; the least margin
#            printed); a scan (Settings' pairing page) starts and runs to
#            its end, the inquiry's 12.8 s, with nothing found; then, 5
#            minutes after boot completion, still on, the same HAL and app
#            processes, no Bluetooth tombstone, FORTIFY abort, init
#            restart, "keeps stopping" or ANR dialog, and the controller's
#            port opened once and never closed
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
#   audio-out
#            guest-probe plays 4 s of a 1 kHz tone through AAudio (the
#            guest's audio HAL on the board's virtio-snd: card 0, device
#            0); the synthetic host's speaker gets the frames and at least
#            1 s of the tone in its 20 ms windows; dumpsys
#            media.audio_flinger meanwhile has the speaker's output thread
#            out of standby; the HAL never fell back to its null sink or
#            tone source (logcat)
#   audio-in guest-probe records 4 s through AAudio (as the shell, or as
#            root where the shell's capture is refused or silenced) while
#            the synthetic host feeds its microphone a 1 kHz tone: the
#            capture is the tone (its RMS, at least 1 s of it in 20 ms
#            windows); dumpsys media.audio_flinger meanwhile has an input
#            thread on the built-in microphone out of standby; no HAL
#            fallback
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
#   vibrate  the runtime set the guest's Settings.System
#            vibrate_input_devices to 1 (one of its guest settings,
#            runtime/README.md, Guest settings) and recorded
#            it in the instance; three guest vibrations of 300 ms through
#            VibratorManagerService (cmd vibrator_manager synced oneshot),
#            which forwards them to the input devices' vibrators, each
#            reach the host's vibrate() as 300 ms at the amplitude asked
#            for (200) within 100 ms of the service's record of the vibration, both in
#            the guest's clock (the host's call pushes a marker to the light
#            sensor, which guest-probe light reads), and the keyboard's evdev
#            shows each rumble's play
#   keyboard the guest's keyboard (android_host.h, set_keyboard(): van/vm.h's
#            van_vm_host.keyboard at the start, --keyboard, and
#            van_vm_set_keyboard() live, the synthetic host's keyboard
#            file) on the Settings search field (focused and tapped; its
#            activity started again while not resumed: a young system
#            kills its process when a provider it depends on dies): never
#            chosen (default), the fresh instance's
#            Settings.Secure show_ime_with_hard_keyboard is the image's 0
#            (dumpsys settings: written by android) and the runtime neither
#            read nor wrote it; chosen host, read and left; LatinIME's view
#            stays hidden although the field asked for the input method
#            (dumpsys input_method: the manager's mInputShown=true,
#            LatinIME's mWindowVisible and mIsInputViewShown not both
#            true); the guest's (at the start, or a live change) makes it
#            1, written by com.android.shell (the runtime's writes go
#            through the guest's shell), LatinIME's view shown (after a live
#            change within 20 s on the field that has the focus, no new
#            focus) and on the next focus, and a tap on its "g" (its
#            window's touchable region) types g into the field; a live
#            change to the host's sets the shell's 1 back to 0 within 60 s,
#            the view hidden within 20 s on the focused field and on the
#            next focus; then another writer's 1 (root's, as the user's
#            own: the image's Settings has no toggle for it) is left by
#            both keyboards, LatinIME shown with it; with adbd as root (the
#            root: service, adb root) the guest's keyboard's 1 is the
#            shell's still and the host's keyboard sets it back to 0, then
#            adbd is the shell's again (unroot:); Android's input method
#            selection (default_input_method, enabled_input_methods) is
#            the same at the stage's end as after the first decision. A
#            start with the default or the host's checks it, guest, host;
#            one with the guest's guest, host. Camera2 is started again by
#            a later stage
#   modem    from 240 s of guest uptime on and 60 s after its first
#            capture: the radio HAL on the runtime's modem (the second
#            console's vport9p1) started once and running with the same
#            pid, no tombstone of it, gsm.sim.state ABSENT,
#            sys.init.updatable_crashing not set for it, no ANR of
#            com.android.phone and no wait of it for the radio services
#   uwb      from 240 s of guest uptime on: the UWB stack initialized on
#            the runtime's controller (UwbServiceCore "Initialization
#            success"), no bug report, no SIGSYS of media.c2's HAL
#   health   no tombstone, ANR, crash or ANR dialog, restart loop or bug
#            report but the known failures of PLAN items not done yet
#            (media.c2's SIGSYS, which any native-stack dump brings), which
#            are listed, and no process that keeps more than half a vCPU
#            busy over 30 s (/proc/<pid>/stat), sampled from 90 s after
#            boot completion on (the boot's own work settled)
#   offs     with the camera and location on and a vibration of a minute
#            playing, a stop request (the synthetic host's
#            VAN_BRIDGES_STOP_FILE: van_vm_stop()'s stop, no guest
#            shutdown) ends the run within 120 s; the runtime turned all
#            three off at the run's end (the host's vibrate(0, 0)) and
#            nothing the run turned on is left on (runtime.log; also its
#            sound card's counts); after the bluetooth stage, the
#            controller's counts at the run's end show an inquiry it ended;
#            it ends the run, so it is last
#
#   android-bridges-test.sh (--work <kernel work dir> | --kernel <freestanding image>)
#                           --launcher <van-run-bridges> --image <installed image dir>
#                           --vanimg <vanimg> --gfx <libvan_gfx.so> [--vcpus N] [--low-window]
#                           [--selinux enforcing|permissive] [--timeout S] [--scratch <dir>]
#                           [--stages "<names>"] [--keyboard default|host|guest]
#
# --work builds the freestanding kernel there as android-boot-test.sh
# --freestanding does (its kernel-src from the series). Aarch64 Linux with
# Mesa's EGL (the renderer on llvmpipe), clang and ld for the probe (linked
# against the guest's libc.so, libm.so, libandroid.so and libaaudio.so), and
# Python's Pillow for the photo. Every wait is bounded; a guest that does
# not answer adb twice in a row fails at once, and so does a kernel that
# exits before the offs stage. Exit status 0 on success, 1 on a failure,
# 2 on usage.
set -euo pipefail
export LC_ALL=C
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
check="$here/bridges/bridges-check.py"
usage="usage: android-bridges-test.sh (--work <dir> | --kernel <image>) --launcher <van-run-bridges> --image <dir> --vanimg <file> --gfx <file> [--vcpus N] [--low-window] [--selinux enforcing|permissive] [--timeout S] [--scratch <dir>] [--stages \"<names>\"] [--keyboard default|host|guest]"
work= kernel= launcher= image= vanimg= gfx= selinux=enforcing timeout_s=2400 scratch=${VAN_TEST_SCRATCH:-}
vcpus=4 low_window=0 stages="bluetooth camera sensors gps battery audio-out audio-in wifi vibrate keyboard modem uwb health offs"
keyboard=default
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
	--keyboard) keyboard=$2; shift 2 ;;
	*) echo "$usage" >&2; exit 2 ;;
	esac
done
{ [ -n "$work" ] || [ -n "$kernel" ]; } && { [ -z "$work" ] || [ -z "$kernel" ]; } &&
	[ -n "$launcher" ] && [ -n "$image" ] && [ -n "$vanimg" ] && [ -n "$gfx" ] && [ -n "$scratch" ] ||
	{ echo "$usage" >&2; exit 2; }
case $vcpus in ''|*[!0-9]*|0) echo "$usage" >&2; exit 2 ;; esac
case $timeout_s in ''|*[!0-9]*) echo "$usage" >&2; exit 2 ;; esac
case $selinux in enforcing|permissive) ;; *) echo "$usage" >&2; exit 2 ;; esac
case $keyboard in default|host|guest) ;; *) echo "$usage" >&2; exit 2 ;; esac
for s in $stages; do
	case $s in camera|sensors|gps|battery|bluetooth|audio-out|audio-in|wifi|vibrate|keyboard|modem|uwb|health|offs) ;;
	*) echo "android-bridges-test: no stage $s" >&2; exit 2 ;;
	esac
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
stop_file=$scratch/stop-request keyboard_file=$scratch/keyboard
rm -f "$stop_file" "$keyboard_file"
start=$(date +%s)
VAN_BRIDGES_STOP_FILE=$stop_file VAN_BRIDGES_STOP_WAIT=$timeout_s VAN_BRIDGES_KEYBOARD=$keyboard \
	VAN_BRIDGES_KEYBOARD_FILE=$keyboard_file __EGL_VENDOR_LIBRARY_FILENAMES=$mesa \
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
say "sys.boot_completed=1 $(( $(date +%s) - start )) s after launch ($vcpus vCPUs$([ "$low_window" -eq 0 ] || echo ', low window'), $selinux, keyboard $keyboard)"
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
camera_starts() { grep -c '^van-rt: android: host camera 0 started at ' "$logs/runtime.log" || true; }
# Camera2 in front with its preview, the host camera started (again, when
# another app came in front since)
start_camera2() {
	local p t starts
	[ "$camera_on" -eq 0 ] || return 0
	starts=$(camera_starts)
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
			[ "$(camera_starts)" -gt "$starts" ]; then
			break
		fi
		adb 'dumpsys window' | grep -q 'mCurrentFocus=.*com.android.camera2' ||
			adb 'am start -n com.android.camera2/com.android.camera.CameraLauncher' >/dev/null
	done
	camera_on=1
	say "Camera2: $(grep '^van-rt: android: host camera 0 started at ' "$logs/runtime.log" | tail -n 1 | sed 's/^van-rt: android: //')"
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
	adb_to 'cat /apex/com.android.runtime/lib64/bionic/libm.so' "$p/libm.so"
	adb_to 'cat /system/lib64/libandroid.so' "$p/libandroid.so"
	adb_to 'cat /system/lib64/libaaudio.so' "$p/libaaudio.so"
	"$cc" --target=aarch64-linux-android30 -O2 -fPIE -fno-stack-protector -fno-builtin -ffreestanding \
		-Wall -Wextra -Werror -c "$here/bridges/guest_probe.c" -o "$p/probe.o"
	"$ld" -pie -z now -z noexecstack --hash-style=both --dynamic-linker /system/bin/linker64 --allow-shlib-undefined \
		-s -o "$p/guest-probe" "$p/probe.o" "$p/libc.so" "$p/libm.so" "$p/libandroid.so" "$p/libaaudio.so"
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

bt_pids() {
	adb 'echo $(pidof android.hardware.bluetooth-service.default) $(pidof com.android.bluetooth)' | tr -d '\r'
}

stage_bluetooth() {
	local t pids
	# on after boot: the stack's own enable (no guest setting changed)
	t=$((booted + 120))
	until adb 'dumpsys bluetooth_manager' >"$out/bt-on.txt" &&
		python3 -I -B "$check" bluetooth-on "$out/bt-on.txt" >"$out/bt-on.check" 2>&1; do
		alive
		before "$t" || { cat "$out/bt-on.check"; fail "Bluetooth is not on within 120 s of boot completion"; }
		sleep 5
	done
	cat "$out/bt-on.check"
	adb 'getprop' >"$out/bt-props.txt"
	python3 -I -B "$check" bluetooth-enable "$logs/logcat.log" "$out/bt-props.txt" || fail "the adapter's start"
	pids=$(bt_pids)
	# a scan: Settings' pairing page starts discovery (an inquiry and an LE
	# scan), which ends with the inquiry (12.8 s)
	adb 'am start -a android.settings.BLUETOOTH_PAIRING_SETTINGS' >/dev/null
	t=$(( $(date +%s) + 120 ))
	until python3 -I -B "$check" bluetooth-scan "$logs/logcat.log" >"$out/bt-scan.check" 2>&1; do
		alive
		before "$t" || { cat "$out/bt-scan.check"; fail "no Bluetooth discovery started and ran to its end"; }
		sleep 5
	done
	cat "$out/bt-scan.check"
	adb 'input keyevent KEYCODE_HOME' >/dev/null
	# Camera2 left the front: a later stage starts it again
	camera_on=0
	# 5 minutes after boot completion: still on, nothing restarted
	t=$((booted + 300))
	while before "$t"; do
		alive
		sleep 5
	done
	[ "$(date +%s)" -ge "$t" ] || fail "the test's deadline came before 5 minutes after boot completion"
	adb 'dumpsys bluetooth_manager' >"$out/bt-end.txt"
	adb 'logcat -b crash -d' >"$out/bt-crash.txt"
	adb 'dumpsys window windows' >"$out/bt-windows.txt"
	adb 'getprop' >"$out/bt-props-end.txt"
	alive
	python3 -I -B "$check" bluetooth-end "$out/bt-end.txt" "$logs/logcat.log" "$out/bt-crash.txt" \
		"$out/bt-windows.txt" "$out/bt-props-end.txt" "$logs/runtime.log" --pids "$pids" "$(bt_pids)" ||
		fail "Bluetooth 5 minutes after boot completion"
	say "bluetooth: PASS"
}

stage_vibrate() {
	local t dev i reading probing
	# the runtime's vibration setting (one of its guest settings,
	# runtime/README.md, Guest settings), after the boot completed, and its
	# record in the instance
	t=$(( $(date +%s) + 180 ))
	until grep -q '^van-rt: android: guest setting vibrate_input_devices = 1' "$logs/runtime.log"; do
		alive
		before "$t" || fail "the runtime did not set the guest's vibrate_input_devices"
		sleep 2
	done
	grep '^van-rt: android: guest setting ' "$logs/runtime.log" | sed 's/^van-rt: android: /android-bridges-test: /'
	[ "$(adb 'settings get system vibrate_input_devices' | tr -d '\r\n')" = 1 ] ||
		fail "the guest's vibrate_input_devices is not 1"
	grep -q '^vibrate_input_devices=1 userdata=' "$vm/guest-settings" 2>/dev/null ||
		fail "the instance has no record of the guest setting"
	# while the guest's VibratorManagerService vibrates: the keyboard's
	# event device (its rumble plays) and the light sensor, whose value is
	# the synthetic host's last vibrate() marker (the host's call in the
	# guest's clock); then the service's record of the vibrations
	guest_probe
	adb 'getevent -pl 2>/dev/null' >"$out/getevent-p.txt"
	dev=$(python3 -I -B "$check" evdev "$out/getevent-p.txt" qwerty2) || fail "no event device of the keyboard"
	grep -a '^van-run-bridges: vibrate ' "$logs/kernel.log" >"$out/host-vibrate-0.txt" || true
	(adb "timeout 20 getevent $dev" >"$out/getevent.txt") &
	reading=$!
	(adb '/data/local/tmp/guest-probe light 18' >"$out/light.txt") &
	probing=$!
	sleep 4
	for i in 1 2 3; do
		adb 'cmd vibrator_manager synced -f -d van-bridges-test oneshot -a 300 200' >"$out/vibrate-cmd-$i.txt"
		sleep 1
	done
	wait "$reading" || true
	wait "$probing" || true
	alive
	adb 'dumpsys vibrator_manager' >"$out/vibrator_manager.txt"
	adb 'date +%z' >"$out/zone.txt"
	adb 'date +%Y' >"$out/year.txt"
	sleep 1
	grep -a '^van-run-bridges: vibrate ' "$logs/kernel.log" >"$out/host-vibrate.txt" || true
	python3 -I -B "$check" vibrate "$out/vibrator_manager.txt" "$out/host-vibrate.txt" "$out/light.txt" \
		"$out/getevent.txt" --before "$out/host-vibrate-0.txt" --zone "$(tr -d '\r\n' <"$out/zone.txt")" \
		--year "$(tr -d '\r\n' <"$out/year.txt")" --duration 300 --count 3 --within 100 --amplitude 200 ||
		fail "vibrate"
	say "vibrate: PASS"
}

kbd_n=0
# The Settings search activity started and resumed within 60 s, started
# again whenever it is not (a young system kills its process when a
# provider it depends on dies)
search_resumed() {
	local t
	t=$(( $(date +%s) + 60 ))
	adb 'am start -a com.android.settings.action.SETTINGS_SEARCH' >/dev/null
	while :; do
		sleep 3
		alive
		adb 'dumpsys activity activities' | grep -q 'topResumedActivity=.*/\.search\.SearchActivity' && return 0
		before "$t" || { say "keyboard: no Settings search resumed within 60 s"; return 1; }
		adb 'am start -a com.android.settings.action.SETTINGS_SEARCH' >/dev/null
	done
}
# The Settings search field focused and tapped, then LatinIME's state:
# shown or hidden as asked (up to 3 tries: a young system may recreate the
# search activity, or kill its process); its captures in
# $out/keyboard-<n>-*
focus_search() {
	local want=$1 try xy f
	for try in 1 2 3; do
		kbd_n=$((kbd_n + 1))
		f=$out/keyboard-$kbd_n
		adb 'input keyevent KEYCODE_HOME' >/dev/null
		sleep 2
		adb 'am force-stop com.android.settings.intelligence' >/dev/null
		search_resumed || continue
		sleep 3
		ui
		dismiss && continue
		xy=$(python3 -I -B "$check" ui "$out/ui.xml" android:id/search_src_text) || continue
		adb "input tap $xy" >/dev/null
		sleep 5
		adb 'dumpsys input_method' >"$f-ime.txt"
		adb 'dumpsys window windows' >"$f-windows.txt"
		adb_to 'screencap -p' "$f.png"
		if python3 -I -B "$check" ime "$f-ime.txt" "--$want"; then
			say "keyboard: LatinIME $want on the focused search field ($f.png)"
			return 0
		fi
	done
	fail "keyboard: LatinIME is not $want on the focused search field in 3 tries"
}
# A tap on LatinIME's g: the field holds g (up to 3 tries, each after a
# new focus of the field: a young system may report LatinIME's view shown
# before its window is drawn)
type_on_latin() {
	local try xy text
	for try in 1 2 3; do
		[ "$try" = 1 ] || focus_search shown
		xy=$(python3 -I -B "$check" imekey "$out/keyboard-$kbd_n-windows.txt") || fail "keyboard: no LatinIME window"
		adb "input tap $xy" >/dev/null
		sleep 4
		ui
		text=$(python3 -I -B - "$out/ui.xml" <<'PY'
import sys
from xml.etree import ElementTree
for n in ElementTree.parse(sys.argv[1]).iter("node"):
    if n.get("resource-id") == "android:id/search_src_text":
        print(n.get("text", ""))
        break
PY
)
		if [ "$text" = g ]; then
			say "keyboard: a tap on LatinIME's g at $xy typed g (try $try)"
			return 0
		fi
		adb_to 'screencap -p' "$out/keyboard-$kbd_n-tap.png"
		say "keyboard: try $try: a tap on LatinIME's g at $xy left '$text' in the field ($out/keyboard-$kbd_n-tap.png)"
	done
	fail "keyboard: a tap on LatinIME's g typed no g in 3 tries"
}
# The setting's value and its writer as the guest's SettingsProvider has them
kbd_setting() { # --value V [--by P | --not-by P]
	adb 'dumpsys settings' >"$out/keyboard-settings.txt"
	python3 -I -B "$check" setting "$out/keyboard-settings.txt" show_ime_with_hard_keyboard "$@" ||
		fail "keyboard: show_ime_with_hard_keyboard"
}
# The runtime log's line of the keyboard (the first after line $2 of
# runtime.log), within $3 s
kbd_logged() {
	local what=$1 from=$2 wait=$3 t
	t=$(( $(date +%s) + wait ))
	until tail -n +"$((from + 1))" "$logs/runtime.log" | grep -q "^van-rt: android: guest setting show_ime_with_hard_keyboard$what"; do
		alive
		before "$t" || fail "keyboard: no 'show_ime_with_hard_keyboard$what' in the runtime log within $wait s"
		sleep 1
	done
}
# A live change (van_vm_set_keyboard()'s, through the synthetic host's
# keyboard file) and the runtime's line for it within 60 s
kbd_switch() {
	local k=$1 what=$2 from t0
	from=$(wc -l <"$logs/runtime.log")
	t0=$(date +%s%N)
	echo "$k" >"$keyboard_file"
	kbd_logged "$what" "$from" 60
	say "keyboard: the $k keyboard live: '$what' $(( ($(date +%s%N) - t0) / 1000000 )) ms after the change"
}
# LatinIME's state on the field that has the focus, with no new focus: as
# asked within 20 s of a live change (Android applies the setting to the
# input method that is up)
ime_live() {
	local want=$1 t f
	f=$out/keyboard-live-$want-$kbd_n
	t=$(( $(date +%s) + 20 ))
	while :; do
		alive
		adb 'dumpsys input_method' >"$f-ime.txt"
		python3 -I -B "$check" ime "$f-ime.txt" "--$want" >"$f-ime.check" 2>&1 && break
		before "$t" || { cat "$f-ime.check"; fail "keyboard: LatinIME is not $want on the focused field within 20 s of the live change"; }
		sleep 2
	done
	cat "$f-ime.check"
	adb_to 'screencap -p' "$f.png"
	say "keyboard: LatinIME $want on the focused field after the live change, no new focus ($f.png)"
}

# Another writer's 1 (as the user's own: the guest's root, whose writes
# SettingsProvider names "root"; this image's Settings has no toggle for
# it): both keyboards leave it, and LatinIME then shows on a focus with
# the host's keyboard too; set back to 0 by the same writer
kbd_users_own() {
	adb 'su 0 settings put secure show_ime_with_hard_keyboard 1' >/dev/null
	kbd_setting --value 1 --by root
	kbd_switch guest ": 1 already (the guest's keyboard; set by root, left as it is)"
	kbd_switch host ": untouched (the host's keyboard; its 1 was set by root, not the runtime)"
	kbd_setting --value 1 --by root
	focus_search shown
	adb 'su 0 settings put secure show_ime_with_hard_keyboard 0' >/dev/null
	kbd_setting --value 0 --by root
	say "keyboard: another writer's 1 (root) left by both keyboards"
}

# adbd restarted by the service $1 (adb.py service: root: or unroot:),
# then its shell's uid $2 within 60 s (adb.py directly: adbd is away for a
# moment, which adb() would record as an unresponsive guest)
kbd_adbd() {
	local o id t
	o=$(timeout 60 python3 -I -B "$root/runtime/scripts/adb.py" --runtime-log "$logs/runtime.log" --timeout 30 \
		service "$1" </dev/null 2>&1) || true
	say "keyboard: adb's $1 service answered '$(printf '%s' "$o" | tr '\r\n' '  ')'"
	t=$(( $(date +%s) + 60 ))
	while :; do
		sleep 2
		alive
		id=$(timeout 40 python3 -I -B "$root/runtime/scripts/adb.py" --runtime-log "$logs/runtime.log" \
			--timeout 30 shell 'id -u' </dev/null 2>/dev/null | tr -d '\r\n') || true
		[ "$id" = "$2" ] && return 0
		before "$t" || fail "keyboard: adbd's shell is not uid $2 within 60 s of $1 ('$id')"
	done
}
# adbd as root (adb root: the root: service, which a computer allowed on
# ADB over the network may send too): the runtime's writes are still the
# shell's, so the host's keyboard undoes the guest's 1 as before; then
# adbd as the shell again (unroot:)
kbd_adb_root() {
	kbd_adbd root: 0
	kbd_switch guest " = 1 (the guest's keyboard; it was 0)"
	kbd_setting --value 1 --by com.android.shell
	kbd_switch host " = 0 (the host's keyboard; the runtime's 1 undone)"
	kbd_setting --value 0 --by com.android.shell
	kbd_adbd unroot: 2000
	say "keyboard: with adbd as root the runtime's 1 is the shell's, undone by the host's keyboard"
}

# Android's input method selection: the default input method and the
# enabled ones, which the runtime never changes (runtime/README.md, Guest
# settings)
ime_selection() {
	adb 'settings get secure default_input_method; settings get secure enabled_input_methods' | tr -d '\r'
}

stage_keyboard() {
	local selection now
	# the Settings search comes to the front: a later stage starts Camera2
	# again
	camera_on=0
	case $keyboard in
	guest)
		# the start's: 1 once the boot completed
		kbd_logged " = 1 (the guest's keyboard; it was 0)" 0 180
		selection=$(ime_selection)
		kbd_setting --value 1 --by com.android.shell
		focus_search shown
		type_on_latin
		;;
	*)
		# never chosen: never read or written (the fresh instance's 0 is
		# the image's own); chosen host: read, and its 0 left
		if [ "$keyboard" = default ]; then
			kbd_logged ": untouched (no keyboard chosen)" 0 180
		else
			kbd_logged ": untouched (the host's keyboard; it is 0)" 0 180
		fi
		selection=$(ime_selection)
		kbd_setting --value 0 --by android
		focus_search hidden
		kbd_switch guest " = 1 (the guest's keyboard; it was 0)"
		ime_live shown
		kbd_setting --value 1 --by com.android.shell
		focus_search shown
		type_on_latin
		;;
	esac
	kbd_switch host " = 0 (the host's keyboard; the runtime's 1 undone)"
	ime_live hidden
	kbd_setting --value 0 --by com.android.shell
	focus_search hidden
	kbd_users_own
	kbd_adb_root
	now=$(ime_selection)
	[ -n "$selection" ] && [ "$now" = "$selection" ] ||
		fail "keyboard: Android's input method selection changed: '$selection', then '$now'"
	say "keyboard: Android's input method selection kept: $(printf '%s' "$selection" | tr '\n' ' ')"
	adb 'input keyevent KEYCODE_HOME' >/dev/null
	grep '^van-rt: android: guest \(keyboard\|setting show_ime\)' "$logs/runtime.log" | sed 's/^van-rt: android: /android-bridges-test: /'
	say "keyboard: PASS"
}

# Waits until the guest has run $1 seconds (/proc/uptime)
wait_uptime() {
	local up t=$(( $(date +%s) + $1 + 300 ))
	while :; do
		alive
		up=$(adb 'cut -d. -f1 /proc/uptime' | tr -d '\r\n')
		case $up in ''|*[!0-9]*) up=0 ;; esac
		[ "$up" -lt "$1" ] || return 0
		before "$t" || fail "the guest's uptime did not reach $1 s"
		sleep 5
	done
}

stage_modem() {
	local t=$(( $(date +%s) + 60 ))
	adb 'su 0 getprop' >"$out/modem-props-0.txt"
	wait_uptime 240
	while before "$t"; do
		alive
		sleep 5
	done
	adb 'su 0 getprop' >"$out/modem-props-1.txt"
	adb 'logcat -b crash -d' >"$out/modem-crash.txt"
	alive
	python3 -I -B "$check" modem "$logs/logcat.log" "$out/modem-crash.txt" "$out/modem-props-0.txt" \
		"$out/modem-props-1.txt" || fail "modem"
	say "modem: PASS"
}

stage_uwb() {
	wait_uptime 240
	adb 'su 0 getprop' >"$out/uwb-props.txt"
	adb 'logcat -b crash -d' >"$out/uwb-crash.txt"
	alive
	python3 -I -B "$check" uwb "$logs/logcat.log" "$out/uwb-crash.txt" "$out/uwb-props.txt" || fail "uwb"
	say "uwb: PASS"
}

# guest-probe's AAudio stream ($1: play or record, as $2: shell or root) of
# 4 s into $out/$1.txt, with dumpsys media.audio_flinger 2 s into it in
# $out/flinger-$1.txt
audio_probe() {
	local running cmd="/data/local/tmp/guest-probe $1 4"
	[ "$2" = shell ] || cmd="su 0 $cmd"
	(adb "$cmd" >"$out/$1.txt") &
	running=$!
	sleep 2
	adb 'dumpsys media.audio_flinger' >"$out/flinger-$1.txt"
	wait "$running" || true
	alive
}

stage_audio_out() {
	local from
	guest_probe
	from=$(wc -l <"$logs/kernel.log")
	audio_probe play shell
	sleep 2  # the speaker's last half seconds
	tail -n +"$((from + 1))" "$logs/kernel.log" | grep -a '^van-run-bridges: audio' >"$out/speaker.txt" || true
	python3 -I -B "$check" audio-out "$out/play.txt" "$out/speaker.txt" --flinger "$out/flinger-play.txt" \
		--logcat "$logs/logcat.log" || fail "audio-out"
	say "audio-out: PASS"
}

stage_audio_in() {
	local who=shell
	guest_probe
	audio_probe record shell
	if ! grep -q 'result AAUDIO_OK' "$out/record.txt" || grep -q ' rms 0\.0 ' "$out/record.txt"; then
		# the shell's capture refused or silenced: as root (a userdebug image)
		say "audio-in: as the shell: $(cat "$out/record.txt")"
		who=root
		audio_probe record root
	fi
	say "audio-in: the capture as $who"
	python3 -I -B "$check" audio-in "$out/record.txt" --flinger "$out/flinger-record.txt" \
		--logcat "$logs/logcat.log" --host "$logs/kernel.log" || fail "audio-in"
	say "audio-in: PASS"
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
	local t vibrating
	start_camera2
	grep -q '^van-rt: android: host location on' "$logs/runtime.log" || fail "the host's location is not on"
	# a vibration of a minute playing (its shell command waits for it, in
	# the background), so the run's end stops that too
	(timeout 150 python3 -I -B "$root/runtime/scripts/adb.py" --runtime-log "$logs/runtime.log" --timeout 120 \
		shell 'cmd vibrator_manager synced -f -d van-bridges-test oneshot -a 60000 200' </dev/null >/dev/null 2>&1) &
	vibrating=$!
	t=$(( $(date +%s) + 60 ))
	until grep -a -q '^van-run-bridges: vibrate 60000 ms, ' "$logs/kernel.log"; do
		alive
		before "$t" || fail "the host's vibrate() did not get the minute's vibration"
		sleep 1
	done
	# a stop request (van_vm_stop()'s: no guest shutdown, the guest closes
	# nothing), so the run's end turns the camera, location and the
	# vibration off
	touch "$stop_file"
	t=$(( $(date +%s) + 120 ))
	while kill -0 "$runner" 2>/dev/null; do
		before "$t" || fail "the run did not end within 120 s of the stop request"
		sleep 2
	done
	kill "$vibrating" 2>/dev/null || true
	wait "$vibrating" 2>/dev/null || true
	say "the run ended: $(tail -n 1 "$scratch/run.out")"
	grep -q '^van-rt: stopped' "$logs/runtime.log" || fail "the runtime did not stop"
	python3 -I -B "$check" offs "$logs/runtime.log" --at-end "camera 0" --at-end location --at-end vibration ||
		fail "offs"
	grep -a -q '^van-run-bridges: vibrate 0 ms, amplitude 0, ' "$logs/kernel.log" ||
		fail "the host's vibrate() was not stopped at the run's end"
	if has bluetooth; then
		python3 -I -B "$check" bluetooth-counts "$logs/runtime.log" || fail "the Bluetooth controller's counts"
	fi
	grep -a -h "van-run-bridges: \(stop requested\|camera 0 stop\|location off\|sensor [0-9]* off\|vibrate 0 ms\|audio \(in\|out\) off\)" \
		"$logs/kernel.log" | awk '!seen[$0]++' | sed 's/^/android-bridges-test: host: /' | head -n 12
	grep -h '^van-rt: sound: ' "$logs/runtime.log" | sed 's/^van-rt: /android-bridges-test: /' || true
	grep -m 1 '^van-rt: wifi: [0-9]* frames from the radio' "$logs/runtime.log" | sed 's/^van-rt: /android-bridges-test: /' || true
	say "offs: PASS"
}

for s in $stages; do
	alive
	"stage_${s//-/_}"
done
say "PASS ($stages; $vcpus vCPUs$([ "$low_window" -eq 0 ] || echo ', low window'), $selinux)"

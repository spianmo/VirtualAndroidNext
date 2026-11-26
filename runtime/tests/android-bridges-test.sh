#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# The bridges boot test (runtime-android-bridges-freestanding-smp;
# runtime/README.md, Host bridges): an installed stock image (default API
# 37.0) booted by van-run-bridges, van-run with the synthetic host of
# tests/bridges/test_host.cpp (a camera, motion sensors, a fix, battery
# steps, a speaker and a microphone), with --wifi on (the default, as the
# app's Wi-Fi network switch) the Wi-Fi's access point on the slirp
# network (wifi.backend = slirp, as libvan_vm sets it for
# van_vm_host.network = 1) and, with --sim on (the default, as the app's
# switch), the modem's virtual SIM with its mobile data on virtio-net's
# own slirp network (ext.android.sim = on, net.backend = slirp, as
# libvan_vm sets them for van_vm_host.cellular = 1), with the app's
# defaults (no hardware timeout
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
#            its end, the inquiry's 12.8 s (classic finds nothing); then, 5
#            minutes after boot completion, still on, the same HAL and app
#            processes, no Bluetooth tombstone, FORTIFY abort, init
#            restart, "keeps stopping" or ANR dialog, and the controller's
#            port opened once and never closed
#   bluetooth-le
#            (with --bluetooth on, the default: the synthetic host's LE
#            central with VAN Pulse and a beacon, tests/bridges/
#            test_host.cpp) the BLE probe (tests/bridges/bleprobe, an
#            instrumentation installed on the fresh instance with its
#            Bluetooth permissions granted, removed after it) scans with
#            Android's own API and finds both peripherals (one
#            connectable), then on VAN Pulse connects, sets the MTU,
#            discovers the services, reads Body Sensor Location and the
#            100-byte test value (a long read), writes the Control Point
#            (accepted, and refused with the peripheral's 0x80), writes 300
#            bytes (a prepared write) and reads them back, gets 3
#            notifications of the Heart Rate Measurement, turns them off
#            and disconnects; the synthetic host's lines show each of
#            these answered and the runtime's the host's scan and
#            connection on and off; the Bluetooth HAL and app are the same
#            processes, with no crash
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
#   battery  dumpsys battery follows the host's steps (every 15 s) for 75 s;
#            then the host holds 80 % discharging (VAN_BRIDGES_BATTERY_HOLD;
#            from the start without this stage), so no low-battery or
#            charging sound reaches the audio stages
#   audio-out
#            guest-probe plays 4 s of a 1 kHz tone through AAudio (the
#            guest's audio HAL on the board's virtio-snd: card 0, device
#            0); the synthetic host's speaker gets the frames and at least
#            3 s of the tone in its 20 ms windows over the tone's span
#            (its first tonal half second to its last); dumpsys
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
#            connectivity has the Wi-Fi as the default network; wifi-validated:
#            the guest's captive_portal_mode is 0 (the runtime's guest
#            setting: Android's validation off) and the network VALIDATED
#            within 60 s of boot completion (at least 30 s after the stage's
#            start), whether or not the host reaches Google's probe addresses
#            (reported, with the runtime's setting and Wi-Fi lines and the
#            probes' results)
#   webview-net
#            WebView Shell (org.chromium.webview_shell, a WebView) loads a
#            page from an HTTP server on the host's 127.0.0.1 through the
#            guest's Wi-Fi (http://10.0.2.2:<port>/): the server serves it
#            and the page's text shows in the window hierarchy (uiautomator)
#            within 90 s; until the shell's stop WebView's sandboxed
#            renderer started and logcat has no "Sanity checks are failing"
#            (SIGSYS), no death of the shell or the renderer and no tombstone
#            of either
#   vibrate  the runtime set the guest's Settings.System
#            vibrate_input_devices to 1 (its setting for vibrations; the test's
#            fresh data never had it); three guest vibrations of 300 ms through
#            VibratorManagerService (cmd vibrator_manager synced oneshot),
#            which forwards them to the input devices' vibrators, each
#            reach the host's vibrate() as 300 ms at the amplitude asked
#            for (200) within 100 ms of the service's record of the vibration, both in
#            the guest's clock (the host's call pushes a marker to the light
#            sensor, which guest-probe light reads), and the keyboard's evdev
#            shows each rumble's play (after a SYN_REPORT written as root:
#            Android writes the plays without one, so Linux keeps them from
#            the device's readers until the next); a prebaked click (touch haptic
#            feedback) is not played on input devices (InputManager's
#            warning; runtime/README.md, Host bridges: only oneshot and
#            step waveforms reach the host); the keyboard haptics overlay:
#            the runtime installed and enabled it on the fresh data (cmd
#            overlay list: [x]) and ended LatinIME's process without
#            Android's input method settings written from the overlay's
#            install on (the secure table's history in dumpsys settings,
#            taken 2 s after the runtime's line by a watcher from the boot:
#            a force-stop of LatinIME, the selected input method, makes
#            InputMethodManagerService choose it anew), and 4 key
#            presses on LatinIME's soft keyboard (shown in Settings'
#            search field with
#            show_ime_with_hard_keyboard 1, put through the shell once the
#            runtime's keyboard made its boot decision and restored after)
#            are each a 12 ms step forwarded to the input devices and a
#            12 ms call of the host's vibrate()
#   keyboard the guest's keyboard (android_host.h, set_keyboard(): van/vm.h's
#            van_vm_host.keyboard at the start, --keyboard, and
#            van_vm_set_keyboard() live, the synthetic host's keyboard
#            file) on the Settings search field (focused and tapped; its
#            activity started again while not resumed: a young system
#            kills its process when a provider it depends on dies): never
#            chosen (default), the fresh instance's
#            Settings.Secure show_ime_with_hard_keyboard is the image's 0
#            (dumpsys settings: written by android, or by com.android.shell
#            after an earlier vibrate stage, which puts its own 1 and its 0
#            back through the shell) and the runtime neither read nor wrote
#            it; chosen host, read and left; LatinIME's view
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
#            the same at the stage's end as after the first decision. The
#            stage begins once the runtime's job for the keyboard haptics
#            overlay is done (its stop of LatinIME closes a keyboard shown
#            then for a moment). A
#            start with the default or the host's checks it, guest, host;
#            one with the guest's guest, host. Camera2 is started again by
#            a later stage
#   notifications
#            the guest's notifications to the host (van_vm_host.notifications
#            on, the synthetic host's VAN_BRIDGES_NOTIFICATIONS; a run with
#            this stage only): the runtime installed the notification helper
#            (pm: its version) and allowed its listener (the notification
#            service's allowed and user-set lines; Settings.Secure
#            enabled_notification_listeners), the host's state connected
#            and Android's keyboard notification at the host
#            ("qwerty2 configured"); no launcher icon of it (no
#            MAIN/LAUNCHER activity, and the launcher's app list, scrolled
#            through, without its label); a shell post (cmd notification
#            post, a title and text with Chinese in it) at the host with
#            its package, app, title, text and flags 0 and the app's icon
#            as its image (a PNG of 48 to 144 px a side), sent once on the
#            channel (a second post names its id alone: one "image" line
#            in the runtime log); a large icon (a 200 x 100 PNG) as a PNG
#            of 144 x 72, one given as a file: URI (Icon's TYPE_URI, never
#            read) with the app's icon, a big picture (800 x 400; a URI of
#            the system's bitmap offload provider on API 37) as a JPEG of
#            480 x 240,
#            a conversation whose sender has no avatar with the app's
#            icon and its sender's name, without an avatar; the test's
#            conversation poster (tests/bridges/poster, installed with its
#            notification permission and uninstalled at the stage's end)
#            through Android's MessagingStyle: one-to-one, its sender's name,
#            its title empty, not a group, its shortcut id, the sender's
#            bitmap icon as the avatar (a PNG) beside the large icon as the
#            image (another id); a group, the last sender's name and avatar,
#            the title, the group flag, the other sender, the large icon as
#            the group's icon (the image's id), the user's own message not
#            a participant; no sender's name in the runtime log or the
#            helper's logcat; the first post's removal
#            (snoozed: reason 18) too; a tap of the keyboard notification
#            (van_vm_notification_open(), the host's open file) fires its
#            content intent: Settings' physical keyboard page in front
#            within 30 s, the host's "opened ... sent", its removal (the
#            listener's cancel of an auto-cancel one: reason 10), the
#            helper's activity not in Recents; a tap of a key that is gone
#            "gone"; no key in the runtime log or the helper's logcat
#            (a key's package and hash instead); a tap on a guest locked
#            with a PIN (set and cleared here) unlocked 40 s later:
#            answered only after the unlock ("no-intent"); the user's
#            turn-off (disallow_listener, as Settings' toggle): revoked,
#            never allowed or connected again over 65 s, then turned on
#            by hand: connected; the switch off (a live change): the
#            helper uninstalled (no user-set record left), the host's
#            state none; on again: installed and allowed anew, connected;
#            no crash or ANR of the helper. Before the fingerprint stage,
#            which sets a PIN of its own.
#            API 33 posts no keyboard notification and a shell post
#            cannot carry a content intent: there a tap of a shell post
#            is answered "no-intent" (the post kept, the helper's
#            activity not in Recents, its log line "open
#            com.android.shell #<hash>: no-intent" instead), and the
#            history at a connection is a shell post left in place
#            across the off and on at the stage's end
#   fingerprint
#            the guest's fingerprint requests (van_vm_host.fingerprint_request:
#            the runtime's one logcat of the HAL's, the power service's and
#            the framework's client lines) and the synthetic host's answers
#            to them, as the app answers after Face ID, with its prompts (no
#            touch of the test's but the panel key's): a PIN set
#            (locksettings), Settings' fingerprint list
#            (android.settings.FINGERPRINT_SETTINGS: its PIN check, then its
#            enrolment) ends the enrolment within 240 s with one print in
#            dumpsys fingerprint, the host having heard "enroll" and its end
#            ("none") and touched by itself (a keyguard over it, or the
#            display asleep, is woken and dismissed with the PIN, the list
#            started again when it went; each of its screens is kept:
#            out/fingerprint-enrol-<n>.xml); then 20 s on the list, which
#            listens to identify a touch, with two touches of the panel's key
#            (VAN_BRIDGES_TOUCH_FILE): both identified by the HAL, the
#            runtime's identify lines (the list's and its two after the
#            touches; the guest's lines of the HAL and of the framework's
#            clients kept: out/fingerprint-list-logcat.txt), no request
#            heard, no touch of the host's, and one
#            prompt of the host's since the enrolment began, its own (its
#            second enroll session without one); on the lock screen no
#            request while the display sleeps, an "authenticate" once it is
#            on, answered once (VAN_BRIDGES_FINGER_FILE 2, a stranger's:
#            onAuthenticationFailed, the keyguard stays, no second touch);
#            the display off ("none") and on ("authenticate"), answered with
#            finger 1 after one prompt: unlocked within 15 s
#            (onAuthenticationSucceeded), the request ended ("none"); the
#            runtime's logcat runs once in the guest (its CPU time printed);
#            then the PIN is cleared
#   modem    from 240 s of guest uptime on and 60 s after its first
#            capture: the radio HAL on the runtime's modem (the second
#            console's vport9p1) started once and running with the same
#            pid, no tombstone of it, gsm.sim.state LOADED with the
#            virtual SIM (ABSENT with --sim off),
#            sys.init.updatable_crashing not set for it, no ANR of
#            com.android.phone and no wait of it for the radio services
#   cellular the virtual SIM (needs --sim on), from 240 s of guest uptime
#            on: the SIM loaded (310260; its name the carrier
#            configuration's where that overrides the SIM's), the network
#            "Virtual Network" 310260, LTE, voice and data in service
#            (dumpsys telephony.registry); the guest's Wi-Fi off
#            (svc wifi disable; with --wifi off it finds no network and
#            is left as it is): a cellular network the default within 90
#            s, eth0 (the radio HAL's data interface, virtio-net) with
#            10.0.2.15/24, "localhost." through its DNS (10.0.2.3) the
#            host's address 10.0.2.2, an HTTP fetch of 100 KiB from the
#            host's 127.0.0.1 through 10.0.2.2 whole, example.com when the
#            host reaches it; cellular-validated: the runtime wrote the
#            guest's captive_portal_mode 0 on the fresh data (its guest
#            setting for the host's network, the Wi-Fi's or the virtual
#            SIM's mobile data), the guest's mode is 0 and the cellular
#            network VALIDATED (within 30 s), whether or not the host
#            reaches Google's probe addresses (reported); the Wi-Fi on
#            again and joined (with --wifi on); a dial (am
#            start CALL) answered by the modem (a simulated call) and,
#            after the end call key, no call left, an SMS (ISms through
#            the shell) taken by the modem without an error; the radio HAL
#            the same process since the boot's 240 s, no tombstone, crash
#            or ANR of it or of com.android.phone
#   calls    the modem's calls (needs --sim on; van_vm_host version 7 of
#            the synthetic host, its call file), from 240 s of guest
#            uptime on with voice in service, fictional numbers (NANP
#            202-555-01XX) and one emergency number that only the host
#            gets: a simulated outgoing call (am start CALL) dialling,
#            alerting and active in the radio log's call lists, off-hook,
#            ended by the end call key; the host's incoming call ringing
#            (call state 1; another of the host's meanwhile refused at
#            once, van_vm_modem_incoming_call() -1 and the runtime's line,
#            the ringing one going on), answered by the call key, active,
#            ended; an
#            unknown caller's (no number) ringing, rejected by the end call
#            key; with
#            the outgoing calls live to the host, a dial reaching the
#            host's call_handoff with its number, the host's cancel (the
#            iOS prompt's) ending the guest's call; a hand-off the host
#            connects active in the guest and the guest's end reaching
#            the host; with the outgoing calls simulated again, 112
#            through Android's emergency path (CALL_PRIVILEGED, as root)
#            reaching the host as an emergency number, cancelled and
#            ended; Telecom's records of the six calls (dialling or
#            ringing, active or not, disconnected), no number in the
#            runtime log, the radio HAL the same process, no tombstone,
#            crash or ANR of it or of com.android.phone and no line the
#            HAL could not parse
#   uwb      from 240 s of guest uptime on: the UWB stack initialized on
#            the runtime's controller (UwbServiceCore "Initialization
#            success"), no bug report, no SIGSYS of media.c2's HAL
#   health   no tombstone, ANR, crash or ANR dialog, restart loop or bug
#            report but the known failures of PLAN items not done yet
#            (media.c2's SIGSYS, which any native-stack dump brings), which
#            are listed, and no process that keeps more than half a vCPU
#            busy over 30 s (/proc/<pid>/stat), sampled from 90 s after
#            boot completion on (the boot's own work settled)
#   offs     with the camera and location on, a vibration of a minute
#            playing and a fingerprint request open (an authenticate the
#            runtime read from one HAL line in the guest's log, as a real
#            one would take the front from Camera2; finger file 0: no
#            touch), a stop request (the synthetic host's
#            VAN_BRIDGES_STOP_FILE: van_vm_stop()'s stop, no guest
#            shutdown) ends the run within 120 s; the runtime turned all
#            three off at the run's end (the host's vibrate(0, 0)) and
#            ended the request (one "none" at the host after the stop) and
#            nothing the run turned on is left on (runtime.log; also its
#            sound card's counts); after the calls stage, first a call
#            handed to the host that the host connects (before Camera2:
#            the in-call screen comes to the front), left open: the
#            runtime ended it at the run's end ("android: call hand-off
#            <id> ended at the run's end") and the host heard its guest
#            end after the stop; after the bluetooth stage, the
#            controller's counts at the run's end show an inquiry it ended,
#            after the bluetooth-le stage its LE counts the stage's scan,
#            connection, ATT requests and notifications, and nothing of the
#            host's Bluetooth is left on; it ends the run, so it is last
#
#   android-bridges-test.sh (--work <kernel work dir> | --kernel <freestanding image>)
#                           --launcher <van-run-bridges> --image <installed image dir>
#                           --vanimg <vanimg> --gfx <libvan_gfx.so> [--vcpus N] [--low-window]
#                           [--selinux enforcing|permissive] [--timeout S] [--scratch <dir>]
#                           [--stages "<names>"] [--keyboard default|host|guest]
#                           [--bluetooth on|off] [--wifi on|off] [--sim on|off]
#
# On the older supported levels (images/README.md, Support) not every stage
# applies: API 33 to 35 have no radio HAL on the modem port (no modem,
# cellular and calls stages) and no UWB port (no uwb), and their image's
# show_ime_with_hard_keyboard is 1 (no keyboard stage: runtime-vm-darwin's
# checks cover their keyboard); API 33's Bluetooth logs no discovery state
# (no bluetooth stage), and its HIDL fingerprint HAL logs no session (no
# fingerprint stage: the runtime hears no request); a caller names the
# others with --stages. The
# camera providers' instances are read from an <fqname> or, on 33 and 34,
# an interface's <instance> (33's ranchu provider from the vendor's own
# manifest.xml); before 35 the vibrate and offs stages run cmd
# vibrator_manager as root (vibrator_cmd), on 33 the vibrate stage's
# input method settings may have the selection recorded in their history
# (keyboard_haptics: a package change's record, from the value before
# the overlay or the fresh data's only), and after the notifications stage's off the
# helper's listener keeps its user-set record.
#
# --bluetooth off: the synthetic host offers no LE central
# (VAN_BRIDGES_BLUETOOTH=off), as the app's Bluetooth switch off: the
# controller has no radio, and the default stages leave out bluetooth-le.
# --wifi off: no wifi.backend and the synthetic host's network 0
# (VAN_BRIDGES_WIFI=off), as the app's Wi-Fi network switch off: the
# access point is off (the guest's Wi-Fi finds no network), the default
# stages leave out wifi and webview-net, and with --sim on the virtual
# SIM's mobile data is the guest's only network.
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
usage="usage: android-bridges-test.sh (--work <dir> | --kernel <image>) --launcher <van-run-bridges> --image <dir> --vanimg <file> --gfx <file> [--vcpus N] [--low-window] [--selinux enforcing|permissive] [--timeout S] [--scratch <dir>] [--stages \"<names>\"] [--keyboard default|host|guest] [--bluetooth on|off] [--wifi on|off] [--sim on|off]"
work= kernel= launcher= image= vanimg= gfx= selinux=enforcing timeout_s=2400 scratch=${VAN_TEST_SCRATCH:-}
vcpus=4 low_window=0 stages="bluetooth bluetooth-le camera sensors gps battery audio-out audio-in wifi webview-net vibrate keyboard notifications fingerprint modem cellular calls uwb health offs"
stages_given=0
keyboard=default bluetooth=on wifi=on sim=on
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
	--stages) stages=$2; stages_given=1; shift 2 ;;
	--bluetooth) bluetooth=$2; shift 2 ;;
	--keyboard) keyboard=$2; shift 2 ;;
	--wifi) wifi=$2; shift 2 ;;
	--sim) sim=$2; shift 2 ;;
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
case $bluetooth in on|off) ;; *) echo "$usage" >&2; exit 2 ;; esac
case $wifi in on|off) ;; *) echo "$usage" >&2; exit 2 ;; esac
case $sim in on|off) ;; *) echo "$usage" >&2; exit 2 ;; esac
if [ "$bluetooth" = off ]; then
	if [ "$stages_given" -eq 0 ]; then
		stages=${stages/bluetooth-le /}
	elif case " $stages " in *" bluetooth-le "*) true ;; *) false ;; esac; then
		echo "android-bridges-test: bluetooth-le needs --bluetooth on" >&2
		exit 2
	fi
fi
# the wifi and webview-net stages are the Wi-Fi's access point's
if [ "$wifi" = off ]; then
	if [ "$stages_given" -eq 0 ]; then
		stages=${stages/wifi webview-net /}
	else
		for s in wifi webview-net; do
			case " $stages " in *" $s "*)
				echo "android-bridges-test: the $s stage needs the Wi-Fi's network (--wifi on)" >&2
				exit 2 ;;
			esac
		done
	fi
fi
for s in $stages; do
	case $s in camera|sensors|gps|battery|bluetooth|bluetooth-le|audio-out|audio-in|wifi|webview-net|vibrate|keyboard|notifications|fingerprint|modem|cellular|calls|uwb|health|offs) ;;
	*) echo "android-bridges-test: no stage $s" >&2; exit 2 ;;
	esac
done
# the cellular and calls stages are the virtual SIM's
case " $stages " in *" cellular "*) [ "$sim" = on ] ||
	{ echo "android-bridges-test: the cellular stage needs the virtual SIM (--sim on)" >&2; exit 2; } ;; esac
case " $stages " in *" calls "*) [ "$sim" = on ] ||
	{ echo "android-bridges-test: the calls stage needs the virtual SIM (--sim on)" >&2; exit 2; } ;; esac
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
# Stage $1 runs before stage $2
earlier() {
	local s
	for s in $stages; do
		[ "$s" != "$2" ] || return 1
		[ "$s" != "$1" ] || return 0
	done
	return 1
}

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
      --working-set none)
[ "$wifi" = off ] || args+=(--option wifi.backend=slirp)
[ "$low_window" -eq 0 ] || args+=(--low-window)
[ "$sim" = off ] || args+=(--option net.backend=slirp --ext android.sim=on)
stop_file=$scratch/stop-request battery_hold=$scratch/battery-hold finger_file=$scratch/finger
keyboard_file=$scratch/keyboard touch_file=$scratch/touch call_file=$scratch/calls
notifications_file=$scratch/notifications notification_open=$scratch/notification-open
# the calls stage's numbers: fictional (NANP 202-555-01XX), and an
# emergency number (only the synthetic host gets it; nothing is called)
call_number=2025550123 call_incoming=12025550142 call_emergency=112
rm -f "$stop_file" "$battery_hold" "$finger_file" "$keyboard_file" "$touch_file" "$call_file" "$notifications_file" \
	"$notification_open"
# the guest's notifications only with their stage (else never chosen: the
# runtime leaves the guest's helper alone)
notifications=default
has notifications && notifications=on
# the host's battery steps (low, charging) end with the battery stage, or
# never start without it: no low-battery or charging sound in the audio
# stages
has battery || : >"$battery_hold"
start=$(date +%s)
VAN_BRIDGES_BLUETOOTH=$bluetooth VAN_BRIDGES_WIFI=$wifi \
VAN_BRIDGES_STOP_FILE=$stop_file VAN_BRIDGES_STOP_WAIT=$timeout_s VAN_BRIDGES_BATTERY_HOLD=$battery_hold \
	VAN_BRIDGES_FINGER_FILE=$finger_file VAN_BRIDGES_TOUCH_FILE=$touch_file VAN_BRIDGES_KEYBOARD=$keyboard \
	VAN_BRIDGES_KEYBOARD_FILE=$keyboard_file VAN_BRIDGES_CALL_FILE=$call_file VAN_BRIDGES_NOTIFICATIONS=$notifications \
	VAN_BRIDGES_NOTIFICATIONS_FILE=$notifications_file VAN_BRIDGES_NOTIFICATION_OPEN_FILE=$notification_open \
	__EGL_VENDOR_LIBRARY_FILENAMES=$mesa \
	"$launcher" "${args[@]}" </dev/null >"$scratch/run.out" 2>&1 &
runner=$!
stop_kernel() {
	[ -z "${snapshotting:-}" ] || kill -TERM "$snapshotting" 2>/dev/null || true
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
sdk=$(adb 'getprop ro.build.version.sdk' | tr -d '\r\n')
case $sdk in ''|*[!0-9]*) fail "ro.build.version.sdk is '$sdk'" ;; esac
# VibratorManagerService's shell command (cmd vibrator_manager): before API
# 35 its vibrations have the usage TOUCH, which the service ignores from a
# process in the background (status ignored_background), as the shell's
# is: there as root, whose uid the service has no process state of (so in
# the foreground)
vibrator_cmd() {
	if [ "$sdk" -lt 35 ]; then echo "su 0 cmd vibrator_manager"; else echo "cmd vibrator_manager"; fi
}
# The secure settings right after the runtime's keyboard haptics overlay
# (the vibrate stage's check of Android's input method settings):
# SettingsProvider keeps only a table's latest 20 operations, and the
# stage may come minutes later. In the background from the boot, its own
# adb error file; its outcome in $out/settings-overlay.{since,at,txt,done}
# or .err. First, at once, the input method subtype history with the
# guest's time of its read (settings-overlay.history: API 33's check
# takes it as the value before the overlay where it was read before the
# overlay's APK was written)
overlay_snapshot() {
	local t line apk since a
	sadb() {
		timeout 90 python3 -I -B "$root/runtime/scripts/adb.py" --runtime-log "$logs/runtime.log" --timeout 60 \
			shell "$1" </dev/null 2>"$scratch/adb-snapshot.err" | tr -d '\r'
	}
	sadb 'echo $(date +%s) $(settings get secure input_methods_subtype_history)' >"$out/settings-overlay.history"
	t=$(( $(date +%s) + 400 ))
	until line=$(grep -m 1 -E '^van-rt: android: guest overlay org\.virtualandroidnext\.latinime\.haptics( installed and enabled | enabled \(installed|: enabled in the guest|: version [0-9]+, disabled| not installed|: not installed after)' \
		"$logs/runtime.log"); do
		kill -0 "$runner" 2>/dev/null || { echo "the kernel exited" >"$out/settings-overlay.err"; return; }
		[ "$(date +%s)" -lt "$t" ] || { echo "no outcome of the overlay within 400 s" >"$out/settings-overlay.err"; return; }
		sleep 1
	done
	# InputMethodManagerService writes within a second of a force-stop
	sleep 2
	apk=$(sadb "pm path org.virtualandroidnext.latinime.haptics" | sed -n 's/^package://p' | head -n 1)
	since=$(sadb "stat -c %Y $apk")
	sadb 'dumpsys settings' >"$out/settings-overlay.txt"
	a=$(sadb 'echo $(date +%s) $(date +%z) $(cut -d" " -f1 /proc/uptime)')
	case $since in
	''|*[!0-9]*) echo "no time of the overlay's APK ($apk): '$since' ($(tr '\n' ' ' <"$scratch/adb-snapshot.err"))" \
		>"$out/settings-overlay.err"; return ;;
	esac
	printf '%s\n' "$since" >"$out/settings-overlay.since"
	printf '%s\n' "$a" >"$out/settings-overlay.at"
	printf '%s\n' "$line" >"$out/settings-overlay.done"
}
snapshotting=
rm -f "$out"/settings-overlay.*
if has vibrate; then
	overlay_snapshot &
	snapshotting=$!
fi
say "sys.boot_completed=1 $(( $(date +%s) - start )) s after launch ($vcpus vCPUs$([ "$low_window" -eq 0 ] || echo ', low window'), $selinux, keyboard $keyboard, bluetooth $bluetooth, wifi $wifi, sim $sim)"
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

# The screen's views in $out/ui.xml; a dump that failed leaves uiautomator's
# message there, not an earlier screen
ui() {
	adb 'rm -f /data/local/tmp/ui.xml; m=$(uiautomator dump /data/local/tmp/ui.xml 2>&1); cat /data/local/tmp/ui.xml 2>/dev/null || echo "uiautomator: $m"' >"$out/ui.xml"
}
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
	# a provider's instance: its <fqname> (ICameraProvider/<instance>), or
	# on older vendors (API 33, 34) its interface's <instance>
	fq_r=$(adb 'cat /vendor/etc/vintf/manifest/*camera.provider.ranchu*.xml' | tr -d '\r\n' |
		sed -n -e 's|.*<fqname>[^<]*ICameraProvider/\([^<]*\)</fqname>.*|\1|p;t' \
			-e 's|.*<name>ICameraProvider</name> *<instance>\([^<]*\)</instance>.*|\1|p')
	# API 33: the ranchu provider (HIDL 2.4, legacy/0) is in the vendor's
	# own manifest, without a fragment of its own
	[ -n "$fq_r" ] || fq_r=$(adb 'cat /vendor/etc/vintf/manifest.xml' | tr -d '\r\n' |
		sed -n 's|.*<name>android\.hardware\.camera\.provider</name> *<transport>hwbinder</transport> *<fqname>[^<]*ICameraProvider/\([^<]*\)</fqname>.*|\1|p')
	fq_g=$(adb 'cat /vendor/etc/vintf/manifest/*camera.provider*google*.xml' | tr -d '\r\n' |
		sed -n -e 's|.*<fqname>[^<]*ICameraProvider/\([^<]*\)</fqname>.*|\1|p;t' \
			-e 's|.*<name>ICameraProvider</name> *<instance>\([^<]*\)</instance>.*|\1|p')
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
	# from here on 80 % discharging (the host holds it)
	: >"$battery_hold"
	t=$(( $(date +%s) + 30 ))
	until grep -a -q '^van-run-bridges: battery held at ' "$logs/kernel.log"; do
		alive
		before "$t" || fail "the host did not hold its battery"
		sleep 1
	done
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

# The BLE probe (tests/bridges/bleprobe): am instrument with these
# arguments, its output into the file, up to $3 s
ble_probe() {
	timeout $(($3 + 60)) python3 -I -B "$root/runtime/scripts/adb.py" --runtime-log "$logs/runtime.log" \
		--timeout "$3" shell "am instrument -w -r $1 org.virtualandroidnext.bleprobe/.Probe" </dev/null >"$2" \
		2>"$scratch/adb.err" || fail "the BLE probe: $(tr '\n' ' ' <"$scratch/adb.err")"
}

stage_bluetooth_le() {
	local t pids
	t=$((booted + 120))
	until adb 'dumpsys bluetooth_manager' >"$out/ble-on.txt" &&
		python3 -I -B "$check" bluetooth-on "$out/ble-on.txt" >"$out/ble-on.check" 2>&1; do
		alive
		before "$t" || { cat "$out/ble-on.check"; fail "Bluetooth is not on within 120 s of boot completion"; }
		sleep 5
	done
	pids=$(bt_pids)
	base64 -d "$here/bridges/bleprobe/bleprobe.apk.b64" >"$out/bleprobe.apk"
	timeout 150 python3 -I -B "$root/runtime/scripts/adb.py" --runtime-log "$logs/runtime.log" --timeout 120 \
		push "$out/bleprobe.apk" /data/local/tmp/bleprobe.apk </dev/null >/dev/null 2>"$scratch/adb.err" ||
		fail "the BLE probe's push: $(tr '\n' ' ' <"$scratch/adb.err")"
	adb 'pm install -g -r /data/local/tmp/bleprobe.apk' >"$out/ble-install.txt"
	grep -q '^Success' "$out/ble-install.txt" || fail "the BLE probe's install: $(tr '\n' ' ' <"$out/ble-install.txt")"
	# the scan: VAN Pulse (connectable) and the beacon, counts only
	ble_probe "-e mode scan -e scan_ms 15000" "$out/ble-scan.txt" 120
	python3 -I -B "$check" ble-probe "$out/ble-scan.txt" --mode scan --devices 2 --connectable 1 ||
		fail "the guest's LE scan"
	# VAN Pulse end to end
	ble_probe "-e name 'VAN Pulse'" "$out/ble-gatt.txt" 300
	python3 -I -B "$check" ble-probe "$out/ble-gatt.txt" --mode gatt || fail "the guest's GATT client on VAN Pulse"
	# the host's side (the feeder writes its lines within a second)
	t=$(( $(date +%s) + 10 ))
	until python3 -I -B "$check" ble-host "$logs/kernel.log" "$logs/runtime.log" >"$out/ble-host.check" 2>&1; do
		alive
		before "$t" || { cat "$out/ble-host.check"; fail "the host's LE central"; }
		sleep 1
	done
	cat "$out/ble-host.check"
	adb 'logcat -b crash -d' >"$out/ble-crash.txt"
	[ "$(bt_pids)" = "$pids" ] || fail "the Bluetooth HAL or app is not the same process ($pids, now $(bt_pids))"
	if grep -E 'Process: com\.android\.bluetooth|Cmdline: \S*bluetooth' "$out/ble-crash.txt" >"$out/ble-crash.found"; then
		fail "a Bluetooth crash: $(head -n 1 "$out/ble-crash.found")"
	fi
	adb 'pm uninstall org.virtualandroidnext.bleprobe; rm -f /data/local/tmp/bleprobe.apk' >/dev/null
	say "bluetooth-le: PASS"
}

stage_vibrate() {
	local t dev i reading probing n0 n1
	# the runtime's guest setting for vibrations, after the boot completed
	t=$(( $(date +%s) + 180 ))
	until grep -q '^van-rt: android: guest setting vibrate_input_devices = 1' "$logs/runtime.log"; do
		alive
		before "$t" || fail "the runtime did not set the guest's vibrate_input_devices"
		sleep 2
	done
	grep '^van-rt: android: guest setting vibrate_input_devices' "$logs/runtime.log" | sed 's/^van-rt: android: /android-bridges-test: /'
	[ "$(adb 'settings get system vibrate_input_devices' | tr -d '\r\n')" = 1 ] ||
		fail "the guest's vibrate_input_devices is not 1"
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
		adb "$(vibrator_cmd) synced -f -d van-bridges-test oneshot -a 300 200" >"$out/vibrate-cmd-$i.txt"
		sleep 1
	done
	# Android writes each play (EV_FF) without a SYN_REPORT, and Linux
	# passes queued events to the device's readers only at a SYN_REPORT
	# (or when its queue fills): one, as root, so getevent sees the plays
	adb "su 0 sendevent $dev 0 0 0" >/dev/null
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
	# touch and keyboard haptic feedback: Android's InputManager does not
	# play a prebaked effect on input devices (the documented limit)
	n0=$(adb 'logcat -d -s InputManager:W' | grep -c "Input devices don't support segment Prebaked") || true
	adb "$(vibrator_cmd) synced -f -d van-bridges-test prebaked 0" >"$out/vibrate-prebaked.txt"
	sleep 2
	n1=$(adb 'logcat -d -s InputManager:W' | grep -c "Input devices don't support segment Prebaked") || true
	say "vibrate: a prebaked click: InputManager's 'not supported' warnings $n0 -> $n1"
	[ "${n1:-0}" -gt "${n0:-0}" ] ||
		fail "a prebaked click was not refused by the input devices: the documented limit changed"
	keyboard_haptics
	say "vibrate: PASS"
}

# The keyboard haptics overlay (runtime/README.md, Guest settings): the
# runtime's install on the fresh data, then LatinIME's key presses at the
# host as 12 ms steps
keyboard_haptics() {
	local t ime frame x keys=4 prev since now zone up overlay=org.virtualandroidnext.latinime.haptics
	t=$(( $(date +%s) + 180 ))
	until grep -q "^van-rt: android: guest overlay $overlay installed and enabled (the guest's data had none)" \
		"$logs/runtime.log"; do
		alive
		before "$t" || {
			grep '^van-rt: android: guest overlay ' "$logs/runtime.log" >&2 || true
			fail "the runtime did not install the keyboard haptics overlay"
		}
		sleep 2
	done
	grep '^van-rt: android: guest overlay ' "$logs/runtime.log" | sed 's/^van-rt: android: /android-bridges-test: /'
	adb 'cmd overlay list com.android.inputmethod.latin' >"$out/overlays-latin.txt"
	grep -q "^\[x\] $overlay\$" "$out/overlays-latin.txt" ||
		fail "the overlay is not enabled: $(tr '\n' ' ' <"$out/overlays-latin.txt")"
	# Android's input method settings not written from the overlay's
	# install on (its APK's time, in the guest's seconds since the epoch:
	# its enable and LatinIME's stop came after it), as
	# InputMethodManagerService writes them within a second of a
	# force-stop of the selected input method's package: the secure
	# settings 2 s after the runtime's line (overlay_snapshot); the
	# history's times have no zone (bridges-check.py ime-writes). On API
	# 33 a package change (the overlay's install and enable, as any app's)
	# makes InputMethodManagerService record the selection, unchanged, in
	# the subtype history (--history-records-selection): the history then
	# is its value before the overlay (read before its APK was written),
	# or the fresh data's "<ime>;-1" became the selection alone
	local records=() read_at history_before
	if [ "$sdk" -eq 33 ]; then
		records=(--history-records-selection)
		read -r read_at history_before <"$out/settings-overlay.history" || true
	fi
	t=$(( $(date +%s) + 120 ))
	until [ -f "$out/settings-overlay.done" ] || [ -f "$out/settings-overlay.err" ]; do
		alive
		before "$t" || fail "no snapshot of the secure settings after the overlay within 120 s"
		sleep 1
	done
	[ ! -f "$out/settings-overlay.err" ] || fail "the secure settings after the overlay: $(cat "$out/settings-overlay.err")"
	since=$(cat "$out/settings-overlay.since")
	read -r now zone up <"$out/settings-overlay.at"
	say "vibrate: the secure settings $(( now - since )) s after the overlay's install"
	if [ "$sdk" -eq 33 ]; then
		case $read_at in
		''|*[!0-9]*) say "vibrate: no read of the subtype history before the overlay: the fresh data's value taken" ;;
		*)	if [ "$read_at" -lt "$since" ] && [ -n "$history_before" ] && [ "$history_before" != null ]; then
				say "vibrate: the subtype history $(( since - read_at )) s before the overlay's APK: $history_before"
				records+=(--history-before "$history_before")
			else
				say "vibrate: the subtype history read $(( read_at - since )) s after the overlay's APK: the fresh data's value taken"
			fi ;;
		esac
	fi
	python3 -I -B "$check" ime-writes "$out/settings-overlay.txt" --since "$since" --now "$now" --uptime "$up" \
		--zone "$zone" ${records[@]+"${records[@]}"} || fail "the overlay's install wrote Android's input method settings"
	# LatinIME's exits, the latest first (the stop's: USER REQUESTED, STOP APP)
	adb 'dumpsys activity exit-info com.android.inputmethod.latin' >"$out/exit-info-latin.txt"
	grep -m 2 -o 'reason=[0-9]* ([A-Z_ ]*) subreason=[0-9]* ([A-Z_ ]*)' "$out/exit-info-latin.txt" |
		sed 's/^/android-bridges-test: vibrate: an exit of LatinIME: /' || true
	# the soft keyboard with the virtio keyboard attached: the guest's
	# setting for it, restored after the stage; only once the runtime's
	# keyboard made its boot decision on it (every keyboard logs one; a
	# try that failed is not one), so that decision never sees this
	# stage's 1
	t=$(( $(date +%s) + 180 ))
	until grep -E -q '^van-rt: android: guest setting show_ime_with_hard_keyboard( = [01] |: untouched |: 1 already |: not applied )' \
		"$logs/runtime.log"; do
		alive
		before "$t" || fail "no keyboard decision of the runtime's in its log within 180 s"
		sleep 2
	done
	prev=$(adb 'settings get secure show_ime_with_hard_keyboard' | tr -d '\r\n')
	adb 'settings put secure show_ime_with_hard_keyboard 1' >/dev/null
	adb 'am start -a com.android.settings.action.SETTINGS_SEARCH' >/dev/null
	t=$(( $(date +%s) + 60 ))
	ime=
	until adb 'dumpsys window windows' >"$out/ime-window.txt" &&
		ime=$(python3 -I -B "$check" ime-frame "$out/ime-window.txt" 2>/dev/null); do
		alive
		before "$t" || fail "LatinIME's soft keyboard did not show in Settings' search"
		# the field without the focus: a tap on it
		ui
		tap android:id/search_src_text || true
		sleep 3
	done
	read -r -a frame <<<"$ime"
	say "vibrate: the soft keyboard at [${frame[0]},${frame[1]}][${frame[2]},${frame[3]}]"
	# LatinIME's creation of its keyboard view vibrates once too (its emoji
	# palette's set-up calls the key-press feedback): before the count
	sleep 2
	grep -a '^van-run-bridges: vibrate ' "$logs/kernel.log" >"$out/host-vibrate-keys-0.txt" || true
	# letter keys of the second row: the area is LatinIME's suggestion
	# strip (its top 15 %) over four rows of keys, the second 36..58 % down
	for x in 3 4 5 6; do
		adb "input tap $(( frame[0] + (frame[2] - frame[0]) * x / 10 )) $(( frame[1] + (frame[3] - frame[1]) * 47 / 100 ))" \
			>/dev/null
		sleep 1
	done
	sleep 1
	adb 'dumpsys vibrator_manager' >"$out/vibrator_manager-keys.txt"
	grep -a '^van-run-bridges: vibrate ' "$logs/kernel.log" >"$out/host-vibrate-keys.txt" || true
	adb 'input keyevent KEYCODE_BACK; input keyevent KEYCODE_HOME' >/dev/null
	if [ "$prev" = null ]; then
		adb 'settings delete secure show_ime_with_hard_keyboard' >/dev/null
	else
		adb "settings put secure show_ime_with_hard_keyboard $prev" >/dev/null
	fi
	grep -a 'ResourceUtils: Find override value: resource=keypress_vibration_durations' "$logs/logcat.log" |
		tail -n 1 | sed 's/^/android-bridges-test: /' || true
	python3 -I -B "$check" keyboard-haptics "$out/vibrator_manager-keys.txt" "$out/host-vibrate-keys.txt" \
		--before "$out/host-vibrate-keys-0.txt" --count "$keys" --duration 12 || fail "keyboard haptics"
	# Settings' search took the front from Camera2: a later stage starts it again
	camera_on=0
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

# The runtime's job for the keyboard haptics overlay done (the host
# vibrates: it runs on every boot), its outcome logged: its stop of
# LatinIME closes a keyboard shown then for a moment
overlay_done() {
	local t
	t=$(( $(date +%s) + 240 ))
	until grep -E -q '^van-rt: android: guest overlay org\.virtualandroidnext\.latinime\.haptics( installed and enabled | enabled \(installed|: enabled in the guest|: version [0-9]+, disabled| not installed|: not installed after)' \
		"$logs/runtime.log"; do
		alive
		before "$t" || fail "keyboard: no outcome of the runtime's keyboard haptics overlay within 240 s"
		sleep 2
	done
}

stage_keyboard() {
	local selection now
	# the Settings search comes to the front: a later stage starts Camera2
	# again
	camera_on=0
	overlay_done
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
		# the image's 0; an earlier vibrate stage of this run put its own 1
		# and the 0 back through the shell
		if earlier vibrate keyboard; then
			kbd_setting --value 0 --by com.android.shell
		else
			kbd_setting --value 0 --by android
		fi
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

# The guest's fingerprint requests the host heard (the synthetic host's
# "fingerprint: request <kind>" lines) since byte $1 of kernel.log
requests_since() {
	tail -c +$(($1 + 1)) "$logs/kernel.log" | { grep -a -o '^van-run-bridges: fingerprint: request [a-z]*' || true; } |
		sed 's/.* request //' | tr '\n' ' ' | sed 's/ $//'
}
# Waits up to $3 s for the host to hear request $2 since byte $1
await_request() {
	local t=$(( $(date +%s) + $3 ))
	until tail -c +$(($1 + 1)) "$logs/kernel.log" | grep -a -q "^van-run-bridges: fingerprint: request $2\$"; do
		alive
		before "$t" || fail "the host did not hear the guest's request '$2' within $3 s (heard: $(requests_since "$1"))"
		sleep 0.5
	done
}
# The synthetic host's touches since byte $1 (finger <id> down)
touches_since() {
	tail -c +$(($1 + 1)) "$logs/kernel.log" | grep -a -c '^van-run-bridges: fingerprint: finger [0-9]* down$' || true
}
# The synthetic host's prompts since byte $1, as the app makes them
# ("prompt for <kind>"), and the lines of the requests that went without
# one
prompts_since() {
	tail -c +$(($1 + 1)) "$logs/kernel.log" | grep -a -c '^van-run-bridges: fingerprint: prompt for ' || true
}
unprompted_since() {
	tail -c +$(($1 + 1)) "$logs/kernel.log" | grep -a -c '^van-run-bridges: fingerprint: [a-z]* without a prompt' || true
}
# The runtime's identifies of Settings' fingerprint list since byte $1 of
# runtime.log
identifies_since() {
	tail -c +$(($1 + 1)) "$logs/runtime.log" |
		grep -c "^van-rt: android: fingerprint requests: Settings' fingerprint list listens to identify a touch" || true
}
# Settings' fingerprint list in front
fingerprint_list() { adb 'dumpsys activity activities' | grep -q 'topResumedActivity=.*com.android.settings/.*FingerprintSettings'; }
keyguard() { adb 'dumpsys window' | grep -o 'isKeyguardShowing=[a-z]*' | head -n 1 | cut -d= -f2; }
# The HAL's successes in the guest's log buffer (logged at debug level,
# which the run's logcat leaves out); its tag only: adbd logs each shell
# command it runs, this one's words among them
hal_successes() {
	adb "logcat -d -s fingerprint-service.ranchu:V | grep -c onAuthenticationSucceeded; true" | tr -d '\r\n'
}
# The display off and on again: the keyguard shows
lock_screen() {
	local t
	adb 'input keyevent 26' >/dev/null
	sleep 3
	adb 'input keyevent 26' >/dev/null
	t=$(( $(date +%s) + 20 ))
	until [ "$(keyguard)" = true ]; do
		alive
		before "$t" || fail "no keyguard after the display went off and on"
		sleep 1
	done
}

# Settings' enrolment in front again (with the PIN set): the guest woken,
# a keyguard over it dismissed with the PIN on its bouncer, the enrolment
# started again from the fingerprint list when it is no longer the top
# activity (3 times at most; the prompts count from the last start,
# byte $k_enrol of kernel.log)
enrol_restarts=0 k_enrol=0
enrolment_front() {
	local t
	adb 'input keyevent KEYCODE_WAKEUP' >/dev/null
	if [ "$(keyguard)" = true ]; then
		adb 'wm dismiss-keyguard' >/dev/null
		sleep 2
		[ "$(keyguard)" = false ] || adb 'input text 1111; input keyevent 66' >/dev/null
		t=$(( $(date +%s) + 10 ))
		until [ "$(keyguard)" = false ]; do
			alive
			before "$t" || { say "fingerprint: the keyguard over the enrolment did not go"; return 0; }
			sleep 1
		done
		say "fingerprint: the keyguard over the enrolment dismissed with the PIN"
	fi
	adb 'dumpsys activity activities' | grep -q 'topResumedActivity=.*com.android.settings/' && return 0
	enrol_restarts=$((enrol_restarts + 1))
	[ "$enrol_restarts" -le 3 ] || fail "Settings' enrolment did not stay in front (started 4 times)"
	say "fingerprint: Settings' enrolment is not in front: started again"
	k_enrol=$(wc -c <"$logs/kernel.log")
	adb 'am start -a android.settings.FINGERPRINT_SETTINGS' >/dev/null
	sleep 5
}

# The host hears the guest's requests and answers them as the app does
# after Face ID, with the app's prompts (the synthetic host:
# tests/bridges/test_host.cpp): no touch of the test's own but the panel
# key's on Settings' fingerprint list
stage_fingerprint() {
	local t from k0 kl rl touches prints n0 heard lc n away p i
	t=$(( $(date +%s) + 60 ))
	until grep -q "^van-rt: android: fingerprint requests: the guest's log read " "$logs/runtime.log"; do
		alive
		before "$t" || fail "the runtime does not read the guest's fingerprint requests"
		sleep 1
	done
	[ "$(adb 'locksettings set-pin 1111' | tr -d '\r')" = "Pin set to '1111'" ] || fail "no PIN set for the enrolment"
	echo 1 >"$finger_file"
	k0=$(wc -c <"$logs/kernel.log")
	rl=$(wc -c <"$logs/runtime.log")
	k_enrol=$k0
	adb 'am start -a android.settings.FINGERPRINT_SETTINGS' >/dev/null
	sleep 5
	# Settings' fingerprint list, as a person enrols: its PIN check, then
	# without a print its enrolment: its introduction (MORE until I AGREE),
	# then it asks for touches, which the host gives by itself, until DONE,
	# back to the list. Another screen twice in a row (the keyguard: a PIN
	# set while the first boot's keyguard still settles keeps it over
	# Settings, and it sleeps after 10 s) brings it to the front again.
	t=$(( $(date +%s) + 240 ))
	n=0 away=0
	while :; do
		alive
		before "$t" ||
			fail "the enrolment did not end within 240 s (heard: $(requests_since "$k0"); its screens: $out/fingerprint-enrol-1.xml to -$n.xml)"
		n=$((n + 1))
		ui
		cp "$out/ui.xml" "$out/fingerprint-enrol-$n.xml"
		if ! grep -q 'package="com.android.settings"' "$out/ui.xml"; then
			away=$((away + 1))
			if [ "$away" -ge 2 ]; then
				away=0
				enrolment_front
				continue
			fi
		else
			away=0
			if grep -q 'password_entry' "$out/ui.xml"; then
				adb 'input text 1111; input keyevent 66' >/dev/null
			elif tap DONE || tap Done; then
				break
			elif grep -q 'text="Finger 1"' "$out/ui.xml"; then
				# the list with the print (DONE tapped before a restart)
				break
			elif ! grep -q -E 'text="(Touch the sensor|Lift, then touch again)"' "$out/ui.xml"; then
				tap 'I AGREE' || tap 'I agree' || tap MORE || tap More || true
			fi
		fi
		sleep 3
	done
	kl=$(wc -c <"$logs/kernel.log")
	touches=$(touches_since "$k0")
	heard=$(requests_since "$k0")
	prints=$(adb 'dumpsys fingerprint' | { grep -o '"count":[0-9]*' || true; } | head -n 1)
	say "fingerprint: enrolled by the host's own touches: $touches touches, requests heard: $heard ($prints)"
	[ "$prints" = '"count":1' ] || fail "dumpsys fingerprint has no print after the enrolment"
	case " $heard " in *" enroll none "*) ;; *) fail "the host did not hear an enrolment start and end ($heard)" ;; esac
	case " $heard " in *" authenticate "*) fail "an authenticate was heard during the enrolment ($heard)" ;; esac
	# back on the list, which listens to show the print a touch matches,
	# and again after each identified touch: no request, no prompt. 20 s
	# on it with two touches of the panel's key (the touch file), then:
	# one prompt in all, the enrolment's (its second enroll session
	# without one)
	n0=$(hal_successes)
	t=$(( $(date +%s) + 30 ))
	until fingerprint_list; do
		alive
		before "$t" || fail "Settings' fingerprint list is not in front after the enrolment"
		sleep 1
	done
	t=$(( $(date +%s) + 20 ))
	for i in 1 2; do
		sleep 5
		echo "1 $i" >"$touch_file"
	done
	while before "$t"; do
		alive
		sleep 1
	done
	fingerprint_list || fail "Settings' fingerprint list left the front during the 20 s"
	# the guest's own lines of it: the HAL's and the framework's clients
	adb 'logcat -d -v threadtime -s fingerprint-service.ranchu:V BiometricStateCallback:D' >"$out/fingerprint-list-logcat.txt"
	heard=$(requests_since "$kl")
	p=$(prompts_since "$k_enrol")
	n=$(( $(hal_successes) - ${n0:-0} ))
	say "fingerprint: the list for 20 s: heard '$heard'; identifies of the list read $(identifies_since "$rl"), the panel's touches identified $n, the host's touches $(touches_since "$kl"); prompts since the enrolment began $p, without a prompt $(unprompted_since "$k_enrol")"
	[ "$p" -eq 1 ] || fail "$p prompts for the enrolment and the list, not 1"
	[ -z "$heard" ] || fail "the host heard requests on Settings' fingerprint list ($heard)"
	[ "$(touches_since "$kl")" -eq 0 ] || fail "the host touched on Settings' fingerprint list by itself"
	[ "$n" -ge 2 ] || fail "the list did not identify the panel's two touches ($n)"
	[ "$(identifies_since "$rl")" -ge 3 ] ||
		fail "the runtime did not read the list's identify and its two after the touches ($(identifies_since "$rl"))"
	tail -c +$((k_enrol + 1)) "$logs/kernel.log" | grep -a -q '^van-run-bridges: fingerprint: enroll without a prompt' ||
		fail "Settings' second enroll session was prompted"
	adb 'input keyevent KEYCODE_HOME' >/dev/null
	sleep 2
	# the lock screen: no request while the display sleeps; once awake, a
	# stranger's finger (the file says 2, a failed Face ID's): rejected,
	# the request still open, no second touch
	echo 2 >"$finger_file"
	from=$(wc -c <"$logs/logcat.log")
	k0=$(wc -c <"$logs/kernel.log")
	adb 'input keyevent 26' >/dev/null
	sleep 4
	heard=$(requests_since "$k0")
	[ -z "$heard" ] || fail "a request was heard while the guest slept ($heard)"
	adb 'input keyevent 26' >/dev/null
	await_request "$k0" authenticate 15
	t=$(( $(date +%s) + 10 ))
	until [ "$(touches_since "$k0")" -ge 1 ]; do
		alive
		before "$t" || fail "the host did not answer the lock screen's request"
		sleep 0.5
	done
	sleep 4
	[ "$(keyguard)" = true ] || fail "finger 2, never enrolled, unlocked the device"
	tail -c +$((from + 1)) "$logs/logcat.log" | grep -a -q 'fingerprint-service.ranchu: .*onAuthenticationFailed' ||
		fail "the HAL did not reject finger 2"
	[ "$(touches_since "$k0")" -eq 1 ] || fail "the host touched more than once for one request ($(touches_since "$k0"))"
	say "fingerprint: lock screen: heard $(requests_since "$k0"), finger 2 rejected, no second touch"
	# the display off (the keyguard's request ends) and on: the owner's
	# finger (the file says 1, Face ID passed) unlocks it at once
	echo 1 >"$finger_file"
	n0=$(hal_successes)
	k0=$(wc -c <"$logs/kernel.log")
	adb 'input keyevent 26' >/dev/null
	await_request "$k0" none 15
	sleep 2
	adb 'input keyevent 26' >/dev/null
	await_request "$k0" authenticate 15
	t=$(( $(date +%s) + 15 ))
	until [ "$(keyguard)" = false ]; do
		alive
		before "$t" || fail "finger 1 did not unlock the device within 15 s of the request (heard: $(requests_since "$k0"))"
		sleep 1
	done
	[ "$(hal_successes)" -gt "${n0:-0}" ] || fail "the HAL did not authenticate finger 1"
	await_request "$k0" 'none' 10
	heard=$(requests_since "$k0")
	say "fingerprint: lock screen again: heard $heard, finger 1 unlocked it ($(touches_since "$k0") touch, $(prompts_since "$k0") prompt)"
	[ "$(touches_since "$k0")" -eq 1 ] || fail "the host touched $(touches_since "$k0") times for one request"
	[ "$(prompts_since "$k0")" -eq 1 ] || fail "$(prompts_since "$k0") prompts for the lock screen after the display off and on"
	# the runtime's one logcat in the guest, and its CPU time so far
	# (the process itself, not a shell that runs it)
	lc=$(adb 'ps -A -o TIME,ARGS' | tr -d '\r' |
		awk '$2 == "logcat" && $3 == "-b" && $4 == "main,system" && $8 == "fingerprint-service.ranchu:V"')
	n0=$(printf '%s' "$lc" | grep -c logcat || true)
	[ "$n0" -eq 1 ] || fail "the runtime's logcat of the fingerprint requests runs $n0 times in the guest"
	say "fingerprint: the runtime's logcat in the guest: CPU time $(printf '%s' "$lc" | awk '{print $1}') at $(adb 'cut -d. -f1 /proc/uptime' | tr -d '\r\n') s of uptime"
	adb 'locksettings clear --old 1111' >/dev/null
	adb 'input keyevent KEYCODE_HOME' >/dev/null
	rm -f "$finger_file" "$touch_file"
	# Settings' enrolment took the front from Camera2: a later stage starts it again
	camera_on=0
	grep -h '^van-rt: android: fingerprint request' "$logs/runtime.log" | tail -n 8 | sed 's/^van-rt: /android-bridges-test: /'
	say "fingerprint: PASS"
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
		"$out/modem-props-1.txt" --sim "$sim" || fail "modem"
	say "modem: PASS"
}

# The virtual SIM: its identity and the network; mobile data with the
# guest's Wi-Fi off (then on again); a dial and an SMS; the radio HAL and
# com.android.phone unharmed
stage_cellular() {
	local t port pid ext v sub
	wait_uptime 240
	adb 'su 0 getprop' >"$out/cellular-props-0.txt"
	t=$(( $(date +%s) + 120 ))
	until adb 'dumpsys telephony.registry' >"$out/cellular-registry.txt" &&
		grep -q 'mServiceState={mVoiceRegState=0(IN_SERVICE), mDataRegState=0(IN_SERVICE)' "$out/cellular-registry.txt"; do
		alive
		before "$t" || break
		sleep 5
	done
	# mobile data with the guest's Wi-Fi off (with --wifi off it finds no
	# network: left as it is)
	[ "$wifi" = off ] || adb 'svc wifi disable' >/dev/null
	t=$(( $(date +%s) + 90 ))
	until adb 'ip -4 addr show eth0' >"$out/cellular-addr.txt" && grep -q 'inet 10\.0\.2\.15/24' "$out/cellular-addr.txt" &&
		adb 'dumpsys connectivity' >"$out/cellular-connectivity.txt" &&
		python3 -I -B "$check" cellular-default "$out/cellular-connectivity.txt" >/dev/null; do
		alive
		before "$t" || break
		sleep 3
	done
	adb 'ping -c 1 -W 3 localhost.' >"$out/cellular-dns.txt" || true
	mkdir -p "$scratch/www-cellular"
	head -c 102400 /dev/urandom >"$scratch/www-cellular/blob"
	http_serve "$scratch/www-cellular" "$scratch/www-cellular.log"
	port=$http_port pid=$http_pid
	[ -n "$port" ] || { kill "$pid" 2>/dev/null; [ "$wifi" = off ] || adb 'svc wifi enable' >/dev/null; fail "no HTTP server on the host"; }
	adb_to "(printf 'GET /blob HTTP/1.0\\r\\n\\r\\n'; sleep 5) | nc -w 20 10.0.2.2 $port" "$out/cellular-local.http"
	kill "$pid" 2>/dev/null || true
	wait "$pid" 2>/dev/null || true
	ext=()
	v=$(host_http http://example.com/)
	if [ "$v" = 200 ]; then
		adb_to "(printf 'GET / HTTP/1.1\\r\\nHost: example.com\\r\\nConnection: close\\r\\n\\r\\n'; sleep 10) | nc -w 20 example.com 80" \
			"$out/cellular-external.http"
		ext=(--external "$out/cellular-external.http")
	else
		say "cellular: the host does not reach http://example.com/ (HTTP $v): no external fetch"
	fi
	# cellular-validated: the runtime turned Android's validation off
	# (captive_portal_mode 0, its guest setting for the host's network:
	# the Wi-Fi's, or the virtual SIM's mobile data alone), so the
	# cellular network validates whether or not the host reaches Google's
	# probes (within 30 s: the stage comes minutes after the write)
	say "cellular: the host's http://connectivitycheck.gstatic.com/generate_204: HTTP $(host_http http://connectivitycheck.gstatic.com/generate_204), https://www.google.com/generate_204: HTTP $(host_http https://www.google.com/generate_204)"
	grep '^van-rt: android: guest setting captive_portal_mode' "$logs/runtime.log" |
		sed 's/^van-rt: android: /android-bridges-test: cellular: runtime: /' || true
	t=$(( $(date +%s) + 30 ))
	while :; do
		adb 'dumpsys connectivity' >"$out/cellular-connectivity-end.txt"
		python3 -I -B "$check" validated --cellular "$out/cellular-connectivity-end.txt" && break
		alive
		before "$t" || break
		sleep 5
	done
	adb 'settings get global captive_portal_mode' >"$out/cellular-captive-mode.txt"
	adb 'dumpsys network_stack' >"$out/cellular-network-stack.txt"
	grep -E 'PROBE_(DNS|HTTP|HTTPS|FALLBACK|PRIVDNS)|partial|PARTIAL|Validation disabled' "$out/cellular-network-stack.txt" | tail -n 8 |
		sed 's/^ */android-bridges-test: cellular: network_stack: /' || true
	if [ "$wifi" = on ]; then
		# the guest's Wi-Fi on again: joined again
		adb 'svc wifi enable' >/dev/null
		wifi_ready
	fi
	# a dial: a simulated call (the calls stage follows its states), ended
	# by the guest's end call key; an SMS through the shell's ISms
	# (sendTextForSubscriber: the default SMS subscription, the shell's
	# package, no attribution tag, no service centre, no intents,
	# persisted, message id 0)
	adb 'am start -a android.intent.action.CALL -d tel:5555550123' >"$out/cellular-dial-start.txt"
	t=$(( $(date +%s) + 30 ))
	until adb 'logcat -b radio -d' | grep -q '< DIAL'; do
		alive
		before "$t" || break
		sleep 2
	done
	sleep 2
	adb 'input keyevent KEYCODE_ENDCALL' >/dev/null
	sleep 5
	adb 'dumpsys telephony.registry' >"$out/cellular-dial.txt"
	adb 'input keyevent KEYCODE_HOME' >/dev/null
	sub=$(adb 'settings get global multi_sim_sms' | tr -d '\r\n')
	case $sub in ''|null|-1|*[!0-9]*) sub=1 ;; esac
	adb "service call isms 5 i32 $sub s16 com.android.shell i32 -1 s16 +15555550123 i32 -1 s16 van-sms i32 0 i32 0 i32 1 i64 0" \
		>"$out/cellular-sms.txt"
	t=$(( $(date +%s) + 30 ))
	until adb 'logcat -b radio -d' >"$out/cellular-radio.txt" && grep -q '< SEND_SMS' "$out/cellular-radio.txt"; do
		alive
		before "$t" || break
		sleep 2
	done
	adb 'logcat -b crash -d' >"$out/cellular-crash.txt"
	adb 'su 0 getprop' >"$out/cellular-props-1.txt"
	alive
	python3 -I -B "$check" cellular --props "$out/cellular-props-1.txt" --registry "$out/cellular-registry.txt" \
		--addr "$out/cellular-addr.txt" --connectivity "$out/cellular-connectivity.txt" --dns "$out/cellular-dns.txt" \
		--local "$out/cellular-local.http" --blob "$scratch/www-cellular/blob" "${ext[@]}" \
		--dial "$out/cellular-dial.txt" --radio "$out/cellular-radio.txt" --sms "$out/cellular-sms.txt" \
		--logcat "$logs/logcat.log" --crash "$out/cellular-crash.txt" --props-before "$out/cellular-props-0.txt" \
		--validated "$out/cellular-connectivity-end.txt" --captive-mode "$out/cellular-captive-mode.txt" \
		--runtime "$logs/runtime.log" || fail "cellular"
	say "cellular: $(grep -m 1 '^van-rt: android: modem: virtual SIM' "$logs/runtime.log" | sed 's/^van-rt: android: modem: //')"
	say "cellular: PASS"
}

# ---- calls (van_vm_host version 7): the synthetic host's call file ----

call_serial=0
# One command of the host's call file (test_host.cpp, VAN_BRIDGES_CALL_FILE)
call_cmd() {
	call_serial=$((call_serial + 1))
	printf '%s %s\n' "$call_serial" "$*" >"$call_file.tmp"
	mv "$call_file.tmp" "$call_file"
}
# Waits up to $2 s for a line of the host's matching the ERE $1 (kernel.log)
host_line() {
	local t=$(( $(date +%s) + $2 ))
	until grep -a -E -q "^van-run-bridges: $1" "$logs/kernel.log"; do
		alive
		before "$t" || return 1
		sleep 1
	done
}
# Waits up to $3 s for a line of the host's matching the ERE $2 after byte
# $1 of kernel.log
host_line_after() {
	local t=$(( $(date +%s) + $3 ))
	until tail -c +"$(($1 + 1))" "$logs/kernel.log" | grep -a -E -q "^van-run-bridges: $2"; do
		alive
		before "$t" || return 1
		sleep 1
	done
}
# The guest's call state (dumpsys telephony.registry's mCallState: 0 idle,
# 1 ringing, 2 off-hook)
call_state() { adb 'dumpsys telephony.registry' | grep -m 1 -o 'mCallState=[0-9]*' | cut -d= -f2; }
# Waits up to $2 s for call state $1
await_call_state() {
	local t=$(( $(date +%s) + $2 )) s
	while :; do
		alive
		s=$(call_state)
		[ "$s" = "$1" ] && return 0
		before "$t" || { say "calls: the call state is ${s:-?}, not $1"; return 1; }
		sleep 1
	done
}
# Waits up to $2 s for the radio log's call list to have a call in state
# $1 (RILJ's GET_CURRENT_CALLS answers: "[id=1,ACTIVE,...")
await_radio_call() {
	local t=$(( $(date +%s) + $2 ))
	until adb 'logcat -b radio -d' | grep -a 'GET_CURRENT_CALLS' | tail -n 1 | grep -q "id=[0-9]*,$1,"; do
		alive
		before "$t" || return 1
		sleep 1
	done
}
# Ends the guest's call as its user does (the end call key)
end_call() { adb 'input keyevent KEYCODE_ENDCALL' >/dev/null; }

stage_calls() {
	local tc0 t
	wait_uptime 240
	t=$(( $(date +%s) + 120 ))
	until adb 'dumpsys telephony.registry' | grep -q 'mVoiceRegState=0(IN_SERVICE)'; do
		alive
		before "$t" || fail "calls: the virtual SIM's voice is not in service"
		sleep 2
	done
	await_call_state 0 30 || fail "calls: a call is in progress before the stage"
	adb 'su 0 getprop' >"$out/calls-props-0.txt"
	# the calls before the stage's (Telecom's call records, CallTC@<n>)
	tc0=$(adb 'dumpsys telecom' | { grep -o 'CallTC@[0-9]*' || true; } | cut -d@ -f2 | sort -n | tail -n 1)
	tc0=${tc0:-0}
	# 1. a simulated outgoing call: dialling, alerting, active; ended by the guest
	adb "am start -a android.intent.action.CALL -d tel:$call_number" >"$out/calls-dial-1.txt"
	await_radio_call ALERTING 20 || fail "calls: the simulated call did not alert"
	await_radio_call ACTIVE 20 || fail "calls: the simulated call did not become active"
	await_call_state 2 10 || fail "calls: the guest is not off-hook in the simulated call"
	sleep 3
	end_call
	await_call_state 0 20 || fail "calls: the simulated call did not end"
	say "calls: a simulated outgoing call dialled, alerted, was active and ended"
	# 2. a simulated incoming call: rings, answered (the call key), ended
	call_cmd incoming "+$call_incoming"
	host_line "call: incoming \+$call_incoming: sent" 10 || fail "calls: the host's incoming call was not sent"
	await_call_state 1 30 || fail "calls: the incoming call does not ring"
	await_radio_call INCOMING 5 || fail "calls: the radio log has no incoming call"
	# another of the host's incoming calls while that one rings: refused at
	# once (van_vm_modem_incoming_call() -1, where the modem would drop
	# it), the ringing one goes on
	call_cmd incoming
	host_line "call: incoming: refused" 10 || fail "calls: a second incoming call was not refused while one rings"
	t=$(( $(date +%s) + 10 ))
	until grep -q "^van-rt: android: modem: the host's incoming call refused (a call rings or is being set up, or 7 calls)\$" \
		"$logs/runtime.log"; do
		alive
		before "$t" || fail "calls: the runtime did not log the refused incoming call"
		sleep 1
	done
	await_call_state 1 5 || fail "calls: the ringing call did not go on after the refused one"
	sleep 2
	adb 'input keyevent KEYCODE_CALL' >/dev/null
	await_call_state 2 20 || fail "calls: the incoming call was not answered"
	await_radio_call ACTIVE 10 || fail "calls: the answered call is not active"
	sleep 3
	end_call
	await_call_state 0 20 || fail "calls: the incoming call did not end"
	say "calls: a simulated incoming call rang (another meanwhile refused), was answered and ended"
	# 2b. an unknown caller (no number), rejected by the guest (the end call
	# key while it rings)
	call_cmd incoming
	host_line "call: incoming: sent" 10 || fail "calls: the host's unknown caller was not sent"
	await_call_state 1 30 || fail "calls: the unknown caller's call does not ring"
	sleep 3
	end_call
	await_call_state 0 20 || fail "calls: the rejected call did not end"
	say "calls: an unknown caller's call rang and was rejected"
	# 3. handed to the host, its user cancels iOS's prompt: ended
	call_cmd outgoing host
	host_line "call: outgoing host: set" 10 || fail "calls: the outgoing calls did not go to the host"
	t=$(( $(date +%s) + 10 ))
	until grep -q 'android: modem: outgoing calls to the host from now on' "$logs/runtime.log"; do
		alive
		before "$t" || fail "calls: the modem did not take the outgoing calls' change"
		sleep 1
	done
	adb "am start -a android.intent.action.CALL -d tel:$call_number" >"$out/calls-dial-3.txt"
	host_line "call: hand-off [0-9]+ dial $call_number emergency 0" 20 || fail "calls: the host got no hand-off"
	host_line "call: hand-off [0-9]+: cancelled \(ended\)" 10 || fail "calls: the host did not cancel"
	await_call_state 0 20 || fail "calls: the cancelled hand-off's call did not end in the guest"
	say "calls: a hand-off the host's user cancelled ended in the guest"
	# 4. handed to the host, connected: active; the guest's end reaches the host
	call_cmd handoff connect
	host_line "call: handoff connect: set" 10 || fail "calls: the host's answer was not set"
	adb "am start -a android.intent.action.CALL -d tel:$call_number" >"$out/calls-dial-4.txt"
	host_line "call: hand-off [0-9]+: connected \(active\)" 20 || fail "calls: the host did not connect"
	await_radio_call ACTIVE 15 || fail "calls: the connected hand-off is not active in the guest"
	await_call_state 2 10 || fail "calls: the guest is not off-hook in the connected hand-off"
	sleep 3
	end_call
	host_line "call: hand-off [0-9]+ guest ended" 20 || fail "calls: the guest's end did not reach the host"
	await_call_state 0 20 || fail "calls: the connected hand-off's call did not end in the guest"
	say "calls: a connected hand-off was active and its guest end reached the host"
	# 5. an emergency number with the outgoing calls simulated: to the host
	# (the privileged CALL Android's emergency dialer sends; root holds
	# CALL_PRIVILEGED), cancelled there, ended
	call_cmd outgoing simulated
	call_cmd handoff cancel
	host_line "call: handoff cancel: set" 10 || fail "calls: the host's answer was not set"
	adb "su 0 am start -a android.intent.action.CALL_PRIVILEGED -d tel:$call_emergency" >"$out/calls-dial-5.txt"
	host_line "call: hand-off [0-9]+ dial $call_emergency emergency 1" 60 ||
		fail "calls: the emergency number did not reach the host"
	host_line "call: hand-off [0-9]+: cancelled \(ended\)" 10 || fail "calls: the host did not cancel"
	await_call_state 0 60 || fail "calls: the emergency call did not end in the guest"
	say "calls: the emergency number went to the host with the outgoing calls simulated"
	adb 'input keyevent KEYCODE_HOME' >/dev/null
	sleep 5
	adb 'dumpsys telecom' >"$out/calls-telecom.txt"
	adb 'logcat -b radio -d' >"$out/calls-radio.txt"
	adb 'logcat -b crash -d' >"$out/calls-crash.txt"
	adb 'su 0 getprop' >"$out/calls-props-1.txt"
	alive
	python3 -I -B "$check" calls --telecom "$out/calls-telecom.txt" --after "$tc0" --radio "$out/calls-radio.txt" \
		--host "$logs/kernel.log" --runtime "$logs/runtime.log" --logcat "$logs/logcat.log" \
		--crash "$out/calls-crash.txt" --props-before "$out/calls-props-0.txt" --props "$out/calls-props-1.txt" \
		--number "$call_number" --emergency "$call_emergency" || fail "calls"
	grep -h '^van-rt: android: \(modem: calls\|call hand-off\)' "$logs/runtime.log" | sed 's/^van-rt: /android-bridges-test: /'
	# Camera2 left the front (the in-call screens): a later stage starts it again
	camera_on=0
	say "calls: PASS"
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

# The guest's Wi-Fi joined the access point, with its lease (Android's
# DHCP client) and the connection
wifi_ready() {
	local t
	t=$(( $(date +%s) + 300 ))
	until grep -q '^van-rt: wifi: station .* joined the access point' "$logs/runtime.log"; do
		alive
		before "$t" || fail "the guest's Wi-Fi never joined the access point"
		sleep 3
	done
	until adb 'ip -4 addr show wlan0' >"$out/wifi-addr.txt" && grep -q 'inet 10\.0\.2\.16/24' "$out/wifi-addr.txt" &&
		adb 'cmd wifi status' >"$out/wifi-status.txt" && grep -q 'AndroidWifi' "$out/wifi-status.txt"; do
		alive
		before "$t" || { cat "$out/wifi-addr.txt" "$out/wifi-status.txt" 2>/dev/null; fail "no lease of 10.0.2.16 on wlan0 or no connection"; }
		sleep 5
	done
}

# An HTTP server on the host's 127.0.0.1 for <dir>, its log <log> (not in
# a subshell): its pid in $http_pid, its port in $http_port (empty: none)
http_pid= http_port=
http_serve() {
	timeout 900 python3 -I -B -u -m http.server 0 --bind 127.0.0.1 --directory "$1" </dev/null >"$2" 2>&1 &
	http_pid=$!
	http_port=
	for _ in $(seq 1 50); do
		http_port=$(sed -n 's/^Serving HTTP on .* port \([0-9]*\) .*/\1/p' "$2" | head -n 1)
		[ -n "$http_port" ] && break
		sleep 0.2
	done
}

stage_wifi() {
	local port pid ext v t
	wifi_ready
	say "wifi: $(grep -m 1 '^van-rt: wifi: station .* joined' "$logs/runtime.log" | sed 's/^van-rt: wifi: //')"
	# DNS through 10.0.2.3, the host's resolver: "localhost." (absolute: not
	# the guest's hosts file) is the host's loopback, which the guest sees
	# as the host's address, 10.0.2.2
	adb 'ping -c 1 -W 3 localhost.' >"$out/wifi-dns.txt" || true
	# HTTP from a server on the host's 127.0.0.1, through 10.0.2.2
	mkdir -p "$scratch/www"
	head -c 102400 /dev/urandom >"$scratch/www/blob"
	http_serve "$scratch/www" "$scratch/www.log"
	port=$http_port pid=$http_pid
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
	# wifi-validated: the runtime turned Android's validation off
	# (captive_portal_mode 0, its guest setting), so the network validates
	# whether or not the host reaches Google's probes: within 60 s of boot
	# completion (at least 30 s from now)
	say "wifi: the host's http://connectivitycheck.gstatic.com/generate_204: HTTP $(host_http http://connectivitycheck.gstatic.com/generate_204), https://www.google.com/generate_204: HTTP $(host_http https://www.google.com/generate_204)"
	grep '^van-rt: android: guest \(setting captive_portal_mode\|Wi-Fi\)' "$logs/runtime.log" |
		sed 's/^van-rt: android: /android-bridges-test: wifi: runtime: /' || true
	t=$((booted + 60))
	[ "$t" -ge $(( $(date +%s) + 30 )) ] || t=$(( $(date +%s) + 30 ))
	while :; do
		adb 'dumpsys connectivity' >"$out/connectivity.txt"
		python3 -I -B "$check" validated "$out/connectivity.txt" && break
		alive
		before "$t" || break
		sleep 5
	done
	adb 'settings get global captive_portal_mode' >"$out/captive-mode.txt"
	adb 'dumpsys wifi' >"$out/wifi-dumpsys.txt"
	# NetworkMonitor's probes of the network (their results, for the report)
	adb 'dumpsys network_stack' >"$out/network-stack.txt"
	grep -E 'PROBE_(DNS|HTTP|HTTPS|FALLBACK|PRIVDNS)|partial|PARTIAL' "$out/network-stack.txt" | tail -n 8 |
		sed 's/^ */android-bridges-test: wifi: network_stack: /' || true
	alive
	python3 -I -B "$check" wifi --status "$out/wifi-status.txt" --addr "$out/wifi-addr.txt" \
		--connectivity "$out/connectivity.txt" --dns "$out/wifi-dns.txt" --dns-want 10.0.2.2 \
		--local "$out/wifi-local.http" --blob "$scratch/www/blob" "${ext[@]}" \
		--want-validated --captive-mode "$out/captive-mode.txt" || fail "wifi"
	say "wifi: PASS"
}

stage_webview_net() {
	local t port pid nonce from renderer bad w=$scratch/www-webview
	wifi_ready
	nonce=van$RANDOM$RANDOM
	rm -rf "$w"
	mkdir -p "$w"
	printf '<!DOCTYPE html><html><head><meta name="viewport" content="width=device-width"><title>%s</title></head><body><h1>WebView over Wi-Fi %s</h1><p>%s</p></body></html>\n' \
		"$nonce" "$nonce" "$nonce" >"$w/page.html"
	http_serve "$w" "$scratch/www-webview.log"
	port=$http_port pid=$http_pid
	[ -n "$port" ] || { kill "$pid" 2>/dev/null; fail "no HTTP server on the host"; }
	from=$(wc -c <"$logs/logcat.log")
	adb "am start -W -n org.chromium.webview_shell/.WebViewBrowserActivity -d http://10.0.2.2:$port/page.html" \
		>"$out/webview-net-start.txt"
	t=$(( $(date +%s) + 90 ))
	until adb "f=/data/local/tmp/van-webview.xml; rm -f \$f; uiautomator dump \$f >/dev/null 2>&1; cat \$f" \
		>"$out/webview-net.xml" && grep -q "$nonce" "$out/webview-net.xml"; do
		alive
		before "$t" || {
			kill "$pid" 2>/dev/null
			cat "$out/webview-net-start.txt" "$scratch/www-webview.log" >&2
			fail "the page's text did not show in WebView Shell within 90 s"
		}
		sleep 5
	done
	sleep 5
	kill "$pid" 2>/dev/null || true
	wait "$pid" 2>/dev/null || true
	say "webview-net: $(grep -c "GET /page.html" "$scratch/www-webview.log") requests of the page; its text in the window"
	grep -q '"GET /page.html HTTP/1.[01]" 200' "$scratch/www-webview.log" || fail "the host's server did not serve the page"
	# the shell's run before its stop (a file: grep -q's early exit must not end a writer)
	tail -c +$((from + 1)) "$logs/logcat.log" | tr -d '\r' >"$out/webview-net-logcat.txt"
	renderer='com\.(google\.)?android\.webview:sandboxed_process'
	grep -a -q -E "ActivityManager: Start proc [0-9]+:$renderer" "$out/webview-net-logcat.txt" ||
		fail "WebView's sandboxed renderer did not start"
	bad=$(grep -a -E "Sanity checks are failing|ActivityManager: Process (org\.chromium\.webview_shell|$renderer)[^ ]* \(pid [0-9]+\) has died|F DEBUG   : Cmdline: .*(webview_shell|webview|sandboxed_process)" \
		"$out/webview-net-logcat.txt" | sed -n 1,3p || true)
	[ -z "$bad" ] || fail "WebView Shell or its renderer failed: $bad"
	adb 'am force-stop org.chromium.webview_shell; input keyevent KEYCODE_HOME' >/dev/null
	# the shell took the front from Camera2: a later stage starts it again
	camera_on=0
	say "webview-net: PASS"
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
	local t vibrating k0 k1 hk handoff=
	if has calls; then
		# a hand-off open at the stop: handed to the host, connected
		# there, never ended (before Camera2, which the in-call screen
		# would send to the background)
		hk=$(wc -c <"$logs/kernel.log")
		# one command at a time (the host reads the file's latest content)
		call_cmd outgoing host
		host_line_after "$hk" "call: outgoing host: set" 10 || fail "offs: the outgoing calls did not go to the host"
		call_cmd handoff connect
		host_line_after "$hk" "call: handoff connect: set" 10 || fail "offs: the host's answer was not set"
		sleep 1
		adb "am start -a android.intent.action.CALL -d tel:$call_number" >"$out/offs-dial.txt"
		host_line_after "$hk" "call: hand-off [0-9]+ dial $call_number emergency 0" 20 ||
			fail "offs: the dial did not reach the host"
		host_line_after "$hk" "call: hand-off [0-9]+: connected \(active\)" 20 || fail "offs: the host did not connect"
		handoff=$(tail -c +"$((hk + 1))" "$logs/kernel.log" | grep -a -o -m 1 -E \
			"^van-run-bridges: call: hand-off [0-9]+: connected \(active\)" | grep -o -E '[0-9]+' | head -n 1)
		await_call_state 2 15 || fail "offs: the guest is not off-hook in the connected hand-off"
		say "offs: hand-off $handoff connected, left open for the stop"
		# the in-call screen took the front from Camera2: start it again
		camera_on=0
	fi
	start_camera2
	grep -q '^van-rt: android: host location on' "$logs/runtime.log" || fail "the host's location is not on"
	# a vibration of a minute playing (its shell command waits for it, in
	# the background), so the run's end stops that too
	(timeout 150 python3 -I -B "$root/runtime/scripts/adb.py" --runtime-log "$logs/runtime.log" --timeout 120 \
		shell "$(vibrator_cmd) synced -f -d van-bridges-test oneshot -a 60000 200" </dev/null >/dev/null 2>&1) &
	vibrating=$!
	t=$(( $(date +%s) + 60 ))
	until grep -a -q '^van-run-bridges: vibrate 60000 ms, ' "$logs/kernel.log"; do
		alive
		before "$t" || fail "the host's vibrate() did not get the minute's vibration"
		sleep 1
	done
	# a fingerprint request open: the runtime reads the HAL's log lines, so
	# one such line opens it (a real authenticate or enroll would take the
	# front from Camera2), and the host does not answer it (finger 0)
	t=$(( $(date +%s) + 60 ))
	until grep -q "^van-rt: android: fingerprint requests: the guest's log read " "$logs/runtime.log"; do
		alive
		before "$t" || fail "the runtime does not read the guest's fingerprint requests"
		sleep 1
	done
	echo 0 >"$finger_file"
	k0=$(wc -c <"$logs/kernel.log")
	adb "log -p d -t fingerprint-service.ranchu '0xb4000030van0001:authenticate:229: AUTHENTICATING operationId=0'" >/dev/null
	await_request "$k0" authenticate 15
	# a stop request (van_vm_stop()'s: no guest shutdown, the guest closes
	# nothing), so the run's end turns the camera, location and the
	# vibration off and ends the request
	k1=$(wc -c <"$logs/kernel.log")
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
	grep -q "^van-rt: android: fingerprint request none at the run's end" "$logs/runtime.log" ||
		fail "the runtime did not end the open fingerprint request at the run's end"
	[ "$(requests_since "$k1")" = none ] ||
		fail "the host heard '$(requests_since "$k1")' after the stop, not one none"
	[ "$(touches_since "$k0")" -eq 0 ] || fail "the host touched for finger file 0"
	say "offs: the open fingerprint request: heard $(requests_since "$k0"), ended at the run's end"
	if [ -n "$handoff" ]; then
		grep -q "^van-rt: android: call hand-off $handoff ended at the run's end\$" "$logs/runtime.log" ||
			fail "the runtime did not end the open hand-off $handoff at the run's end"
		tail -c +"$((k1 + 1))" "$logs/kernel.log" | grep -a -q "^van-run-bridges: call: hand-off $handoff guest ended\$" ||
			fail "the host heard no end of the open hand-off $handoff after the stop"
		say "offs: the open hand-off $handoff: ended at the run's end, the host heard its end"
	fi
	if has bluetooth; then
		python3 -I -B "$check" bluetooth-counts "$logs/runtime.log" || fail "the Bluetooth controller's counts"
	fi
	if has bluetooth-le; then
		python3 -I -B "$check" bluetooth-le-counts "$logs/runtime.log" || fail "the Bluetooth controller's LE counts"
	fi
	grep -a -h "van-run-bridges: \(stop requested\|camera 0 stop\|location off\|sensor [0-9]* off\|vibrate 0 ms\|audio \(in\|out\) off\)" \
		"$logs/kernel.log" | awk '!seen[$0]++' | sed 's/^/android-bridges-test: host: /' | head -n 12
	grep -h '^van-rt: sound: ' "$logs/runtime.log" | sed 's/^van-rt: /android-bridges-test: /' || true
	grep -m 1 '^van-rt: wifi: [0-9]* frames from the radio' "$logs/runtime.log" | sed 's/^van-rt: /android-bridges-test: /' || true
	say "offs: PASS"
}

# ---- notifications ----

helper=org.virtualandroidnext.notifications
kbd_key='-1|android|19|null|1000'
# The host's notification() call of this kind (bridges-check.py
# notification's arguments) after call $2 (notification-count), within $3 s
await_notification() { # <after> <seconds> <kind> [check args]
	local after=$1 wait=$2 t
	shift 2
	t=$(( $(date +%s) + wait ))
	until python3 -I -B "$check" notification "$logs/kernel.log" "$@" --after "$after" >"$out/notification.txt"; do
		alive
		before "$t" || { cat "$out/notification.txt"; fail "notifications: no $1 at the host within $wait s ($*)"; }
		sleep 1
	done
	sed 's/^bridges-check: /android-bridges-test: notifications: /' "$out/notification.txt"
}
notification_calls() { python3 -I -B "$check" notification-count "$logs/kernel.log"; }
listener_lines() {
	adb "dumpsys notification p $helper 2>&1 | sed -n '/^    Allowed notification listeners:/,/^    All notification listeners/p'" \
		>"$out/notification-listeners-$1.txt"
	cp "$out/notification-listeners-$1.txt" "$out/notification-listeners.txt"
}
# The runtime's notifications line matching $1 after line $2 of its log, within $3 s
notifications_logged() {
	local t
	t=$(( $(date +%s) + $3 ))
	until tail -n +"$(( $2 + 1 ))" "$logs/runtime.log" | grep -E -q "^van-rt: android: notifications: $1"; do
		alive
		before "$t" || fail "notifications: no '$1' in the runtime log within $3 s"
		sleep 1
	done
	tail -n +"$(( $2 + 1 ))" "$logs/runtime.log" | grep -E -m 1 "^van-rt: android: notifications: $1" |
		sed 's/^van-rt: /android-bridges-test: /'
}

# The test's conversation poster (tests/bridges/poster): its receiver's
# broadcast with the mode (32: to a stopped package), its result checked
poster() {
	adb "am broadcast -n org.virtualandroidnext.poster/.Poster -f 32 --es mode $1" >"$out/poster-$1.txt"
	grep -q "data=\"ok $1\"" "$out/poster-$1.txt" ||
		fail "notifications: the poster's $1: $(tr '\n' ' ' <"$out/poster-$1.txt" | head -c 300)"
}

# Conversations (MessagingStyle) of an app's own: the sender's name and
# avatar, the title, the group flag and icon, the other senders
notification_conversations() {
	local n0 uid one group image avatar icon
	base64 -d "$here/bridges/poster/poster.apk.b64" >"$out/poster.apk"
	timeout 150 python3 -I -B "$root/runtime/scripts/adb.py" --runtime-log "$logs/runtime.log" --timeout 120 \
		push "$out/poster.apk" /data/local/tmp/poster.apk </dev/null >/dev/null 2>"$scratch/adb.err" ||
		fail "the poster's push: $(tr '\n' ' ' <"$scratch/adb.err")"
	adb 'pm install -g -r /data/local/tmp/poster.apk' >"$out/poster-install.txt"
	grep -q '^Success' "$out/poster-install.txt" || fail "the poster's install: $(tr '\n' ' ' <"$out/poster-install.txt")"
	uid=$(adb 'pm list packages -U org.virtualandroidnext.poster' | sed -n 's/^package:org\.virtualandroidnext\.poster uid:\([0-9]*\).*/\1/p')
	[ -n "$uid" ] || fail "notifications: no uid of the poster"
	one="0|org.virtualandroidnext.poster|1|null|$uid"
	group="0|org.virtualandroidnext.poster|2|null|$uid"
	# one-to-one: the sender's own picture the avatar, the large icon the image
	n0=$(notification_calls)
	poster one
	await_notification "$n0" 30 posted --key "$one" --field package=org.virtualandroidnext.poster \
		--field sender=VanAnn --field conversation= --field group=0 --field conversation_id=van-ann \
		--field participants= --field 'avatar^=png ' --field image_kind=1 --field image_format=png \
		--field group_icon=none
	image=$(python3 -I -B "$check" notification-value "$logs/kernel.log" posted --key "$one" --name image_id)
	avatar=$(python3 -I -B "$check" notification-value "$logs/kernel.log" posted --key "$one" --name avatar_id)
	[ -n "$avatar" ] && [ "$avatar" != "$image" ] ||
		fail "notifications: one-to-one: the avatar ($avatar) is not apart from the image ($image)"
	grep -q "^van-rt: android: notifications: image $avatar: PNG " "$logs/runtime.log" ||
		fail "notifications: the avatar's image line"
	# a group: the last sender's avatar, the large icon the group's icon
	n0=$(notification_calls)
	poster group
	await_notification "$n0" 30 posted --key "$group" --field sender=VanBob --field 'conversation=VAN group' \
		--field group=1 --field participants=VanCara --field 'avatar^=png ' --field 'group_icon^=png ' \
		--field image_kind=1
	image=$(python3 -I -B "$check" notification-value "$logs/kernel.log" posted --key "$group" --name image_id)
	avatar=$(python3 -I -B "$check" notification-value "$logs/kernel.log" posted --key "$group" --name avatar_id)
	icon=$(python3 -I -B "$check" notification-value "$logs/kernel.log" posted --key "$group" --name group_icon_id)
	[ "$icon" = "$image" ] && [ -n "$avatar" ] && [ "$avatar" != "$icon" ] ||
		fail "notifications: a group: avatar $avatar, group icon $icon, image $image"
	say "notifications: conversations: $(python3 -I -B "$check" notification "$logs/kernel.log" posted --key "$group" |
		grep -o '"avatar": "[^"]*", "group_icon_id": "[^"]*", "group_icon": "[^"]*"')"
	# no name in the logs (the logs name a key's package and hash)
	grep -a -q -E 'VanAnn|VanBob|VanCara|VanMe' "$logs/runtime.log" &&
		fail "notifications: a sender's name in the runtime log"
	grep -a 'VanNotifications' "$logs/logcat.log" | grep -a -q -E 'VanAnn|VanBob|VanCara|VanMe' &&
		fail "notifications: a sender's name in the helper's log"
	# uninstalled: its notifications go with it
	n0=$(notification_calls)
	adb 'pm uninstall org.virtualandroidnext.poster; rm -f /data/local/tmp/poster.apk' >/dev/null
	await_notification "$n0" 30 removed --key "$one"
	await_notification "$n0" 30 removed --key "$group"
	adb 'pm list packages org.virtualandroidnext.poster' | grep -q 'poster' && fail "notifications: the poster stayed"
	return 0
}

stage_notifications() {
	local n0 r0 i top tapped kbd_notification=yes
	# API 33 posts no keyboard notification ("qwerty2 configured"), and a
	# shell post cannot carry a content intent (cmd notification post -c:
	# the shell may not send as package android): there the tap of the
	# keyboard notification is a tap of a shell post, answered no-intent,
	# and the history at a connection is checked at the last one
	[ "$sdk" -ge 34 ] || kbd_notification=no
	# installed and allowed once the boot completed
	notifications_logged 'helper installed and allowed \(the guest.s data had none\)' 0 240
	await_notification 0 120 state --field state=1
	adb "pm list packages --show-versioncode $helper" >"$out/notification-helper-pm.txt"
	grep -q "^package:$helper versionCode:6" "$out/notification-helper-pm.txt" ||
		fail "notifications: the helper is not installed ($(tr '\n' ' ' <"$out/notification-helper-pm.txt"))"
	listener_lines on
	python3 -I -B "$check" listener "$out/notification-listeners.txt" --allowed yes --user-set yes ||
		fail "notifications: the helper's listener is not allowed"
	adb 'settings get secure enabled_notification_listeners' | grep -q "$helper/" ||
		fail "notifications: enabled_notification_listeners lacks the helper"
	# the history at the connection: Android's keyboard notification, silent
	[ "$kbd_notification" = no ] || await_notification 0 30 posted "--key=$kbd_key" --field package=android
	# no launcher icon: no MAIN/LAUNCHER activity, and not in the launcher's app list
	adb "cmd package query-activities --brief -a android.intent.action.MAIN -c android.intent.category.LAUNCHER" \
		>"$out/launcher-activities.txt"
	grep -q "$helper" "$out/launcher-activities.txt" && fail "notifications: the helper has a launcher activity"
	grep -q 'com.android.settings/' "$out/launcher-activities.txt" ||
		fail "notifications: the launcher activities' list is not one ($(head -c 200 "$out/launcher-activities.txt"))"
	adb 'input keyevent KEYCODE_HOME' >/dev/null
	sleep 2
	adb 'input swipe 360 1100 360 200 300' >/dev/null
	sleep 3
	for i in 1 2 3 4; do
		ui
		cp "$out/ui.xml" "$out/launcher-apps-$i.xml"
		adb 'input swipe 360 1000 360 300 300' >/dev/null
		sleep 2
	done
	python3 -I -B "$check" launcher "$out"/launcher-apps-*.xml --present Settings --absent "VirtualAndroid notifications" ||
		fail "notifications: the launcher's app list"
	adb 'input keyevent KEYCODE_HOME' >/dev/null
	camera_on=0
	# a post, with Chinese in it, then its removal
	n0=$(notification_calls)
	adb "cmd notification post -t 'VAN title 通知' van_bridges 'VAN text 中文'" >/dev/null
	await_notification "$n0" 30 posted --key '0|com.android.shell|2020|van_bridges|2000' --field package=com.android.shell \
		--field 'title=VAN title 通知' --field 'text=VAN text 中文' --field flags=0 \
		--field image_kind=3 --field image_format=png --field 'image_width>=48' --field 'image_width<=144' \
		--field 'image_height>=48' --field 'image_height<=144' --field 'image_size<=65535'
	# its image: the app's icon (Shell has no large icon), sent once on the
	# channel; a second post of the app names it alone
	app_icon=$(python3 -I -B "$check" notification-value "$logs/kernel.log" posted \
		--key '0|com.android.shell|2020|van_bridges|2000' --name image_id) || fail "notifications: no image id"
	n0=$(notification_calls)
	adb "cmd notification post -t 'VAN again' van_again 'VAN again'" >/dev/null
	await_notification "$n0" 30 posted --key '0|com.android.shell|2020|van_again|2000' --field "image_id=$app_icon" \
		--field image_kind=3
	i=$(grep -c "^van-rt: android: notifications: image $app_icon: PNG " "$logs/runtime.log")
	[ "$i" -eq 1 ] || fail "notifications: the app's icon reached the runtime $i times on one channel"
	grep -m 1 "^van-rt: android: notifications: image $app_icon: " "$logs/runtime.log" | sed 's/^van-rt: /android-bridges-test: /'
	# a large icon (a 200 x 100 PNG): 144 x 72, its shape kept
	n0=$(notification_calls)
	adb "cmd notification post -t 'VAN icon' -I 'data:base64,$(python3 -I -B "$check" png 200 100)' van_icon 'VAN large icon'" \
		>/dev/null
	await_notification "$n0" 30 posted --key '0|com.android.shell|2020|van_icon|2000' --field image_kind=1 \
		--field image_format=png --field image_width=144 --field image_height=72 --field 'image_size<=65535'
	# a large icon given as a URI (a file the helper could read, as another
	# app's content: would be): never read (Icon reads it on the listener's
	# thread), the app's icon instead
	adb "echo '$(python3 -I -B "$check" png 200 100)' | base64 -d >/data/local/tmp/van-uri-icon.png && chmod 644 /data/local/tmp/van-uri-icon.png" >/dev/null
	n0=$(notification_calls)
	adb "cmd notification post -t 'VAN uri' -I file:///data/local/tmp/van-uri-icon.png van_uri 'VAN URI icon'" >/dev/null
	await_notification "$n0" 30 posted --key '0|com.android.shell|2020|van_uri|2000' --field image_kind=3 \
		--field "image_id=$app_icon"
	adb 'rm -f /data/local/tmp/van-uri-icon.png' >/dev/null
	# a big picture (800 x 400): a JPEG of 480 x 240 (API 37 hands it over
	# as content://com.android.bitmapoffload/..., the system's provider)
	n0=$(notification_calls)
	adb "cmd notification post -t 'VAN picture' -S bigpicture --picture 'data:base64,$(python3 -I -B "$check" png 800 400)' van_picture 'VAN big picture'" \
		>/dev/null
	await_notification "$n0" 30 posted --key '0|com.android.shell|2020|van_picture|2000' --field image_kind=4 \
		--field image_format=jpeg --field image_width=480 --field image_height=240 --field 'image_size<=65535'
	say "notifications: the picture as Android has it: $(adb 'dumpsys notification --noredact' |
		grep -a -A40 'tag=van_picture ' | grep -a -m 1 -E 'android\.picture(Icon)?=[^n]' | sed 's/^ *//')"
	# a conversation (MessagingStyle, its sender without an avatar): the app's icon
	n0=$(notification_calls)
	adb "cmd notification post -S messaging --conversation 'VAN chat' --message 'Ann:VAN hello' van_chat 'VAN chat'" >/dev/null
	await_notification "$n0" 30 posted --key '0|com.android.shell|2020|van_chat|2000' --field image_kind=3 \
		--field "image_id=$app_icon"
	python3 -I -B "$check" notification "$logs/kernel.log" posted --key '0|com.android.shell|2020|van_chat|2000' \
		--field 'sender=Ann' --field avatar=none --field avatar_id= --field 'conversation=VAN chat' --field group=0 \
		>/dev/null || fail "notifications: the shell's conversation without its sender's name"
	notification_conversations
	for i in van_again van_icon van_uri van_picture van_chat; do
		adb "cmd notification snooze --for 3600000 '0|com.android.shell|2020|$i|2000'" >/dev/null
	done
	n0=$(notification_calls)
	adb "cmd notification snooze --for 3600000 '0|com.android.shell|2020|van_bridges|2000'" >/dev/null
	await_notification "$n0" 30 removed --key '0|com.android.shell|2020|van_bridges|2000' --field reason=18
	if [ "$kbd_notification" = yes ]; then
		# a tap of the keyboard notification: its content intent, Settings' page
		tapped=$kbd_key
		n0=$(notification_calls)
		printf '%s\n' "$tapped" >"$notification_open"
		await_notification "$n0" 30 opened "--key=$tapped" --field detail=sent
		await_notification "$n0" 30 removed "--key=$tapped" --field reason=10
		t=$(( $(date +%s) + 30 ))
		until top=$(adb 'dumpsys activity activities' | grep -m 1 'topResumedActivity=') && case $top in *com.android.settings/*) true ;; *) false ;; esac; do
			alive
			before "$t" || fail "notifications: the tap did not bring Settings to the front ($top)"
			sleep 1
		done
		say "notifications: after the tap: ${top# *}"
	else
		# a tap of a shell post (no content intent): the helper's activity
		# claims the ticket and answers no-intent; the post stays
		tapped='0|com.android.shell|2020|van_open|2000'
		n0=$(notification_calls)
		adb "cmd notification post -t 'VAN open' van_open 'VAN open'" >/dev/null
		await_notification "$n0" 30 posted "--key=$tapped"
		n0=$(notification_calls)
		printf '%s\n' "$tapped" >"$notification_open"
		await_notification "$n0" 30 opened "--key=$tapped" --field detail=no-intent
		sleep 2
		python3 -I -B "$check" notification "$logs/kernel.log" removed "--key=$tapped" --after "$n0" >/dev/null &&
			fail "notifications: the tapped shell post was removed"
		say "notifications: after the tap: $(adb 'dumpsys activity activities' | grep -m 1 'topResumedActivity=' | sed 's/^ *//')"
	fi
	# Recents as the launcher lists them: the helper's task (excludeFromRecents) not among them
	adb 'dumpsys activity recents' >"$out/notification-recents.txt"
	python3 -I -B "$check" recents "$out/notification-recents.txt" --absent "$helper" ||
		fail "notifications: the helper's activity is in Recents"
	adb 'input keyevent KEYCODE_HOME' >/dev/null
	[ "$kbd_notification" = yes ] || adb "cmd notification snooze --for 3600000 '$tapped'" >/dev/null
	# a key that is gone
	n0=$(notification_calls)
	printf '%s\n' '0|com.example.none|1|null|10999' >"$notification_open"
	await_notification "$n0" 30 opened --key '0|com.example.none|1|null|10999' --field detail=gone
	# the logs name a tapped key's package and hash, never the key (its tag is the app's string)
	grep -a -q -F -e "$tapped" -e '|com.example.none|' "$logs/runtime.log" &&
		fail "notifications: the runtime log has a notification's key"
	grep -a 'VanNotifications' "$logs/logcat.log" | grep -a -q -F -e "$tapped" -e '|com.example.none|' &&
		fail "notifications: the helper's log has a notification's key"
	local opened='open android #[0-9a-f]{8}: sent'
	[ "$kbd_notification" = yes ] || opened='open com\.android\.shell #[0-9a-f]{8}: no-intent'
	grep -a -E -m 1 "^van-rt: android: notifications: $opened\$" "$logs/runtime.log" |
		sed 's/^van-rt: /android-bridges-test: /' | grep . || fail "notifications: no '$opened' line"
	# a tap on a locked guest (a PIN) whose unlock comes 40 s later, past
	# the 30 s in which the helper's activity claims its ticket: no answer
	# before the unlock, then the notification's (a shell post has no
	# content intent: no-intent)
	screen_off=$(adb 'settings get system screen_off_timeout' | tr -d '\r')
	adb 'settings put system screen_off_timeout 600000' >/dev/null
	adb 'locksettings set-pin 1234' | grep -q -i 'set to' || fail "notifications: locksettings set-pin"
	n0=$(notification_calls)
	adb "cmd notification post -t 'VAN locked' van_locked 'VAN locked'" >/dev/null
	await_notification "$n0" 30 posted --key '0|com.android.shell|2020|van_locked|2000'
	adb 'input keyevent KEYCODE_SLEEP' >/dev/null
	sleep 8
	n0=$(notification_calls)
	printf '%s\n' '0|com.android.shell|2020|van_locked|2000' >"$notification_open"
	sleep 40
	if python3 -I -B "$check" notification "$logs/kernel.log" opened --key '0|com.android.shell|2020|van_locked|2000' \
		--after "$n0" >"$out/notification.txt"; then
		cat "$out/notification.txt"
		fail "notifications: the locked tap was answered before the unlock"
	fi
	adb 'dumpsys activity activities' | grep -m 1 'topResumedActivity=' | sed 's/^ */android-bridges-test: notifications: locked: /'
	adb 'input text 1234' >/dev/null
	adb 'input keyevent KEYCODE_ENTER' >/dev/null
	await_notification "$n0" 60 opened --key '0|com.android.shell|2020|van_locked|2000' --field detail=no-intent
	adb 'locksettings clear --old 1234' >/dev/null
	case $screen_off in ''|*[!0-9]*) screen_off=60000 ;; esac
	adb "settings put system screen_off_timeout $screen_off" >/dev/null
	adb 'input keyevent KEYCODE_HOME' >/dev/null
	adb "cmd notification snooze --for 3600000 '0|com.android.shell|2020|van_locked|2000'" >/dev/null
	# the user's turn-off in Android's Settings (Settings' toggle and the
	# shell's disallow_listener record it alike): revoked, never allowed
	# again across the reconnections; turned on again by hand: connected
	n0=$(notification_calls)
	r0=$(wc -l <"$logs/runtime.log")
	adb "cmd notification disallow_listener $helper/.NotificationsListener 0" >/dev/null
	await_notification "$n0" 90 state --field state=3
	sleep 65
	listener_lines revoked
	python3 -I -B "$check" listener "$out/notification-listeners.txt" --allowed no --user-set yes ||
		fail "notifications: the user's turn-off was undone"
	python3 -I -B "$check" notification "$logs/kernel.log" state --field state=1 --after "$n0" >/dev/null &&
		fail "notifications: connected again after the user's turn-off"
	tail -n +"$(( r0 + 1 ))" "$logs/runtime.log" | grep -E -q '^van-rt: android: notifications: helper .*allowed' &&
		fail "notifications: the helper was allowed again after the user's turn-off"
	say "notifications: the user's turn-off kept over $(tail -n +"$(( r0 + 1 ))" "$logs/runtime.log" | grep -c 'turned off in Android' ) state line(s)"
	n0=$(notification_calls)
	adb "cmd notification allow_listener $helper/.NotificationsListener 0" >/dev/null
	await_notification "$n0" 90 state --field state=1
	# a post left in place for the history at the last connection (API 33)
	if [ "$kbd_notification" = no ]; then
		n0=$(notification_calls)
		adb "cmd notification post -t 'VAN history' van_history 'VAN history'" >/dev/null
		await_notification "$n0" 30 posted --key '0|com.android.shell|2020|van_history|2000'
	fi
	# off: uninstalled, Android's record of its access gone with it
	n0=$(notification_calls)
	r0=$(wc -l <"$logs/runtime.log")
	echo off >"$notifications_file"
	notifications_logged 'helper version 6 uninstalled \(Android.s record of its access with it\)' "$r0" 120
	await_notification "$n0" 30 state --field state=0
	adb "pm list packages $helper" | grep -q "^package:$helper\$" && fail "notifications: off left the helper installed"
	listener_lines off
	# (Android 13 and 14 keep the uninstalled listener's user-set record,
	# which the next on takes for none)
	set_after_off=no
	[ "$sdk" -ge 35 ] || set_after_off=yes
	python3 -I -B "$check" listener "$out/notification-listeners.txt" --allowed no --user-set "$set_after_off" ||
		fail "notifications: off left a record of the listener"
	# on again: installed and allowed anew
	n0=$(notification_calls)
	r0=$(wc -l <"$logs/runtime.log")
	echo on >"$notifications_file"
	notifications_logged 'helper installed and allowed' "$r0" 120
	await_notification "$n0" 60 state --field state=1
	if [ "$kbd_notification" = no ]; then
		# the history at this connection: the post left in place
		await_notification "$n0" 30 posted --key '0|com.android.shell|2020|van_history|2000'
		adb "cmd notification snooze --for 3600000 '0|com.android.shell|2020|van_history|2000'" >/dev/null
	fi
	# no crash or ANR of the helper
	adb 'logcat -b crash -d' >"$out/notification-crash.txt"
	grep -q "$helper" "$out/notification-crash.txt" && fail "notifications: the helper crashed"
	grep -a -q "ANR in $helper" "$logs/logcat.log" && fail "notifications: the helper's ANR"
	say "notifications: PASS ($(grep -c 'van-run-bridges: notification: ' "$logs/kernel.log") host calls)"
}

for s in $stages; do
	alive
	"stage_${s//-/_}"
done
say "PASS ($stages; $vcpus vCPUs$([ "$low_window" -eq 0 ] || echo ', low window'), $selinux)"

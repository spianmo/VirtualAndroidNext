# app

The iOS application (SwiftUI, iOS 17.4+, iPhone and iPad) and the macOS
development viewer (The macOS viewer). The iOS application is the image
library (browse every stock Android emulator image of Google's SDK
repository, any API level, with Android 17 (API 37.0, `default`) selected by
default; accept the licence; download, verify and install; prepare the boot
inputs of a virtual device) and, in a device build with the guest's
frameworks (The guest's frameworks), the virtual device itself: Start on
the Device tab, the app's home (Device screen), boots the installed image
in the app's own process (`runtime/include/van/vm.h`) and shows it full
screen with touch (The guest on the iPhone). The app is in English and
Simplified Chinese and follows the system's language (Localization).

## What this component owns

| Path | Contents |
|---|---|
| `project.yml` | XcodeGen manifest; `VirtualAndroidNext.xcodeproj` is generated from it and not tracked |
| `CMakeLists.txt` | registers `scripts/test.sh` with CTest (macOS hosts only); the app is not built by CMake |
| `Config/Signing.xcconfig` | bundle id and team defaults, communication notifications off (`VAN_COMMUNICATION_NOTIFICATIONS`, Signing); includes the ignored `Signing.local.xcconfig` (template: `Signing.local.xcconfig.example`) |
| `VirtualAndroidNext/Core/` | Swift wrapper of the images C API (`Images.swift`) and the boot.json reader (`BootPlan.swift`, format 2) |
| `VirtualAndroidNext/Model/` | app state (`AppModel`), catalog fetch and cache, downloads and installs, settings (each device's `DeviceSettings`), the Device features card's model (`DeviceFeatures`), storage usage and the Storage sheet's model (`StorageResize`); Foundation only |
| `VirtualAndroidNext/UI/`, `App/` | SwiftUI screens: Images (`LibraryView`, `ImageDetailView`, `Images/Downloads.swift`), Installed, Device (`Device/`, one file per card and sheet), Settings; the look (`Theme.swift`) and the shared views (`Components.swift`, Look and UI components) |
| `VirtualAndroidNext/Guest/` | host input and logs for a guest, shared by the iOS app and the viewer (Foundation and CoreGraphics only): `GuestKeys.swift` (macOS key codes and HID usages to the stock qwerty2.kl's keys), `GuestTouch.swift` (the display's aspect-fit geometry, host touches as fingers, a scroll as a drag, a pinch and a rotation as two fingers), `GuestComposition.swift` (an input method's composition and what it commits, the hardware keys that go to the guest), `GuestInputLanes.swift` (the input's two lanes off the main thread: touches, and keys and text in order), `GuestPanel.swift` (the guest screen's panel: its collapse, its track, its icons' angle), `GuestStats.swift` (the guest screen's statistics: samples of the process, CPU share, memory, frame rate), `LogBundle.swift` (the log bundle zip) |
| `VirtualAndroidNext/GuestVM/` | `GuestSession.swift`: one guest through `van/vm.h` (module `VanVM`), shared by the iOS app and the viewer: start (the caller's prepare, the host's permissions, then the boot), state, frames to a `GuestFrameSink`, input, the clipboard, the host bridges' `van_vm_host` and pushes, the fingerprint sensor and the guest's requests for a finger, the restart, the renderer's readback, `session.log`, the log bundle; compiles without `VanVM` (a core without the guest for the SDK), where a start fails; `GuestAdbNetwork.swift`: ADB over the network (Guest screen), the runtime's listener on the Wi-Fi's address, its settings' types, the address and the status line's decision; `GuestWebViews.swift`: WebGPU in the guest's web views (Device screen, Web views), the runtime's option line, the session log's line and the card's words |
| `VirtualAndroidNext/Bridges/` | the host bridges (Host bridges), shared by the iOS app and the viewer: `GuestPeripherals.swift` (the per-instance switches, the decision before a boot, the pushes' types and sink), `GuestPermissions.swift` (the permissions settled before the boot), `HostBridges.swift` (`GuestBridges`: the `van_vm_host` of a plan, its callbacks), `GuestHaptics.swift` (the guest's vibrations to the haptics while its runs last), `GuestFingerprint.swift` (the guest screen panel's fingerprint key: Face ID or Touch ID decides whose finger touches the guest's sensor; `GuestFingerprintAuto`: Face ID automatically), `GuestFingerprintRequests.swift` (Face ID automatically's state machine, pure), `GuestNotifications.swift` (Android's notifications in iOS's Notification Centre: the decisions, pure, `GuestNotificationModel`; the bridge; iOS's centre, its permission and the taps' delegate), `GuestCommunication.swift` (Android's conversations as iOS's communication notifications: the look of a copy, pure, `GuestCommunication`, its `INSendMessageIntent`, and the run-time path, `GuestCommunicationDelivery`), `CameraBridge`, `MotionBridge`, `LocationBridge`, `BatteryBridge`, `AudioBridge`, `HapticsBridge` (ported from the user's earlier VirtualAndroid app, Apache-2.0: LICENSES/README.md), `BluetoothBridge.swift` (the host's Bluetooth LE central: Core Bluetooth; its pushes' types, the advertisement's and the database's conversions); `GuestVM/VMBluetoothSink.swift` the Bluetooth pushes over `van/vm.h` |
| `VirtualAndroidNext/UI/GuestScreen.swift`, `GuestControlPanel.swift`, `GuestSettingsSheet.swift`, `GuestOrientation.swift`, `GuestScreenMetrics.swift`, `GuestStatsViews.swift`, `GuestAdbNetworkViews.swift`, `GuestDisplayUIView.swift`, `GuestTextInput.swift` | the running guest on iOS (Guest screen, under Contracts): the full-screen guest screen, its control panel, its settings sheet, the portrait lock, the window's metrics for Fit this screen, the statistics on screen, the sheet's Developer section and the ADB approval prompt, the display view (Metal blit of the frame's IOSurface, touches) and the text input (`UITextInput` with marked text, hardware keys) |
| `Viewer/` | the macOS viewer: `ViewerApp.swift` (window, image, its instance's prepare, start and stop, log export), `GuestDisplayView.swift` (the IOSurface layer, mouse, gestures, keys, `NSTextInputClient`) |
| `VirtualAndroidNext/Guest/GuestFileModel.swift`, `GuestFilesService.swift`, `GuestFolderModel.swift`, `GuestTransfers.swift`, `GuestVM/GuestStorage.swift`, `UI/GuestFiles/` | the guest's files (`van/vm.h`, The guest's files; Guest screen: Apps and the file browser): entries, paths, sort, import names, symbols, the installer's words, an APK's dex size (`GuestFileModel`); the operations' protocol and the session's proxy of them (`GuestFilesService`, `GuestSession.files`); the browser's and the installer's models (`GuestFolderModel`); the transfers' queue (`GuestTransfers`); the operations on `van/vm.h` (`GuestStorage`, `VMFileService`); the sheet's two sections, the sheet root's pickers, share sheets and queue (`GuestSheetPresenter`), the browser, its transfers' list and the document picker (`UI/GuestFiles/`) |
| `VirtualAndroidNext/Model/ApkInbox.swift`, `Guest/ApkManifest.swift`, `UI/ApkInstallViews.swift` | APK files opened from other apps (Open in, under Contracts): the inbox's files, their copies, answers and installs (`ApkInbox`, Foundation only), what an APK's manifest says (`ApkManifest`: its zip directory and binary XML), the app's device for it, the sheet and its presenter (`ApkInstallViews`) |
| `VirtualAndroidNext/Support/` | `Info.plist` (with the camera, microphone, location, motion, local network and Face ID usage strings, and the APK's type and document type: Open in), privacy manifest (`PrivacyInfo.xcprivacy`), device entitlements (`VirtualAndroidNext.entitlements`; `VirtualAndroidNextCommunication.entitlements` with Communication Notifications, Signing), `Assets.xcassets` (the accent, warning and danger colours), the String Catalogs `Localizable.xcstrings` and `InfoPlist.xcstrings` (Localization) |
| `Tests/Unit/` | XCTest model tests (iOS Simulator and macOS) |
| `Tests/VanVMTypes/` | the module map of `van/vm.h`'s types without its library (module `VanVMTypes`), for the model tests' `van_vm_host` |
| `Tests/UI/` | XCUITest UI tests (iOS Simulator); `LibraryUITests.swift` the image library; `HomeUITests.swift` the Device tab in English and Chinese (Device screen); `GuestUITests.swift` boots the guest, on the Simulator (`scripts/test.sh --simulator-only` with `VAN_UI_GUEST_IMAGE`) and on an iPhone (`scripts/device-ui-test.sh`), and reads its state with `GuestAdb.swift` (an adb client of the guest's forward); `GuestBridgesUITests.swift` the host bridges in the guest (Simulator); `GuestKeyboardUITests.swift` the Android keyboard and back to the iOS keyboard, the app in Chinese (the Simulator and an iPhone: `scripts/device-ui-test.sh`); `GuestFilesUITests.swift` the settings sheet's Apps and file browser (the Simulator and an iPhone: `scripts/device-ui-test.sh`); `GuestAdbNetworkUITests.swift` ADB over the network with the guest running, a computer of the test's (`NetworkAdbComputer.swift`, adb's client side of the handshake with a key of its own) allowed always and revoked, and in Chinese denied; `GuestAdbNetworkDeviceUITests.swift` the iPhone's side of `scripts/device-adb-network-test.sh` (a Mac's adb on the network); `GuestPauseDeviceUITests.swift` the iPhone's side of `scripts/device-pause-test.sh` (Android paused in the background); `GuestStart.swift` the start they make, the permission prompts allowed |
| `scripts/build-core.sh` | builds `van_images` with the CMake presets into `VanImages.xcframework`; with `--runtime` also the guest's frameworks for the device, the Simulator or both (The guest's frameworks) |
| `scripts/install-device.sh` | the device build, signed and verified, installed on the connected iPhone; `--check-runtime` loads the embedded frameworks there |
| `VirtualAndroidNext/App/NativeProbe.swift`, `scripts/native-probe-inputs.sh` | the native-code probe (Debug, iPhone: Native-code probe) and the Mac's dylibs for it |
| `VirtualAndroidNext/UI/NativeCodeView.swift`, `Model/NativeCodeModel.swift`, `Model/NativeIdentity.swift`, `Model/NativeCertificate.swift`, `GuestVM/GuestNativeCode.swift`, `Bridges/GuestNativeSigning.swift` | native code (Native code): Settings > Native code and its certificate import sheet; the screen's model (the identity, a `.p12` opened in the app, the native code on disk); the identity in the app's keychain, its `.p12` import and its signer; a certificate's and the provisioning profile's facts and their check; the runtime's choice and status as values and words; `van_vm_host` version 9's signing callbacks |
| `scripts/push-image.sh` | an installed image copied into the app's store on the connected iPhone (The guest on the iPhone) |
| `scripts/device-ui-test.sh` | `GuestUITests` on the connected iPhone: the boot, the launcher, a tap on Phone; `HomeUITests`, `LibraryUITests`, `GuestFilesUITests`, `GuestKeyboardUITests` (The guest on the iPhone) |
| `scripts/device-adb-network-test.sh` | ADB over the network on the connected iPhone with this Mac's adb as the computer (The guest on the iPhone) |
| `scripts/device-pause-test.sh` | Android paused in the background on the connected iPhone, checked in the guest and in the session log (The guest on the iPhone) |
| `scripts/notices.py` | the notices of the embedded binaries: `stage` (by `build-core.sh --runtime`), `check` (by `install-device.sh`) |
| `Tests/Scripts/` | `test_notices.py` (`app-notices`), `test_ui_results.py` (`app-ui-results`), `test_localization.py` (`app-localization`) |
| `scripts/check-localization.py` | the String Catalogs, the Swift literals and the compiler's extracted keys (Localization) |
| `scripts/test.sh` | the build and test entry point |
| `scripts/make-test-image.py` | synthetic image archive for the model tests (from `images/tests/pylib/synthimage.py`) |
| `scripts/build-viewer.sh` | the macOS viewer from a CMake build tree (The macOS viewer) |
| `scripts/check-key-table.py` | `app-key-table`: `GuestKeys.stock` is the virtio keyboard's list, and the host keys that are not text reach the Android keys qwerty2.kl gives their codes (only F4 reaches End Call, none the Home button) |

The app depends on `images` through its C API
(`images/include/van/images.h`, module `VanImages` from the xcframework),
and on the runtime through `VanVM.framework` (module `VanVM`: `van/vm.h`,
and pack's `van/pack.h`, whose `van_pack_*` the framework exports: The
guest's frameworks).
`Images.swift` copies every string the library returns at once, serialises
calls on a catalog handle, and runs installs and `prepare` off the main
actor. The images profiles (`images/profiles/`) are bundled as the
`profiles` folder.

## Build and test

Needs macOS with Xcode 26.1 or later, xcodegen, CMake 3.27+, Ninja and
python3.

```sh
app/scripts/test.sh                   # everything below; exit 2 without an iPhone Simulator
app/scripts/test.sh --no-simulator    # steps 1-4
app/scripts/test.sh --simulator-only  # steps 1, 2 and 5
```

1. `app/scripts/build-core.sh`: `van_images` for `ios-device`,
   `ios-simulator` and macOS (the model tests), packed with
   `images.h` and a module map into `<core>/VanImages.xcframework`.
   Run it again after the images library changes.
2. `xcodegen generate --spec app/project.yml`.
3. Model tests on macOS (scheme `VirtualAndroidNextMacTests`).
4. App, unit-test and UI-test bundles for the iOS Simulator, then
   `check-localization.py` on that build's extracted keys (its
   `Debug-iphonesimulator` objects; Localization); the app for the iOS
   device SDK, unsigned.
5. Scheme `VirtualAndroidNext` on an iPhone Simulator (`VAN_SIMULATOR` = a
   UDID or name, else the first available iPhone; built for testing, then
   tested): model tests and UI tests. `HomeUITests` expect the Device
   tab of a build with the guest when the core has the Simulator's guest
   frameworks, else one without; `GuestUITests` and `HomeUITests`'s test
   of the Device tab with an image run with `VAN_UI_GUEST_IMAGE` (The
   guest on the Simulator), else they are skipped, and the run then fails
   unless both of `HomeUITests`'s tests passed. The result bundle and its screenshots go to
   `<derived>/logs/simulator-tests.xcresult` and `simulator-attachments/`.
   The Simulator needs the iOS platform of Xcode (Settings > Components, or
   `xcodebuild -downloadPlatform iOS`).

Build trees go to `$VAN_APP_BUILD_DIR/core` and `$VAN_APP_BUILD_DIR/derived`
(DerivedData and logs) when `VAN_APP_BUILD_DIR` is set, else to
`.build/app-core` and `.build/app-derived`. The project finds the
xcframework through the build setting `VAN_CORE_DIR` (default
`.build/app-core`), which `test.sh` passes to every `xcodebuild`, so runs
with different build directories share only the generated project, whose
content does not depend on them. Swift is compiled in the Swift 6 language
mode with warnings as errors; `test.sh` also fails on any other build
warning.

`CMakeLists.txt` registers two `integration` tests for CTest on macOS (with
xcodebuild and xcodegen found), both on one build directory below the CMake
binary dir: `app-build-and-model-tests` (`--no-simulator`) and
`app-simulator-tests` (`--simulator-only`, reported as skipped without an
iPhone Simulator); `app-viewer-build` (integration, macOS, a build with
`van_vm`, the kernel package and the renderer) runs `build-viewer.sh` on
the same build directory; `app-key-table` (tooling) compares the key
lists; `app-notices` (tooling) runs `notices.py` on a made-up prefix,
kernel image, libslirp tree and bundles: `stage` writes every notice and
refuses a prefix that lacks one, `check` fails a bundle without them (or
without the kernel's, one of ANGLE's, or libslirp's for a `VanVM` with
libslirp in it); `app-localization` (tooling) runs
`check-localization.py` on the checkout and on made-up catalogs, sources
and extracted keys (Localization). The model tests include
`DeviceSettingsTests` (the System sheet's vCPU choices, guest RAM under
the runtime's rule on `fit_guest_ram()`'s own cases and the slider's
marks, the notes' GiB, the slider's labels at large text, per-device
settings and their lenient decoding (a broken entry alone dropped), an
old settings.json, the backup exclusion, a device's storage usage, binary
sizes, the Device features rows' switches and their state lines, the
switches of a device saved before Speaker, Motion and Vibration),
`StorageResizeTests` (the Storage sheet's maximum and steps, the row's
state of a pending, retried and failed grow with the runtime's reason,
where the row offers Resize, the watch while Android runs, the refusals
Save uses, the sheet's sentences for the library's errors, and the grow
through the model on a prepared synthetic instance: refused while a run's
lock holds the disk, rounded up to a whole MiB and measured with its
pending grow, kept by a prepare, retry and cancel busy under the lock,
grow, retry and cancel busy while another holder has the instance's lock
(a snapshot operation, a prepare, a start), then retried and cancelled, a
Play Store image refused; the sheet's words for a busy refusal while a
snapshot of the device is taken or restored),
`CatalogModelTests`' support reasons (each kind of the fixture's said in
the app's words), `DeviceSnapshotsTests` (a device's snapshots through
`DeviceSnapshots` on the synthetic image: taken with the date as the
default name, listed with their manifest's image and files, the row's
summary, a fresh clone with nothing of its own and an older one with the
blocks the device wrote over, renamed and a control character refused,
restored with the userdata's marker back and kept, the device's usage
without its snapshots, the log lines; the instance's lock refusing take,
restore and the start's prepare, another revision refused, each in the
app's words; Erase keeping them and a restore bringing the data back, the
image's deletion taking them; the free-space rule; the launch arguments
and their actions; with Android running, a stand-in session holding the
instance's lock as the runtime does: take and restore stop it once and
wait for the stop, a guest of another device is left alone, one that does
not stop fails the take in the app's words, and too little free space,
another revision and a damaged snapshot are refused before the stop, with
Android still running; a pending storage resize refusing take and restore
in the app's words before the stop, with Android running and stopped, the
device, its grow and its snapshots unchanged, both working again once the
resize is cancelled, and a grow record the library cannot read refusing
them before the stop too; only a take or a restore of the device
holding the instance's lock (seen while each stops Android), not a
rename or a delete; the listing's free space and the low-space
warning), `InstallPipelineTests`' device tests (a device's RAM in
boot.json, its vCPUs over `-VANVcpus`, its backup flag on the instance,
Erase, the opening tab's image before a silent repository's fetch ends;
a prepare without profiles: the library's English as the session log's
reason, a failure's English words),
`GuestInputTests` (the key maps against the
stock keys, the display geometry (aspect-fit, and the guest screen's
fill within a point with its touches), the scroll, pinch and rotation
fingers, the log bundle's zip, the touch tracker's finger ids, an input method's
composition: what each edit commits, Return and Backspace with and
without a composition, the hardware keys that go to the guest),
`GuestBridgesTests` (the host bridges without a guest: the sensor ids
against `van/vm.h`'s, iOS's axes and units as Android's, the synthetic
gravity of each orientation, the legacy orientation's degrees, the
camera list's orientations (90 for the back, front and synthetic
cameras), NV12 to NV21, the synthetic camera's frame and the colours
its bars decode to, its frames after the guest's start and none after
its stop, the audio ring adapters and the tone, the Simulator's
microphone at real time with coalesced timer fires and after a stall,
the decision before a boot (what is asked, the plan, the fingerprint's
finger and its button's check by the device's biometrics: at once only
without Face ID or Touch ID set up, the passcode after a lockout, no
touch where iOS Settings refuse them; Speaker, Motion, Vibration and the
virtual SIM off), the
`van_vm_host` of a plan (`cellular` version 6's; `outgoing_calls` and
`call_handoff` version 7's, the hand-offs taken by every plan) and its callbacks reaching the bridges with
everything off after a run's end, the switches' offs in it, the
battery's, location's and haptics' conversions (a vibration under 30
ms a transient, a longer one continuous, the intensity the amplitude's),
the transients' rate limit on a test clock (one within 15 ms of the last
played one's start dropped, a burst played once per 15 ms, continuous
ones not limited), the guest's vibrations
through `vibrate` to the haptics on the main queue only while the runs
last, with the vibration in the plan and in the foreground, a vibration still playing stopped once at the
runs' end and in the background, the ring's calls in their order (its
1 s plays, the stop right behind a play, a stop after a play's end, the
background's drops), the session log's lines with each
vibration's kind, the switches in
`settings.json`, the prepare's time zone, a bounded wait),
`GuestNotificationsTests` (Android's notifications without a guest: one
thread per app, the key replaced, the same content once, removals, the
channel's list and the helper off, turned off in Android's Settings or
the run's end removing every copy, nothing while Android's screen shows
or iOS refuses nor of what was there before the channel connected, the
rate limit, a tap's key, Android's image checked (PNG or JPEG, the
bound, vm.h's kinds), its attachment file written, each delivery with
its image and its id part of the content, `van_vm_notification`'s fields
with the image copied (none past the bound or without the fields), the bridge to
a fake centre from another thread, the switch off by default with its
plan only with iOS's permission, the `van_vm_host` of a plan and the
card's line), `GuestCommunicationTests` (Android's conversations as
communication notifications without iOS's centre: the look of a copy,
one-to-one and a group, the sender with the avatar, a titled group's
name, icon and recipients (the user and the other senders, at least
two), an untitled group as its sender's message, the title, subtitle and
body, a big picture alone attached, none without a sender or an image
for the left (an untitled group with only its icon keeps today's
attachment); the `INSendMessageIntent` and its persons built from it,
without the message; the model's requests carrying it, its avatar and
participants part of the content; `van_vm_notification`'s conversation
fields as events, none without the struct's fields; the delivery's paths
with a fake donation and update: the build's setting off, a copy without
the look, a failed donation and a refused update each today's content,
else the communication content donated as incoming with the
conversation's identifier; the log's words without a name or the error's
text; the setting off without the Info.plist key; a removed copy's
donations deleted, none with the setting off; the centre's adds on their
way, `GuestNotificationAdds`: the latest posted, an earlier one dropped,
one removed meanwhile dropped with its donations deleted),
`GuestFingerprintTests` (Face ID automatically's state machine: one
prompt per request, only with the guest screen up and the app active, a
request from the background asked once on the return, passed finger 1,
not matched finger 2, else none, the guest's end of its request and
leaving the screen withdrawing the prompt (asked again on the return),
Face ID's own sheet not, a prompt the system interrupted asked again once
the app or the screen was away and is back (the outcome before or after
the background) and not without that, an enrolment's one prompt and
touches until it ends with Settings' second enroll session without a
prompt, an authenticate right after an answered request or a re-request
without a prompt until the guest was quiet for longer (not after a
failed, cancelled or withdrawn one), another client's request a moment
later asked (an app's BiometricPrompt after the lock screen, the lock
screen again), the app or the screen away ending that (a re-request, or
a request that came while away, asked on the return), the iPhone's
recorded Settings fingerprint list after an enrolment with 3 prompts,
not one per touch,
nothing when off, also on the screen's return; LocalAuthentication's
errors as outcomes and as the device's biometrics; the switch in
`settings.json` from before it, the plan (a lockout answers, not set up,
refused or none not), the card's state line, the `van_vm_host` of a plan
with `fingerprint_request` only when the plan answers requests),
`GuestCallsTests` (the hand-off's state machine without a guest or a
phone: iOS's prompt cancelled by its answer and by the return with no
call, a call iOS connected and ended as its observer reports it, the
return's grace and a check made stale by leaving again, the return
deciding alone without the observer, Android's end while iOS's call or
its prompt goes on, another dial, an uncallable number and a dial in the
background ended at once, an emergency number a hand-off like any other
and never refused (during another hand-off, prompting, connected or
ended on Android's side, and in the background: `tel:` opened);
the bridge opening `tel:` and pushing the states; the choice in
`settings.json` (written only once chosen, an unknown value never
chosen) and in `van_vm_host`; a simulated incoming call's numbers),
`AdbNetworkTests` (ADB over the network without a guest: the switch off
by default and kept per device, the computers allowed always (a broken one
dropped alone, a settings.json from before them), set, remembered and
revoked through the model and saved at once, the Wi-Fi's address among
the interfaces and the command, the status line's decision, the listener
without VanVM, an open question counting as over the guest screen for
Face ID automatically until it is answered or ends), `GuestInputLanesTests` (touches past a paste in progress, a tap after the
text before it and no longer than its bound, commits joined while a paste
runs but not across a key, a paste or a tap), `GuestSessionTests`
(`GuestSession` without VanVM: a stop while the instance is prepared ends
the start, its states as values, a prepare's failure with its message as
the detail and its English in the session log, a restart's start run only once the guest stopped (at once
when it is stopped or failed; a failure drops it, a Stop meanwhile
cancels it), a frame's surface in
use until it was shown, frames held in
the background and the last one shown on return, a guest reboot's
report clearing the bridges on the runtime's thread before it returns,
so the next run's first enables stay on) and `GuestScreenTests`
(Fit this screen for five screens filling their whole windows less
than a point short, the next width up not fitting, and a window no width
fits within a point getting the closest; the window's metrics and their
old form, the safe area alone, read from `settings.json`; the display
cutout where the display reaches under a sensor housing's top inset, none
for an iPad's or a home button's status bar inset, and the prepare's
`props`; the guest screen's room and its safe area; the
iPhone's default display, an explicit one kept and the old default
migrated; the panel's collapse by its timer, at a touch on the display,
never under VoiceOver; its track clamped above the keyboard and the
composition, its position kept; its icons' angle;
`-VANPanelIdleSeconds`, `-VANSafeAreaValue`; the statistics: the CPU share of all cores, its
history, the memory against the limit, the frame rate, their texts in a
locale's numbers, this process sampled), `GuestStatusTests` (the guest's
states, the runtime's reasons in the shapes the runtime gives them in
their kinds, the app's own failures, a prepare's, the images library's
errors in their kinds and the licences' warnings, each in English and
Simplified Chinese from the catalog the bundle carries, with the
locale's numbers; the session log's English), `NativeCodeTests` (Native
code with throwaway identities made at test time, never in a keychain: a
certificate's facts from its DER (SHA-256, UTCTime and GeneralizedTime,
common name, the team in its OU, issuer, RSA and its bits; EC; damaged DER
refused), a provisioning profile's (CMS-wrapped, constructed content, a
plist found in a CMS that cannot be walked, damaged ones refused), the
certificate checked against the profile (each blocking issue, the 7-day
warning, no profile, signing until the earlier end), each issue's and
error's words in English and Chinese; on macOS a `.p12` of
`/usr/bin/openssl` imported (a wrong password, no `.p12`, no key refused;
its signature verified with the certificate's key; another identity
replacing it; removal; the keychain read once; a keychain that cannot be
read before the device's first unlock read again and said, not taken for
none, and a removal that fails said to have failed), a `.p12` opened from
another app waiting for its password and iOS's copy deleted, the native
code on disk counted and forgotten; `van_vm_host` version 9's callbacks
(only with a signer; a buffer too small, the signer gone); the runtime's
status as values and words (unknown values, the coverage, the summary in
the locale's numbers, the session log's line and what changes it); the
setting off by default, its damaged fields falling back alone, kept in
`settings.json`, the launch argument over it); the model tests compile `Core`,
`Model`, `Guest`, `GuestVM` and `Bridges` (`van/vm.h`'s types through
`Tests/VanVMTypes`, no guest) and carry `Support/Localizable.xcstrings`.

The live-repository tests are skipped unless a repository is named:

```sh
TEST_RUNNER_VAN_APP_LIVE_REPOSITORY=https://dl.google.com/android/repository/ \
  xcodebuild -project app/VirtualAndroidNext.xcodeproj -scheme VirtualAndroidNextMacTests \
  -destination 'platform=macOS,arch=arm64' -derivedDataPath .build/app-derived/mac \
  VAN_CORE_DIR="$PWD/.build/app-core" test
```

They read the live catalog and transfer a few MB of the default archive
(pause, resume, cancel); nothing is installed.

## The macOS viewer

`VirtualAndroidNextViewer` (macOS application, scheme of the same name):
boots an installed image in its own process through the runtime's
in-process guest (`runtime/include/van/vm.h`, module `VanVM`;
runtime/README.md, The in-process guest), the path the iOS app takes with
P2. Ad hoc signed (`CODE_SIGN_IDENTITY = -`), no team, no sandbox, no
hardened runtime; it runs locally.

```sh
cmake --preset host-release -B <build> -DVAN_KERNEL_IMAGE=<freestanding kernel ELF> \
    -DVAN_GFXSTREAM_PREFIX=<gfxstream prefix with ANGLE>
cmake --build <build> --target van_vm van_kernel_package van_gfx
app/scripts/build-viewer.sh --build <build>
open .build/app-derived/viewer/Build/Products/Release/VirtualAndroidNextViewer.app \
    --args -VANImage <installed image directory> -VANAutoStart YES
```

- `build-viewer.sh` stages `libvan_vm`, the kernel package
  (`libvan_kernel.dylib`), `libvan_gfx` (with an `@loader_path` run path),
  `libgfxstream_backend` and ANGLE's `libGLESv2` into
  `<viewer>/lib` and `van/vm.h` with its module map into
  `<viewer>/include` (`VAN_VIEWER_DIR`, default `.build/app-viewer`), then
  builds the scheme for the macOS the libraries were built for; a build
  phase copies the libraries into `Contents/Frameworks` and signs them ad
  hoc.
- The image is the directory of an installed image (`vanimg install`, or
  the iOS app's store); `-VANImage <dir>` or the Image button chooses it.
  Start prepares its instance in `~/Library/Application Support/
  VirtualAndroidNextViewer/instances/<image>` (the images library, 720 x
  1280 at 320 dpi, no boot animation, the debug ramdisk's timeout
  multiplier 20; the data is kept across starts) and boots it; the logs
  are in `.../logs/<image>`. Stop stops the guest (a power cut for its
  file systems); Start boots it again in the same process. A guest reboot
  stays in the process. While a guest runs the viewer holds a
  user-initiated activity, so App Nap does not throttle the guest's
  threads when its window is hidden.
- The guest is the shared `GuestSession` (`VirtualAndroidNext/GuestVM/`),
  as in the iOS app; the viewer's prepare is its own (above), with the
  Mac's time zone. Its host bridges (Host bridges) with every switch on:
  the synthetic camera, the Mac's battery (its power sources; unknown
  without one), the Mac's location (Core Location, after its prompt) and
  microphone (after its prompt); no motion sensors (the guest's stay at
  rest).
- Display: a layer whose contents are the IOSurface of the frame the guest
  last posted, set only when a frame comes and when the display is
  attached (the session's last frame; no redraw timer; the guest's vsync
  stays 60 Hz), aspect-fit on black; the shown surface's use count is
  held so the renderer writes another one.
- Pointer: the mouse is one finger (a drag that leaves the display stays on
  its edge); a scroll (two fingers on a trackpad, or a wheel notch) a
  one-finger drag from the pointer; a pinch and a rotation two fingers
  about the pointer; the right button Back.
- Keys: keys that are not text (Return, Backspace, Delete, arrows, Tab,
  Escape, F1-F4, F10, Home, End, volume) and Control combinations go to the
  virtio keyboard as the stock layout's keys (Shift around a key that has
  it; Control is held as the host holds it): Escape is Back, F1 and F10
  Menu, F2 Soft Left, F3 Call, F4 End Call (the display off, as the
  emulator's), Home and End move the caret (MOVE_HOME, MOVE_END; the
  layout's Home button and End Call are other codes). `app-key-table`
  checks these against qwerty2.kl. Text comes from the input
  method through `NSTextInputClient`: marked text (a composition, such as
  a Chinese or Japanese input method's) is shown at the bottom of the view
  and the candidate window beside it; committed text goes to the guest
  with `van_vm_text()` (US-layout keys, everything else pasted: the stock
  image's input method has no key path for it). Command-V pastes the
  host's clipboard, Command-C and Command-X copy and cut in the guest,
  Command-A selects all.
- Clipboard: the guest's copies go to the host's pasteboard; the host's
  pasteboard goes to the guest when the viewer becomes active and on
  Command-V.
- Started from a terminal (`Contents/MacOS/VirtualAndroidNextViewer -VANImage
  <dir> -VANAutoStart YES`), it writes its state changes (with the time
  since the start), the boot time with the footprint, its peak and the
  thermal state, and the first frame shown after each state (and every thousandth) to standard error
  (`guest: ` lines) and to `session.log` in the log directory.
- vCPUs: `-VANVcpus N` (a user default) offers the kernel N vCPUs; without
  it the runtime's default (4 where the Mac has at least 4 cores, else 1);
  the window's status line shows the count.
- File > Export Log Bundle (Shift-Command-E) writes a zip of the logs
  (`console.log`, `logcat.log`, `runtime.log`, `kernel.log`, `vanrt.conf`),
  the instance's boot.json and `versions.txt` (the viewer, macOS, the
  renderer, the image).

## The guest's frameworks

The app embeds the in-process guest and the renderer when the core has
them for the SDK it is built for (the iPhone's, the Simulator's):

```sh
app/scripts/build-core.sh --runtime --kernel <freestanding kernel ELF> \
    [--gfx-prefix <gfxstream prefix for iphoneos with ANGLE>] \
    [--gfx-prefix-simulator <gfxstream prefix for iphonesimulator with ANGLE>]   # gfx/README.md, Building
app/scripts/install-device.sh [--configuration Debug --check-runtime] [--no-entitlements]
```

- `build-core.sh --runtime` builds one Release tree per SDK it is given a
  prefix for (`<core>/ios-device-runtime` with the `ios-device` preset,
  `<core>/ios-simulator-runtime` with `ios-simulator`; runtime/README.md,
  iOS), the same kernel image in both and libslirp, the guest's network
  (`third_party/libslirp/fetch.sh` into its default cache, which needs the
  network the first time; `VanVM.framework` links it: runtime/README.md,
  The Wi-Fi), and makes
  `<core>/VanVM.xcframework` (`VanVM.framework` with `van/vm.h` and the
  module `VanVM`) and `<core>/VanKernel.xcframework` (the kernel package),
  each with the slices built (`ios-arm64`, `ios-arm64-simulator`), and
  per SDK (`<sdk>`: `device` or `simulator`)
  `<core>/ios-<sdk>-frameworks/` (the two frameworks),
  `<core>/ios-<sdk>-renderer/` (`libvan_gfx.dylib` with an `@loader_path`
  run path, `libgfxstream_backend.dylib`, ANGLE's `libGLESv2.dylib`, and
  MoltenVK's `libMoltenVK.dylib` where the prefix has it: gfx/README.md,
  Vulkan) and
  `<core>/ios-<sdk>-notices/` (`notices.py stage`; it refuses a prefix
  without ANGLE's or gfxstream's licence or one of `gfx/angle.env`'s
  `ANGLE_NOTICES`, and one with MoltenVK without its licence or one of
  `gfx/moltenvk.env`'s `MOLTENVK_NOTICES`). A run removes the slice it is not given, so a core's
  guest frameworks are of one revision.
- The app's post-build phase copies the SDK's frameworks and renderer
  into `Frameworks` and signs each with the app's identity (ad hoc in the
  Simulator); Xcode then seals them into the app's signature. A core
  without them for the SDK embeds nothing. The app's Swift links
  `VanVM.framework` (the framework search path
  `<core>/ios-<sdk>-frameworks`, which `build-core.sh` always creates,
  empty without the SDK's slice) and loads the kernel package and the
  renderer at run time (`GuestConfiguration.bundledRuntime()`).
- Notices: the same phase copies `<core>/ios-<sdk>-notices` to
  `Acknowledgements/` in the bundle (sealed with it; a core that has the
  frameworks but no notices fails the build): `README.txt` (which notice
  covers which binary); `VirtualAndroidNext/` (the project's GPL-2.0
  `LICENSE`, `LICENSES.md`, `SOURCE`: the revision built) for the app,
  `VanVM.framework` and `libvan_gfx.dylib`; `linux/NOTICE` for
  `VanKernel.framework` (GPL-2.0; the upstream tarball and its SHA-256 of
  `kernel/source.env`, the patch series' count and last tree, the
  configuration fragments, the revision, the image's SHA-256 and version
  banner); `gfxstream/` (Apache-2.0 `LICENSE`, `third_party/` licences,
  `patches/`, `source.env`, `build.env`) for `libgfxstream_backend.dylib`;
  `angle/` (BSD-3-Clause `LICENSE`, `third_party/<name>/` for each
  `ANGLE_NOTICES`, `build.env`) for `libGLESv2.dylib`; `moltenvk/`
  (Apache-2.0 `LICENSE`, `third_party/<name>/` for each `MOLTENVK_NOTICES`,
  `build.env`) for `libMoltenVK.dylib`; `libslirp/`
  (BSD-3-Clause `LICENSE`, `COPYRIGHT`, `MIT-NOTICES`: the notice of each
  of its MIT-licensed files, `SOURCE`: the pin) for the libslirp in
  `VanVM.framework`. The app does not show them yet.
- `VanVM.framework` also carries `pack/` (pack/README.md: the dylib writer,
  the code signer, the certificate and profile readers) and exports its C
  API (`van_pack_*`, module `VanVM`'s `van/pack.h`), which the app's
  native-code packs use (Native-code probe).
- `install-device.sh` builds in a fresh derived-data directory, requires
  `codesign --verify --deep --strict`, every embedded item signed by the
  app's team and every embedded binary's notices (`notices.py check`),
  installs with `tools/dev/ios-device` and with
  `--check-runtime` (Debug) launches the app with
  `-VANCheckEmbeddedRuntime YES`: it loads each framework and library on
  the device, looks up one symbol of each (`VanVM`'s `van_vm_create` and
  `van_pack_sign`) and exits 0 when all are there.
  `--no-entitlements` builds without the kernel memory entitlements, under
  the bundle id `<VAN_BUNDLE_ID>.noentitlements` (the guest cannot run
  there: docs/architecture.md, Darwin host on iOS).

## Native-code probe

Whether this app may run native code that it, or a Mac, signed (the plan for
packs of generated host code: a sideloaded app may `dlopen` a dylib in its
container that a certificate of its provisioning profile signed). A Debug
build on an iPhone launched with `-VANNativeProbe YES` (without
`-VANAutoStart`: it never touches the guest or its data) runs these steps,
each a line of standard error and of `Documents/logs/native-probe.log`
(appended) with its time, and exits 0 when every expectation held (none
failed, none skipped), else 1:

0. The identity's files, before anything else (no dylib is tried before
   them): when `Documents/native-probe/identity.p12` or `identity.pass` (its
   password, one line) exists, both are read and deleted at once (whatever
   follows; one alone is deleted and a failure), the identity imported
   (`SecPKCS12Import`) and stored in the app's keychain
   (`kSecAttrAccessibleAfterFirstUnlockThisDeviceOnly`, label
   `VirtualAndroidNext native-probe`, replacing an earlier one), its public
   key hash (SHA-1 of the public key, the private key's
   `kSecAttrApplicationLabel` and the certificate's `kSecAttrPublicKeyHash`)
   recorded and the key and certificate looked up by it.
1. The app's `embedded.mobileprovision` (pack's reader): the team's length
   (never the team), the expiry and the days left, each developer
   certificate's SHA-256 and expiry, `get-task-allow`.
2. Every `Documents/native-probe/in/<name>.dylib` whose `<name>.json`
   (`{"expect": "load", "seed": N, "text_size": N}`) says `load`: `dlopen`,
   `dlsym` of `van_pack_probe` and `van_pack_probe_table`, a call, its result
   against `van_pack_probe_expected` (pack/README.md, The probe dylib), with
   the times of the `dlopen` and of the call.
3. The keychain's identity, if any: its certificate's SHA-256, RSA size and
   expiry, whether the profile lists it, whether its team is the profile's,
   whether its issuer's name is Apple's WWDR G3 (names only), and until when
   packs it signs can load (the earlier of its expiry and the profile's).
4. The dylibs earlier launches generated
   (`Library/Application Support/native-probe/`, which a reinstall over the
   app keeps and a delete of the app removes), loaded and called as in 2.
5. With an identity: a probe dylib of 16 KiB and one of 4 MiB of code
   generated in the app (`van_pack_probe_dylib`), signed with pack and the
   keychain's key (`van_pack_sign` with a `SecKeyCreateSignature` callback,
   RSA PKCS#1 v1.5 SHA-256), read back, written to
   `Library/Application Support/native-probe/` with their expectation (the
   newest six kept), loaded and called as in 2, with the times of the build,
   the signature and the write.
6. Must be refused (`dlopen` fails, the process lives on): a probe signed in
   the app with the identity's certificate and a throwaway key (when there is
   an identity), one signed ad hoc, and every `Documents/native-probe/in`
   dylib whose JSON says `refuse`.

A dylib being tried is marked (`<dylib>.attempt` beside it, holding the
file's SHA-256): a launch that dies in a `dlopen` or a call leaves the mark,
the next launch reports that dylib as failed (the process was killed) and
turns the mark into `<dylib>.killed`, and every later launch skips that
dylib (counted as skipped) until its file changes or
`-VANNativeProbeForget`; a negative the app makes anew each launch is
skipped by its name. `-VANNativeProbeForget YES` deletes the probe's
identity from the keychain (its key and certificate by reference, every
item of its label, the key and certificate of the recorded public key
hash), checks by that hash that neither is left and counts what is left in
the app's keychain (the app keeps nothing else there), deletes the
generated dylibs and `Documents/native-probe`, logs it and exits 0 when
nothing is left. Keychain items may outlive a delete of the app: run
`-VANNativeProbeForget YES` before one, or after reinstalling the app
(same team and bundle id). The log holds no password, certificate, name or
Team ID (fingerprints and "matches" only). Release builds ignore both.

`scripts/native-probe-inputs.sh --van-pack <host build>/pack/van-pack --out
<dir>` makes the Mac's dylibs for `in/` (each with its JSON): `mac-team`
(expect load; `codesign` with this Mac's Apple Development identity of
`DEVELOPMENT_TEAM`, found at run time and never printed), `neg-other-team`
(expect refuse; `codesign` with an Apple Development identity of another
team, when the Mac has one and its key may be used, which macOS may ask the
user to allow; `--no-other-team` skips it: a valid Apple chain outside the
app's profile),
`neg-throwaway-team`, `neg-throwaway-other` and `neg-throwaway-noteam`
(expect refuse; pack with a throwaway CA and leaf made then, the leaf's OU
the team, another or none: the one macOS loads), `neg-adhoc` (expect
refuse; `codesign -s -`). They reach the app with
`tools/dev/ios-device push <bundle id> <dir>/in Documents/native-probe/in`.

## Native code

Settings > Native code ("原生代码"; `UI/NativeCodeView.swift`) turns on the
runtime's native code (`runtime/README.md`, Native code): while Android
runs, the runtime profiles its hot code, generates native host code for its
pages in the background, signs it with the identity the user imported and
loads it; Android itself is never changed. iOS loads that code only when a
development certificate of the app's provisioning profile signed it, so the
screen imports one.

- The choice (`AppSettings.nativeCode`, every device's, in `settings.json`:
  `{"enabled", "budgetMiB"}`; a damaged field falls back alone): on or off
  (off by default) and the storage limit per image (64 MiB to 1 GiB,
  default 256 MiB: the runtime deletes the least recently used packs past
  it). Each start gives it to the runtime (`van_vm_native_configure()`,
  `GuestConfiguration.nativeCode`); a change applies at once to the running
  guest (`GuestSession.setNativeCode()`; off: profiling and generation
  stop, the code loaded stays until the run ends). `-VANNativeCode YES|NO`
  (Debug) overrides it for a launch; `-VANNativeGenerateAfter S` (Debug)
  asks for Generate now S seconds after Android runs.
- Status (`GuestSession.nativeStatus`, `van_vm_native_get_status()` read
  every 2 s while a guest is made; `GuestNativeStatus`): what it does now
  (off; on without Android running; finding the hot code; generating;
  loading) with the pages that have native code, the last problem in the
  user's words and the runtime's own reason (English) under it, packs loaded
  and on disk with their size, pages with native code, the share of the
  run's profile samples in native code, entries into native code, hot pages
  waiting, the last generation. "Generate now" (`van_vm_native_generate()`,
  only while Android runs) makes a pack from the profile so far; "Forget all
  native code" deletes every device's `<instance>/native` (the running
  guest's through `van_vm_native_forget()`, which also unregisters its
  units). Each change of the status but its counters is a `session.log`
  line (`native code: on, profiling, 2 packs on disk ...`), as is each
  choice and its signer (`native code: on, budget 256 MiB per image,
  signer: the app's identity`; `no usable identity` without one or with a
  certificate iOS would refuse; `none ...` in the macOS viewer).
- The certificate: "Import a certificate (.p12)…" (the Files picker), or a
  `.p12` / `.pfx` opened in the app from Files, Mail or the share sheet
  (Info.plist's document type for `com.rsa.pkcs-12`, "Signing certificate",
  role Viewer, rank Alternate; the app switches to Settings and asks for the
  password; iOS's copy in `Documents/Inbox` or `tmp/<bundle id>-Inbox` is
  deleted as it is read, whatever follows, and copies a launch left in
  `Documents/Inbox` go when the app goes to the background, so the key
  never stays in the container or its backup; a copy the app cannot delete,
  in a directory it does not own (devicectl's are root's), is said on the
  sheet: certificates come through Files or the share sheet only). The
  password is used once by `SecPKCS12Import` (in memory: macOS 15 and iOS
  18's `kSecImportToMemoryOnly`) and never kept; the first identity of the
  file whose key is RSA is kept in the app's keychain (label
  `VirtualAndroidNext native code`,
  `kSecAttrAccessibleAfterFirstUnlockThisDeviceOnly`: never in a backup or
  on another device), replacing an earlier one (the same certificate or
  key kept under another label, the native-code probe's, is found by its
  public key's hash and replaced). Errors in the user's
  words: a wrong password, a file that is no `.p12`, a file without the
  private key, an unreadable certificate, a key that is not RSA, the
  keychain's status. The keychain is read once per process once it could
  be read: a status other than "not found" (before the device's first
  unlock: `errSecInteractionNotAllowed`) is no identity for now, read again
  at the next use, and the screen says the keychain cannot be read until
  the device is unlocked instead of "No certificate". "Remove the
  certificate" deletes its certificate and key, and says it failed unless
  every deletion succeeded (or found nothing) and nothing of it is found
  afterwards (packs already signed keep loading until they expire).
- The check (`NativeIdentityCheck`, `Model/NativeCertificate.swift`: the
  certificate's DER read here, `embedded.mobileprovision`'s CMS-wrapped
  plist read here): blocking, as iOS would refuse what it signs: a key that
  is not RSA, not yet valid, expired, the profile expired, not among the
  profile's developer certificates, another team than the profile's;
  warnings: signing ends within 7 days (free accounts' profiles last 7 days:
  import the new certificate after the app is refreshed), no profile to
  check against (the Simulator, a Mac). "Signs until" is the earlier of the
  certificate's and the profile's ends. The screen's footer says how to
  export the identity: Keychain Access > My Certificates > the "Apple
  Development" certificate the app is signed with, with its key > File >
  Export Items (.p12, a password); SideStore and AltStore export theirs in
  their settings.
- The signer (`NativeUsableSigner` over `NativeIdentityStore`, a
  `GuestNativeSigner`): the session's `nativeSigner` at every start of the
  iOS app, the kept identity only while its check has no blocking issue (a
  certificate iOS would refuse is never given to the runtime, so it neither
  signs new packs nor signs the existing ones again), given to the runtime
  as `van_vm_host` version 9's
  `native_certificate` (the certificate's DER) and `native_sign`
  (`SecKeyCreateSignature`, `.rsaSignatureMessagePKCS1v15SHA256`, of the
  CMS signed attributes the runtime passes), both only when there is a
  signer, asked for each pack on the runtime's native-code thread (an
  identity imported or removed during a run counts from the next pack). The
  macOS viewer has none: the runtime signs ad hoc there.
- Nothing of the identity (its password, certificate, names, Team ID) goes
  to a log; the screen shows the certificate's common name and dates.

`NativeCodeTests` (model tests) cover it with throwaway identities made at
test time (Native code's tests under Build and test).

## The guest on the iPhone

A device build with the guest's frameworks boots an installed image in
the app's process (`GuestSession`, `runtime/README.md`, The in-process
guest), development-signed with both kernel entitlements (Signing).

- Start (the Device tab's floating bar) prepares the image's instance
  with the current launch options (Launch options, under Contracts;
  `AppModel.prepareBootPlan`; the device's data is kept) and boots it with
  the device's vCPUs and RAM, by default the runtime's: 4 vCPUs (an iPhone
  17 Pro Max has 6 cores), RAM 0 (boot.json's, capped under the memory
  limit), the
  read-only disks in host windows and the instance's working set;
  SELinux as delivered (enforcing unless the bring-up option is on). The
  guest screen (Guest screen, under Contracts) opens full screen: the
  state while it starts and boots, then the display; Stop cuts the
  guest's power (`van_vm_stop()`; while the instance is still being
  prepared it ends the start there, before the boot); Close leaves the
  guest running (Show Android on the Device tab opens it again). Prepare
  and Prepare again (the boot plan) and Erase are disabled while a guest
  runs. A failure
  shows its reason and the log bundle's export.
- Display: the frame's IOSurface (the renderer's ring, gfx/README.md,
  Frames) is copied on the GPU into the next drawable of a `CAMetalLayer`
  the size of the guest's display, shown aspect-fit at the device's scale,
  and presented, only when a frame comes and, with the last frame that
  came, when the display is made or put on screen (the guest screen
  opened again with Show Android while the guest posts nothing); the
  surface is in use (`IOSurfaceIncrementUseCount`) from the frame callback
  (`CallbackBox`) until the copy completed, so the renderer writes no
  newer frame into it; a frame replaced before the main thread took it is
  let go at once. The session keeps the last frame in use until a newer
  one comes or the guest stops or fails (the renderer never writes the
  last posted surface anyway). In the background no frame is presented
  (iOS refuses a background app's GPU work): the last one that came
  meanwhile is shown on return. While the scene is only inactive (Control
  Center, a notification pulled down, a system alert, the way to the
  background and back) frames are presented as in the foreground (the
  app's own command queue: the renderer's gate, below, is what holds
  Android's GPU work). The device stays awake while a guest runs (the
  idle timer is off).
- The renderer's GPU gate (`GuestGpuGate`, `GuestGpuGate.swift`;
  `van_vm_gpu_pause()`, runtime/README.md, The in-process guest): iOS
  refuses a background app's GPU work, and a command buffer it refuses
  loses the fence signals in it, after which the renderer's GPU context
  is lost for the process. The gate follows UIKit's notifications on the
  main thread, before SwiftUI's scene phase: `willResignActive` closes it
  (the renderer takes no more of Android's GPU work and waits, up to
  1 s, for what it gave the GPU; Android itself runs on, its graphics
  waiting), `didEnterBackground` waits on the main thread, up to 1.5 s,
  for that close (or makes it, from active) before UIKit's handling of it
  returns, `didBecomeActive` opens it; `willEnterForeground` keeps it
  closed. An inactive stay longer than 5 s (Control Center left open)
  opens it again, as Android's graphics may not wait that long, and a
  background after it closes it again before returning. The closes and
  opens run in their order on a queue of their own; a guest made while
  the app is not active starts with it closed. This comes before and
  apart from the pause 2 s into the background (below), which keeps its
  delay. The session log has each change (`gpu: the renderer's gate
  closed (the app is no longer active) in N ms`, `gpu: the renderer's
  gate open (the app is active) in N ms`, `gpu: the background waited N
  ms for the renderer's gate`, or that it did not close within the
  bound).
- A lost GPU context (the renderer's probe finds its context reset):
  nothing of the renderer can draw again in the process, so Android stops
  at once (no framework restarting in a loop on a GL that answers
  nothing) and the guest screen shows "Android's graphics stopped
  working. Close the app and open it again to start Android." (Chinese:
  "Android 的图形功能已停止工作。请关闭 App 并重新打开，以启动 Android。")
  with the runtime's reason below it (`GuestFailure.Kind.gpuLost`); the
  session log has the failure, and a start in the same process fails with
  the same words. Opening the app again starts Android normally.
- Background: Android pauses while the app is in the background
  (`GuestPauseController`, `GuestPause.swift`; `van_vm_pause()`,
  runtime/README.md, The in-process guest). 2 s after the scene went to
  the background (not while it is only inactive: Control Center, the
  app switcher, a notification pulled down, nor for a shorter stay) the
  guest's run pauses: every vCPU parked, the device loops held, no CPU
  time taken, its monotonic clock still; the pause runs under a
  background task of iOS's, begun when the app went to the background
  and ended once the pause answered, so it completes before iOS
  suspends the process. When the scene is active again the guest resumes
  at once (its boot and real-time clocks gain the time paused, as after a
  phone's suspend to RAM); the display shows the last frame at once and
  the guest's fresh frames after the resume. A pause asked while the
  kernel is loaded (a start, a reboot, also one Android asked for) is
  asked again each second, up to 10 times while the app stays in the
  background; a pause whose vCPUs do not all park within 5 s leaves
  Android running (iOS then suspends the process with the guest in it,
  as without the pause). The pause and the resume run in their order on
  a queue of their own, never on the main thread: a return while a pause
  still waits for the vCPUs resumes Android after it, and a new stay in
  the background meanwhile has its own background task from its start
  and its own pause once that one answered. ADB over the network stops listening in the background and
  while paused, and listens again on the return. Stop, Restart and Close
  work while paused (Stop and Restart end the paused run; the app ends
  the guest when it quits). The session log has each pause and resume
  with its time, how long the app had been in the background, and the
  process's CPU time at the pause and over it (`pause: Android paused
  after 2.0 s in the background, in N ms; ...`, `resume: Android resumed
  in N ms after N s paused; the process's CPU time over the pause N s
  (N% of a core) in N s in the background, N s to the resume`: the
  background's share up to the scene's leaving it, then the whole, with
  the app's own drawing on the return; `resume: the busiest threads in
  the background: <thread> N s, ...`, the threads by their names), or why
  Android runs on. There is no setting to keep Android running in the
  background (iOS suspends a background app anyway).
- Touch: every UIKit touch that begins on the display is a guest finger
  (`GuestTouchTracker`: ids 0..9, the lowest free one), in display pixels
  (`GuestDisplayGeometry`), moved and lifted with it; one that leaves the
  display stays on its edge. The screen edges' system gestures are
  deferred. The display view takes them from a gesture recognizer of its
  own that never recognizes (`GuestTouchRecognizer`: it cancels, delays
  and prevents nothing), not from its own touch methods: the window's
  home indicator gate holds back from the view the end of a touch near
  the bottom edge's middle until it ruled out its own swipe (about 0.4 s
  however short the tap, longer than Android's long press, whatever the
  deferred edges and the home indicator's state), but not from a
  recognizer, so a tap on Android's navigation bar there is a tap; a
  touch the system takes for its own gesture lifts the finger. Touches on
  the guest screen's control panel and its handles never reach the guest.
- Orientation: the guest screen stays portrait, the app's other screens
  rotate (Guest screen, under Contracts); Android rotates its content
  when its auto-rotate is on (off in a new device; the guest's
  accelerometer follows the device, Host bridges).
- Input order and latency (`GuestInputLanes`): touches go to the guest on
  a lane of their own and never wait behind a paste (about 1.3 s or more
  each: the guest's clipboard, runtime/README.md, The in-process guest),
  except that a touch that puts a finger down waits for the text and
  pastes committed before it, up to 2 s (a tap lands after them, in the
  field that had the focus). Keys (the panel's Back, Home, Recents, Volume
  and Power, the power key held, a hardware keyboard's), text, pastes and
  the host's clipboard keep their order on
  the other lane, so a key after a paste waits for it; text committed
  while that lane is busy goes out with the text queued before it (a burst
  of an input method's candidates is one paste), never across a key, a
  paste or a tap.
- Keyboard: the control panel's keyboard button makes the text input
  (`GuestTextInputView`, a `UITextInput`) the first responder, so the iOS
  keyboard shows (with a hardware keyboard only its bar), and again hides
  it; the display shrinks to the space above the keyboard. The input's
  document is only the input method's composition (`GuestComposition`):
  marked text (Chinese, Japanese and Korean keyboards) is shown at the
  bottom of the display until it is committed (at its top with the
  Android keyboard: Keyboard); committed text goes to the
  guest with `van_vm_text()` (US-layout keys, everything else through the
  guest's clipboard and paste key, as the viewer's), Return without a
  composition is the Enter key, Backspace without one the Backspace key; a
  composition still marked when the keyboard is hidden is committed. No
  autocorrection, capitalisation or smart punctuation. A hardware
  keyboard's keys that are not text (Escape, Tab, F1-F4, F10, Home, End,
  forward Delete, the arrows, volume) and every key with Control go to
  the virtio keyboard as the stock layout's keys (Shift around a key that
  has it held; `GuestKeys.hidGoesToGuest`), except while the input method
  composes, which then gets them; the other keys reach the input method.
  Command-V pastes the host's clipboard, Command-C and Command-X copy and
  cut in the guest, Command-A selects all (Control-A). The text input
  takes user interaction (UIKit sends presses only to such a view) and no
  touches (its `hitTest` returns nil). That a hardware keyboard's presses
  reach it has not been seen (the Simulator's XCUITest `typeKey` reaches
  neither its presses nor its text input).
- The guest screen's settings (its gear; Guest screen, under Contracts):
  the log bundle through the share sheet, the renderer's readback
  (`van_vm_read_screen()`) as a PNG, the host's text pasted.
- Logs: `Documents/logs/<image>/` (the runtime's `console.log`,
  `logcat.log`, `runtime.log`, `kernel.log`, `vanrt.conf`; `session.log`:
  the thermal state at the start, every state with the time since the
  start, the vCPUs and the adb port, the boot time, with the footprint,
  the highest footprint since the process started (`TASK_VM_INFO`'s
  ledger peak), `os_proc_available_memory()` and the thermal state
  (`ProcessInfo.thermalState`) at boot completion and 60 s later, the
  frames shown, the app's scene phase
  changes while a guest runs and the frames that came in the background,
  each pause and resume of the guest (Background),
  the host peripherals' plan, the first vibrations and each bridge's
  state at the end (Host bridges); `screen.png` with `-VANReadbackPeriod`;
  `snapshots.log`: the device's snapshot operations, kept across starts),
  which `tools/dev/ios-device pull-logs` copies.

The developer path to a booting app, with a Mac that has the image
installed (`vanimg install`, the viewer's or the app's store):

```sh
app/scripts/build-core.sh --runtime --kernel <freestanding kernel ELF> \
    --gfx-prefix <gfxstream prefix for iphoneos with ANGLE>
app/scripts/install-device.sh --configuration Debug     # Release also boots it
app/scripts/push-image.sh <store>/android-37.0_default_arm64-v8a-r6
tools/dev/ios-device launch --console <bundle id> -- -VANAutoStart YES   # Debug builds
app/scripts/device-ui-test.sh <output dir> [--adb-port 5555] [--files-apk <BasicDreams.apk>]
    [--build-only | --prebuilt]
app/scripts/device-adb-network-test.sh build <output dir>
app/scripts/device-adb-network-test.sh run <output dir> [--adb <adb>] [--via <host:port>]
app/scripts/device-pause-test.sh <output dir> [--image <name>] [--build-only | --prebuilt]
```

- `push-image.sh` copies the image directory (1.8 GB for API 37.0 r6)
  into `Library/Application Support/VirtualAndroidNext/images/<name>` of
  the app's data container (`tools/dev/ios-device push`, devicectl;
  unchanged files are skipped); the app lists it at its next launch, and
  the instance is prepared on the device at the first Start, so its
  boot.json names the device's paths. The app's own download path
  (Images tab, licence, download, install) puts the image in the same
  place.
- On the phone: open VirtualAndroid, tap the Device tab, then Start;
  Android shows its boot, then the launcher.
- `device-ui-test.sh` builds the app (Debug: Release builds ignore the
  launch argument that sets the guest's adb port, `-VANAdbPort`) and
  `GuestUITests` in a fresh derived-data directory and runs
  it on the iPhone (`tools/dev/ios-device xcodebuild`), the checks of The
  guest on the Simulator below, with the guest's adb forward on the
  device's 127.0.0.1 (`--adb-port`, default 15555), which the test runner
  reaches on the same device, `HomeUITests` (the Device tab with the
  image, in English and Chinese), and `LibraryUITests` on the synthetic
  repository of `images/fixtures`, copied first into
  `tmp/uitest-repository` of the app's data container (the app cannot
  read the runner's bundle on an iPhone; `-VANRepositoryURL
  uitest-repository`), and `GuestFilesUITests` with the files it takes as
  picked copied into `tmp/uitest-picker` (a text file, a 100 MiB file and
  `--files-apk`'s APK, the image's own BasicDreams.apk, which the test
  compares with the guest's `/system/app` copy), and `GuestKeyboardUITests`
  (with `--pinyin` also its composition at the display's top, which
  then must not note `no composition checked`); the screenshots are exported to
  `<output dir>/attachments/`. `--build-only` builds the app and its
  runner for testing without the device, `--prebuilt` then runs that
  build (`test-without-building`), so a shared iPhone is taken only for
  the run. Installing the test build keeps the app's
  data. The iPhone's current keyboard must be one of Apple's: XCUITest
  types nothing on a keyboard extension, so with one the test fails
  where `android` is typed (the field keeps its hint).
- With `-VANAdbPort 5555` the guest's adb listens on the device's
  127.0.0.1:5555; `iproxy -s 127.0.0.1 15555:5555` forwards it over USB to
  the Mac, where `runtime/scripts/adb.py --port 15555 shell <command>`
  reaches it.
- `device-pause-test.sh` checks Android's pause in the background
  (Background, above): it builds the app and `GuestPauseDeviceUITests`
  alone, runs it on the iPhone (`TEST_RUNNER_VAN_UI_PAUSE=1`): the app
  launched with `-VANAutoStart YES` and the guest's adb forward on the
  device's 127.0.0.1:15573, the boot completed, the home button, the
  guest's adb not answering within 10 s 20 s into the background, the app
  activated after 60 s (`VAN_UI_PAUSE_SECONDS`), the same boot id, adb
  answering, the guest's boot clock on by the time away (within 5 s) and,
  where `su` runs, its monotonic clock by at most 10 s of it, then the
  guest's Home key and new frames shown (the settings sheet's count);
  then it copies the app's `session.log` and checks the background, the
  pause within 3.5 s of it, the process's CPU time over the pause in the
  background below 1% of a core and the resume, and prints the busiest
  threads in the background. `--build-only` and `--prebuilt` as for
  `device-ui-test.sh`.
- `device-adb-network-test.sh` checks ADB over the network with the Mac
  as the computer on the iPhone's Wi-Fi: `build` builds the app and its UI
  tests (no device), `run` runs `GuestAdbNetworkDeviceUITests` on the
  iPhone (the Developer section, the approval prompt over the log
  bundle's share sheet, Deny, Always allow, Revoke, then in Chinese over
  the guest screen, Allow once, the banner and Disconnect; each step a
  line `ADBNET <step>` in the runner's output) and answers each step with
  Google's adb on private server ports: two new keys in temporary homes
  and the Mac's own `~/.android/adbkey`, which the device must already
  trust. It checks that each prompt showed its key's fingerprint, the
  first key `unauthorized` after Deny, the trusted key in without a
  question, `getprop ro.build.version.sdk` through each allowed key, and
  the key gone after Revoke and Disconnect (`<output dir>/steps.log`, the
  screenshots in `attachments/`); the switch's state is put back.
  `--via` connects adb to a relay on the Mac instead of the listener's
  address: macOS's local network privacy can keep a downloaded adb off
  the LAN (its connect fails with "No route to host"), while Apple's own
  tools (`/usr/bin/nc`) reach it.

## The guest on the Simulator

A Simulator build whose core has the Simulator's guest frameworks boots
an installed image in the app as on an iPhone, with the Simulator's
differences (a macOS process: the Mac's address space, no memory limit
and so guest RAM as boot.json gives it, the Mac's cores and GPU, ad hoc
signing; docs/architecture.md, Darwin host on iOS):

```sh
gfx/scripts/build-angle.sh --work <angle dir> --sdk iphonesimulator
gfx/scripts/build-gfxstream.sh --work <dir> --sdk iphonesimulator --angle <angle dir>/prefix-iphonesimulator
app/scripts/build-core.sh --runtime --kernel <freestanding kernel ELF> \
    --gfx-prefix-simulator <dir>/prefix-iphonesimulator [--gfx-prefix <iphoneos prefix>]
VAN_SIMULATOR='iPhone 17 Pro Max' VAN_UI_GUEST_IMAGE=<store>/android-37.0_default_arm64-v8a-r6 \
    app/scripts/test.sh --simulator-only
```

- The Simulator is `VAN_SIMULATOR`, else one of the guest's tests' own,
  named `VirtualAndroidNext guest` (`test.sh` creates it at the first run,
  of the device type and runtime of the first available iPhone of the
  newest iOS runtime; delete it with `xcrun simctl delete`). Its keyboards
  are set for the composition before the tests: `test.sh` writes Pinyin
  first and current, English and emoji (`defaults` in the Simulator:
  `AppleKeyboards`, `ApplePasscodeKeyboards`,
  `com.apple.keyboard.preferences` `KeyboardsCurrentAndNext`) and marks
  QuickPath's introduction as shown (`DidShowContinuousPathIntroduction`,
  else it covers the keys), boots the Simulator again when it changed
  them, and passes `VAN_UI_PINYIN=1` to the test; the Simulator's
  language is not changed.
- `test.sh` boots the Simulator, installs the app, grants it the
  location, microphone and motion permissions (`simctl privacy`; the
  start would ask for the location and the microphone, Host bridges; the
  Simulator has no altimeter, so the barometer's motion permission is
  never asked there), sets the Simulator's location
  to 51.477928, -0.001545 (`simctl location`, cleared at the end), clones
  the image into its store (`Library/Application Support/VirtualAndroidNext/images/
  <name>` of the data container, `xcrun simctl get_app_container <udid>
  <bundle id> data`; an APFS clone takes no space) unless it is there, and
  runs the unit and UI tests. `GuestUITests` does what a user does,
  finds the app's elements by their identifiers (never by a title: the
  app is localized; `TEST_RUNNER_VAN_UI_LANGUAGE=zh-Hans` in the
  environment of `test.sh` runs the app in Simplified Chinese), and reads the guest's state through its adb forward
  (`GuestAdb.swift`, on the Mac's 127.0.0.1:`VAN_UI_ADB_PORT`): Device
  tab, Start (`GuestStart`: a permission prompt allowed), the guest
  running (the panel's keys enabled, up to 900 s);
  SELinux enforcing and 4 vCPUs (`getenforce`, `nproc`); the launcher
  with the input focus (no dialog over it) and its Phone icon laid out
  (uiautomator, every read from a dump written anew; a screenshot); the
  guest screen's room the whole window and the default display filling
  it edge to edge, each edge within a point of the window's, the panel's
  room the window's safe area (`-VANSafeAreaValue`); the guest's display cutout
  (`dumpsys window displays`) and status bar (its `statusBars` frame) at
  least as deep as the window's top inset, and its clock and Back and
  Home keys (uiautomator, every window) on the screen, the clock clear
  of the middle 40 % above the top inset (the sensor housing) and inside
  a rounded corner of 62 points, give or take 3 for the clock view's
  padded box (a screenshot); the panel's keys, 44
  points high at least, at the trailing edge (a screenshot), collapsed
  into its handles after its idle time
  (`-VANPanelIdleSeconds 10`; a screenshot), opened by a tap on them and
  collapsed at once by a touch on the display, moved 120 points by a
  vertical drag, closed by a swipe towards the edge (and still closed a
  second later) and opened by a swipe from it; the guest screen closed
  (Close in the power menu) and opened again (Show Android), its display
  not black 2 s later though the idle launcher posts no frame and the
  panel where it was moved to (a screenshot); a tap on the Phone icon through the display's touches (at
  its pixel in the guest's display size), the dialer with the focus (a
  screenshot); taps on the handles, a gap of the panel and the gear, the
  settings sheet (a screenshot) closed, and no motion event in the
  guest's input dispatcher since (`dumpsys input`); a tap on the dialer's
  search field, a focused text field; the panel's keyboard button, the
  iOS keyboard shown (the display shrinks above it: any keyboard, also
  another app's keyboard extension, which XCUITest does not list), the
  room ending above it and the panel inside it (a screenshot); `android`
  typed on it, the field's text (keys); `世界` typed on it, the field's
  text then `android世界` (the guest's clipboard and paste); with
  `VAN_UI_PINYIN=1` (the current keyboard Apple's Pinyin, as `test.sh`
  sets it; `device-ui-test.sh --pinyin` on an iPhone whose current
  keyboard is: a keyboard extension's keys are not XCUITest's) the keys
  n, i, h, a, o tapped on the keyboard, their composition (`ni hao`)
  shown over the display, clear of the open panel, and nothing more in
  the field (three reads a second apart), then the candidate 你好 tapped,
  the composition gone and the field `android世界你好` (not the
  clipboard's `世界` pasted again; screenshots; when the keys compose
  nothing the test fails and names what the keyboard shows), without it a
  note that the composition was not checked; the keyboard button again,
  the keyboard hidden (the display as high as before); Back until the
  launcher has the focus; Home held 1 s and tapped at once: one
  KEYCODE_APP_SWITCH and one KEYCODE_HOME in the input dispatcher's
  recent key events, the launcher with the focus; Home held with the
  finger moving 4 points (as a real finger does): one KEYCODE_APP_SWITCH,
  no KEYCODE_HOME, the launcher's overview (Recents) shown (a
  screenshot), Home and the overview gone; Phone again and one tap
  through the display's touches on the middle of Android's own
  navigation bar's Home key (uiautomator's bounds, over the home
  indicator), the launcher with the focus, then Phone and the navigation
  bar's Back key (up to three taps) likewise (a screenshot); volume up
  three times and the guest's music volume raised (`cmd media_session
  volume`; the first press shows Android's volume panel; a screenshot),
  volume down three times and it lowered; the settings sheet's CPU share,
  memory and frame rate sampled while it is open (a screenshot), its Show
  on screen on and the statistics over the display, sampled, clear of
  the panel (a screenshot), then off again; the Simulator turned to
  landscape: the display's frame as before and the power button's icon
  turned a quarter (its image against the portrait one; a screenshot),
  then portrait again; the app in the background for 60 s (the home
  button; Android pauses there: Background) and back: the guest still
  running, its boot completed and its
  boot id as before, the launcher with the focus after the Home key, the
  display lit and more frames than before the background (the settings
  sheet's Frames; a screenshot; an app XCUITest launched is not
  suspended in the background on an iPhone, so this is not iOS's
  suspension of the process); last, Restart in the power menu, the guest
  running again with a new boot id, and Stop, confirmed, the keys
  disabled and adb no longer answering.
- `GuestBridgesUITests` boots the guest as well and reads the host
  bridges in the guest: `persist.sys.timezone` is the Simulator's time
  zone; `vendor.qemu.sf.fake_camera` is `none`, the ranchu camera
  provider lists 1 camera and Google's emulated one 0, and Camera2's
  preview (its permissions granted, its first-run prompt answered with
  photo locations on) shows the synthetic camera's bars (`screencap`:
  each on at least 10000 pixels within 3 per channel; the capture and a
  screenshot attached); Camera2's location request gives the gps
  provider the Simulator's location (`dumpsys location`, within 1e-5);
  the device turned to landscape left, the accelerometer's recent events
  (`dumpsys sensorservice`; Camera2's orientation listener keeps it on)
  read the gravity along +x and the guest screen stays portrait (a
  screenshot), upright again along +y; `dumpsys battery`'s level and AC
  power are what `UIDevice` says (the Simulator's: unknown, 100 % on
  AC); the runtime set the guest's `vibrate_input_devices` to 1, and a
  guest vibration (`cmd vibrator_manager synced oneshot`), forwarded to
  the input devices, shows in the guest settings' Statistics: Vibrations
  (`guest.settings.vibrations`, the sheet opened from the panel's gear);
  4 s recorded as root on the guest's sound card (`tinycap`, card 0
  device 0, the board's virtio-snd that its audio HAL uses) are the
  app's microphone, the Simulator's 300 Hz tone (RMS of at least 1000, at
  least half of its 20 ms windows with at least half their power at
  300 Hz), and 2 s of a constant level played there (`tinyplay`) reach
  the app's speaker (Statistics: Sound played, `guest.settings.sound`, up
  by at least 1.5 s; the sheet closed again); the licences screen
  (`android.settings.LICENSE`) opens in the HTML viewer and keeps the
  focus for 15 s with no ANR of it or of WebView (a screenshot).
- `GuestFilesUITests` boots it too and drives the settings
  sheet's Apps and File browser (Guest screen): the first Install APK…
  and the first Import show the system's document picker
  (`-VANPickerSystemFirst`), which must still be there 3 s later, while
  the sheet's statistics reload its rows, and is cancelled (a screenshot
  each); the later picks take the files of a folder as picked
  (`-VANPickerDirectory`: in the Simulator a folder of the test runner's,
  which the Simulator's apps can read, with a text file, a 512 MiB file
  and the image's BasicDreams.apk read from the guest's `/system`; on an
  iPhone the app's `tmp/uitest-picker` that `scripts/device-ui-test.sh`
  fills, with a 100 MiB file): the sheet's two sections, the browser's
  root with Download and DCIM and its … menu, an import of the three
  into the test's own folder in Download (`van-uitest-<id>`, made and
  removed through adb; the transfers' progress caught when it shows, and
  then Download listed and the test's folder opened again within 10 s
  each while the copy goes on; the transfers' list with the three done)
  that adb sees with their sizes and the APK byte for byte, a delete in selection
  mode, the APK installed from the browser and from the sheet's Install
  APK…, each as an update of BasicDreams in `/data/app` (`pm path`), the
  image's version put back after each (`pm uninstall-system-updates`),
  and last (a third-party keyboard on an iPhone may fail it) a rename
  (the text file's extension deleted: the Simulator's keyboard composes
  Pinyin) and a delete through the context menu;
  screenshots of each step (`VAN_UI_LANGUAGE=zh-Hans` for the Chinese
  ones); a second launch in dark mode (`-VANAppearance dark`) at an
  accessibility text size (Accessibility L) takes screenshots of the
  sheet's Apps and File browser, the browser's root and the test's folder
  with a file.
- `GuestKeyboardUITests` (Keyboard; the app in Simplified
  Chinese, `VAN_UI_LANGUAGE` another language, the guest's UI unchanged)
  launches with `-VANForgetKeyboards YES`, so the instance's keyboard was
  never chosen, and finds the Device features card's Keyboard showing the
  app's default, the Android keyboard (its second choice), selected
  before Start (`GuestStart`), with a screenshot of the row; once
  Android runs, the guest's `show_ime_with_hard_keyboard` is 1 written by
  `com.android.shell`; on the dialer's search field (the launcher's Phone
  icon, then the field) LatinIME's keyboard view is in uiautomator's dump
  of every window with its input view shown (`dumpsys input_method`), and
  a tap on its g (the middle of the second of its four key rows) types g;
  the settings sheet's Show on screen puts the statistics over the
  display; the panel's keyboard button (its label names the iOS
  keyboard) opens the iOS keyboard over LatinIME, whose a follows the g while LatinIME's input view stays shown
  (asserted), and a tap on LatinIME's g in the display shrunk above it
  types a second g; with the panel opened again by its handles (the tap
  on the display collapsed it), Pinyin's n, i then compose at the
  display's top, below the statistics and clear of them and of LatinIME's
  keys, the open panel below the composition's room, with nothing sent,
  and the candidate 你 commits; Show on screen
  goes off again and the settings sheet's Keyboard switched to the iOS
  keyboard during the run sets the setting to 0 within 60 s and hides
  LatinIME's view on the focused field within 20 s; on a fresh dialer's
  search field LatinIME's view stays hidden although the field asked for
  the input method, and the iOS keyboard types `android` and `世界`;
  the sheet's Keyboard back to the Android keyboard sets the setting to
  1 by the shell again within 60 s, shows LatinIME's view on the focused
  field within 20 s and on a fresh dialer's search field (screenshots of
  each step). At its end, passed or not, a launch with
  `-VANForgetKeyboards YES` leaves every instance's keyboard never
  chosen (a failure before Show on screen went off leaves the statistics
  on); `GuestUITests` launches with it too and then sets the Device
  features card's Keyboard to the iOS keyboard before Start, so its iOS
  keyboard steps run with Android's own input method hidden, and at its
  end, passed or not, launches with it again (the default back).
- The guest's tests allow a permission prompt if one shows (`GuestStart`).
  `test.sh` then reads the result bundle (`scripts/check-ui-results.py`):
  the run fails unless each passed, not skipped, with every screenshot
  and no note that a composition was left out (xcodebuild counts a
  skipped test as passed), and both of `HomeUITests`'s tests passed. A
  hardware keyboard is not driven: XCUITest's `typeKey` reaches neither
  the view's presses nor its text input in the Simulator
  (`GuestInputTests` checks which keys go to the guest). The screenshots
  are in `<derived>/logs/simulator-attachments/`. On a heavily loaded Mac
  the boot can take minutes and a system ANR dialog can cover the
  launcher, where the test then fails.
- One Simulator step of `test.sh` runs at a time for the user (an
  `flock(2)` on `$TMPDIR/VirtualAndroidNext-simulator.lock`, held while
  the script runs; another run waits up to `VAN_SIMULATOR_LOCK_WAIT`
  seconds, default 3600, then fails), as runs from several checkouts share
  the guest's Simulator; `test.sh` shuts that Simulator down at the end
  when it booted it (its data, about 4 GB with the image's instance,
  stays).
- Under a debugger (a run from Xcode: the scheme launches the app under
  LLDB) every fault the guest's kernel takes and handles itself (its
  fault hook, `SIGSEGV` and `SIGBUS` in kernel code) first stops the
  debugger as a Mach exception (`EXC_BAD_ACCESS`), whatever the signal
  mask. The scheme's Run and Test name `Config/Guest.lldbinit` as their
  LLDB init file (instead of `~/.lldbinit`), which passes them on
  (`settings set platform.plugin.darwin.ignored-exceptions
  EXC_BAD_ACCESS|EXC_BAD_INSTRUCTION`, `process handle SIGSEGV SIGBUS -n
  false -s false -p true`); the debugger then stops on no crash of the
  app either (the host's report of a fault outside the kernel is on the
  console). `simctl launch` (below) attaches no debugger.
- By hand (Debug): `xcrun simctl launch <udid> <bundle id> -VANAutoStart
  YES -VANAdbPort N [-VANResetData YES] [-VANReadbackPeriod 10]`; the logs
  are in the data container's `Documents/logs/<image>/`, the guest's adb
  forward listens on the Mac's 127.0.0.1:N (`runtime/scripts/adb.py --port
  N shell <command>`), `xcrun simctl io <udid> screenshot <png>` takes the
  Simulator's screen.

## Host bridges

The guest's peripherals that the device feeds (`VirtualAndroidNext/
Bridges/`, through `van/vm.h`'s `van_vm_host` and its pushes;
runtime/README.md, Host bridges). `GuestBridges` holds the bridges;
`GuestSession` gives the guest a plan at each start and their pushes go
to the run in progress.

- Before the boot (after the prepare; the state "Checking the
  permissions…", in the session log "settling the host's peripherals"):
  the guest lists its cameras and sensors once per boot,
  so the permissions are settled first. What the instance's switches
  allow and the user has not answered is asked (the system's prompts,
  each waited for up to 300 s; an unanswered one is off for this start);
  then the plan (`GuestPeripheralDecision`): a camera listed only with
  the camera permission (else none, and the guest shows its own test
  camera), the microphone with its permission (else the guest records
  silence), the location with When In Use (else no fix), the motion
  sensors as switched and among them the barometer with Motion & Fitness
  (asked with Motion on where the device has an altimeter; else the
  guest's barometer stays at rest), the speaker, the network, the
  virtual SIM and the vibration as switched (they need no permission),
  Bluetooth LE with the Bluetooth permission (asked with the Bluetooth
  switch on where the device has Bluetooth: a central manager made then
  shows iOS's prompt; refused or unanswered, the guest's Bluetooth
  controller has no radio; none in the Simulator), and Android's
  notifications with iOS's notification permission (asked when the
  switch is turned on, or here where it is on and unanswered; refused or
  unanswered, the helper is removed: Notifications, below).
  While the guest runs nothing asks but iOS's local network prompt, which
  iOS shows at the guest's first connection to a local device and no API
  asks for ahead (Network, below). A build without the guest asks
  nothing. `session.log` names the plan and
  why something is off.
- Switches (`GuestPeripheralSwitches`, the device's
  `DeviceSettings.peripherals` in `settings.json`; the Device tab's
  Device features card, Device screen), each on by default (but
  `notifications`, below), also when
  `settings.json` has no value for it (a device saved before the switch
  existed, or the old per-instance `peripherals` key, which is read and
  never written); a change takes effect at the next start (but
  `notifications`'s, at once). Off means:
  `camera` the guest lists no host camera (its own test scene),
  `microphone` it records silence, `speaker` `van_vm_host.audio` without
  the speaker, so the guest's sound card plays to paced silence and no
  engine starts, `location` no fix, `motion` `van_vm_host.sensors` 0, so
  the guest's sensors keep the stock values at rest and Motion & Fitness
  is not asked, `network` the guest's Wi-Fi finds no access point (and
  the runtime does not join the Wi-Fi's saved network again; with
  `cellular` on, the virtual SIM's mobile data stays, and the runtime
  still writes the captive portal mode where the guest's data never had
  one: runtime/README.md, Guest settings),
  `cellular` the guest's modem has no SIM card (`van_vm_host.cellular` 0:
  "No service", the runtime's modem without a SIM),
  `vibration` none of the guest's vibrations plays (`GuestHaptics` drops
  them; `van_vm_host.vibrate` stays, so the runtime still makes the
  guest's haptics changes, `vibrate_input_devices` and the keyboard
  haptics overlay: runtime/README.md, Guest settings),
  `autoFingerprint` no Face ID automatically (below: the guest's
  requests are not read; the panel's key still touches the sensor),
  `bluetooth` no host Bluetooth (`van_vm_host.bluetooth` 0: Android's
  Bluetooth is on and finds nothing, and iOS does not ask for Bluetooth),
  `notifications` (the one switch off by default, also for a device
  saved before it, and the one that applies at once) no copies of
  Android's notifications in iOS's Notification Centre and Android's
  notification helper removed (Notifications, below). The card
  shows for each whether the running guest has it (the start's plan) and
  whether iOS refused its permission.
- Camera (`CameraBridge`): an iPhone's back camera and front camera,
  each at 1280 x 720, 640 x 480 and 320 x 240 and each with sensor
  orientation 90: the buffers are passed unrotated and unmirrored, and
  the iPhone's front camera delivers them turned like the back camera's
  (at an Android phone's usual 270 the front preview showed upside down);
  Android mirrors the front preview itself, and a photo's JPEG
  orientation is the guest's own (its camera app's `JPEG_ORIENTATION`
  from the sensor orientation; the runtime only lists the orientation).
  The guest's start runs an `AVCaptureSession` (420f, the preset of
  the size), `VTPixelTransferSession` crops and scales to the size, the
  chroma is swapped to NV21 (full range) and pushed
  (`van_vm_camera_frame()`); its stop ends the capture. A capture that
  does not start (the camera busy) or ends with a runtime error is made
  again 2 s later while the guest keeps the camera on. Without camera
  hardware (the Simulator, macOS) one synthetic back camera (orientation
  90): colour bars (white, yellow, cyan, green,
  magenta, red, blue, black, left to right), a black and white checker in
  the top-left quarter and a blue square moving across the middle, at 30
  frames a second (what `runtime/tests/bridges/test_host.cpp` draws).
- Motion (`MotionBridge`): the guest's sensor ids are `van/vm.h`'s
  (`GuestSensor`); the iPhone feeds the acceleration (Core Motion's, as
  Android's: -iOS x 9.80665 m/s^2), the gyroscope and the calibrated
  magnetic field (device motion; the raw field while it is uncalibrated),
  the orientation (azimuth, pitch, roll from the attitude turned into
  Android's east-north-up frame) and the pressure (the altimeter's kPa x
  10, with Motion & Fitness); the uncalibrated twins follow in the
  runtime; each runs while the guest has it on, at its period (at least
  10 ms), and a sensor the start's plan does not offer is never fed. The
  guest's sensors HAL turns every sensor the host offers on at its start
  and off only at the run's end, whether or not an app uses it, at one
  period for all of them (its fastest client's: 66 ms from the boot on,
  the window manager's orientation listener on the accelerometer); the
  host cannot tell which sensors have clients without a guest change, so
  Core Motion (device motion, the accelerometer, the gyroscope, the
  magnetometer, the altimeter) runs for the whole session at about 15 Hz
  with Motion on (off: not at all); its cost on an iPhone is not
  measured. The Simulator feeds the
  acceleration as the gravity of the device's physical orientation
  (`UIDevice`; turning the Simulator turns it), once a second and at each
  turn; macOS feeds none.
- Location (`LocationBridge`): Core Location's fixes while the guest's
  GNSS HAL has the location on (`van_vm_location_update()`; unknown
  altitude, speed, bearing and accuracy as NaN).
- Battery (`BatteryBridge`): `UIDevice`'s level and state (charging,
  full) at the start and at each change (`van_vm_battery_set()`, which
  later runs keep); unknown (the Simulator) shows as 100 % on AC. On
  macOS the power sources' (IOKit) change notification stands in for
  `UIDevice`'s, its run loop source invalidated with the bridge.
- Audio (`AudioBridge`): each of the guest's streams (`audio_stream`)
  that the plan takes (the speaker with Speaker on, the microphone with
  its switch and permission) starts its own `AVAudioEngine`: the speaker pulls the guest's S16
  frames on the render thread (`van_vm_audio_read()`, real-time safe,
  silence for what is missing), the microphone's tap converts to the
  stream's rate and channels and pushes them (`van_vm_audio_write()`); a
  stream's start or stop changes only its own engine (the guest's sounds
  start and stop the speaker often; a recording runs on), and both stop
  only when the session's category changes or it ends. The session is
  `.playAndRecord` (speaker default, Bluetooth; haptics and system sounds
  allowed while recording, so the guest's vibrations are felt) while the
  microphone records, else `.playback` mixing with others, with a 5 ms
  buffer; after an interruption or a route change the engines that
  stopped start again, an engine's configuration change makes that engine
  again, a media services reset both. In the Simulator the microphone is
  a 300 Hz tone at real time by the host's clock (`SyntheticMicrophone`:
  a timer's late or coalesced fires still write every frame due, a gap
  past 100 ms only its last 100 ms) unless `-VANSimulatorMic YES` (Debug
  builds) asks for the Mac's. The guest settings' Statistics show the seconds
  of the guest's sound the speaker played since the start (its frames
  that were not silent; `GuestSession.soundSeconds`, read each second);
  `session.log` has each engine's starts, the frames pulled and taken at
  the end. The streams are the board's sound card's (virtio-snd, from API
  33: the guest's audio HAL plays and records through it;
  runtime/README.md, Sound).
- Network (the switch): on, the guest's Wi-Fi joins the host's access
  point "AndroidWifi" on the runtime's slirp network (`van_vm_host.network`
  1; runtime/README.md, The Wi-Fi); off, its radio finds no network (the
  virtual SIM's mobile data, below, stays while that switch is on). The
  guest's first connection to a device on the local network brings iOS's
  local network prompt (`NSLocalNetworkUsageDescription`); without it the
  guest reaches the internet but no local device. With the network the
  runtime turns Android's network validation off (the guest's
  `captive_portal_mode` 0 where its data never had a mode, approved by
  the user; runtime/README.md, Guest settings), so the Wi-Fi validates
  and Android keeps joining it also where Google is unreachable (there
  its HTTPS probe fails, and Android disables a network that never
  validated for good; a saved network left disabled that way is joined
  again, once per boot, while the guest's Wi-Fi is on and where the join
  changes nothing else of the network). The guest detects no captive
  portal; iOS handles a portal of the iPhone's own network.
- Virtual SIM (the switch `cellular`; on Android 13 to 15, API 33 to 35,
  not available: their images have no radio HAL on the runtime's modem
  port, so the row and the Calls row say so in the app's words,
  `DeviceFeatures.unavailableReason`, and Android has no SIM): on, the
  guest's modem has the runtime's virtual SIM (`van_vm_host.cellular` 1, version 6;
  runtime/README.md, Host bridges): a SIM ("Virtual SIM" on "Virtual
  Network", the stock emulator's network code 310 260; its IMSI, a
  made-up ICCID and a number of a fiction range; Android shows the
  SIM's operator as T-Mobile, the image's carrier configuration for
  310 260), registered at home over LTE with full bars, and mobile data
  on the guest's eth0 through a slirp network of its own, so Android
  has the iPhone's connection as cellular data too (also with its Wi-Fi
  off, and with the Wi-Fi network switch off); its calls as Calls
  (below) has them; no SMS: an SMS is taken and dropped (Android shows
  it sent). With the SIM, also with the Wi-Fi network switch off, the
  runtime turns Android's network validation off as for the Wi-Fi
  network (the guest's `captive_portal_mode` 0 where its data never had
  a mode, approved by the user; runtime/README.md, Guest settings), so
  the mobile data validates also where Google is unreachable. Off, no
  SIM card: "No service", as without the
  modem's SIM (an emergency number's call still goes to the iPhone).
- Calls (`van_vm_host` version 7; runtime/README.md, Host bridges:
  calls): the instance's choice of its outgoing calls
  (`DeviceSettings.outgoingCalls`, `GuestOutgoingCalls`: Simulated, the
  default, or Call with the iPhone; the Device features card's Calls row
  and the guest screen's settings; taken at once, during a run too, as
  `van_vm_host.outgoing_calls` at each start and
  `van_vm_modem_set_outgoing_calls()` at a change). Simulated calls are
  the modem's on the virtual SIM's network: an outgoing one dials, the
  other side rings, then answers; the guest settings' Simulate incoming
  call rings Android (`van_vm_modem_incoming_call()`, from the number
  typed there, '+' and up to 20 digits with spaces and dashes left out,
  or none for an unknown caller; refused while another call rings or is
  being set up, or with 7 calls) until it is answered, rejected or 30 s
  pass; the other side is silent (they are for testing apps). With Call
  with the iPhone every outgoing call, and an emergency number's always
  (110 119 120 122 112 911 999 000 08 118, and every number Android
  dials as one; whatever the choice, with the virtual SIM or without; it
  is never simulated), reaches `call_handoff` (`GuestCallBridge`; the
  state machine `GuestCallHandoff`): the app opens `tel:<number>` with
  `UIApplication.open`, for which iOS shows its own confirmation, and
  the call runs in iOS's Phone with the iPhone's SIM; nothing places a
  call without that confirmation, and Android's call is never active
  unless iOS reported the call connected. Android's call follows
  (`van_vm_modem_handoff_state()`): dialling until iOS's call connects,
  active while it lasts, ended when it ends, as CallKit's
  `CXCallObserver` reports iOS's calls (made at the first hand-off; it
  needs no entitlement; the first outgoing call iOS lists after the
  prompt is the hand-off's); ended when iOS does not take the URL or the
  app is active again for 2 s with no call of iOS's (the prompt
  cancelled: Android shows a normal end, its radio HAL reports no busy).
  Without the observer the return alone decides (ended). CallKit's
  observer works on devices in China; App Review rejects App Store apps
  with CallKit functionality, an observer alone included, on the China
  storefront (since 2018): an App Store build for China would leave it
  out, and the return would then decide alone. One hand-off at a time
  (another dial meanwhile ends at once); a number with `*`, `#` or
  letters (a supplementary service code), which iOS does not call for an
  app, and a dial while the app is in the background end at once. An
  emergency number is never refused: during another hand-off that one is
  followed no more (Android's side of it ended, iOS's call, if any, goes
  on) and the emergency number's `tel:` opens; in the background its
  `tel:` opens too and iOS's answer decides (refused: ended). No API
  ends a phone call of iOS's: hanging up in Android ends only Android's
  side, and the in-call state line (over the guest screen, in the guest
  settings' Calls section and in the Calls row) says so while a hand-off
  runs; the call's sound stays on the iPhone. `session.log` has each
  hand-off's steps without its number (`calls: call hand-off <id>: ...`).
- Fingerprint: the fingerprint key of the guest screen's panel
  (`GuestFingerprint`: Face ID's or Touch ID's symbol, read once) touches
  the guest's sensor (`van_vm_fingerprint_touch()`, half a second), as
  the device's biometrics at the touch decide
  (`GuestPeripheralDecision.fingerprintCheck` of `GuestBiometrics`):
  finger 1 after Face ID or Touch ID passed (locked out, after the
  device's passcode, which also ends the lockout), finger 2 when they
  failed, none when the check was cancelled; at once only where neither
  is set up or the device has none; none where iOS Settings refuse the
  app Face ID or Touch ID, and an alert says so. The Device features
  card's fingerprint row says which (read when the card appears, the app
  comes back or Android starts or stops, not at each redraw). It stays
  when Face ID comes up by itself.
- Face ID automatically (the switch, `GuestPeripheralSwitches.autoFingerprint`,
  on by default; not available on Android 13, whose fingerprint HAL
  tells the runtime nothing: its row says so,
  `DeviceFeatures.unavailableReason`): when the guest asks for a finger (its fingerprint HAL
  started an authenticate: the lock screen, an app's BiometricPrompt; or
  an enroll: Settings' enrolment), Face ID or Touch ID comes up by itself.
  A start whose switch is on, where Face ID or Touch ID is set up and
  allowed or only locked out for now (`GuestHostCapabilities.biometrics`,
  `GuestBiometrics` from `canEvaluatePolicy`'s error: a lockout's prompt
  says so itself; not set up, refused in iOS's Settings or none on the
  device do not answer; never in the macOS viewer, which has no guest
  screen to ask over), offers
  `fingerprint_request` (van_vm_host version 3; the plan's
  `fingerprintRequests`), so the runtime reads the guest's requests
  (runtime/README.md, Host bridges); off, or without them, the runtime
  reads none and only the panel's key touches the sensor. The callback hops
  to the main queue (`GuestFingerprintAuto`), whose state machine
  (`GuestFingerprintRequests`, pure) decides: a prompt only while the guest
  screen is up with no sheet, alert or ADB approval prompt over it and the
  app is active (`GuestScreen` reports its own sheets and alerts and the
  phase, `GuestSession` adds an open question of ADB over the network,
  whose prompt UIKit presents over the screen: no Face ID over a computer's
  question until it is answered or ends; a request that comes otherwise is asked
  once when they are back, and a prompt they leave is withdrawn and asked
  again on the return; Face ID's own sheet, which makes the app inactive,
  does not withdraw it; a prompt iOS ended itself, `LAError.systemCancel`,
  `.appCancel` or `.notInteractive`, as when the app leaves, whichever of
  that end and the background comes first, is asked again once the app
  was in the background or the screen away and is back, and is no answer
  without that); one prompt per request (no passcode fallback: Android's
  PIN is that): passed touches finger 1, a face or finger that did not
  match finger 2, anything else (cancelled, locked out, not available)
  none, and nothing more until the guest asks again (the lock screen keeps
  listening after a wrong finger without a second prompt); the guest's
  end of its request (a success, the display off, a cancel) withdraws the
  prompt showing (`LAContext.invalidate()`). An enroll gets one prompt
  and then touches paced like a finger (half a second down, a second
  lifted) until it ends; an enroll that starts within 5 s of a passed
  one's end goes on without a prompt (Settings' enrolment is two enroll
  sessions, 0.2 s apart), and a failed or cancelled prompt enrols nothing.
  One prompt per intent: an authenticate that starts within half a
  second (`GuestFingerprintRequests.rerequestGap`) of the end of a
  request finger 1 answered (a passed prompt's touch, an enrolment's
  touches) or of such a re-request, with the app active or under Face
  ID's sheet and the guest screen up all the while, goes on without a
  prompt, until the guest was quiet for longer (a client that listens
  again at once after each identified touch, 10-70 ms later on the
  iPhone, gets one prompt, not one per touch; Settings' fingerprint
  list, which does so, is no request at all: runtime/README.md, Host
  bridges); the app in the background or the guest screen closed or
  covered ends that: a re-request then, and a request that comes while
  away, is asked once they are back. The session log has
  the guest's requests, the prompts and their outcomes, a re-request's
  `fingerprint: no prompt: ...`, and the touches (`fingerprint: ...`).
- Time zone: every prepare passes the device's (`TimeZone.current`) as
  `timezone` (Launch options), which the guest takes as
  `persist.sys.timezone`.
- Haptics (`HapticsBridge`, `GuestHaptics`): every plan offers
  `vibrate` (van_vm_host version 2), so the runtime sets the guest's
  `vibrate_input_devices` to 1 where the guest's data never had it (a
  user's 0 is kept) and installs the keyboard haptics overlay, a
  resource overlay of the guest's keyboard (LatinIME) in its data, where
  the guest has none (the guest changes it makes, approved by the user,
  with the display cutout's overlays of Guest screen: runtime/README.md,
  Guest settings). What reaches the iPhone: Android's
  real vibrations (its oneshot and step waveform vibrations: an app's
  `Vibrator.vibrate` of a duration, `VibrationEffect.createOneShot` and
  `createWaveform` of steps, notifications' and alarms' patterns, the
  charging ramp, an incoming call's ring: 1 s on, 1 s off, ended with
  the ring when the call is answered, rejected, missed or silenced, as
  the runtime ends it: runtime/README.md, Host bridges, the ring's end)
  and, through the overlay, the key presses of the
  guest's soft keyboard (12 ms at full amplitude, each a tap; also once
  when the keyboard's process first shows it). What does not: touch
  feedback (`View.performHapticFeedback`: the prebaked effects click, tick, heavy
  and double click of taps, navigation buttons and a long press), haptic
  primitives (`VibrationEffect.Composition`) and anything while the user
  has `vibrate_input_devices` at 0. Android's InputManager plays only
  oneshot and step waveforms on input devices, the image's own vibrator
  (AOSP's example HAL, `android.hardware.vibrator-service.example`)
  drives no device, and system_server maps haptic feedback from the
  image's own resources, which no overlay in the guest's data reaches, so
  no host path reaches the rest. The call (the device models' event
  loop thread) hops to the main queue; there a vibration plays while the
  start's runs last (`GuestSession` opens the haptics at the boot and
  closes them when the guest stops, fails or is freed), the start's plan
  has the vibration (the Vibration switch) and the app is in the
  foreground, and is dropped otherwise; the guest's stop (0 ms or
  amplitude 0) stops the one playing, and the runs' end and the
  background stop a vibration that may still play. `HapticsBridge`
  plays a vibration shorter than 30 ms (a key press) as a transient, a
  Core Haptics transient event (a tap: amplitude 1-255 as its
  intensity, sharpness fixed at 0.7, a crisp tap as a key's), and a
  longer one as a continuous event (amplitude as its intensity,
  sharpness 0.5, at most 30 s, also for a vibration until stopped);
  without Core Haptics `UIImpactFeedbackGenerator` at the amplitude's
  intensity (rigid for a transient, heavy for a continuous one); nothing
  where the device has no haptics, as the Simulator and a Mac, where it
  only counts. A transient that reaches the bridge within 15 ms of the
  start of the last transient it played is dropped (a dropped one moves
  nothing; continuous vibrations are not limited), so fast typing, or
  key presses that come in a burst after a stall, queue no backlog of
  taps. The guest settings' Statistics show how many played since the
  start; `session.log` has a line of each of a start's first 10
  vibrations and then of every 100th with its kind (`vibration N: 300 ms
  at amplitude 200, continuous, played`, `vibration N: 12 ms at
  amplitude 255, transient, played`, or dropped with why: no run,
  switched off, in the background, within 15 ms of the last) and the
  counts at the end (the bridge's transient, continuous and skipped).
- Keyboard: the instance's keyboard reaches the guest as
  `van_vm_host.keyboard` at each start and through
  `van_vm_set_keyboard()` at each change (Keyboard, below).
- Bluetooth (`BluetoothBridge`; runtime/README.md, Bluetooth): a plan
  with Bluetooth offers `van_vm_host.bluetooth` (version 5), so the
  guest's Bluetooth controller has this device's LE central behind it:
  Bluetooth Low Energy only, the guest the central and a GATT client (iOS
  gives an application no classic Bluetooth and no way for the guest to
  advertise or be connected to). One `CBCentralManager` on the bridge's
  own queue, foreground only (no restore identifier, no Bluetooth
  background mode: in the background iOS stops its scans and may end its
  connections), its power alert off. The guest's LE scan (Android's
  scanners, Settings' pairing page) scans for every peripheral with
  duplicates; each advertisement goes to the guest as it comes
  (`van_vm_bluetooth_advertisement()`: the local name, else the
  peripheral's own name, the service, overflow and solicited UUIDs,
  manufacturer and service data, TX power, connectable; the runtime
  rebuilds the guest's reports and coalesces a peripheral's identical
  ones). A connection the guest asks for connects that peripheral, reads
  its whole database (the primary services, the secondary services their
  includes name, the includes, characteristics, descriptors; at most
  512 services and 20 s, else the attempt fails) and gives it with the
  ATT MTU (`maximumWriteValueLength(.withoutResponse)` + 3). Each of Core
  Bluetooth's connection answers is matched with the connect or cancel it
  answers (`GuestBluetoothConnections`): a connection the guest asks again
  while the cancel of its last one is unanswered (the peripheral still
  disconnecting) is made once that cancel is answered, and that answer
  ends nothing the guest asked after it; a cancel unanswered for 10 s is
  settled by the peripheral's state (disconnected), else after 30 s. The
  guest's
  GATT requests are Core Bluetooth's reads, writes with and without a
  response (those waiting for the peripheral queued, at most 64) and
  notify switches, each result with the ATT error Core Bluetooth gives
  (else Unlikely Error); an update no read waits for is a notification or
  indication; a peripheral that changes its services is read again and
  given again (the guest gets Service Changed); a peripheral that
  disconnects, or Bluetooth turned off on this device, ends the guest's
  link. Pairing: iOS pairs with a peripheral by itself (its own alert)
  when a characteristic needs it; Android's own pairing is refused. The
  peripherals' ids are the process's (one per Core Bluetooth identifier);
  the bridge holds the peripherals seen in the last 5 minutes or in use
  (a connection asked for one let go retrieves it by its identifier),
  and the runtime keeps at most 1024 (devices/README.md); the guest sees
  random addresses of the runtime's, new at each boot, and never a name
  or address of this device. `session.log` has the bridge's counts at the
  end of a run.
- Notifications (`GuestNotifications`, the switch Notifications to
  iPhone, off by default): turning the switch on asks iOS for the app's
  notification permission at that moment (alerts, sounds, badges; a
  start with the switch on and no answer yet asks before the boot, as the
  other permissions); the plan has them only with the permission (else a
  note, and `VAN_VM_NOTIFICATIONS_OFF`). Every plan gives
  `van_vm_host.notifications` (van_vm_host version 8): `ON` with the
  plan's notifications, else `OFF` (the macOS viewer, which has no
  notification centre: `DEFAULT`, the guest's helper left as it is), so
  the runtime installs and allows
  Android's notification helper, "VirtualAndroid notifications", or
  removes it (runtime/README.md, Guest settings: a guest change the user
  approved; no icon on Android's home screen, listed in Android's
  Settings under Apps and Notification access); a change of the switch
  while Android runs applies at once (`van_vm_set_notifications()`). The
  runtime's `notification` calls (its thread) hop to the main queue,
  where `GuestNotificationModel` decides: a copy only while Android's
  screen does not show (the guest screen not up, or the app not active:
  another tab, or the brief time in the background before iOS suspends
  the app and Android pauses), with iOS's permission, and not of what
  Android showed already when the helper's channel connected (after a
  boot those are old); one thread per Android app (`threadIdentifier`
  the package), the app's name the title, the notification's title the
  subtitle, its text the body, and Android's image of it
  (`van_vm_notification.image`: a big-picture notification's picture,
  else its large icon, its conversation's sender's avatar or the Android
  app's icon; runtime/README.md, Host bridges) as the attachment
  (`GuestNotificationImage`: a PNG or JPEG of at most 65535 bytes written
  to a file in the app's temporary directory, `android-notification-images`,
  which iOS moves into its store; iOS shows it on the right and larger
  when the notification is expanded; the left icon is this app's, a
  communication notification's the sender's avatar or the group's icon,
  below); a missing, oversized or unreadable image, or one
  iOS refuses (the request is sent again without it), leaves the copy
  without one; the same key replaced (its identifier
  `van.notification.<key>`), the same content (its image's id with it)
  once; per Android app and
  minute at most 5 alerting copies (a banner and a sound), the rest of
  its first 20 quiet (`interruptionLevel` passive: into the list only),
  any more dropped; Android's silent ones (low importance, Do Not
  Disturb) and an update of an alert-once one quiet. Android's removal
  removes the copy; the helper's list at a (re)connection removes the
  copies of notifications no longer in it; the helper off or turned off
  in Android's Settings, the run's end and the app's launch (an earlier
  process's copies, and the images' files left) remove every copy.
  Android's conversations (`MessagingStyle`: `van_vm_notification`'s
  conversation fields, the sender of the last message from another
  person, its avatar, the conversation's title, the group flag and icon,
  the other senders; runtime/README.md, Host bridges; CallStyle's caller
  and other notifications' people are not read) whose sender has an
  avatar, or whose group has a title and an icon, go as iOS's
  communication notifications where the build has the capability
  (`VAN_COMMUNICATION_NOTIFICATIONS` `YES`, Signing; Info.plist
  `VANCommunicationNotifications`) and iOS takes them
  (`GuestCommunicationDelivery`, checked for each copy): an incoming
  `INSendMessageIntent` (the sender an `INPerson` with the avatar as
  `INImage(imageData:)` and a handle of the package and name; a titled
  group's recipients the user, an `INPerson` with `isMe` and no name, and
  its other senders, or the sender where none other spoke, since iOS
  shows a group's name and icon only for two recipients or more, its
  title as `speakableGroupName` with the group's icon set for it; an
  untitled group as its sender's message, without recipients; no content:
  the message is the copy's body alone; the conversation's identifier the
  package and Android's shortcut id, else the key) donated in an
  `INInteraction` (incoming, the copy's identifier, the conversation's
  group identifier), then the copy's content `updating(from:)` the
  intent: the avatar on the left with this app's icon as its badge (a
  titled group's icon in a group), the title the sender (a group's title
  in a group), the subtitle the Android app's name (the sender in a
  group), the body the message, a big picture alone attached (the large
  icon or the app's icon is not repeated on the right). The setting off,
  a conversation without an image for the left (no avatar, and no titled
  group's icon), a failed donation or a refused update (each copy tries
  again): the copy as above, its image attached, the left icon this
  app's. A copy goes to iOS's centre once its content is ready (the
  donation is asynchronous), not when Android removed it or sent newer
  content for it meanwhile. A donation holds the conversation's names,
  images and identifier, never the message; a removed copy's donations
  are deleted (`INInteraction.delete(with:)` of its identifier, also for
  a copy removed before its content was ready), and the app's launch
  deletes all of the app's (`INInteraction.deleteAll`, with an earlier
  process's copies). In the
  foreground on another tab
  a copy shows as a banner (`GuestNotificationTaps`, the app's one
  notification delegate, installed in the app's `init`:
  `GuestNotificationModel.foreground` decides, Android's copies as above,
  any other local notification of the app as iOS shows it in the
  background, banner, list, sound and badge; a later bridge's
  notifications and taps go through this delegate, never a second one). A tap on a copy
  opens the Device tab and Android's screen and passes the key to the
  runtime (`van_vm_notification_open()`, retried for 30 s while the
  helper's channel is not up, as Android resumes): Android wakes and fires
  the notification's content intent as a tap in its shade does (a locked
  Android asks for its PIN first). The Device features card's state line
  says when the helper's access was turned off in Android's Settings
  (`Turned off in Android Settings`: the runtime does not turn it on
  again; Android's Settings > Notifications > Device & app notifications
  turns it back on) or Android cannot take the helper (`Not available in
  this Android`); the session log has the helper's state, each of the
  first 10 notifications (package, flags and its image's kind, format and
  size, a conversation's shape: one-to-one or a group, with an avatar or a
  group icon; no content and no name), the count in
  iOS's centre after each copy (its delivered list) with a conversation's
  path (`a communication notification`, or `plain` and why: the setting
  off, the donation failed or iOS refused the update, with the error's
  domain and code), taps and their
  outcomes (a key as its package and the 8 hex digits of its FNV-1a,
  `GuestNotificationModel.logLabel`, as the runtime logs it: never the
  key, whose tag is the posting app's own string). Notifications arrive
  only while Android runs: it pauses 2 s after the app goes to the
  background (The guest on the iPhone, Background), and iOS then
  suspends the app.
- Background and the end of a run: in the background the camera,
  motion, location and audio pause and come back with what the guest has
  on, and no vibration plays (Bluetooth's scan and links are iOS's to
  pause); when a run ends (the guest stops, fails or
  reboots) every bridge is off (the runtime's balanced offs, and the
  session's own for what they missed: at a reboot inside the state
  callback, on the runtime's thread before the next run starts, at a stop
  or failure on the main thread); the haptics stay open across a
  reboot; the last state of each is in `session.log`.

## Keyboard

Each instance's guest text fields get the iOS keyboard or the image's own
Android keyboard (`GuestKeyboardChoice`; the device's `keyboard` in
`settings.json`'s `devices`, one of its keys, written once chosen; an
unknown value reads as never chosen and is not written back, the
device's other keys kept, those this build does not know too (Data); the
top-level `keyboards` of earlier builds, by instance, is read into the
devices that name none and neither written again nor kept as an unknown
key). A device whose keyboard the user did not choose
gets the Android keyboard (`GuestKeyboardChoice.appDefault`, the user's
decision; `AppModel.keyboard(for:)`): both pickers show it selected and
every start passes `VAN_VM_KEYBOARD_GUEST`, while `settings.json` keeps
no keyboard for it until the user picks one. The runtime's
`VAN_VM_KEYBOARD_DEFAULT` (never read or write the guest's setting) stays
for embedders that do not choose, such as the macOS viewer (which keeps
the Mac's keyboard): the default is the app's decision, not the
runtime's.

- iOS keyboard: the panel's
  keyboard button opens it (`GuestTextInput`: ASCII as the virtio
  keyboard's keys, the rest through the guest's clipboard and its paste
  key, every input method iOS has: Chinese, Japanese, dictation, a
  hardware keyboard). Android's own input method stays hidden, as it does
  with a hardware keyboard (the board's virtio keyboard is one), except on
  Android 13 to 15 (API 33 to 35), whose images show it beside a hardware
  keyboard by their own default, which the runtime leaves
  (runtime/README.md, `show_ime_with_hard_keyboard`): both keyboard
  choices of a device of those levels carry a note that says so
  (`GuestKeyboardChoice.levelNote`, `device.keyboard.note`,
  `guest.settings.keyboard.note`). On API 33 and 34 the virtio keyboard's
  key layout has no copy, paste, cut, caret and forward delete keys: the
  runtime sends the shortcuts of the same actions instead, and the
  forward delete through the guest's shell; on API 33, whose layout has
  no Ctrl, also copy, paste and cut, and Ctrl with a letter (Select All's
  Ctrl+A, a hardware keyboard's Ctrl shortcuts) through the guest's shell
  (runtime/README.md, The in-process guest), so the iOS keyboard's
  Chinese text (a paste), the clipboard keys and Select All work there as
  on the later levels.
- Android keyboard (the default): the image's input method (LatinIME on
  the stock images: Latin layouts, no Chinese input) opens inside the guest's
  display when a text field takes the focus, and its keys are touches
  like any other. The expanded panel floats over the display's trailing
  edge and covers the rightmost keys of the LatinIME rows it sits beside
  (such as p, l and Backspace; with the iOS keyboard up too, the display
  is narrower and the panel's room shorter): it collapses at a touch on
  the display and after its idle time, which uncovers them. The panel's
  keyboard button still opens the iOS keyboard over it: both stay, and
  either types into the field (LatinIME's keys
  are then smaller, in the display shrunk above the iOS keyboard: about
  24 points wide on a 402-point-wide iPhone); the iOS keyboard's
  composition (Pinyin, kana) is shown at the top of the display's part in
  the safe area (below the sensor housing), below the
  statistics' card when Show on screen draws it there (and drawn over
  it) and below the ADB arrival banner while a computer's arrival is
  shown, clear of LatinIME's keys at its bottom (`GuestCompositionPlace`),
  with its room kept free by the panel.
- Where: the Device tab's Device features card (its Keyboard row under
  the switches, a segmented control: Device screen) and the guest
  screen's settings sheet (Keyboard), both the instance's choice: a
  change takes effect at once, and a running guest of that instance gets
  it during the run (`GuestSession.setKeyboard()`,
  `van_vm_set_keyboard()`): the field that has the focus shows or hides
  LatinIME within seconds, as does every later focus. The row's footnote
  and the sheet's footer say that Android's own keyboard types English
  (Latin letters) only, and that Chinese goes through the iOS keyboard
  from the panel or through an input method installed with Install APK…
  (the sheet's Apps) and chosen in Android's settings; the strings are
  in the String Catalog (English, Simplified Chinese).
- The guest's setting: the runtime writes Settings.Secure
  `show_ime_with_hard_keyboard` for it (runtime/README.md, Guest
  settings): 1 for the Android keyboard, the default too (an instance at
  0 that never chose gets 1 at its next start; a 1 anyone wrote is
  kept); with the iOS keyboard chosen, only its own 1 goes back to 0, so
  a 1 the user set inside Android stays theirs. `session.log` names the
  start's keyboard and each change.
- Android's input method selection is never changed: neither the app
  nor the runtime writes `default_input_method` or
  `enabled_input_methods`, runs `ime enable`/`ime set` or force-stops
  LatinIME, after which Android would choose its input method anew (the
  haptics overlay's install ends LatinIME's process with `am stop-app`:
  a keyboard shown then closes and comes back from its next process)
  (`repository-input-method-selection` checks every source). An input
  method the user installs in Android and picks in Android's settings
  stays theirs, and `show_ime_with_hard_keyboard` = 1 lets its view show
  as LatinIME's does. A run that ends while the runtime
  writes it (Stop, Restart, the kernel's panic) stops that write; each
  start, the session's held Restart's too, gives the next run the
  instance's choice, which the runtime applies at that run's boot.

## Signing

- Simulator: no team, no entitlements (the Simulator's processes have no
  memory limit and the Mac's address space); signed ad hoc; the defaults
  work.
- iPhone: copy `Config/Signing.local.xcconfig.example` to
  `Config/Signing.local.xcconfig` (ignored) and set `DEVELOPMENT_TEAM` and
  `VAN_BUNDLE_ID`. Device builds carry
  `com.apple.developer.kernel.increased-memory-limit` and
  `com.apple.developer.kernel.extended-virtual-addressing`
  (`Support/VirtualAndroidNext.entitlements`); both need a paid Apple
  Developer team with the capabilities enabled on the App ID, and a
  provisioning profile for the bundle id that carries them (Xcode makes one
  with `-allowProvisioningUpdates` when it has the team's account in
  Settings > Accounts; without an account only existing profiles are
  used). No Team ID or signing identity goes into a tracked file.
- Communication notifications (Host bridges, Notifications): off by
  default; `VAN_COMMUNICATION_NOTIFICATIONS = YES` in
  `Config/Signing.local.xcconfig` (`Config/Signing.xcconfig` has `NO`; any
  other value fails the build) signs device builds with
  `Support/VirtualAndroidNextCommunication.entitlements` (the two kernel
  keys and `com.apple.developer.usernotifications.communication`) and
  sets Info.plist's `VANCommunicationNotifications`, which the app reads
  at run time. YES needs the Communication Notifications capability on
  the App ID and a provisioning profile that carries it: with the team's
  account in Xcode's Settings > Accounts, `-allowProvisioningUpdates`
  adds both; without an account the signing fails (`No Accounts`, and the
  existing profile "doesn't include the
  com.apple.developer.usernotifications.communication entitlement" and
  "doesn't support the Communication Notifications capability"), and NO
  builds and signs as before. Info.plist always
  declares `INSendMessageIntent` in `NSUserActivityTypes` (the
  capability's requirement; the app donates only with YES). App Review:
  Apple documents communication notifications for apps whose users
  communicate person to person (messages, calls); this app relays
  another system's messages, so a store build with YES risks a
  rejection (keep NO for a store submission unless Apple agrees).

## Contracts

### Data

```text
Application Support/VirtualAndroidNext/
  settings.json            repository, userdata size, launch options, selection, filters,
                           the guest screen's metrics, each device's own settings
                           (`devices`: vCPUs, RAM, backup, host peripheral switches,
                           keyboard)
  images/                  the image store of images/README.md (excluded from backup)
    licenses.json          accepted licences (id, SHA-1 of the text)
    <store-id>-r<rev>/     installed images
    downloads/             <store-id>-r<rev>.zip / .resume / .job.json while a job exists;
                           nothing else (other files are deleted at launch)
  instances/<store-id>-r<rev>/   boot inputs of the image's virtual device (prepare),
                           its working set, its data, its lock (instance.lock) and its
                           snapshots (snapshots/); excluded from backup unless the
                           device's Backup switch is on
Caches/VirtualAndroidNext/catalog/   index files of the last successful fetch + catalog.json
Documents/logs/<store-id>-r<rev>/    the guest's logs (The guest on the iPhone); excluded
                           from backup
```

The backup flags (`isExcludedFromBackup`, `Model/Backup.swift`) are set
at every launch (the root included, images/ and logs/ excluded, each
instance by its device's switch), at a change of the switch and after a
prepare made an instance directory. A device's settings
(`DeviceSettings`, keyed by the instance directory's name) decode
leniently: a missing or mistyped value is its default; a device without
an entry gets the defaults and the shared `ramMiB` of a settings.json from
before devices had their own; deleting an image drops its device's
settings. Keys this build does not know, at the top of settings.json, in
a device's entry and in its `peripherals` switches, are kept as they were
read and written back (`Model/SettingsPassthrough.swift`), so a build
without a setting (an older one, or one of another branch) never erases
it; each type's known keys are its explicit `CodingKeys`, each written
once from its field; a legacy key that is migrated is read, never written
back.

### Catalog

- The repository is Google's (`https://dl.google.com/android/repository/`,
  the default), the Tencent Cloud mirror
  (`https://mirrors.cloud.tencent.com/AndroidSDK/`) or a custom https mirror
  with the same layout.
- The newest site list that exists (`addons_list-7.xml`, then older) names
  the system-image indexes; they are fetched in parallel and parsed by the
  images library, then archive URLs are rewritten to the mirror. Requests
  time out after 20 s without data and 120 s in total.
- A successful fetch is cached; when the repository does not answer, the
  cached catalog is shown, marked offline, with archive URLs on the current
  repository.
- A refresh cancels the one before it, and only the newest refresh sets
  the catalog. Switching to another repository drops the shown catalog
  until the new one loads; an unusable custom URL leaves no catalog.
- The list holds every arm64-v8a package (newest revision, both page sizes),
  grouped by API major.minor (title "Android <release>", subtitle the API
  level as published), newest first. Within a version: `default`,
  `google_apis`, `google_apis_playstore`, `aosp_atd`, `google_atd`, then
  other tags; 4 KiB before 16 KiB. SDK-extension images (`36x`) join their
  version.
- Filters: previews (hidden by default), unsupported images (shown by
  default, with the library's reason), primary tags.
- The selection is the library's default (Android 17, API 37.0, `default`)
  until the user selects another image.

### Licence, download, install

- Before every download the full licence text of the index is shown;
  `android-sdk-arm-dbt-license` and the preview licence get the library's
  warning, preview images a note. Accepting records (id, SHA-1 of the text)
  with `van_img_license_record`.
- Downloads use URLSession with `Accept-Encoding: identity` (dl.google.com
  gzips archives otherwise, and such a stream cannot be resumed); no data for
  60 s or 6 hours in total fails the transfer. Pause keeps resume data on
  disk, so a paused job also resumes after a relaunch.
- A finished archive is checked with `van_img_verify_file` (size and SHA-1
  of the index) and installed with `van_img_install` (which verifies again),
  one install at a time on a background queue. A failed verification
  deletes the archive; a failed install keeps it for "Retry install". The
  archive is deleted after a successful install. Unsupported images
  (16 KiB pages, API below 28, other form factors, and API 28 to 32, which
  their profiles mark unsupported; images/README.md, Support) are listed
  with the reason but cannot be downloaded: the library offers API 33 to
  37.
- Cancel deletes the job's files at once, in every phase; an install still
  running stops at its next progress call and its result is dropped (an
  image it finished installing stays installed), so the same image can be
  downloaded again right away. A pause that reaches a
  transfer after it finished leaves the archive to be installed.
- At launch, a job whose package and revision are installed already (the
  app stopped before its clean-up) and files without a job record are
  deleted; the others come back paused or failed with a retry.
- Deleting an installed image (`van_img_store_remove`) also deletes its
  instance directory. Staging directories of interrupted installs are
  removed at launch (`van_img_store_clean_partials`).

### Launch options

These go to every `van_img_prepare` (images/README.md, "Launch options");
they are kept in `settings.json`, not in the instance, so each prepare
delivers exactly the current ones:

| Setting | Where | Default | prepare / start |
|---|---|---|---|
| vCPUs | the device's (System sheet) | the runtime's: 4 from 4 cores, else 1 (`-VANVcpus` when the device has none) | `van_vm_options.vcpus` at the start |
| RAM | the device's (System sheet) | profile default | `ram_mib` (0) |
| userdata size | Settings (New device data) | profile default | `userdata_mib` (0), when the device's data is made |
| Display | the Device tab's Resolution sheet or the guest screen's settings, for every device | Fit this screen on an iPhone, else 720 × 1280 at 320 dpi; also 720 × 1280 at 320 (interpreter runs), 1080 × 1920 at 420, 1080 × 2340 at 440 (the stock emulator's) | `skin`, `lcd_density` |
| Boot animation | Settings | on | off: `no_boot_animation`; Android 13 and 14 (API 33, 34) keep it (their profiles' `none`: the composer crashes without it), and the Device tab's boot plan says so under its Boot animation row (`LaunchOptionNotes.bootAnimation`) |
| SELinux permissive (bring-up) | Settings | off: the profile's mode, enforcing (API 28 and 29: permissive) | on: `selinux = "permissive"`; userdebug images honour it, the Play Store images (user builds) enforce anyway |
| Timeout multiplier (bring-up) | Settings | off | `hw_timeout_multiplier` 2, 5, 10, 20 or 50: the debug ramdisk; prepare refuses it below API 32 |
| (no setting) | | the device's time zone | `timezone`: `TimeZone.current`'s identifier (the guest's `persist.sys.timezone`) |
| (no setting) | | the display's cutout | `props`: `vendor.overlay.theme` = `com.android.internal.display.cutout.emulation.emu01;com.android.systemui.emulation.pixel_8_pro` when the display, drawn edge to edge, reaches under the window's top inset and that inset is a sensor housing's, deeper than 24 points (`GuestCutout`), else none |

Fit this screen (`AppSettings.fitSkin`, `ScreenMetrics.fit`) is the
display that fills the whole screen, edge to edge (under the sensor
housing and the home indicator): the widest width of at most the screen's
portrait width in pixels and 1080, a multiple of 8, whose height (a
multiple of 8 next to the window's aspect) draws it aspect-fit less than a
point short of the portrait window both ways; at the standard density
nearest to the one that makes Android as many dp wide as the window is
points wide (an iPhone 17 Pro Max: 1072 × 2328 at 400 dpi, 1080 wide
would fall 1.04 points short; an iPhone 17 Pro: 1080 × 2352 at 420; an
iPhone 16e: 1080 × 2336 at 440; an iPhone SE: 736 × 1312 at 320). A
window no width fits within a point (none of the iPhones' or iPads'
whole screens; a window such as 523 × 1043 points) gets the width that
falls the least short, the widest of those, aspect-fit with a bar that
thin. The app
measures its window in portrait (`ScreenMetricsReader`: the root view at
launch, the guest screen): its size, its safe-area insets and the screen's
pixels across, kept in `settings.json` (`screen`: `pixelWidth`, `width`,
`height`, `top`, `left`, `bottom`, `right`; settings that stored the safe
area alone, `safeWidth` and `safeHeight`, read as a window of that size
without insets until the next measurement, at launch); until then the
fitted display is 720 × 1280 at 320 dpi. An instance prepared with the
earlier fitted size gets the new one at its next start. The cutout (Guest
screen) goes with the display: a display that reaches under a sensor
housing's top inset has it, one drawn below the inset (such as 1080 ×
1920 on an iPhone 17 Pro Max) has none. A display picked on the Device tab's Resolution sheet or in the
guest screen's settings is kept (`displayChosen`); settings that
never picked one get the platform's default, also when they stored 720 ×
1280, the default before. Like every launch option it applies at the next
start of the guest (prepare), also a start in the same process after a
stop or a Restart. A start the runtime cannot serve fails before the boot
with its reason, and a run that ends in the kernel's panic shows as Failed
with the panic's message (runtime/README.md, The in-process guest): the
app lives on and a later start works. A stored launch option of the wrong type, or
a display or timeout multiplier outside the choices, falls back to its
default; the other settings are kept. Debug props (`debug_prop_*`) are
passed by `Images.prepare` but have no setting.

### Device screen

The Device tab is the app's home: the app opens on it once an image is
installed (on the Images tab before), decided once the store is listed,
before the catalog's fetch (`AppModel.start(opened:)`: a slow or silent
repository does not hold it). Its large title is the app's name,
an info button opens the About sheet (version, the device's image and
profile, the licences and the embedded software's notices), and the page
is cards (`UI/Device/`, one file each):

- Virtual machine (`VirtualMachineCard`): the installed image it boots
  (Change picks another when several are installed; not while Android
  runs), Android's state, CPU and memory with Edit (the System sheet),
  Resolution with Change (the Resolution sheet), Storage (the userdata
  disk's written part of its size, as a bar, with Resize: the Storage
  sheet; "· grows at the next start" while a grow waits for Android, "·
  did not grow" after the runtime gave up; before the first start the
  size it will have, without Resize, as for an image whose encryption
  fixes the size or that has no root access for the grow, a Play Store
  image, unless a grow is pending), Snapshots with Manage (`SnapshotsRow`: None, or
  how many and the newest one's date, and "Little free space: Android's
  writes can fail" when little is left, below; the Snapshots sheet,
  below) and
  Boot plan (below). Notes under it: an
  unsupported image's reason, a launch option prepare refuses, a failed
  start (the session's message under the app's line), and that changes
  apply at the next start while Android runs.
- Device features (`DeviceFeaturesCard`, Host bridges): what of this
  iPhone the device's Android uses. Switch rows, each with a footnote of
  what it gives Android and what off means, a change taken at the next
  start: Camera (back and front), Microphone, Speaker, Location, Motion
  sensors (accelerometer, gyroscope, magnetometer, and the barometer
  where iOS allows Motion & Fitness: when it does not, a second line says
  the barometer is off in iOS's Settings, with Open Settings), Wi-Fi
  network (with the note that the guest's captive portal detection is
  off, so the Wi-Fi validates and stays connected also where Google
  cannot be reached: runtime/README.md, Guest settings, and that off
  leaves the Virtual SIM's mobile data), Virtual SIM
  (with the note that it is a virtual SIM whose mobile data goes
  through this iPhone's connection and validates also where Google
  cannot be reached, the guest's captive portal detection off as with
  the Wi-Fi network, that its calls are simulated or made
  with this iPhone (Calls, below the switches), and that it sends no
  SMS: Virtual SIM, above), Vibration
  (with the note that the guest's keyboard's key presses play as taps:
  Host bridges, Haptics and Switches), Face ID automatically and Bluetooth (below);
  each with a state line: off in iOS's Settings with an Open Settings link when iOS refused the
  permission (not in the Simulator, whose camera and microphone are
  synthetic), in use while Android runs and has it (the start's plan),
  not in this run when switched on after the start, or that iOS asks at
  the next start (`DeviceFeatures.state`, `Model/DeviceFeatures.swift`).
  `DeviceFeatures.switches` gives every row its switch, the
  `GuestPeripheralSwitches` field of the row's name. At accessibility
  text sizes a row's switch goes under its title.
  Face ID automatically (Touch ID automatically on an iPhone with Touch
  ID; Host bridges), with Face ID's or Touch ID's symbol: while on,
  its state line says it is off in iOS's Settings where they are refused
  to the app (with Open Settings), that Face ID (Touch ID) is not set up
  on this iPhone, or that it has neither (`DeviceFeatures.state(on:
  biometrics:inUse:)`; a lockout says nothing of its own), else as the
  other switches'. Then Bluetooth (Host bridges: LE devices only through
  this iPhone's Bluetooth, no classic Bluetooth, the iPhone stays the one
  that connects, so other devices cannot find or connect to Android;
  off, Android's Bluetooth is on and finds nothing), its state line as the
  other permissions' (off in iOS's Settings with Open Settings when iOS
  refused Bluetooth, asked at the next start while unanswered).
  Notifications to iPhone (`DeviceFeatures.ID.notifications`, the last
  switch, after Bluetooth; Host bridges, Notifications): off by default; turned
  on it asks iOS for the notification permission, and unlike the other
  switches it applies at once, to the running Android too
  (`AppModel.setNotifications`); its footnote says that Android's
  Settings list the helper under Apps and Notification access, and that
  notifications arrive only while Android runs; besides the usual state
  lines (off in iOS's Settings, in use) it says `Turned off in Android
  Settings` or `Not available in this Android` from the running
  Android's helper (`DeviceFeatures.notificationsLine`).
  Under the switches, Keyboard (`DeviceFeatures.keyboard`, the device's
  `DeviceSettings.keyboard`): the iOS keyboard or the Android keyboard,
  a segmented choice shown as the Android keyboard, the app's default,
  while none was made, that applies at once, to the running Android too
  (Keyboard). Under it, Calls (`DeviceCallsRow`, `device.calls`, the
  device's `DeviceSettings.outgoingCalls`): Simulated (the default) or
  Call with the iPhone, at once, to the running Android too; its
  footnote says simulated calls ring and connect with a silent other
  side, that with the iPhone iOS asks and then the iPhone calls, that
  hanging up in Android does not end that call, and that emergency
  numbers always go to the iPhone; while a call is handed to the iPhone
  its in-call state line (`device.calls.state`; Host bridges, Calls).
  Rows without a switch: Battery (follows the iPhone's), Fingerprint (a
  button of the guest screen's panel, after Face ID or Touch ID where the
  iPhone has them), Clipboard (Android's copies reach iOS; the guest
  screen's settings paste iOS's text) and Time zone (the iPhone's, set at
  each start).
  Android's Bluetooth is always on (without its controller Android's
  Bluetooth HAL aborts again and again); the Bluetooth switch only gives
  it this iPhone's LE central or not.
- Video (`VideoCard`), where this iPhone decodes H.264 and HEVC in
  hardware (`HostVideoDecoding.hardware`) and the image's profile has the
  `host_codecs` launch option (`van_img_profile_has_option()`; API 37.0):
  Hardware video decoding (`DeviceSettings.hostVideoDecoding`, on by
  default; `device.hostVideoDecoding`), which has prepare switch the
  image's `c2.goldfish` H.264 and HEVC decoders on, decoding with the
  iPhone's VideoToolbox (runtime/README.md, Host video decoding); it
  applies at the next start. Off, or elsewhere, the guest decodes in
  software as before.
- Graphics (`GraphicsCard`), where this build embeds MoltenVK beside its
  renderer (`GuestVulkan.bundled`: `Frameworks/libMoltenVK.dylib`, staged
  by `scripts/build-core.sh` from a gfxstream prefix with MoltenVK) and the
  image's profile has the `vulkan` launch option (API 37.0): Vulkan and
  OpenGL ES 3.1 (`DeviceSettings.vulkan`, off by default;
  `device.vulkan`), which has prepare give the guest its Vulkan driver and
  the image's ANGLE as every app's OpenGL ES (runtime/README.md, Vulkan),
  for games that need more than OpenGL ES 3.0; it applies at the next
  start. Apps then draw through ANGLE on Vulkan, at more cost to the
  processor.
- Web views (`WebViewsCard`), for every image but a Play Store one (a
  user build, whose WebView reads no command-line file:
  `LaunchOptionNotes.webViewReadsCommandLine`): Turn off WebGPU in web
  views (`DeviceSettings.webGPUOffInWebViews`, on by default;
  `device.webGPUOffInWebViews`; in Chinese 在网页视图中关闭 WebGPU), whose
  footnote says that Android's WebView 143 to 145 closes apps that open a
  web page with WebGPU on this iPhone's graphics (OpenGL ES 3.0), that on,
  where Android's WebView is one of them, its command-line file turns
  WebGPU off and that off removes the file at the next start
  (`GuestWebViews`). The start gives the runtime
  `ext.android.webview_webgpu=off` (on) or `=on` (off) as an option line
  of the guest it makes (`van_vm_options.options`; another choice makes
  the guest anew), and `session.log` has `web views: WebGPU off (...)` or
  `web views: WebGPU as WebView has it (...)` (runtime/README.md, Guest
  settings: the file is written at each start where the guest has none,
  WebView reads it and is 143 to 145; a file there, also one written by
  hand, is kept as it is).
- Backup (`BackupCard`): the device's data in this iPhone's iCloud and
  computer backups (off by default; Data).
- Erase (`EraseCard`): after a confirmation, the device's data made anew
  (prepare with `reset_data`: userdata, cache, metadata; the serial number,
  the image and the device's snapshots stay, which the confirmation says
  when it has any, with their count); not while Android runs, while it is
  prepared, while a snapshot of it is taken or restored, or before its
  data exists.
- Without an installed image a card points to the Images tab (the
  Installed tab shows the same card); a build without the guest's
  frameworks says it cannot run Android.

The floating bar at the bottom (`StartBar`) holds Start (prepare with the
current settings, the data kept, then the boot; The guest on the iPhone),
disabled while nothing can boot or a snapshot of the device is taken or
restored (with its reason above it unless a card gives it); while Android
runs Show Android and Stop; after a failure Start and Show Android (the
reason and the log bundle).

The System sheet (`SystemSheet`) sets the device's vCPUs (1 to the host's
cores, at most 8, with the runtime's default marked) and guest RAM (2 to
8 GiB in 512 MiB steps, the image's default among them), each a tick
slider; Use the default goes back to the default; Save stores them, Cancel
does not. Under the memory limit of an iPhone the RAM sizes are marked by
what the runtime would start them with from the memory iOS leaves the
app now (`os_proc_available_memory()`, the runtime's input and rule:
`fit_guest_ram()`, The guest on the iPhone): red when it would lower the
size or refuse to start, orange when it fits with less than 512 MiB
beside it (`Model/DeviceResources.swift`); not while Android runs, which
holds that memory, nor in the Simulator, which has no limit. The notes
under the sliders give sizes in GiB as the slider does, rounded down to a
tenth (`ByteFormat.gibibytes(mib:)`). The
Resolution sheet chooses the display of every device (Launch options):
Fit this screen first (its size and density as the measured screen gives
them), then the fixed ones; Save keeps the choice (`chosenSkin`), as the
guest screen's settings do.

The Boot plan row opens `van_img_prepare`'s result for the instance:
Prepare writes the boot inputs with the launch options above; the screen
reads boot.json (format 2 only; another format is reported, not read) and
shows the profile and tier, the SELinux mode as delivered (permissive
marked as bring-up, or as ignored with a note on a Play Store image), the
display (size, density, vsync) and boot animation, the board devices
(switches, touchscreens, console ports), the kernel command line, the
five disks with their virtio-mmio slots, the initrd parts, the transports
(graphics pipe device and services, the other services with their
fallback, adb, vsock CIDs, binder), the debug ramdisk (timeout
multiplier, `adb_debug.prop` lines) and the boot properties. With the
timeout multiplier on, an image below API 32 gets a warning that names
the setting, and a failed prepare adds it to the library's message. One
prepare runs per instance at a time; asking again while it runs shows
that run's progress.

The Storage sheet (`StorageSheet`, `Model/StorageResize.swift`) grows the
device's storage, the userdata disk (images/README.md, Growing the
userdata disk; runtime/README.md, Growing the userdata filesystem): the
chosen size big over "Current size" or "New size", a tick slider from 1
GiB up to the largest size this iPhone's free space allows
(`StorageResize.maximum`: the images library's maximum, the disk's
allocated bytes plus the free space less the 2 GiB it keeps free once
Android has filled its storage, at most 256 GiB, whole GiB; the sizes up
to the current one hatched, not choosable; steps of 1, 2, 4 or 8 GiB so
that there are at most 64, the current size and the maximum among
them), the disk's use ("X of Y used", a bar) with the note "Storage can
only grow. The larger size applies at the next start.", and Cancel and
Save. Save grows the disk at once (`AppModel.growStorage`, the images
library's `van_img_userdata_grow`; on a volume that cannot clone files
without the copy from before the grow), which needs Android stopped: while
it runs the slider and Save are off and the sheet offers Stop Android (a
run holds the disk; the library says so if one still does, and after a
run that could not stop the sheet asks to quit and reopen the app).
Save's state is `StorageResize.refusal`. Android's filesystem grows at
the next start; the Device tab measures the storage every 5 s while it
runs and the grow is pending or retried (at most 3 minutes). A grow that
waits says so ("The storage grows to X at the next start."; while
Android runs, that it grows once Android has started), a failed try
gives the runtime's reason in the app's language (`StorageResize.Why`
from the record's `reason`: no root access in the image, none given,
no answer, a storage that cannot grow, Android stopped during the grow,
the resize tool's error) and that the next start tries again, and after
the runtime's 3 tries the sheet offers "Try again at the next start"
(`van_img_userdata_grow_retry`). A pending grow can be cancelled ("Cancel
the resize", `van_img_userdata_grow_cancel` without restore: the disk
shrinks back to what Android's filesystem can have used, its size before
the grow while no resize ran, and the copy from before the grow is
deleted); the sheet says that the copy is kept until the resize applies
or is cancelled and takes more space as Android changes its data. Retry
and cancel are off while Android runs; the library's errors show in the
sheet in the app's language (`StorageResize.message`): a grow, retry or
cancel it refuses as busy while a snapshot of the device is taken or
restored (the instance's lock; `DeviceSnapshots.holdsInstanceLock`: a
rename or a delete takes no lock) says "A snapshot of this device is
being taken or restored. Try again once it has finished." While a resize
is pending, snapshots are neither taken nor restored (below).

The Snapshots sheet (`SnapshotsSheet`, `Model/DeviceSnapshots.swift`)
holds cold snapshots of the device's storage (images/README.md,
Snapshots: its userdata, cache and metadata disks and its serial number,
as Android left them at a stop; restored, Android starts from them as
after a stop):

- Take asks for a name, the date and time by default. First no resize of
  the device's storage may be pending (`DeviceSnapshots.growPending`, the
  images library's record of the grow; images/README.md, Snapshots), then
  the free space is checked: a volume that clones (APFS, every iPhone) needs 512
  MiB free beside the snapshot, which takes no space when taken; one that
  copies needs the device's data besides. Then, while Android runs this
  device, Take stops it and waits for it, up to 60 s: Stop's power cut,
  which the question says (what apps have not saved yet is lost, from the
  device and from the snapshot; to keep it, power Android off from its own
  power menu first, Hold the power key). A refusal (a pending resize, the
  space) leaves Android running. Its progress shows in the sheet.
- The list, newest first: each snapshot's name, date and size, the size
  of its files with the part only it holds (`van_img_snapshot_usage`:
  shares its space with the device while that part is none; it grows as
  the device writes over what the snapshot holds); Edit opens Restore…,
  Rename… and Delete….
- Restore asks first (the device's current storage is replaced by the
  snapshot's, its apps and data as they are now are lost; Android is
  stopped first when it runs; take a snapshot first to keep them), checks
  the device and the snapshot (no storage resize pending, of this image
  and revision, not damaged: `van_img_snapshot_check`; a refusal leaves
  Android running), then
  stops Android if it runs and restores (progress in the sheet); the
  next Start prepares and boots the restored storage. Rename takes a new
  name (not blank); Delete asks first. Rename and Delete work while
  Android runs.
- One operation at a time, off the main actor; Done and the swipe that
  closes the sheet wait for it. A failure shows its title (Cannot take,
  restore, rename or delete the snapshot) and the reason in plain words:
  Android using the device's storage (the instance's lock: a running or
  preparing guest), a snapshot of another revision of the image, not
  enough free space (the space needed and free), a resize of the storage
  that has not applied, whether pending, tried again or given up, with
  Android running or stopped ("A resize of the device's storage has not
  finished yet. Try again once it has applied or has been cancelled
  (Storage, Resize).": a snapshot of the grown disk without its pending
  grow, or a restore under it, would lose data), a cancel; anything else
  with the images library's message.
- The footnotes say what a snapshot holds (the storage at a stop, not
  what was running: open apps and memory), that it shares its space with
  the device (on a volume that clones), what the snapshots hold of their
  own and the free space, with what that means: the device's changes after
  a snapshot need new space, and once the storage is full Android's writes
  fail; in red, and the Snapshots row too, when less than 512 MiB is free
  while a snapshot shares blocks with the device (its data can then be
  damaged: delete a snapshot or other data), and that snapshots are kept with
  the device's data: Back up device data includes them (they are in its
  instance directory), Erase device keeps them, and deleting the Android
  image deletes them.
- Every operation and failure is a line of the device's
  `Documents/logs/<image>/snapshots.log` (the free space before and
  after, the snapshot's own bytes, a restore's userdata.img file number
  before and after; in the log bundle).
- The device's usage (Storage, the Erase card's size, Settings' storage)
  counts a snapshot by the part only it holds, not its shared blocks.

Identifiers the UI tests use: `device.start`, `device.show`,
`device.stop`, `device.guestState`, `device.image`, `device.imagePicker`,
`device.systemSummary`, `device.editSystem`, `device.resolution`,
`device.changeResolution`, `device.storage`, `device.resizeStorage` (the
Storage sheet: `storage.size`, `storage.slider`, `storage.usage`,
`storage.save`, `storage.cancel`, `storage.stop`, `storage.pending`,
`storage.retrying`, `storage.failed`, `storage.retry`, `storage.cancelGrow`,
`storage.growing`, `storage.noRoot`, `storage.noSpace`, `storage.error`),
`device.details`,
`device.peripheral.<camera, microphone, speaker, location, motion,
network, cellular, vibration, autoFingerprint, bluetooth, notifications>` (the switches; `.state` their state lines,
`device.peripheral.motion.barometer` the barometer's), `device.keyboard` (its
choices in GuestKeyboardChoice's order: the iOS keyboard, the Android
keyboard), `device.feature.<battery, fingerprint, clipboard,
timezone>`,
`device.snapshots`, `device.manageSnapshots`,
`device.backup`, `device.erase` (`.confirm`, `.cancel`), `device.about`,
`device.noImage`, `device.openImages`, `device.startReason`,
`device.engineUnavailable`; the sheets' `system.*`, `resolution.<skin>`,
`resolution.save`/`.cancel`, `about.*`, `snapshots.<take, take.name,
take.confirm, takeState, progress, none, row.<n>, menu.<n>, restore,
restore.confirm, rename, rename.name, rename.confirm, delete,
delete.confirm, done>`; `installed.empty`,
`installed.openImages`.

### Look and UI components

`UI/Theme.swift` holds the look: the accent in two shades, defined once
in `Support/Assets.xcassets` (`AccentColor`, #5146D9 light and #6A5AE0
dark, a fill behind white text: the Start button, icon tiles, the
slider's thumb; `AccentText`, #5146D9 light and #B4ADFF dark, text,
symbols and every control's tint, which the root view sets, so switches,
links and toolbar buttons take it; a prominent button, white on its tint,
sets `Theme.accent` itself); the warning and danger colours (`Warning`,
#B5500A light and #FF9230 dark; `Danger`, #C9261F light and #FF6961
dark: readable as small text on the cards, at least 4.5:1, for the notes,
the slider's marks and their labels, errors and badges); the grouped
backgrounds; the cards' corners (those of the system's inset grouped lists: 26 pt on iOS 26, 10 pt
before); row, tile and target sizes. Liquid Glass (`glassProminent`,
`glass`, `safeAreaBar`) on iOS 26, materials and bordered styles before.

`UI/Components.swift` has the views the screens are built from; text
parameters are `LocalizedStringKey`s (a literal at the call site is a
catalog key), `verbatim:` variants take data:

| View | Signature | What |
|---|---|---|
| `SectionHeader` | `(_ title: LocalizedStringKey)`, `(verbatim:)` | the title above a card |
| `Card` | `{ rows }` | a rounded container of rows |
| `CardSection` | `(_ title:, footnote:) { rows }` | a header, a card, a footnote |
| `CardDivider` | `(inset: Bool = true)` | between a card's rows, from the text on |
| `Footnote` | `(_ text: LocalizedStringKey, color:)`, `(verbatim:color:)`, `(_ text: Text, color:)` | secondary small text |
| `IconTile` | `(systemImage:style:)`, style `.accent`, `.destructive`, `.neutral`, `.warning` | an SF Symbol on a tinted rounded square (growing with the text up to half again its size) |
| `UsageBar` | `(fraction:tint:)` | a thin bar of how full something is |
| `ValueRow` | `(systemImage:title:value:progress:tile:valueIdentifier:) { accessory }` | tile, title, value, optional bar, a trailing accessory (under the text at accessibility sizes) |
| `ToggleRow` | `(systemImage:title:isOn:footnote:tile:identifier:) { status }`, or `footnoteText: Text?` | tile, title, switch (under the title at accessibility sizes); a footnote under the title and an optional status line under it |
| `StatusLine` | `(_ text:, systemImage:tint:linkTitle:action:)` | an icon in the status colour and a secondary text, an optional link button (such as Open Settings) |
| `DisclosureRowLabel` | `(systemImage:title:value:tile:)` | a row that leads somewhere (a chevron); the value under the title at accessibility sizes |
| `EmptyStateCard` | `(systemImage:title:message:actionTitle:actionIdentifier:action:)` | a screen with nothing to show yet |
| `CapsuleButton` | `(_ title:, role:action:)` | a row's action: tinted capsule, at least 88 pt wide (scaled), so a card's actions line up |
| `TintedCapsuleStyle` | `(tint:)` | its style, also for a `Menu`'s label |
| `PrimaryCapsuleButton` | `(_ title:, systemImage:action:)` | the screen's main action, full width, about 50 pt high |
| `RoundIconButton` | `(systemImage:label:role:action:)` | a round symbol button |
| `.floatingBar { }` | view modifier | the bar of the main actions at the bottom, 10 pt above the tab bar, the content scrolling under it |
| `TickSlider` | `(index:ticks: [Tick(label:level:)], minimumIndex:accessibilityLabel:valueText:)`, level `.normal`, `.warning`, `.danger` | a stepped slider: ticks (labelled ones major), orange and red ranges, hatched ticks below the minimum, a VoiceOver adjustable; at accessibility sizes the first, last and selected labels and no two others side by side (`SliderLabels.shown`) |
| `Badge`, `SupportBadge` | `(_ text:, color:)`, `(tier:)` | small capsule labels |

### Localization

The app is localized in English (the development language, the catalog's
source) and Simplified Chinese (`zh-Hans`) and follows the system's
language and region (`CFBundleLocalizations`; no in-app choice). Strings
are in the String Catalogs `Support/InfoPlist.xcstrings` (the bundle's
names and the permission prompts' usage strings, by their Info.plist
keys; the APK document type's name and its imported type's description,
"Android app", by their own text, as iOS looks them up) and
`Support/Localizable.xcstrings` (the app's text; XcodeGen adds
both to the app's resources and their languages to the project's
regions), whose keys
are the English text as the compiler extracts it
(`SWIFT_EMIT_LOC_STRINGS`): SwiftUI's `Text`, `Button`, `Label`, ... and
the app's components with a literal, `String(localized:)` and
`LocalizedStringResource` in the model; counts have English plural
variations. The images library's reasons why an image is not supported
are said in the app's words (`Model/SupportReason.swift`, by the start of
the library's text: ABI, page size, API level, no profile, form factor,
a profile that marks its API unsupported, and the notes of the profiles
of API 28 to 32: Android 12 and 12L crash on more than one vCPU, Android
11 needs ION and adb over the goldfish pipe, Android 9 and 10's SELinux
policy cannot run enforcing; another reason, a profile's own note, as the
library has it). The library's warning on a licence
(`van_img_license_warning`: the SDK licence with its Arm
dynamic-binary-translation clause, a preview's licence, another licence
than the plain SDK licence) is said in the app's words too
(`Model/LicenseWarning.swift`, by the licence's id as the library sorts
it), on the licence sheet and the image's page; the catalog's channels
(stable, beta, dev, canary) and the boot plan's console ports are words
of the catalog; the packages the library skipped are listed under the
app's line "Packages the images library skipped:" with its reasons.

The guest's state is a value (`GuestSession.status`, a `GuestStatus` in
`GuestVM/GuestStatus.swift`: not started, preparing, checking the
permissions, loading the kernel, booting with the boot's number, running,
rebooting, stopping, stopped, halted with the kernel's status, failed with
a `GuestFailure`) that the app words from the catalog in the user's
language with the locale's numbers (`text()`; an exit status's digits as
they are; the guest screen over the display from each start until its
first frame, `guest.state.<id>` for the UI tests, and a halted guest's
status on the guest screen and the Device tab); the session log says it
in English (`logText`). Text that comes in English from below
the app is sorted into kinds the app words itself, the English kept as a
detail line under them (smaller, selectable), and text of no known kind is
shown under a general title of its kind's family:

- the runtime's reasons (van_vm_create, van_vm_set_host, van_vm_start,
  `van_vm_info.error`; `GuestFailure`, by the start or the words of the
  runtime's text, the kernel package's after its path): memory, the
  display, a guest already running, vCPUs, the instance's boot.json, the
  kernel package (dlopen's, the image's own and the bridge ABI's words),
  the kernel's panic, its fatal end, a vCPU that did not stop (also after
  a panic's or a fatal end's words, and every later start in the process,
  which the kernel host refuses with "a kernel runs in this process": the
  advice to close and reopen the app), no network (van_vm_set_host's or
  van_vm_start's), the host's peripherals; another one "Android ran into
  an error."; the app's own
  failures (no guest in this build, the app closing, the last start's
  image removed) without a detail, and a prepare's failure under "The
  virtual device could not be prepared." with the prepare's message as the
  Device tab shows it (its English words in the session log: the images
  library's, boot.json's, else the error's domain and code; the profiles'
  English kept beside their message): the guest
  screen's failure and the Device tab's virtual machine card show the
  title and the detail;
- the images library's errors (`ImagesError.kind`, by its code and the
  words of its text, `Core/ImagesErrorKind.swift`): cancelled, a damaged
  file (checksum, size, CRC), not an image archive, no free storage, an
  unsupported image, installed already, a missing file, the app's profile,
  a setting the image does not take, the app's files, memory; another one
  "The images library reported an error."; `localizedDescription` is the
  title and the library's words on the next line, under the download's
  "Install failed." or "Verification failed; the download was deleted.",
  in the prepare's failure and under the library page's "Profiles not
  loaded; support tiers are unknown.";
- the installer's (`GuestInstallResult`), the guest's files'
  (`GuestFileError`) and ADB over the network's listener (`AdbListenFailure`;
  for one of no known kind its words under "Cannot listen on the network")
  likewise.

Not translated: data (image tags, paths, sizes, the licences' texts; the
chrome around them is), marked `// i18n-verbatim` where a literal is data,
the runtime's and the library's words in a detail line, and the session
log's lines (`GuestSession`, the host bridges). Sizes are formatted for
the locale (`ByteFormat`: decimal units for files, binary units for RAM
and disks).

`scripts/check-localization.py --source <checkout> [--stringsdata
<objroot>]` checks that every catalog entry has a translated `zh-Hans`
value with the key's format specifiers (and English plural variations
theirs) that is Chinese (not the English copied, with a Chinese
character; a short list of technical keys, units and names excepted),
that `InfoPlist.xcstrings` has exactly the localizable keys of
`Info.plist` (the usage strings, the bundle's names, the document types'
names and the imported types' descriptions) with the plist's
English (iOS shows the catalog's: a usage string is changed in
`Info.plist` and `InfoPlist.xcstrings` together), that no natural-language
literal of the app's Swift files misses the localizing calls (a localized
call's argument, a memberwise initialiser's localized property, a case
arm or a return of a function or property of a localized type; the host
bridges', the guest's models' and the guest session's helpers' files left
out: their literals are mostly the session log's; the words a text is
matched against (a case pattern, not an enum's raw value), an error's
`english:` words and log calls are not shown), that in the files the user sees (`UI/`, `App/`,
`GuestVM/GuestSession.swift`, `GuestVM/GuestStatus.swift`) no
`verbatim:` literal has an English word outside a short list of units,
symbols and names (paths, URLs and hexadecimal numbers are data) and no
`String(describing:)` is shown, and, with one configuration's object
directory, that every key the compiler extracted from the app's sources
is in the catalog and no entry is stale (a .stringsdata of a removed
source is left out; a key in code of the guest's own builds only, `#if
canImport(VanVM)`, is extracted only from those, so their words are made
outside it). `test.sh` runs it on the Simulator build; `app-localization`
is its tooling test. The model tests carry the catalog (its `en.lproj`
and `zh-Hans.lproj`) and say the states, the failures, the licences'
warnings and the library's errors in both languages (`GuestStatusTests`).

### Open in

Other apps hand APK files to the app (Files, Safari's downloads, Mail,
WeChat's "用其他应用打开", the share sheet's Open in and Copy to):

- `Info.plist` imports the type `com.android.package-archive` ("Android
  app"; conforms to `public.zip-archive` and `public.data`; extension
  `apk`, MIME `application/vnd.android.package-archive`) and declares a
  document type for it (role Viewer, `LSHandlerRank` Alternate: the
  sender's own handler, where it has one, comes first).
  `LSSupportsOpeningDocumentsInPlace` is NO: iOS copies the file into the
  app's container before the app gets its URL (`Documents/Inbox`, or
  `tmp/<bundle id>-Inbox`, where files from Files arrive since iOS 14), so
  the sender's file may go at once; the app never opens a document in place
  (`ApkInboxTests` checks the declarations).
- The URL (SwiftUI `onOpenURL`, also at a cold start) goes to the inbox
  (`Model/ApkInbox.swift`), which makes the file its own at once, off the
  main actor: iOS's copy (a file in `Documents/Inbox` or in a `*-Inbox`
  folder of `tmp`) moved, and removed when it cannot be, its folder
  removed once empty (`rmdir`: a file iOS puts there meanwhile stays), any
  other file URL copied (security-scoped where it is, a
  coordinated read: a cloud file downloaded first) into
  `tmp/ApkInbox/<uuid>/<name>`, whose leftovers a later launch removes.
  APKs left in `Documents/Inbox` (a launch that ended before it took its
  file; the folder is in the device's backup) are deleted when the app
  goes to the background, but for the files being taken and
  `-VANOpenURL`'s; not at a launch, as a cold start's file is there before
  its URL comes; `tmp`'s copies are left to iOS, which empties `tmp`.
  It reads the APK's manifest where that is cheap
  (`Guest/ApkManifest.swift`: the zip directory, `AndroidManifest.xml` of
  at most 4 MiB, Android's binary XML): the package, `versionName` and the
  application's label when the manifest holds it as text (a label from
  the app's resources is not read), with the file's size; a damaged
  manifest (a chunk, a header or a count past its bounds) is read as none.
- A sheet (`UI/ApkInstallViews.swift`, `apk.inbox.sheet`; UIKit's
  page sheet over the topmost presented view controller, so over the
  guest screen and other sheets too, put back while it has files) lists
  each file (`apk.inbox.item`): "Install “<label, else the file's name
  without .apk>” on <device>?" ("要在 <device> 上安装“<name>”吗？"), its
  package, "version <v>" ("版本 <v>") and size, Install
  (`apk.inbox.install`) and Cancel (`apk.inbox.cancel`); Install All
  (`apk.inbox.installAll`) with more than one waiting. While a file waits
  or installs the sheet cannot be swiped away; then Done
  (`apk.inbox.done`) clears the list, and Open Android
  (`apk.inbox.openAndroid`, after an install) shows the Device tab and
  Android's screen.
- The device: the one whose Android runs, else the Device tab's (the
  user's pick, else the last used: `settings.json` `vmImage`); the
  sheet's footer says so. Install starts Android on it when it is
  stopped or failed ("Starting Android…", "正在启动 Android…") and waits
  for it to run, at most 10 minutes; then the APK goes through the guest
  screen's install path (`GuestApkInstaller` on its own transfer queue:
  `van_vm_install_apk` with the `.dm` of the APK's baseline profile:
  runtime/README.md, The guest's files; on an iPhone or iPad the verify
  filter as Apps has it, for big APKs and any APK with a baseline
  profile), one after the other in the order they were answered: "Waiting
  for other transfers…", "Copying to Android… 42%", "Installing…", then
  the installer's words ("<package> (version <v>) is installed.", or its
  failure in plain words, with Apps' note of a `run-from-apk` result or
  pm's code below). Failures say "Not installed: …" ("未安装：…"): the file
  could not be received (the system's words), no device is installed,
  Android could not be started (this build has no runtime), its start
  failed (the session's words), it stopped before the install, it did not
  start within 10 minutes, the transfer's or the installer's error. Cancel
  drops a question or a wait, or cancels the transfer of a running
  install. The app's copy is deleted at each file's end.
- `-VANOpenURL <file>` (Debug) hands a file to the same path at launch
  (Launch arguments); the share sheet itself is not driven by a test.

### Guest screen

The running guest (`UI/GuestScreen.swift`, a full-screen cover over the
tabs), as on a phone whose whole screen is Android's:

- Display: edge to edge. The guest screen's room (`guest.screen`) is
  the whole window, under the sensor housing and the home indicator;
  the display is drawn in it aspect-fit and centred, and fills it
  instead where it falls less than a point short of it both ways
  (`GuestDisplayGeometry.screenFill`: stretched by less than a point,
  the touches mapped to the same rectangle): the default display on an
  iPhone, Fit this screen (Launch options), so leaves no black row. There is no bar above or below it;
  the status bar is hidden, the home indicator hidden
  (`persistentSystemOverlays(.hidden)`) and the screen edges' gestures
  deferred. The display's accessibility
  frame (`guest.display`) is the drawn rectangle. With the iOS keyboard
  shown the room ends above the keyboard and the display shrinks into
  it. The panel, the statistics and the composition stay in the
  window's safe area (`GuestScreenRoom`; with `-VANSafeAreaValue`,
  `guest.screen`'s accessibility value is `safe area <x> <y> <width>
  <height>` in its points, which the UI tests read).
- Display cutout, as on a phone with one: a display that reaches under
  the window's top inset where that is a sensor housing's (a Dynamic
  Island, a notch: deeper than 24 points, the status bar's inset of an
  iPad or an iPhone with a home button, which get none) is booted with two
  of the image's emulation overlays named as Android's default overlays
  (`GuestCutout`: the boot property `vendor.overlay.theme`, Launch
  options): the framework's emulator cutout,
  `com.android.internal.display.cutout.emulation.emu01`, a notch 171
  pixels deep (70 points of a fitted iPhone 17 Pro Max, whose top inset
  is 62) with a status bar as high, so the status bar's clock and icons
  sit beside the island and apps' content starts below it; and SystemUI's
  `com.android.systemui.emulation.pixel_8_pro`, whose status bar content
  starts 16 dp from the screen's edge (4 dp without it), so the clock is
  inside the screen's rounded corner (Android is not told of the corners
  themselves: no overlay of the image has the iPhone's). Android's overlay
  manager enables the first at the boot, the runtime the second, and the
  guest keeps them enabled in its data; the runtime makes the boot lay
  out with them, which on data already booted without them takes one
  more boot of the guest early in the start (the first start after an
  update from the earlier fit, or after another display), turns them
  off early in a later boot whose display needs none, and after each boot
  that keeps them, and each restart of the guest's framework in it,
  checks that the window manager and the status bar have the cutout,
  repairing a miss once without a reboot (runtime/README.md, Host
  bridges). The navigation bar (three buttons, 120 pixels) is
  drawn above the hidden home indicator's line, its keys on the screen;
  a tap on them is a tap, also over the home indicator (Touch).
  An image without an overlay boots without it: Android 13's (API 33)
  has the framework's emulator cutout but no `pixel_8_pro` overlay of
  SystemUI (its newest is `pixel_7_pro`), so there the status bar's
  content starts 4 dp from the screen's edge (the runtime's log: "not in
  this image"); Android 14 to 16 (API 34 to 36) have both.
- Orientation, like a real phone: the guest screen stays in portrait
  and iOS never turns it (`GuestOrientation.lockPortrait`, applied by
  the `guestPortraitLock` modifier while the screen is up, answered by
  the app delegate's `supportedInterfaceOrientations` through
  `GuestAppDelegate`); the guest's framebuffer never turns and the touch
  mapping stays the same in every orientation. Android turns its own
  content from the device's gravity (the host bridges' accelerometer), so
  a landscape app is drawn sideways, filling the portrait framebuffer.
  Only the chrome follows the device: held sideways, the panel's icons
  and its power menu turn to read upright
  (`GuestDeviceOrientation.iconAngle`), the panel stays at the portrait
  screen's trailing edge, and the settings sheet lifts the lock while it
  is up, so it is presented upright for the way the device is held; the
  guest screen under it then turns with the interface (the display drawn
  aspect-fit in the landscape room, the guest's framebuffer and touches
  as they were) and is in portrait again once the sheet is closed.
  There is no landscape layout of the display. (An iPad with
  multitasking ignores the lock; its display fits whatever shape the
  window has.)
- Control panel (`UI/GuestControlPanel.swift`, `guest.panel`): glass
  buttons (Liquid Glass on iOS 26, the thin material before) floating
  over the display at the trailing edge, 8 points from it, centred
  vertically until moved. A row of two square buttons, Settings
  (`guest.settings`: the settings sheet) and Power (`guest.power`, a
  status dot: green running, yellow starting or booting, orange
  stopping, red failed, grey stopped; its menu: Power key
  `guest.power.key`, KEY_POWER pressed (the display off or on); Hold the
  power key `guest.power.hold`, KEY_POWER held 1.2 s (`GuestSession.hold`:
  Android's power menu); Restart `guest.restart`, stop, then
  prepare and start again with the current settings (`GuestSession.restart`:
  the session holds the start until the guest stopped, so the restart goes
  on when the guest screen closes meanwhile; a failure drops it, a Stop
  meanwhile cancels it; a new
  display applies: the process's renderer takes the display of each
  start, runtime/README.md, Android extension); Stop `guest.stop`,
  confirmed with `guest.stop.confirm`; Close `guest.close`, back to the
  tabs, the guest keeps running); two pills, Back over Home
  (`guest.key.back`, `guest.key.home`: KEY_BACK, KEY_HOME, the touch
  held half a second KEY_APPSELECT, Recents, once per touch, its release
  then no Home) and volume up over volume down (`guest.volume.up`,
  `guest.volume.down`: KEY_VOLUMEUP, KEY_VOLUMEDOWN, all the virtio
  keyboard's); and a row of accessories (`GuestPanelItem`; an item alone
  spans the row, two share it): the iOS keyboard's toggle
  (`guest.keyboard`, "Show the iOS keyboard", whichever keyboard the
  instance has: Keyboard) and the guest's fingerprint sensor
  (`guest.fingerprint`, Host bridges). Every key is at
  least 44 points both ways; the keys are disabled while the guest does
  not run, and the state over the display stays as it is while it
  starts, boots or failed (with the log bundle's export).
- Collapse (`GuestPanelState`): the panel collapses into slim handles at
  the edge (`guest.panel.handle`, a 44-point touch area) 4 seconds after
  the last touch on it (`-VANPanelIdleSeconds`) and at once when a touch
  begins on the display; a tap on the handles or a swipe from the edge
  opens it, a swipe towards the edge closes it. It does not collapse by
  itself while VoiceOver runs, nor by its timer while its menu, a drag
  or the settings sheet holds it; when that ends its time starts anew,
  the panel open or closed as it is. A vertical drag on the panel or the
  handles moves it within the room (8 points from its ends;
  `GuestPanelTrack`); its position (0 at the top, 1 at the bottom) is
  kept in `settings.json` when the drag ends. With the iOS keyboard
  shown the room ends above the keyboard, so the panel moves up with it,
  and while the input method composes, the composition's room is kept
  free (at the bottom; at the top with the Android keyboard: Keyboard). Touches on the panel, its gaps, its menu and the
  handles never reach the guest; every other touch on the display does,
  as before.
- Settings sheet (`UI/GuestSettingsSheet.swift`, the gear; done:
  `guest.settings.done`): a grouped sheet. Android: the state, the boot
  time, the vCPUs, the frames the guest posted (`guest.settings.frames`)
  and the display's size; Apps and File browser (below); Statistics
  (below); At the next start: the
  display of the next start (the launch option, saved at once; a different
  one offers Restart to apply it, in this process, without opening the app
  again); Keyboard: the instance's keyboard, at once
  (`guest.settings.keyboard`; Keyboard); Clipboard: Paste the clipboard;
  Diagnostics: Export log bundle, Save screenshot; the host bridges'
  sections join there (`hostSections`): Calls (`UI/GuestCallsViews.swift`,
  `GuestCallsSection`: the outgoing calls' choice, at once
  (`guest.settings.calls.outgoing`), the in-call state line while a call
  is handed to the iPhone (`guest.settings.calls.state`), the caller's
  number (`guest.settings.calls.number`, the phone pad; empty: an unknown
  caller) and Simulate incoming call (`guest.settings.calls.incoming`,
  while Android runs; its result under it, `guest.settings.calls.result`:
  Android's phone rings (the modem took it), or what it needs: the
  virtual SIM registered, no other call ringing or being set up, a number
  of up to 20 digits); Host bridges, Calls); then Restart, Stop
  (confirmed) and Close. Developer (below) follows Statistics.
- Developer (`UI/GuestAdbNetworkViews.swift`, `GuestVM/GuestAdbNetwork.swift`;
  the runtime's adb on the network, `runtime/README.md`): ADB over the
  network (`guest.settings.adbNetwork`, a `ToggleRow` with a terminal tile),
  off by default and kept per device (`DeviceSettings.adbNetwork` in
  `settings.json`, with the computers allowed always, at most 64: the one
  allowed longest ago goes). While it is on, Android runs and the app is
  in the foreground, the runtime listens on this device's Wi-Fi IPv4
  address (`en0`'s, getifaddrs; a new address, which `NWPathMonitor`
  reports, moves it there) on port 5555 or the next free one; iOS suspends
  a background app, so it stops there (every computer is disconnected; one
  allowed once asks again) and listens again on the return while the
  switch stays on. Its status line: On the network: and the command on a
  line of its own (`adb connect <address>:<port>`, selectable,
  `guest.settings.adbNetwork.state`) with Copy the command
  (`guest.settings.adbNetwork.copy`; Copied for 2 s), Not on Wi-Fi (with
  Personal Hotspot's network up: that it is not supported), Listens once
  Android runs, or why it cannot listen (the ports 5555-5585 in use, the
  Wi-Fi's address gone, too many allowed computers, another failure; the
  runtime's words go to the session log); a failure is shown until the
  listener is no longer wanted. After a Deny, or a question left without an
  answer, a line names the address refused for a minute
  (`guest.settings.adbNetwork.refusal`). Connected now lists the computers
  in (`guest.settings.adbNetwork.connection`: the name it asked with or its
  remembered computer's, its address, allowed this time or always) with
  Disconnect (`guest.settings.adbNetwork.disconnect`; a computer allowed
  always gets in again at its next connection: Revoke forgets it). Allowed
  computers lists the computers allowed always, each with its name
  (`user@host`), its key's fingerprint on two lines, the day it was
  allowed and Revoke (`guest.settings.adbNetwork.revoke`: the listener no
  longer trusts it and disconnects it; trusted keys the runtime refuses
  stop the listener). The footer says that an allowed computer can control
  Android, that each new one asks first, that Android's USB debugging is
  not needed (the runtime's own adb always runs) and that it listens only
  while the app is on screen.
- On the guest screen: while it listens, a terminal mark on the panel's
  gear (filled in the accent while a computer is connected, then also a
  dot beside the collapsed handles), and a banner at the top for a few
  seconds when a computer comes in (`guest.adb.arrival`, `<name> connected
  with ADB`, also announced to VoiceOver).
- In-call state line (`guestCallBanner`, `guest.call.state`): while a call
  is handed to the iPhone, at the guest screen's top, what it is
  (confirm in iOS's prompt, calling, in a call, or that Android ended the
  call while the iPhone's goes on) with the note that hanging up in
  Android does not end the iPhone's call (Host bridges, Calls).
- ADB approval prompt (`AdbPromptPresenter`, `guest.adb.prompt`): a
  computer whose key the device does not trust brings up a card presented
  over whatever is on screen (the tabs, the guest screen, its settings
  sheet, a share sheet, an alert: the topmost presented view controller of
  the key window, put back if something is presented over it while the
  question lasts; Face ID automatically counts the guest screen as covered
  meanwhile), the screen under it dimmed, with a haptic and VoiceOver
  focus on its title: Allow ADB from this computer?, A computer at
  `<address>`, its RSA key's fingerprint as Android shows it (MD5), the
  name it gives itself as its claim (It calls itself `<user@host>`.), Always
  allow from this computer (`guest.adb.prompt.always`, off for each
  question), what an allowed computer can do, Deny (`guest.adb.prompt.deny`)
  and Allow (`guest.adb.prompt.allow`, active a second after the question
  showed); each answers the question the card showed, not a later one. The
  text scrolls where it does not fit (landscape, large text), the buttons
  stay under it. Allowed always, the computer is remembered for the device
  once it signed with that key. Denied, or not answered within 120 s, the
  runtime refuses its address for 60 s; another computer's question waits
  until this one ended. The local network usage string
  (`NSLocalNetworkUsageDescription`) names Android's apps reaching devices
  on the local network and ADB over the network: iOS asks once, for
  outgoing local traffic (the guest's network); listening does not need
  it. The listener advertises no Bonjour service.
- Statistics (`Guest/GuestStats.swift`, `UI/GuestStatsViews.swift`):
  the app's CPU use as a share of all the device's cores (every thread's
  time, `task_info` `MACH_TASK_BASIC_INFO` for the ended threads and
  `TASK_THREAD_TIMES_INFO` for the live ones) with a sparkline of the
  last 30 samples (`guest.settings.cpu`); its memory, `phys_footprint`
  against what iOS lets it use (the footprint plus
  `os_proc_available_memory()`, a bar; the footprint alone in the
  Simulator, which has no limit; `guest.settings.memory`); the guest's
  frames per second, from the frame numbers it posted
  (`guest.settings.fps`). One sample a second, taken off the main
  thread, only while the sheet's Statistics or the overlay shows them.
  The sheet's Statistics also show the session's counts since the start:
  the guest's vibrations the haptics played (`guest.settings.vibrations`)
  and the seconds of its sound the speaker played
  (`guest.settings.sound`, one decimal).
  Show on screen (`guest.settings.overlay`, kept in `settings.json`)
  draws them in a small card at the display's top leading corner
  (`guest.stats`), which takes no touches.
- Apps and the file browser (`UI/GuestFiles/`; the operations are the
  runtime's, `van/vm.h` The guest's files, through the guest's adbd as
  its shell user; `GuestSession.files` follows the guest of each start,
  and every operation fails with "Android is not running" without one):
  - The sheet's root presents the document picker and the share sheet
    for both sections (`GuestSheetPresenter`; the picker's view is
    `guest.documentPicker`): a presentation hung on a row of the Form ends
    when the statistics reload the rows once a second.
  - Transfers (`Guest/GuestTransfers.swift`, the sheet's queue): the
    browser's imports (one per file), shares (an export of the entries),
    deletes of folders and both sections' APK installs run one at a time
    in the order they were asked for, beside everything else the browser
    does (the runtime's lanes, `runtime/README.md`, The guest's files:
    listings, a new folder, rename and a file's delete never wait for
    them). Each is queued ("Waiting for the transfers before it…"),
    running with its progress, then done, failed (why, in the user's
    words) or cancelled; a queued one's cancel takes it out, a running
    one's ends its copy (a folder's delete cannot be cancelled once it
    runs). Leaving the browser leaves them running; while one is queued
    or runs the sheet does not close by a swipe, and its Done and the
    browser's Done ask first ("Stop the transfers?",
    `guest.files.leave.confirm`), as closing the sheet ends them. The
    item a transfer works on (an imported file, a shared entry, a folder
    being deleted, an installed APK of the storage), what is in it and
    the folders it is in take no second operation until it ended: its
    row's Share, Install, Rename and Delete are off, and a tap on it or a
    selection's Delete says "A transfer is using this item."; so does a
    rename or a new folder onto the name a running import copies to
    (compared without case). Nothing is made in a folder whose delete or
    export is queued or runs (or in a folder in it): its New Folder and
    Import say "A transfer is deleting or sharing this folder."
  - Apps: Install APK… (`guest.settings.installApk`, an accent tile, "From
    Files", under the title at accessibility sizes; off with a footer
    that says why while Android does not run, and while its install is
    queued or runs) opens the document picker
    for Android's package type (`com.android.package-archive`, else the
    `.apk` extension), the picked file read in place (security-scoped,
    its zip directory read off the main actor); the APK is copied into
    Android and installed there (`pm install -r -t`, an installed version
    replaced) as a transfer: queued behind the ones before it ("Waiting
    for the transfers before it…" with Cancel, `guest.install.queued`),
    then its progress (the copy's share, then "Installing in
    Android…") with Cancel in the section (`guest.install.progress`),
    then the outcome (`guest.install.done`: "<package> (version <v>) is
    installed."; `guest.install.failed`: the installer's code in plain
    words, else general words, with pm's code or text below). On an iPhone or iPad an APK
    with at least 16 MiB of dex code (its zip directory's `classes*.dex`)
    installs with the verify compiler filter (`VAN_VM_INSTALL_VERIFY`,
    that install only: its dex2oat could outlast installd's limit on the
    emulated CPU; on Android 13 and 14 the verify compile comes after the
    install, which keeps the guest's own filter and so may still take up
    to installd's limit where it compiles: runtime/README.md, big APKs),
    and so does any APK with a baseline profile
    (`assets/dexopt/baseline.prof`, `ApkArchive.contents`): its `.dm` would
    make the install's dexopt a `speed-profile` compile, which was not
    measured on an iPhone; the `.dm` stays with the package for Android's
    background dexopt (on Android 13 and 14 the APK goes without it); a
    result of `run-from-apk` says the app starts slowly until Android
    compiles it.
  - File browser: Internal storage (`guest.settings.files`, disabled while
    the guest does not run) pushes the browser of the shared storage
    (`/storage/emulated/0`) in the sheet. Its header: Back
    (`guest.files.back`: a folder up, at the storage's root back to the
    sheet; Cancel in selection mode), the folder's name (Internal storage
    at the root) over "N items · X free" (the storage's free space in
    binary units; "N selected" in selection mode; `guest.files.title`),
    the … menu (`guest.files.menu`: Select, Select All, New Folder, Sort
    By name, date modified or size, ascending or descending, and Show
    Hidden Files; the sort and the hidden files kept in the user
    defaults) and Done (`guest.files.done`, closes the sheet). Its rows
    (`guest.files.item.<name>`, an inset grouped list, folders first):
    an accent folder tile, with the standard folders' symbols at the
    storage's root (Alarms, Android, Audiobooks, DCIM, Documents,
    Download, Movies, Music, Notifications, Pictures, Podcasts,
    Recordings, Ringtones), a file's tile by its type, the name, a file's
    size (binary units, as the free space) and the date modified (on
    lines of their own at accessibility sizes, the size first), a chevron
    for a folder; VoiceOver reads its kind and what a tap does; hidden
    names (a leading dot) only with Show Hidden Files. A tap opens a folder,
    offers an APK's install (confirmed; its result in an alert) and
    shares any other file (pulled into a temporary folder, the share
    sheet; the copies removed when it closes, and a copy needs room on
    this device first); a row's context menu: Open, Install, Share (a
    folder as a zip archive of at most 5000 files and 2 GiB), Rename,
    Delete (confirmed: a folder with everything in it, as a transfer). A new folder's or
    a rename's name may not have `" * : < > ? \ |` or control
    characters, which the storage refuses. Selection mode (Select, Select All)
    shares or deletes the selected rows. The floating bar at the bottom:
    the location (`guest.files.location`, the path from the storage on;
    its menu opens any folder above), the transfers' button once there
    are any (`guest.files.progress` while one is queued or runs: their
    count and the running one's progress as a ring; then
    `guest.files.transfers`, a check, or a warning when one failed) and
    Import (`guest.files.import`: the document picker, several files,
    each a transfer at the queue's end (another Import's join behind
    them), copied into this folder and listed once it is in; the
    storage's refused characters in a name become "_", and a name the
    folder has when its copy begins (its listing then, whose failure
    fails the import) or that a rename or a new folder in it creates
    meanwhile, compared without case, "name (1).ext", "name (2).ext",
    ...). The transfers' button lists them
    (`guest.transfers.list`, a sheet of its own: In Progress, the
    running one with its progress and the queued ones in their order,
    and Finished, the newest first; `guest.transfers.item.<name>`, a
    cancel on each that takes one, `guest.transfers.cancel.<name>`;
    Clear, `guest.transfers.clear`, removes the finished ones). Pull to
    refresh lists again, also in an empty or failed folder. A folder the shell user cannot read
    (another app's data) shows No access, no guest "Android is not
    running" (`guest.files.error`), an empty folder its own state
    (`guest.files.empty`). A failure's alert says what failed ("“x” was
    not deleted") and why in the user's words (a transfer uses the item, Android is busy, the
    storage refuses the name, the item is gone, Android does not allow
    it, part of a folder stayed, Android did not answer, ...), the
    runtime's or the guest tool's own words on a line below. The
    operations run off the main actor; leaving the browser cancels its
    listings, closing the sheet also the transfers, queued and running
    (a push's partial file is removed, the file it would have replaced
    stays; an install that Android's installer already runs may still
    finish there). A name whose bytes are no UTF-8 is shown but cannot
    be renamed, deleted or shared.

- Localization (Localization, above): every string the guest screen,
  its panel, its sheet and the display choices show or speak, and the
  fingerprint check's reasons (the panel's key and Face ID
  automatically's), is a catalog key; accessibility labels are
  localized, accessibility identifiers are not, and the UI tests find
  elements by identifier only (the state over the display while Android
  boots: `guest.state.<GuestStatus.id>`). The guest's state
  (`GuestSession.status`) and its failures are shown in the user's
  words, the runtime's and the prepare's English only as a detail line
  (Localization); the macOS viewer shows them from the same words (in
  English, as it has no catalog).

### Launch arguments (Debug builds only)

| Argument | Effect |
|---|---|
| `-VANRepositoryURL <url>` | repository base for this run (https, or file:// for a local mirror; a relative path is a directory below the app's temporary directory) |
| `-VANDataRoot <path>` | all data (settings, store, instances, cache) below `<path>`; a relative path is below the app's temporary directory |
| `-VANCheckEmbeddedRuntime YES` | (iPhone) loads the embedded guest's frameworks and libraries, reports each on standard error and exits (The guest's frameworks) |
| `-VANNativeProbe YES` | (iPhone) the native-code probe: the Mac's and the app's own signed dylibs loaded and called, an imported identity kept in the keychain, refusals; `Documents/logs/native-probe.log`; exits (Native-code probe) |
| `-VANNativeProbeForget YES` | (iPhone) deletes the native-code probe's keychain identity (and checks that its key and certificate are gone), its generated dylibs and `Documents/native-probe`, and exits (Native-code probe) |
| `-VANNativeCode YES` | native code on (`NO`: off) for this launch's starts, whatever Settings > Native code says (Native code) |
| `-VANNativeGenerateAfter S` | once Android of a start from the app runs (waited for an hour at most), native code is generated after S seconds, as Generate now (Native code) |
| `-VANAutoStart YES` | boots the Device tab's image at launch and opens the guest screen |
| `-VANVcpus N` | vCPUs offered to the kernel (default the runtime's: 4 where the device has at least 4 cores) |
| `-VANAdbPort N` | the guest's adb forward on 127.0.0.1:N (default a free port; `session.log` names it) |
| `-VANReadbackPeriod S` | while the guest runs, its screen read back into `<logs>/screen.png` every S seconds |
| `-VANResetData YES` | the auto start resets the device's data first (a first boot) |
| `-VANStorageSize MiB` | the auto start grows the device's storage to MiB first, as the Storage sheet's Save does (`session.log`: `storage: userdata grown to <bytes> bytes ...`, or why not; Android's filesystem grows after the boot); a grow cannot be undone, so checks use it with `-VANDataRoot` on a scratch instance (docs/testing.md) |
| `-VANAppearance dark` | the app in dark (or `light`) mode whatever the system's: the UI tests' dark screenshots, as the Simulator's own appearance switch does not reach the app on every runtime |
| `-VANPanelIdleSeconds S` | the guest screen's panel collapses after S seconds without a touch on it (default 4; 0: never by itself) |
| `-VANSafeAreaValue YES` | the guest screen's accessibility value (`guest.screen`) is its safe area, `safe area <x> <y> <width> <height>` in its points (the UI tests read it); without it, none |
| `-VANSnapshotTake <name>`, `-VANSnapshotRestore <name>`, `-VANSnapshotDelete <name>` | at launch, before `-VANAutoStart`'s start, on the Device tab's device, in this order: a snapshot taken with that name, the newest snapshot of that name restored, every snapshot of that name deleted (`DeviceSnapshots.runLaunchActions`; their lines in `snapshots.log`) |
| `-VANSnapshotWhileRunning YES` | the snapshot actions once Android runs after `-VANAutoStart`'s start (up to 10 minutes), with the session: take and restore stop Android first, as the Snapshots sheet's do (a power cut) |
| `-VANForgetKeyboards YES` | every instance's keyboard choice dropped at launch and from `settings.json` (never chosen again, so the app's default, the Android keyboard: Keyboard) |
| `-VANIncomingCall <number>` | a simulated incoming call from `<number>` (`unknown`: no number) once Android of a start from the app runs (waited for an hour at most), after `-VANIncomingCallDelay` seconds (default 60; Host bridges, Calls) |
| `-VANSimulatorMic YES` | (Simulator) the guest's microphone is the Mac's instead of a tone (Host bridges) |
| `-VANInstallImage <package path>` | the catalog's image of that path (`system-images;android-36;default;arm64-v8a`) installed through the library at launch, as the Images tab's Download after its licence (download, verification, install), then the Device tab's image, which `-VANAutoStart` then boots; its licence is accepted only when `-VANLicenseSHA1 <sha1>` names the SHA-1 of its text (as `vanimg --accept-license`); an unsupported image is refused. Each step is a line of `<logs>/launch-images.log`; the install may take 3 hours at most |
| `-VANDeleteImage <package path>` | at launch, before `-VANInstallImage`, every installed image of that path deleted with its device, as the Images tab's Delete (`launch-images.log`); both need `-VANDataRoot` and act on that root only (without it both are refused, a line of `launch-images.log`, so a launch never deletes or replaces the user's own devices), as on-device checks of an older image use them (docs/testing.md) |
| `-VANPickerDirectory <path>` | the guest screen's document pickers (Install APK…, the file browser's Import) take the files of `<path>` (a relative path is below the app's temporary directory) instead of asking: the first `.apk` by name for an install, every file for an import (`GuestFilesUITests`) |
| `-VANPickerSystemFirst YES` | with `-VANPickerDirectory`: the first Install APK… and the first Import show the system's document picker all the same (`GuestFilesUITests`' check that it stays) |
| `-VANAdbThisHost YES` | ADB over the network also takes computers at this host's own addresses (the Simulator's Mac; the key's approval still applies) |
| `-VANOpenURL <file>` | once the installed images are listed, `<file>` (a path below Documents, or absolute) goes to the inbox as another app's open-in hands it over: a file in `Documents/Inbox` moved, any other copied (Open in); a script puts an APK there with `tools/dev/ios-device push <bundle id> <apk> Documents/Inbox/<name>` |
| `-VANOpenURLInstall YES` | with `-VANOpenURL`: Install answered at once (the device checks, which cannot tap the sheet) |
| `-VANOpenURL <file>.p12` | a `.p12` or `.pfx` goes to Settings > Native code's import instead, its password asked for on the device; a copy in `Documents/Inbox` is deleted as it is read (Native code). For checks with throwaway identities only: a user's certificate never goes by a devicectl push, whose directories are root's and keep the file (the sheet says so) |

Release builds ignore them. The UI tests (Debug) use both: the synthetic
repository of `images/fixtures`, bundled with the UI-test target, and a
fresh data root.

### Privacy manifest

`Support/PrivacyInfo.xcprivacy`: no tracking and no collected data; the
required-reason APIs are user defaults (CA92.1, the launch arguments), disk
space (85F4.1 and E174.1, the storage view and the download hint) and file
metadata (C617.1, files in the app's container).

## Status

Works: live catalog from Google or the Tencent mirror with cache and offline
fallback; grouping, filters, default selection; detail view; licence sheet
with warnings; download with progress, pause and resume; SHA-1 verification
and install; installed list with delete; storage usage; boot plan from
`prepare` (boot.json format 2); settings for repository, userdata size
and the launch options, each device's vCPUs, RAM, host peripherals and
backup on the Device tab; on an iPhone 17 Pro Max (iOS 27.2) the stock API
37.0 r6 image boots in the app with SELinux enforcing on 4 vCPUs to the
launcher, drawn on the phone's screen, and a tap on the launcher's Phone
icon opens the dialer (`device-ui-test.sh`; times in
docs/optimization-history.md); in the iOS Simulator (iOS 26.1, iPhone 17
Pro Max, on an M2 Max) the same image boots in the app with SELinux
enforcing on 4 vCPUs to the launcher (a fresh instance in 37-40 s from
Start, its second boot in 19-21 s, on a shared Mac at a load average of
14-30), and
the unit and UI tests pass there (`test.sh --simulator-only`, The guest
on the Simulator): the library's, the Device tab's in English and
Chinese (`HomeUITests`, last passed with the card's seven switches: its
check of the eleven switch rows' order, Face ID automatically's and
Notifications to iPhone's among them, has not run yet and is left to the
run on an iPhone), the guest's
with the dialer from a tap, text typed on the iOS keyboard (keys and
pastes), a Pinyin composition shown and committed (`GuestUITests`), and
the per-instance keyboard's with the app in Chinese
(`GuestKeyboardUITests`: LatinIME typing, also with the iOS keyboard
over it, the composition at the display's top clear of the open panel,
the switch back to the iOS keyboard during the run), as they were before
the Android keyboard became the default: since then
`GuestKeyboardUITests` (the default shown and applied, the iOS keyboard,
back to Android) and `GuestUITests`' iOS keyboard chosen before Start
are type-checked only, not run, and so are both keyboards' compositions
in the guest screen's safe area (the display edge to edge; drawn over
the statistics, below the ADB arrival banner) and the footnotes naming
Install APK…. The Device tab's cards and sheets and the Chinese text
have run in the Simulator only, not on an iPhone (the memory slider's
marks need an iPhone's memory limit).

ADB over the network (the settings sheet's Developer section and the
approval prompt) passes `GuestAdbNetworkUITests` in the iOS Simulator
(iOS 26.1, iPhone 17 Pro) with a test computer on the Mac: allowed always,
`getprop` through the guest's adbd, remembered and revoked; in Chinese,
denied. Google's adb against the runtime's listener passes on macOS
(`runtime-adb-network-adb`). On an iPhone 17 Pro Max (iOS 27.2) the
listener served the phone's Wi-Fi on port 5555 to a Mac's adb on the same
network: the prompt, Always allow, later connections in without a
question, `adb shell getprop ro.build.version.sdk` answering 37, the
listener stopping in the background and listening again on the return;
Deny and Revoke there by hand. On that iPhone the listener also refused a
second new key from the same address while a question was open, ended
an unanswered question after 120 s and then refused the address for
60 s, and asked again after that (a Mac's adb through a loopback relay).
`device-adb-network-test.sh run` has not passed on the iPhone: its
XCUITest runner fails with "Timed out while enabling automation mode"
there, so the approval prompt's taps on the device (over a share sheet,
Deny, Always allow, Revoke, Disconnect, the banner) are checked in the
model tests and by hand only. A computer on another machine of the
network than the Mac has not run it.

The keyboard path (`GuestTextInput`, the paste's hold, the input lanes)
has not run on an iPhone yet, and a hardware keyboard's keys have not
reached the guest in a test (only the decision which keys go is
checked); the Android keyboard has been tried by hand on an iPhone
(chosen, before it became the default), not in a test there (LatinIME's
latency on the phone, a hardware keyboard with
`show_ime_with_hard_keyboard` 1). In the background Android pauses
(Background, under The guest on the iPhone; `GuestPauseTests` on macOS:
the scene phases to pauses and resumes, the delay, a brief background
and Control Center not pausing, a return during the pause, the retries
while the kernel loads, a timeout, a stop while paused, the background
task's end and expiry; the pause itself on the Mac in
`runtime-vm-darwin-pause`; on an iPhone 17 Pro Max, iOS 27.2,
`device-pause-test.sh` passes: paused 2.3 s into the background, the
guest's adb silent there, the same boot after 60 s, its boot clock on by
the time away and its monotonic clock not, 0.84% of a core in the
background while paused; with the app XCUITest launched, which iOS does
not suspend). The renderer's GPU gate passes `GuestGpuGateTests` on
macOS (the close that the inactive phase begins done before the
background's handler returns, the background's bounded wait, the open at
active, 50 rapid foreground and background changes in order, a long
inactive stay opening it again, a guest made while not active starting
closed, frames presented while inactive and none in the background) and,
with Metal refusing a
background app's command buffers on the Mac, `runtime-vm-darwin-gpu`
(runtime/README.md); on an iPhone it is the device check's (not run
yet). The host bridges pass
`GuestBridgesTests` (macOS and the Simulator) and, in the Simulator,
`GuestBridgesUITests` (the synthetic camera's preview, the Simulator's
location, the accelerometer of the turned Simulator with the guest screen
portrait, the battery, the time zone, a guest vibration at the app's
haptics, the app's microphone and speaker on the guest's sound card, the
WebView licences without an ANR; not the fingerprint button, the network
switch or the Wi-Fi: the build server's bridges boot test answers the
guest's fingerprint requests as Face ID automatically does, enrols a
finger and unlocks with it, and checks the Wi-Fi),
which passes there on the guest screen with the control panel and the
Speaker, Motion and Vibration switches (the vibration and speaker checks
read the guest settings' Statistics, `guest.settings.vibrations` and
`guest.settings.sound`; the switches' offs are checked by
`GuestBridgesTests` alone); not run on an iPhone yet:
the real cameras (orientation, the front camera's mirroring, cost, a
capture made again after a runtime error), Core Motion's axes, rates and
cost, Core Location, the permission prompts (the barometer's Motion &
Fitness and the local network's among them), the fingerprint button with
Face ID, Face ID coming up by itself at the guest's lock screen and
enrolment, the microphone and speaker (latency, interruptions, routes, an
engine's configuration change, a recording while the speaker starts and
stops), the Wi-Fi over the phone's own networks, the haptics on a device
that has them (while the microphone records too).
The download path is not
tested on the device with the full image (the pushed image is). Downloads
run in a foreground URLSession: leaving the app for long can interrupt a
transfer, which then resumes from its saved data where the server allowed
it. There is no app icon.

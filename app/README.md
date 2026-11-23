# app

The iOS application (SwiftUI, iOS 17.4+, iPhone and iPad) and the macOS
development viewer (The macOS viewer). The iOS application today is the
image library: browse every stock Android emulator image of Google's SDK
repository, any API level, with Android 17 (API 37.0, `default`) selected by
default; accept the licence; download, verify and install; prepare the boot
inputs of a virtual device. It cannot boot Android yet: device builds
embed the kernel package, the in-process guest (with the A64 engine) and
the renderer (The guest's frameworks), but the app does not call them,
and the Device screen says so.

## What this component owns

| Path | Contents |
|---|---|
| `project.yml` | XcodeGen manifest; `VirtualAndroidNext.xcodeproj` is generated from it and not tracked |
| `CMakeLists.txt` | registers `scripts/test.sh` with CTest (macOS hosts only); the app is not built by CMake |
| `Config/Signing.xcconfig` | bundle id and team defaults; includes the ignored `Signing.local.xcconfig` (template: `Signing.local.xcconfig.example`) |
| `VirtualAndroidNext/Core/` | Swift wrapper of the images C API (`Images.swift`) and the boot.json reader (`BootPlan.swift`, format 2) |
| `VirtualAndroidNext/Model/` | app state (`AppModel`), catalog fetch and cache, downloads and installs, settings, storage usage; Foundation only |
| `VirtualAndroidNext/UI/`, `App/` | SwiftUI screens: Images, Installed, Device, Settings |
| `VirtualAndroidNext/Guest/` | host input and logs for a guest, shared by the iOS app and the viewer (Foundation and CoreGraphics only): `GuestKeys.swift` (macOS key codes and HID usages to the stock qwerty2.kl's keys), `GuestTouch.swift` (the display's aspect-fit geometry, a scroll as a drag, a pinch and a rotation as two fingers), `LogBundle.swift` (the log bundle zip) |
| `Viewer/` | the macOS viewer: `ViewerApp.swift` (window, image, start and stop, log export), `GuestSession.swift` (the guest through `van/vm.h`), `GuestDisplayView.swift` (the IOSurface layer, mouse, gestures, keys, `NSTextInputClient`) |
| `VirtualAndroidNext/Support/` | `Info.plist`, privacy manifest (`PrivacyInfo.xcprivacy`), device entitlements |
| `Tests/Unit/` | XCTest model tests (iOS Simulator and macOS) |
| `Tests/UI/` | XCUITest UI tests (iOS Simulator) |
| `scripts/build-core.sh` | builds `van_images` with the CMake presets into `VanImages.xcframework`; with `--runtime` also the guest's frameworks for the device (The guest's frameworks) |
| `scripts/install-device.sh` | the device build, signed and verified, installed on the connected iPhone; `--check-runtime` loads the embedded frameworks there |
| `scripts/notices.py` | the notices of the embedded binaries: `stage` (by `build-core.sh --runtime`), `check` (by `install-device.sh`) |
| `Tests/Scripts/` | `test_notices.py` (`app-notices`) |
| `scripts/test.sh` | the build and test entry point |
| `scripts/make-test-image.py` | synthetic image archive for the model tests (from `images/tests/pylib/synthimage.py`) |
| `scripts/build-viewer.sh` | the macOS viewer from a CMake build tree (The macOS viewer) |
| `scripts/check-key-table.py` | `app-key-table`: `GuestKeys.stock` is the virtio keyboard's list, and the host keys that are not text reach the Android keys qwerty2.kl gives their codes (only F4 reaches End Call, none the Home button) |

The app depends on `images` only, through its C API
(`images/include/van/images.h`, module `VanImages` from the xcframework).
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
4. App, unit-test and UI-test bundles for the iOS Simulator; the app for the
   iOS device SDK, unsigned.
5. Scheme `VirtualAndroidNext` on an iPhone Simulator (`VAN_SIMULATOR` = a
   UDID or name, else the first available iPhone): model tests and UI tests.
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
kernel image and bundles: `stage` writes every notice and refuses a prefix
that lacks one, `check` fails a bundle without them (or without the
kernel's or one of ANGLE's). The model tests include `GuestInputTests` (the key maps against the
stock keys, the display geometry, the scroll, pinch and rotation fingers,
the log bundle's zip).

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
- Display: a layer whose contents are the IOSurface of the frame the guest
  last posted, set only when a frame comes (no redraw timer; the guest's
  vsync stays 60 Hz), aspect-fit on black; the shown surface's use count
  is held so the renderer writes another one.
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
  <dir> -VANAutoStart YES`), it writes its state changes and the first
  frame shown after each (and every thousandth) to standard error.
- vCPUs: `-VANVcpus N` (a user default) offers the kernel N vCPUs; without
  it the runtime's default (4 where the Mac has at least 4 performance
  cores, else 1); the window's status line shows the count.
- File > Export Log Bundle (Shift-Command-E) writes a zip of the logs
  (`console.log`, `logcat.log`, `runtime.log`, `kernel.log`, `vanrt.conf`),
  the instance's boot.json and `versions.txt` (the viewer, macOS, the
  renderer, the image).

## The guest's frameworks (iPhone)

The device build embeds the in-process guest and the renderer when the
core has them:

```sh
app/scripts/build-core.sh --runtime --kernel <freestanding kernel ELF> \
    --gfx-prefix <gfxstream prefix for iphoneos with ANGLE>   # gfx/README.md, Building
app/scripts/install-device.sh [--configuration Debug --check-runtime] [--no-entitlements]
```

- `build-core.sh --runtime` builds one `ios-device` tree
  (`<core>/ios-device-runtime`, runtime/README.md, iOS) and makes
  `<core>/VanVM.xcframework` (`VanVM.framework` with `van/vm.h` and the
  module `VanVM`), `<core>/VanKernel.xcframework` (the kernel package),
  `<core>/ios-device-renderer/` (`libvan_gfx.dylib` with an `@loader_path`
  run path, `libgfxstream_backend.dylib`, ANGLE's `libGLESv2.dylib`) and
  `<core>/ios-device-notices/` (`notices.py stage`; it refuses a prefix
  without ANGLE's or gfxstream's licence or one of `gfx/angle.env`'s
  `ANGLE_NOTICES`).
- The app's post-build phase copies them into `Frameworks` of a device
  build and signs each with the app's identity; Xcode then seals them into
  the app's signature. Simulator builds and a core without them embed
  nothing. Swift does not link them yet (the Device screen does not boot).
- Notices: the same phase copies `<core>/ios-device-notices` to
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
  `ANGLE_NOTICES`, `build.env`) for `libGLESv2.dylib`. The app does not
  show them yet.
- `install-device.sh` builds in a fresh derived-data directory, requires
  `codesign --verify --deep --strict`, every embedded item signed by the
  app's team and every embedded binary's notices (`notices.py check`),
  installs with `tools/dev/ios-device` and with
  `--check-runtime` (Debug) launches the app with
  `-VANCheckEmbeddedRuntime YES`: it loads each framework and library on
  the device, looks up one symbol of each and exits 0 when all are there.
  `--no-entitlements` builds without the kernel memory entitlements, under
  the bundle id `<VAN_BUNDLE_ID>.noentitlements` (the guest cannot run
  there: docs/architecture.md, Darwin host on iOS).

## Signing

- Simulator: no team, no entitlements; the defaults work.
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

## Contracts

### Data

```text
Application Support/VirtualAndroidNext/   (excluded from backup)
  settings.json            repository, RAM, userdata size, launch options, selection, filters
  images/                  the image store of images/README.md
    licenses.json          accepted licences (id, SHA-1 of the text)
    <store-id>-r<rev>/     installed images
    downloads/             <store-id>-r<rev>.zip / .resume / .job.json while a job exists;
                           nothing else (other files are deleted at launch)
  instances/<store-id>-r<rev>/   boot inputs of the image's virtual device (prepare)
Caches/VirtualAndroidNext/catalog/   index files of the last successful fetch + catalog.json
```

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
  (16 KiB pages, API below 28, other form factors) are listed but cannot be
  downloaded.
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

Settings passes these to every `van_img_prepare` (images/README.md, "Launch
options"); they are kept in `settings.json`, not in the instance, so each
prepare delivers exactly the current ones:

| Setting | Default | prepare |
|---|---|---|
| RAM, userdata size | profile default | `ram_mib`, `userdata_mib` (0) |
| Display | 720 × 1280 at 320 dpi (interpreter runs); also 1080 × 1920 at 420, 1080 × 2340 at 440 (the stock emulator's) | `skin`, `lcd_density` |
| Boot animation | on | off: `no_boot_animation` |
| SELinux permissive (bring-up) | off: the profile's mode, enforcing (API 28 and 29: permissive) | on: `selinux = "permissive"`; userdebug images honour it, the Play Store images (user builds) enforce anyway |
| Timeout multiplier (bring-up) | off | `hw_timeout_multiplier` 2, 5, 10, 20 or 50: the debug ramdisk; prepare refuses it below API 32 |

A stored launch option of the wrong type, or a display or timeout
multiplier outside the choices, falls back to its default; the other
settings are kept. Debug props (`debug_prop_*`) are passed by
`Images.prepare` but have no setting.

### Device screen

`van_img_prepare` writes the instance's boot inputs with the launch options
above; the screen reads boot.json (format 2 only; another format is
reported, not read) and shows the profile and tier, the SELinux mode as
delivered (permissive marked as bring-up, or as ignored with a note on a
Play Store image), the display (size, density, vsync) and boot animation,
the board devices (switches, touchscreens, console ports), the kernel
command line, the five disks with their virtio-mmio slots, the initrd
parts, the transports (graphics pipe device and services, the other
services with their fallback, adb, vsock CIDs, binder), the debug ramdisk
(timeout multiplier, `adb_debug.prop` lines) and the boot properties. With the timeout multiplier on, an image below API 32 gets a
warning that names the setting, and a failed prepare adds it to the
library's message. Start is disabled: no engine. One prepare runs per
instance at a time; asking again while it runs shows that run's progress.

### Launch arguments (Debug builds only)

| Argument | Effect |
|---|---|
| `-VANRepositoryURL <url>` | repository base for this run (https, or file:// for a local mirror) |
| `-VANDataRoot <path>` | all data (settings, store, instances, cache) below `<path>`; a relative path is below the app's temporary directory |
| `-VANCheckEmbeddedRuntime YES` | (iPhone) loads the embedded guest's frameworks and libraries, reports each on standard error and exits (The guest's frameworks) |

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
`prepare` (boot.json format 2); settings for repository, RAM, userdata size
and the launch options.

Not yet in the iOS app: booting (the in-process guest runs in the macOS
viewer; the device build embeds the guest's frameworks, which load on an
iPhone, but nothing calls them), display, input and the host bridges. Downloads run in a foreground URLSession: leaving the app for
long can interrupt a transfer, which then resumes from its saved data where
the server allowed it. There is no app icon.

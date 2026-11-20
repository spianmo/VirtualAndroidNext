# app

The iOS application (SwiftUI, iOS 17+, iPhone and iPad). Today it is the
image library: browse every stock Android emulator image of Google's SDK
repository, any API level, with Android 17 (API 37.0, `default`) selected by
default; accept the licence; download, verify and install; prepare the boot
inputs of a virtual device. It cannot boot Android yet: the kernel and the
A64 engine are not part of the app, and the Device screen says so.

## What this component owns

| Path | Contents |
|---|---|
| `project.yml` | XcodeGen manifest; `VirtualAndroidNext.xcodeproj` is generated from it and not tracked |
| `CMakeLists.txt` | registers `scripts/test.sh` with CTest (macOS hosts only); the app is not built by CMake |
| `Config/Signing.xcconfig` | bundle id and team defaults; includes the ignored `Signing.local.xcconfig` (template: `Signing.local.xcconfig.example`) |
| `VirtualAndroidNext/Core/` | Swift wrapper of the images C API (`Images.swift`) and the boot.json reader (`BootPlan.swift`, format 2) |
| `VirtualAndroidNext/Model/` | app state (`AppModel`), catalog fetch and cache, downloads and installs, settings, storage usage; Foundation only |
| `VirtualAndroidNext/UI/`, `App/` | SwiftUI screens: Images, Installed, Device, Settings |
| `VirtualAndroidNext/Support/` | `Info.plist`, privacy manifest (`PrivacyInfo.xcprivacy`), device entitlements |
| `Tests/Unit/` | XCTest model tests (iOS Simulator and macOS) |
| `Tests/UI/` | XCUITest UI tests (iOS Simulator) |
| `scripts/build-core.sh` | builds `van_images` with the CMake presets into `VanImages.xcframework` |
| `scripts/test.sh` | the build and test entry point |
| `scripts/make-test-image.py` | synthetic image archive for the model tests (from `images/tests/pylib/synthimage.py`) |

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
iPhone Simulator).

The live-repository tests are skipped unless a repository is named:

```sh
TEST_RUNNER_VAN_APP_LIVE_REPOSITORY=https://dl.google.com/android/repository/ \
  xcodebuild -project app/VirtualAndroidNext.xcodeproj -scheme VirtualAndroidNextMacTests \
  -destination 'platform=macOS,arch=arm64' -derivedDataPath .build/app-derived/mac \
  VAN_CORE_DIR="$PWD/.build/app-core" test
```

They read the live catalog and transfer a few MB of the default archive
(pause, resume, cancel); nothing is installed.

## Signing

- Simulator: no team, no entitlements; the defaults work.
- iPhone: copy `Config/Signing.local.xcconfig.example` to
  `Config/Signing.local.xcconfig` (ignored) and set `DEVELOPMENT_TEAM` and
  `VAN_BUNDLE_ID`. Device builds carry
  `com.apple.developer.kernel.increased-memory-limit` and
  `com.apple.developer.kernel.extended-virtual-addressing`
  (`Support/VirtualAndroidNext.entitlements`); both need a paid Apple
  Developer team with the capabilities enabled on the App ID. No Team ID or
  signing identity goes into a tracked file.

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

Not yet: booting (no kernel or engine in the app), display, input and the
host bridges. Downloads run in a foreground URLSession: leaving the app for
long can interrupt a transfer, which then resumes from its saved data where
the server allowed it. There is no app icon.

# Testing

CTest is the registry; `cmake/VanTesting.cmake` is the only way to register a
test. Every test has exactly one suite and a timeout.

| Suite | What it covers | Default timeout |
|---|---|---|
| `unit` | first-party code in-process, a built target | 120 s |
| `tooling` | scripts, generators, repository checks | 300 s |
| `integration` | whole components, real images, the build server | 1800 s |

The `perf` label marks benchmarks; they are never correctness gates and their
conclusions go to [`optimization-history.md`](optimization-history.md).

## Workflows

```sh
cmake --workflow --preset check-unit        # host build, unit suite
cmake --workflow --preset check-tooling     # repository checks, generators
cmake --workflow --preset check-integration # needs the inputs it names
cmake --workflow --preset check-asan        # unit suite under ASan + UBSan
cmake --workflow --preset check-perf        # optimized build, perf label
```

On the build server: `tools/dev/dgx --sync 'cmake --workflow --preset check-unit'`.

An integration test that needs an input (an image, a kernel build) declares it
with `REQUIRES` and is skipped at configure time, with a message, when the
input is absent.

## Oracles

Expected results come from the architecture or from native hardware, never
from the engine under test. The engine's differential tests run the same
instruction sequence natively on the host (both hosts are arm64) and compare
registers, flags and memory.

## Repository checks (`tooling`)

- `repository-license-headers`: SPDX header by location (`LICENSES/README.md`).
- `repository-environment-portability`: no personal or site values
  (`--list-rules` describes them); the emulator's guest network
  10.0.2.0/24 is not a site's address.
- `repository-cmake-tests`: no raw `add_test`.
- `repository-no-x18`: no host source names x18 or w18 outside a comment;
  the added lines of the kernel patches are checked by `kernel-series`
  (`kernel/scripts/series_common.py`).
- `tools-bt-hci-gen`: `tools/bt/hci_gen.py` (the Bluetooth controller's
  command table) on made-up packet definitions, and its failures.
- `tools-dgx-sync`: `tools/dev/dgx --sync` into a local mirror through a
  stub `ssh`: the tracked files, untracked ones and `.git` arrive; no
  ignored file (a build tree, `*.local.env`, names with a wildcard, a
  space, a backslash, a double quote or a tab), `.claude/` (at the top or
  deeper; of one with a tracked file only its worktree), nested git
  repository or worktree (a valid one, a copied one, names with a
  wildcard and a space; of a clone among tracked files its `.git`) or
  deleted file does, and a sync removes those an older sync left there,
  caches in them included; an ignored name with a line break arrives,
  with a warning; the mirror's own `.build/`, `.local/`, `images/cache/`
  and Python cache stay.
- `tools-ios-device` (macOS): `tools/dev/ios-device` with a stub
  `devicectl`: `uninstall`, and `pull-logs` passing only logs written since
  the run began (a missing or older one fails and is listed; an earlier
  run's files are set aside); no output names the device.

## Component entry points and inputs

| Component | Tests | Inputs (cache variables or environment) |
|---|---|---|
| engine | `engine-unit`, `engine-native-diff` (against native execution), `engine-atomic-stress`, `engine-code-stress`, `engine-code-stress-jitter`, `engine-code-race` (instruction fetch against the cross-modifying-code rules), `engine-aspace-churn` (address spaces destroyed from any thread while vCPUs that may still have them selected run others), `engine-inventory`, `engine-bench` (perf) | none; run the stress tests, `engine-aspace-churn` and `engine-code-race` under `check-asan` and ThreadSanitizer on the build server with `CC=clang-18 CXX=clang++-18` (the suppressions are built into the tests; gcc 13's ASan is too slow for them; ASan hangs before `main` on macOS 26.6 with Xcode 26.1) |
| engine/harness | `harness-unit`, `harness-static`, `harness-busybox`, `harness-android-toybox` (Linux aarch64 only) | `VAN_HARNESS_ANDROID_SYSROOT`, made by `engine/harness/tools/make_android_sysroot.py --fs <image>/fs --out <dir>`; `VAN_HARNESS_BUSYBOX` (default: busybox on `PATH`) |
| images | `images-unit-*`, profile and CLI checks, `images-live-catalog` (network), real-image install and prepare | `VAN_IMAGES_MIRROR_URL` (empty: Google's repository), `VAN_IMAGES_SAMPLES`, `VAN_BOOTCONFIG_TOOL` |
| devices | `devices-*` unit tests (`devices-bt_hci`: the Bluetooth controller with the API 37 guest's HCI traffic replayed), `devices-dtb-dtc`, stock `genfscon` check, `devices-teardown`, `devices-bt-hci-table` (tooling: the controller's command table is its generator's output of the input it names); run the vsock, pipe, net, console, Bluetooth and teardown tests under host-asan and ThreadSanitizer on the build server | `VAN_DTC`, `VAN_DEVICES_STOCK_ROOT` (an unpacked image's vendor policy), `VAN_BT_HCI_PDL` (`hci_packets.pdl` of the table, `tools/bt/README.md`) |
| kernel | `kernel-series`, `kernel-scripts` (also `check-freestanding.py` on synthetic images), `kernel-cpu-profile` (tooling); `kernel-k1-boot-{engine,ptrace,seccomp,freestanding}`, `kernel-k1-boot-freestanding-smp`, `kernel-android-boot-freestanding-smp`, `runtime-board-boot-freestanding-smp` (the freestanding image on 4 vCPUs: `run-boot-test.sh --vcpus 4`, with `smptest` across the CPUs, a CPU taken down and up, a suspend to RAM), `kernel-k1-boot-engine-android`, `kernel-android-boot-{engine,ptrace,seccomp,freestanding}`, `kernel-android-boot-engine-binder-misc` (integration, Linux aarch64; `freestanding`: the freestanding image run by `van-kernel` with 16 KiB host pages, after `van-kernel-table-test` found every unusable bridge table refused (with a window at 2^41 and one at `0x70_0000_0000`, an iPhone's), each boot with the kernel's host-page emulation (on several vCPUs in the common suite also `host_page_smp_selftest`, and there the deadline of a TLB flush's wait for user accesses, `uaccess_wait_selftest`) and interrupt polling (`irq_poll_selftest`) self-tests, no refused window call and at most 10000 maps and unmaps; its format, and that every load and store in it is one the emulation decodes, checked by `check-freestanding.py --tools` at every build) | `VAN_KERNEL_WORK`: the boot test's own work directory; `VAN_HARNESS_ANDROID_SYSROOT` (an API 37 root from `make_android_sysroot.py`) for the Android boots |
| runtime | `runtime-kernel-image` (unit: the freestanding image's format on synthetic images), `runtime-kernel-host`, `runtime-kernel-host-16k` (unit, Linux: the freestanding kernel's host on a stand-in image, with the 16 KiB host-page refusals and their count, the vCPU's identity stored late by `pthread_create()`), `runtime-kernel-host-stall` (unit, Linux: the stall watchdog reports a loop that never takes interrupts, sampled in that loop; before that the fatal fault of a host thread, of a thread a runtime thread started (a renderer's), and of the thread that runs the kernel, started with every signal blocked, at the run's end, is reported before the process dies), `runtime-kernel-host-release` (unit, Linux; `runtime-kernel-host-darwin-image-release`, integration, macOS: a run that wrote half of its RAM leaves the process's resident memory, the footprint on macOS, as it was; six runs in the process of 64, 64, 48, 64, 96 and 64 MiB of RAM, a window reserved for the first and the fifth only, as a window whose reservation holds a later run's layout is kept, also for more RAM than the run before), `runtime-kernel-host-stop` (unit, Linux; `runtime-kernel-host-darwin-image-stop`, integration, macOS: runs on 4 and then 2 vCPUs ended by a stop request while one vCPU holds a lock across its stop points and others spin for it and for an answer without a bridge call, and another thread reads the host's statistics: each ends within 5 s, its RAM given back (of 128 MiB written, at most a quarter stays resident), and a run of the smp checks follows), `runtime-kernel-host-stuck` (unit, Linux; `runtime-kernel-host-darwin-image-stuck`, integration, macOS: a run on 2 vCPUs that never reach a stop point fails 30-34 s after the stop request, `van_kernel_host_running()` stays 1, the run's log sink still gets the lines of the vCPU that still runs, and the process runs no kernel again), `runtime-kernel-host-smp` (unit, Linux: four vCPUs on their carriers, kernel bits and kicks between them, a timer each, TLB shootdowns while another vCPU runs guest code on the engine and a third one, after each shootdown, loads in the same address space and then runs another, so its bank of the first is kept at the next shootdown, three runs in the process whose mapped memory grows by less than 1 MiB after the first (each vCPU's stacks kept for later runs; not checked under ThreadSanitizer); `runtime-kernel-host`, `-16k`, `-stall`, `-release`, `-stop`, `-stuck` and `-smp` also under ThreadSanitizer on the build server, `CC=clang-18 CXX=clang++-18`, `CMAKE_CXX_FLAGS` and `CMAKE_EXE_LINKER_FLAGS` `-fsanitize=thread` (not `CMAKE_C_FLAGS`: the stand-in image stays freestanding)), `runtime-host-lifecycle` (unit: the guest's clock across suspensions and the host system's sleep, on synthetic and the platform's clocks, the timer armed again from its callback, the vCPU hints' QoS classes, the default vCPUs of a host's cores, the working set file), `runtime-kernel-host-darwin` (unit, macOS: the Darwin host's pieces: kernel package alias, window, RAM views, timer, idle wait, fault frame, a file in a host window, RAM faulted in ahead, QoS classes), `runtime-kernel-host-darwin-image`, `runtime-kernel-host-darwin-image-stall`, `runtime-kernel-host-darwin-image-smp` (integration, macOS: the whole host on the Linux-built stand-in image), `runtime-vm-darwin-image-mask`, `runtime-vm-darwin-image-stuck` (integration, macOS: the in-process guest of `van/vm.h` on that image: the state callbacks of the process's first boot thread, before and after its run, with the synchronous fault signals unblocked; a stop of the stuck mode's run that gives up 30-34 s on, `FAILED`, and the lines of the vCPU that still runs in `kernel.log` after the stop and after `van_vm_destroy()`, none in a file opened after the stop), `runtime-config` (unit: the option file, boot.json, the second console's and the sound and Wi-Fi switches and the console port tokens, an instance's boot planned, the kernel's command line with quoted words and paths with spaces), `runtime-net-slirp` (unit, offline: the slirp network's DHCP, ARP, ICMP echo, DNS from the host's resolver, UDP and TCP through 10.0.2.2 to the host's loopback, bursts of 200 datagrams with no wait over 250 ms, a refused host port, the `net.backend` option; also under ASan and ThreadSanitizer on the build server, `CMAKE_C_FLAGS` too: libslirp is C), `runtime-slirp-fetch` (tooling: `third_party/libslirp/fetch.sh` with a stub `curl`), `runtime-board` (unit: the board on fake RAM, its second console, named ports' endpoints (stopped after the runtime's workers) and their sinks driven by a guest), `runtime-android` (unit: the Android extension with a stand-in renderer; renderer threads block the kernel's signals, not SIGSEGV where the host reports faults; DMA hook bounds; the warning for a bootconfig that names the guest's Vulkan driver while the renderer's Vulkan is off, and the renderer's Vulkan from the overrides and the environment alone; an embedder's `van_vm_host` through the guest's pipes: its cameras listed, started only at a listed size, refused and fed from the latest-frame buffer, the sensor mask the stock set and the host's with only the host's sensors forwarded and an uncalibrated twin's clients as its calibrated sensor's, location, the fingerprint, the battery, everything still on called off once at the run's end, a bad host refused, and a balanced off that gives up within 2 s while another thread holds the pipe lock, the Bluetooth controller on the console port `bluetooth` (not where the option file gives the port a sink or the board has none) and its counts at the run's end; also under ThreadSanitizer on the build server); `runtime-vm-host` (unit: `van_vm_host` copied by its size and version and each bad value refused, the sensors the guest's HAL lacks among them, the host sensor of each guest sensor, a camera's listed sizes, the battery as the board shows it, the fix and sensor checks, a camera's latest-frame buffer with its new frames counted, also from two threads), `runtime-audio-ring` (unit: the host's audio rings, their streams' generations, listener and balanced off, both sides on threads of their own); both also under ThreadSanitizer on the build server; `runtime-bridges-check` (tooling: the bridges boot test's checks on synthetic captures of the guest's tools, each also failing); `runtime-android-bridges-freestanding-smp` (integration, Linux aarch64, `runtime/tests/android-bridges-test.sh`: the freestanding image on 4 vCPUs in the iPhone's low window, SELinux enforcing, the app's defaults, booted by `van-run-bridges`, a synthetic host: Bluetooth on after boot through the runtime's controller, each step of the adapter's start within the stack's limit (4 s; the least margin printed), a discovery that runs to its end, and 5 minutes after boot completion still on with the same HAL and app and no Bluetooth crash, restart or dialog; the camera through the ranchu provider in Camera2's preview (every colour bar within 3, at least 20 frames a second, at least 20 of the host's frames a second read new) and a full-range photo with the fix as its EXIF position, the four motion sensors' host values at a guest probe built against the guest's own libraries and in `dumpsys sensorservice`, the fix through the GNSS HAL in `dumpsys location`, `dumpsys battery` following the host's steps, no tombstone, ANR, dialog, restart loop, bug report or process busy for more than half a vCPU (30 s from 90 s after boot completion) but the listed known ones, the camera and location turned off at the run's end of a stop request, nothing left on); `runtime-scripts` (tooling: `run-android.sh` with a stand-in kernel); `runtime-boot-test-script` (tooling, aarch64 Linux with Mesa or arm64 macOS: `android-boot-test.sh --kernel --launcher` with stand-ins: an unresponsive guest fails at once, and so does a kernel that exits before boot completion, `--host-page` passed on, a left-behind kernel process stopped); `runtime-suspension-check` (tooling: the log checks of `android-boot-test.sh --suspend` on synthetic logs: only the lines since the stop count, another process's ANR is information, the system process's fails); `runtime-board-boot-{engine,ptrace,seccomp,freestanding,freestanding-smp}` (integration, Linux aarch64, `kernel/tests/run-boot-test.sh --suite board`, the stock board's second console included: the test extension's echo endpoints on `bluetooth` (vport8p3) and `modem` (vport9p1), hvc2 read and discarded; `-smp`: 4 vCPUs, every file of a run, the option file on the kernel's command line among them, in a directory with spaces in its path); `runtime-android-boot-darwin`, `runtime-android-boot-darwin-smp` (integration, macOS: the freestanding image packaged, booted by `van-run` with the renderer on ANGLE Metal, the read-only disks in host windows, the same acceptance as below; `-smp` on 4 vCPUs); `runtime-android-suspend-darwin` (integration, macOS: that boot on 4 vCPUs, then the kernel process stopped for 10 minutes: no watchdog reset, no ANR of the system process, the same system_server, the guest's clocks as after a suspend to RAM); `runtime-vm-input` (unit: the in-process guest's touch units, US-layout keys and text plan, the turns of its clip after a paste); `runtime-vm-darwin` (integration, macOS: the image booted in-process through `van/vm.h` with a headless present sink: the surface equal to the readback, frames only after SurfaceFlinger presented, a tap and KEY_HOME in getevent and the dispatcher, every key character of the US layout typed at once without an input buffer overrun, typed and pasted CJK text in the Settings search field, the clipboard both ways, the guest's copy again after a host text and a paste of that copy (a host text right after it waits for its clip), the probe's synthetic `van_vm_host` (`--host`: its camera listed by the ranchu provider, its acceleration in the guest's sensor events, the battery, every host callback off before `REBOOTING` and `STOPPED`), an in-process reboot, a stop that gives the guest's RAM back (the lowest footprint of the 30 s after it) and a start again, the instance and its logs in a directory with spaces in its path, as an application's "Application Support"); `runtime-vm-test-script` (tooling: that test's frame windows, the display-off fallback included, its reading of the search field, its retry rule, its footprint after a stop and its check of the host callbacks' offs, on stand-ins); `runtime-android-boot-{engine,ptrace,freestanding,freestanding-smp}` (integration, Linux aarch64, `runtime/tests/android-boot-test.sh`: API 37.0 to `sys.boot_completed` with SELinux enforcing, the launcher drawn, `screencap -p` equal to the renderer's readback, taken while no guest bug report runs; the webview stage: `ro.hardware.vulkan` empty, Settings' licences (HTML Viewer's WebView) displayed within 20 s (a hang shows here at the default multiplier 20), no ANR of it in the 15 s after (a hang shows here only at a multiplier of 0 to 2), with `VAN_TEST_VKPROBE` the guest's `vkEnumerateInstanceVersion` within 1 s; `freestanding`: no refused window call and no stall report, every vCPU started; `freestanding-smp` on 4 vCPUs; a guest that stops answering adb fails as unresponsive) | `VAN_LIBSLIRP_SOURCE` (the tree of `third_party/libslirp/fetch.sh`; default its default destination; without it no slirp network and no `runtime-net-slirp`); `VAN_KERNEL_WORK`; `VAN_ANDROID_IMAGE` (an installed vanimg store directory) and `VAN_GFXSTREAM_PREFIX` for the Android boots; optional `VAN_TEST_VKPROBE` (`runtime/tests/guest/vkprobe.c` built with the NDK's `aarch64-linux-android30-clang`) for their webview stage; on macOS `VAN_KERNEL_IMAGE` (the freestanding ELF of common, android, board and freestanding fragments, from the build server), `VAN_GFXSTREAM_PREFIX` (with ANGLE, `gfx/scripts/build-gfxstream.sh --angle`) and `VAN_ANDROID_IMAGE`; `VAN_KERNEL_TEST_IMAGE` (`van_kernel_test_image` of a Linux build) |
| services | `services-*` unit tests, end-to-end through the vsock pipe host (also under ASan and TSan on the build server) | none |
| gfx | `gfx-services`, `gfx-frame-pacing` (unit); `gfx-source-pin`, `gfx-build-script`, `gfx-angle-script` (`build-angle.sh`'s tree digest check and notices, stub tools), `gfx-prefix-check` (the gfxstream and ANGLE patch ids and SDKs of a prefix) (tooling); protocol tests without a guest (integration, Linux aarch64 and macOS): `gfx-protocol` (renderControl handshake, color buffer clear and readback), `gfx-processes`, `gfx-teardown-open`, `gfx-teardown-racing-opens`, `gfx-environment`, `gfx-dma` (read color buffer DMA on guest memory in place), `gfx-dma-bounds`, `gfx-dma-buffers`, `gfx-sync-lifetime` (a fence the guest destroyed stays alive for the waits queued behind the sync thread's; `GLIBC_TUNABLES` without the heap's per-thread caches) | `VAN_GFXSTREAM_PREFIX`, built by `gfx/scripts/build-gfxstream.sh` for the platform's SDK with the checkout's patch set (`GFXSTREAM_SDK`, `GFXSTREAM_PATCHES` in its `build.env`; on macOS with ANGLE from `gfx/scripts/build-angle.sh`, `--angle`, with the checkout's `ANGLE_PATCHES` and its notices); `VAN_GFX_EXPECT_RENDERER` (`Metal Renderer` checks ANGLE's Metal backend) |
| app | `app-build-and-model-tests`, `app-simulator-tests`, `app-viewer-build` (integration, macOS), `app-key-table`, `app-notices` (the embedded binaries' notices, `scripts/notices.py`), `app-ui-results` (a UI-test result bundle's checks, `scripts/check-ui-results.py`, on made-up results: a skipped, failed or missing test, a missing attachment or the note of a check left out fails) (tooling) | Xcode 26.1+, xcodegen; the Simulator test needs the iOS platform (`xcodebuild -downloadPlatform iOS`) and is skipped (exit 2) without it; its guest UI test (`GuestUITests`: the boot, the launcher, the guest screen closed and opened again showing the last frame at once, the dialer from a tap, text and a Pinyin composition typed on the iOS keyboard) runs from `app/scripts/test.sh --simulator-only` with the Simulator's guest frameworks in the core and `VAN_UI_GUEST_IMAGE`, on a Simulator of its own whose keyboards it sets, one such run at a time for the user (`app/README.md`, The guest on the Simulator), and the run fails unless its result bundle shows it passed with the composition checked; not from CTest, whose `app-simulator-tests` runs without the guest whatever `VAN_UI_GUEST_IMAGE` and `VAN_SIMULATOR` the caller exported; `app-viewer-build` a build with `van_vm`, the kernel package and the renderer (`-DVAN_KERNEL_IMAGE`, `-DVAN_GFXSTREAM_PREFIX` with ANGLE), built first |

A test that needs a service only known at run time (the live repository, an
Xcode platform) is reported as skipped through `SKIP_RETURN_CODE`; everything
else is decided at configure time with `REQUIRES`.

The kernel boot test can also run directly on the build server:

```sh
tools/dev/dgx --sync 'kernel/tests/run-boot-test.sh --work ../kernel-test --refresh --runs 3'
tools/dev/dgx --sync 'kernel/tests/run-boot-test.sh --work ../kernel-test --refresh --runs 3 --suite android --android-sysroot ../harness-sysroot-37'
tools/dev/dgx --sync 'kernel/tests/run-boot-test.sh --work ../kernel-test --refresh --runs 3 --suite board --freestanding'
tools/dev/dgx --sync 'kernel/tests/run-boot-test.sh --work ../kernel-test --refresh --runs 3 --suite board --freestanding --vcpus 4 --low-window'
```

`--low-window` (also of `runtime/tests/android-boot-test.sh --kernel
--launcher`) places the kernel's window below 2^39 as on an iPhone (from
2^38 up, 1 GiB aligned; the guest's user address space ends at it) and
requires the host's report of it.

On an iPhone (macOS with a connected, unlocked device and a team in
`app/Config/Signing.local.xcconfig`; `tools/dev/ios-device` picks the
device and never prints its identifier), four scripted checks, not
registered with CTest (they need the device): `tools/spikes/darwin-m0/ios/build.sh
--run` (the M0 probes), `tools/spikes/ios-host-check/build.sh --run` (the
kernel host's checks of `runtime-kernel-host-darwin` and
`-darwin-image` in `VanHostCheck.framework`, and the kernel up to its
console's end: each step pass or FAIL in `steps.txt`, the kernel step's by
its console (Linux's banner, every vCPU brought up, the panic at mounting
root); both uninstall each app first, so its data container holds only
the run's logs, and fail when a step's log is missing or older than the
run, the host check also when a step did not pass), `app/scripts/install-device.sh --configuration Debug
--check-runtime` (the app's device build, its signature, the embedded
binaries' notices, and every embedded framework loaded on the device) and
`app/scripts/device-ui-test.sh <dir>` (`GuestUITests` on the device, after
`app/scripts/push-image.sh` put the image in the app's store: the stock
image boots in the app to Running, the launcher in a device screenshot, a
UIKit tap on the launcher's Phone icon and a screenshot after it;
`app/README.md`, The guest on the iPhone).

The application's own entry point is `app/scripts/test.sh` (`--no-simulator`,
`--simulator-only`, `VAN_APP_BUILD_DIR`); opt-in live download tests use
`TEST_RUNNER_VAN_APP_LIVE_REPOSITORY=<base>`.

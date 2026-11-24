# VanHostCheck: the kernel host on an iPhone (P2)

A small iOS application, never part of the shipping app, that runs the
kernel host's checks of the macOS tests on a device: the Darwin platform
piece by piece (`runtime-kernel-host-darwin`), the whole host on the
Linux-built stand-in image (`runtime-kernel-host-darwin-image`: alias,
window, RAM, timers, the idle wait, faults; its `smp` mode a vCPU carrier
per vCPU on 4 vCPUs, `release` and `stop` the RAM given back and a clean
stop), and the freestanding Android kernel up to its console's end (no
disks: it panics at mounting root). The checks are the same sources as the
macOS tests, in `VanHostCheck.framework` (`runtime/tests/host_check/`);
the application embeds it with the packages it runs, all signed by Xcode.

| Path | Contents |
|---|---|
| `project.yml` | xcodegen: `VanHostCheck` (no entitlements) and `VanHostCheckFull` (extended-virtual-addressing and increased-memory-limit) |
| `src/main.m` | the application: one check per launch, by its arguments; standard error to the console and `Documents/<check>.log` |
| `build.sh` | builds the frameworks of an iOS CMake tree, the apps (fresh derived data, signature verified), and with `--run` installs and runs them (`tools/dev/ios-device`) |

## Run

```sh
# the stand-in image (runtime-kernel-host's) and the kernel, on the build server
tools/dev/dgx --sync 'cmake --preset host -B ../hc -DCMAKE_BUILD_TYPE=Release \
    -DVAN_ENABLE="engine;devices;runtime" && cmake --build ../hc --target van_kernel_test_image'
# (the kernel: kernel/README.md, The freestanding image; copy both to the Mac)
cmake --preset ios-device -B .build/ios-device -DVAN_ENABLE="engine;images;devices;services;gfx;runtime" \
    -DVAN_KERNEL_TEST_IMAGE=<van_kernel_test_image> -DVAN_KERNEL_IMAGE=<kernel ELF>
tools/spikes/ios-host-check/build.sh --build .build/ios-device --out .build/host-check --run \
    [--apps VanHostCheckFull] [--plan 'darwin image smp release stop kernel'] \
    [--no-get-task-allow] [--bundle-id <id>]
```

`--out` may be any directory, in the checkout or outside it: `build.sh`
copies `project.yml` there and generates the project beside it.

`--no-get-task-allow` signs the apps again without `get-task-allow`, as a
distribution build is signed (`tools/spikes/darwin-m0`, Run).

Signing comes from `app/Config/Signing.local.xcconfig`; `VanHostCheckFull`
needs a provisioning profile of the team with both entitlements for its
bundle id (`-allowProvisioningUpdates` makes one when Xcode has the team's
account and can use it: not while the Mac is locked). `--bundle-id` builds
the one app of `--apps` under another bundle id, one the team already has
such a profile for (`<VAN_BUNDLE_ID>.m0spike.full` once
`tools/spikes/darwin-m0` built `M0SpikeFull`); that app is replaced on
the device. Results go to `<out>/results/<app>/` (`<step>.console`, the
app's `Documents/<check>.log`). Each app is uninstalled before it is
installed, so its data container holds only the run's logs; `logs.txt`
lists each step's log as fresh, missing or stale (`tools/dev/ios-device
pull-logs`), what the run did not write goes to `stale/`, and a missing or
stale log makes `build.sh` exit 1. `steps.txt` gives each step pass or
FAIL: a check by its report's `host-check: exit 0`, the kernel step by its
console (Linux's banner, `smp: Brought up 1 node, 4 CPUs` and the panic at
mounting root, after which the kernel's fatal end ends the run: `host-check:
kernel result -1: the kernel panicked: VFS: Unable to mount root fs ...`);
a step that did not pass makes `build.sh` exit 1.

## Results (iPhone 17 Pro Max, iOS 27.2)

Both apps build, pass `codesign --verify --deep --strict`, install and pass
every step of `darwin image smp release stop kernel`, signed with a
development certificate and get-task-allow; `VanHostCheckFull` (both
entitlements, built with `--bundle-id <VAN_BUNDLE_ID>.m0spike.full` while
Xcode could not make a profile for its own bundle id) four times, once
re-signed without get-task-allow (`--no-get-task-allow`), `VanHostCheck`
twice, all with the same results; the last run of each app was built with
`--out` outside the checkout. A value below is the range over the six
runs; `release` and the window of the smp checks after `stop` are those
of the last two (the four before ran an older `release` of two 64 MiB
runs and placed those smp checks in a new window: a window was then kept
only for the same layout):

- `darwin`: every check of `runtime-kernel-host-darwin`; the window at
  `0x70_0000_0000` (the search from 1 TiB fails, the one from 2^38 finds
  the top of the task's range: `tools/spikes/darwin-m0`), the user address
  space ending there, and the iPhone's placement again at
  `0x70_4000_0000`.
- `image`: the whole host on the stand-in image in a window at
  `0x70_0000_0000`, its four 16 KiB refusals counted (checks `0xc3`).
- `smp`: three runs in the process on 4 vCPUs, each with its 4 carriers,
  200 TLB shootdowns (200 engine runs stopped), checks `0xff`, no stall;
  the reused window keeps the text's alias (iOS refuses to replace an
  executable mapping, `KERN_PROTECTION_FAILURE`).
- `release`: five runs in the process, of 64, 64, 48, 96 and 64 MiB of
  RAM, each writing half of it; resident memory 12081-12321 KiB after
  each (7361-7441 KiB before the first); a window reserved for the first
  (`0x70_0000_0000`, 128 MiB) and the fourth (`0x70_4000_0000`, 160 MiB,
  which the first's does not hold) only, the others run in the window
  before them. Since these runs the check also runs 64 MiB again after
  the 48 MiB run (six runs, the fourth in the first window), not yet on
  an iPhone.
- `stop`: runs on 4 and 2 vCPUs ended 97-108 ms after the stop request
  (result 257), every vCPU started, then the smp checks in the same
  window at `0x70_0000_0000`.
- `kernel`: `VanKernel.framework` with `mem=512M console=hvc0` on 4 vCPUs in
  a 4608 MiB window at `0x70_0000_0000`: `Linux version 6.18.64
  (kernel@virtualandroidnext) ... #1 SMP`, `smp: Brought up 1 node, 4
  CPUs`, `Memory: 494484K/524288K available`, the drivers' lines, and
  without disks `VFS: Cannot open root device "98:0"` and `Kernel panic -
  not syncing: VFS: Unable to mount root fs on unknown-block(98,0)` at
  0.09-0.11 s of uptime; the host's fatal end then ends the process.

Without the entitlements (`VanHostCheck`) the same steps pass the same way:
the 6 GiB from `0x70_0000_0000` to the end of its address space hold these
windows (the kernel's 4608 MiB too), not an Android instance's (about 10
GiB).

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
    [--no-get-task-allow]
```

`--no-get-task-allow` signs the apps again without `get-task-allow`, as a
distribution build is signed (`tools/spikes/darwin-m0`, Run).

Signing comes from `app/Config/Signing.local.xcconfig`; `VanHostCheckFull`
needs a provisioning profile of the team with both entitlements for its
bundle id (`-allowProvisioningUpdates` makes one when Xcode has the team's
account). Results go to `<out>/results/<app>/` (`<step>.console`, the
app's `Documents/<check>.log`). Each app is uninstalled before it is
installed, so its data container holds only the run's logs; `logs.txt`
lists each step's log as fresh, missing or stale (`tools/dev/ios-device
pull-logs`), what the run did not write goes to `stale/`, and a missing or
stale log makes `build.sh` exit 1.

## Results (iPhone 17 Pro Max, iOS 27.2)

`VanHostCheck` (no entitlements) builds, passes `codesign --verify --deep
--strict`, installs and runs. The task's address space ends at
`0x71_8000_0000` (`tools/spikes/darwin-m0`), below the window's floor of
2^39, so the window cannot be reserved ("(os/kern) no space available").
`darwin` then runs its other checks on a reservation below 2^39, and all of
them pass on the iPhone: `VanKernelTestText.framework` found by its
anchor, its alias run and `r-x` for current and maximum protection, never
writable; RAM's memory entry, a second and a read-only view, protection,
unmapping to the reservation, a 4 KiB offset refused, a discard reading
zero in every view; the clocks, the kqueue timer and the
`os_sync_wait_on_address` idle wait; the fault frame; RAM faulted in
ahead; the QoS classes; errno, entropy, the executable's path and the
stack guard. Three checks fail, all of the window's place: the
reservation from 2^39, the window's address, and the file window, which
the platform reserves from 1 TiB up (its mapping is not tried). `image`,
`smp`, `release`, `stop` and `kernel` fail at the reservation.
Signed without get-task-allow (`--no-get-task-allow`), `darwin`, `image`
and `kernel` give the same results. `VanHostCheckFull` was not built:
Xcode had no account of the team, and no profile of the team carries
extended-virtual-addressing for its bundle id.

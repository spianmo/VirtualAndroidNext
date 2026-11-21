# runtime

The host side of the User-Mode Linux kernel. The Linux-host kernel
(`CONFIG_UML_VAN_HOST`, `kernel/config/board.fragment`) links
`libvan_runtime.a` and `libvan_devices.a` into its host bundle and calls the
C ABI of [`include/van/um_host.h`](include/van/um_host.h) on its host thread.
The freestanding kernel (`kernel/config/freestanding.fragment`) links
nothing: the runtime loads its image and runs it in its own process, behind
the bridge table of [`include/van/kernel_bridge.h`](include/van/kernel_bridge.h)
(see The freestanding kernel). The runtime owns the ranchu board of
`devices/` (models, device tree, MMIO windows, interrupt lines), the
backends (disk files, console sinks, the adb forward), the device-memory
area and the device worker threads. It never calls kernel code, except the
callbacks the freestanding kernel registers (the engine's page provider,
the fault hook).

| Path | Contents |
|---|---|
| `include/van/um_host.h` | the C ABI the kernel calls (`VAN_UM_HOST_ABI_VERSION`) |
| `include/van/kernel_bridge.h` | the freestanding kernel's bridge table (`VAN_BRIDGE_ABI_VERSION`), shared with the kernel |
| `include/van/kernel_host.h` | the C ABI of the freestanding kernel's host (`van_kernel_host_run()`) |
| `include/van/runtime/runtime.h` | `Runtime`, extensions, `start_host_thread()` |
| `include/van/runtime/config.h` | the option file and boot.json |
| `include/van/runtime/device_memory.h` | device memory (the goldfish_address_space area) |
| `src/` | the implementation; `host_io.*` holds console sinks, stdin and the adb forward; `kernel_image.*` the freestanding image's format, `kernel_host.cpp` its host (the part every platform shares), `kernel_host_platform.h` what differs, `kernel_host_linux.cpp` the Linux platform, `call_on_stack.S` the stack switch, `van_kernel_main.cpp` the launcher |
| `tests/` | unit tests (`runtime-config`, `runtime-board`, `runtime-android`), the launcher's tooling test (`runtime-scripts`), the test extension and the Android extension's stand-in renderer |

## Option file (`vanrt=<path>`)

`key = value` lines; `#` starts a comment line; every key at most once;
`format = 1` is required. boot.json (`boot_json = <path>`, written by
`vanimg prepare`, format 1 or 2) applies first, then the file's own keys.
Besides the board, `Config` keeps boot.json's `androidboot` and
`qemud_props` and, from format 2, its `display`, for extensions.

| Key | Value |
|---|---|
| `boot_json` | path of an instance's boot.json; absent: a test board |
| `api_level` | 21..99: the stock device set and console ports |
| `devices` | `none` or words of `rng net battery sync pipe address_space rtc vsock console touchscreen keyboard` |
| `touchscreens` | 0..11 |
| `disk.vda`..`disk.vde` | a disk image path, or `none`; `disk.<slot>.read_only` a boolean |
| `dt_fstab.<partition>.<property>` | `/firmware/android/fstab` properties, in order |
| `vsock.guest_cid` | 3..2^32-1 (default 77) |
| `console.<port>` | `null`, `stdout`, `stderr`, `file:<path>` (truncated when the runtime starts) or `append:<path>` (kept across the kernel's re-execution on a guest reboot) for a console port (`hvc0`, `hvc1`, ...); default hvc0 to stdout, others dropped |
| `console.input` | `stdin` (copied to hvc0) or `none` |
| `adb.forward` | `<IPv4 or localhost>:<port>` or `none`; port 0 picks a free port |
| `log` | `null`, `stdout`, `stderr` (default), `file:<path>` or `append:<path>` (both append) |
| `log.level` | `info` or `debug` |
| `battery.capacity`, `battery.ac` | 0..100; `online` or `offline` |
| `extensions` | names of extensions linked into the build |
| `ext.<name>.<key>` | an extension's option |

Log lines start with `van-rt: `. With `adb.forward` the runtime logs exactly
one line `van-rt: adb: listening on <address>:<port> -> guest vsock port
<n>` with the port it got (the board boot test reads it).

## Lifecycle, threads and signals

- `van_um_host_init()` (in `setup_arch()`, before the kernel's allocator):
  reads the option file, registers RAM (guest-physical 0 is the kernel's
  physmem) with the models, builds the board and its device tree, opens the
  backends, runs the extensions' `init`. No thread starts.
- `van_um_host_start()` (core_initcall, before drivers probe): starts the
  two device loops (`van-virtio`: the transports' queue work; `van-devices`:
  the models' scheduler and executor), the adb forward, the stdin pump and
  the extensions' `start`.
- `van_um_host_stop()` (the kernel's exit path; idempotent): extensions'
  `stop`, forwards, the loops, then the board, then disk flushes.
- Every runtime thread runs with every signal blocked
  (`start_host_thread()`): the kernel's host signals reach only its own
  thread.
- The ABI's functions run on the kernel's thread with its signals
  disabled; `init`, `start`, `stop` and the register reads and writes run
  on a 1 MiB host stack of the kernel's shim (`van-host.c`), not on the
  task's 16 KiB kernel stack. None waits for the guest. A host API that waits for the guest
  (`GoldfishSync::create_timeline()`, `create_fence()`) runs on a thread of
  its own, never on a vCPU and never on `Runtime::loop()`, whose timers the
  guest's reply may need.

## Interrupts (`van,uml-intc`)

The board's `IrqController` holds the lines; the kernel's irqchip
(`arch/um/drivers/van_intc.c`) masks, unmasks, acks and retriggers them
through the ABI. A line that becomes pending while unmasked kicks: one byte
into a non-blocking pipe whose read end (`van_um_host_irq_fd()`) is the
kernel's SIGIO interrupt source, at most one byte per batch (a flag). The
kernel's handler calls `van_um_host_irq_drain()`, which empties the pipe and
then clears the flag, and then scans the pending lines. A kick before the
clear finds the flag set and needs no byte: the scan that follows sees its
line. A kick after the clear writes a byte the next interrupt takes.
Unmasking a line that is still pending kicks again.

## Device memory

The goldfish_address_space area (`0x8_0000_0000`, 8 GiB) is mirrored by an
arena: area offset N is arena offset N. On Linux the arena is a memfd, so
UML's ptrace and seccomp modes map blocks into the userspace processes from
the file; the engine reads them at the arena's address. The model's blocks
(allocator blocks and the shared-slots sub-device's shared blocks) are
arena memory, and the renderer reads and writes them at the same host
address through the model (`host_range()`, its DMA hook, bounded by the one
allocation behind an access): one host page behind every view, nothing
copied.

- A block reads as zero when it is mapped: its pages are returned to the
  system (`FALLOC_FL_PUNCH_HOLE`, elsewhere a fresh anonymous mapping) when
  it is mapped and again when it is unmapped. `discard()` does the same for
  part of a block (a shared slot when it is allocated and when it is
  freed; elsewhere it writes zeros).
- `van_um_host_devmem_lookup()` of a page that no block backs: prot 0, no
  host address, and on Linux the fault backing as its file: an empty memfd
  sealed against growing, so every access through a mapping of it is
  SIGBUS. The engine faults on prot 0 itself; the other modes map the fault
  backing, so the guest sees SIGBUS in every mode.
- `van_um_host_devmem_generation()` increases on every map and unmap. The
  kernel drops what it cached before userspace runs again: the engine's
  TLB, and in the ptrace and seccomp modes the host mappings of every
  device-memory page table entry of the mm, mapped again through lookup
  (gralloc maps a block before the host backs it, so a mapping made then is
  the fault backing).
- `van_um_host_devmem_fds()` lists the arena and the fault backing; the
  ptrace-mode stubs inherit them.
- Host memory that is not the arena's (`add_external()`: the model's
  renderer memory, `map_user_memory()`) has no file: its lookup gives the
  fault backing as its file, so the ptrace and seccomp modes see `SIGBUS`
  there and only the engine maps it. Engine mode reports each run of
  userspace (`van_um_host_devmem_enter()` before it, which returns the
  generation the run sees, `van_um_host_devmem_leave()` after it);
  `remove_external()` returns only once no run that started before the
  removal is in progress (bounded: 2 s, then it logs), so the owner may free
  the memory after it. The arena needs no wait: a stale view of a block
  reads zero.

## Extensions

`Extension {name, init, start, stop}`: the build links a list
(`van_runtime_extensions()`, weak and empty in the runtime), the option
file's `extensions` enables them by name. `van_runtime_test_extension`
(`tests/extension/`) is the board boot test's: pipe services `echo` and
`k4ctl` on the goldfish pipe and on vsock port 5000 (host actions and
observations, among them device memory: a pattern both ways, a host
thread that answers a word the guest stores, the model's slot counts, and
host memory of its own shown as a renderer's), and a goldfish_sync
host-wait handler. Only test kernels link it (`kernel/scripts/build.sh
--test-extension`).

## Android extension (`extensions = android`)

`van_runtime_android` (`android/android_extension.cpp`) gives a stock image
the host side the board's models do not: it installs the AndroidPipe
services of `services/` (`qemud`, `QemuMiscPipe`, `clipboard`,
`multidisplay`) on the pipe core at `init`, with the boot properties of
`services` followed by boot.json's `qemud_props` and the display density,
and at `start` loads the host renderer of `gfx/` (`libvan_gfx.so`) with
`dlopen()`, registers its graphics pipes and wires goldfish_sync and
goldfish_address_space to it: DMA (`dma_host_addr` = the model's
`host_range()`: an access reaches only the allocation it starts in), the
shared-slots allocator (`shared_slots`, so the
renderer offers read color buffer DMA, which mapper.ranchu needs for CPU
reads of GPU buffers such as `screencap`, and gralloc allocates from
shared slots) and the renderer's own memory in the area
(`map_user_memory` = the model's). Options (`ext.android.<key>`):

| Key | Value |
|---|---|
| `gfx` | path of `libvan_gfx.so`; absent or `none`: no renderer (the guest's graphics pipes are refused, so SurfaceFlinger cannot start) |
| `gfx_features` | gfxstream feature overrides (`VanGfxConfig.feature_overrides`) |
| `gfx_log` | `error`, `warning` (default), `info` or `debug` |
| `screenshot`, `screenshot_period` | write the frame last posted on display 0 as a PNG to this path, checked every period (seconds, default 30) and written when it changed |
| `sensors_min_period` | fastest sensor report period in ms (default 10) |

The renderer is created and torn down on threads with every signal blocked
(`start_host_thread()`), so all of its threads block the kernel's host
signals, and every callback into it from the kernel's thread (pipe
callbacks, goldfish_sync's host-wait trigger) runs with every signal
blocked. The services' writes into the area (`address_space_write`,
camera frames) go through `host_range()` too. Before loading it the extension
puts the C library's `libm.so.6` into the global scope (llvmpipe's JIT
resolves the math functions of shaders with `dlsym(RTLD_DEFAULT)`). The
renderer needs a dynamically linked kernel (`kernel/config/renderer.fragment`).
The runtime log has `android: renderer <GL_RENDERER> ..., read color buffer
DMA on|off` once it runs and `android: guest boot completed` when
`QemuMiscPipe` reports it. `gfx_features=HasSharedSlotsHostMemoryAllocator:disabled`
turns read color buffer DMA off (gralloc then uses the host-memory
allocator, and `screencap` aborts in mapper.ranchu). The
services are not destroyed at stop (the board may still hold guest pipes);
the process exits after it.

## Running Android

On the build server (aarch64 Linux): build the kernel with the board, the
Android extension and the dynamic link, the renderer, and `vanimg`, then
install and prepare an image:

```sh
kernel/scripts/build.sh --src <work>/kernel-src --out <work>/kernel-build/android-run \
    --fragment kernel/config/common.fragment --fragment kernel/config/android.fragment \
    --fragment kernel/config/board.fragment --fragment kernel/config/renderer.fragment \
    --android-extension
cmake --preset host -B <build> -DVAN_GFXSTREAM_PREFIX=<gfxstream prefix> \
    -DVAN_ENABLE="images;devices;services;gfx;runtime" && cmake --build <build>
<build>/images/vanimg install arm64-v8a-37.0_r06.zip --store <store> --sha1 <index SHA-1>
<build>/images/vanimg prepare <store>/android-37.0_default_arm64-v8a-r6 --out <vm> \
    --skin 720x1280 --no-boot-anim --hw-timeout-multiplier 20 [--selinux permissive]
__EGL_VENDOR_LIBRARY_FILENAMES=/usr/share/glvnd/egl_vendor.d/50_mesa.json \
runtime/scripts/run-android.sh --kernel <work>/kernel-build/android-run/linux --vm <vm> \
    --logs <logs> --mode ptrace|engine --timeout <s> --extensions android \
    --ext android.gfx=<build>/gfx/libvan_gfx.so --ext android.gfx_features=HostComposition:disabled \
    --ext android.screenshot=<logs>/screen.png
runtime/scripts/adb.py --runtime-log <logs>/runtime.log wait-boot --timeout <s>
runtime/scripts/adb.py --runtime-log <logs>/runtime.log shell 'getprop sys.boot_completed'
```

- `run-android.sh` writes `<logs>/vanrt.conf` from the instance's
  boot.json (RAM, command line, initrd with its bootconfig) and runs
  `linux initrd=<vm>/initrd.img umlmode=<mode> mem=<ram>M vanrt=... console=hvc0
  <boot.json command line>` under `timeout`, with its physical memory and
  umid directory in `<logs>/scratch` (removed afterwards). Logs, appended
  across the kernel's re-execution on a guest reboot: `console.log` (hvc0:
  the kernel log and init's console), `logcat.log` (hvc1, the image's
  logcat port at `androidboot.logcat`'s filter), `runtime.log`, `kernel.log`
  (the kernel's stderr console). It stops the kernel after `--max-reboots`
  guest reboots (default 0) and then exits 3; otherwise it exits with the
  kernel's status (124: the timeout). SIGTERM, SIGINT or SIGHUP to the
  script stop the kernel (SIGTERM, then `timeout`'s SIGKILL 30 s later),
  remove `<logs>/scratch` and exit 128 + the signal.
- The freestanding kernel: build it with `freestanding.fragment` in place
  of `renderer.fragment` (and `--android-extension`, which builds
  `van-kernel` with the Android extension beside it) and pass
  `--launcher <out>/van-kernel [--host-page 16384]`; the script then runs
  `van-kernel --host-page <n> <image> ...` without the host-file console
  arguments (engine mode only), and `kernel.log` is the kernel's hostlog
  console.
- Host composition is turned off (`HostComposition:disabled`): the
  standalone gfxstream build composes HWC's layers without posting the
  result, so neither the readback (`screenshot`, `van_gfx_read_screen()`)
  nor `present` would see a frame; without it the composer posts
  SurfaceFlinger's client target with `rcFBPost`.
- The renderer's EGL driver is chosen by glvnd: Mesa's llvmpipe with
  `__EGL_VENDOR_LIBRARY_FILENAMES` as above (CPU, deterministic), otherwise
  the first vendor (the NVIDIA EGL device on the build server).
- `adb.py` speaks the adb protocol on the forwarded port itself (the image
  sets `ro.adb.secure=0`; no Android SDK on the server) and takes the port
  from the runtime's `adb: listening on` line.
- The kernel's console (`console=hvc0`) is the image's `/dev/console`; a
  debuggable image starts its console shell there, which `--stdin` feeds
  from the script's stdin (a pipe or a file: the kernel runs in a process
  group of its own, so a terminal would stop it).

## The freestanding kernel (`van-kernel`)

```sh
van-kernel [--host-page N] [--vmalloc-mib N] <image> [kernel arguments...]
```

`van_kernel_host_run()` (`include/van/kernel_host.h`; Linux so far, Darwin
in P1) runs a freestanding kernel image once in this process and returns
its halt status, or 256 when the guest asks for a reboot; the launcher
(`van-kernel`, with the Android extension when `services/` is built;
`van-kernel-test`, with the test extension, a test target) then executes
itself again with the same arguments, as the Linux-host kernel does. The
kernel arguments are the command line (`mem=`, `initrd=`, `vanrt=` and the
rest as for the Linux-host kernel, without its host-file options).

- Image: `src/kernel_image.*` checks the format (`kernel/README.md`, The
  freestanding image) for the host page size and gives the plan: the
  read-only part `[0, mem_start)` is mapped in place from the image file's
  same bytes (so every read-only segment lies at its address in the file,
  and no writable segment's bytes lie there), the writable segments are
  copied into RAM at their link addresses and the `R_AARCH64_RELATIVE`
  relocations of `DT_RELA` applied there (an image with any other
  relocation table, initializers or a dynamic tag the loader does not know
  is refused); the image's `VAN_BRIDGE_NOTE_ABI` note must name this
  host's `VAN_BRIDGE_ABI_VERSION`.
- Window: reserved once (`PROT_NONE`) from 1 TiB up, never below 2^39 (the
  end of the kernel's user address space): `[0, mem_start)` the text,
  mapped read-only and executable from the image file; `[mem_start,
  ram_end)` RAM, one shared memory file (memfd) mapped writable; RAM's size
  is `mem=` (64 MiB without it) rounded up to the host page;
  `[ram_end, end)` the kernel's virtual area (`--vmalloc-mib`, default
  4096), reserved until the kernel maps RAM there.
- Host pages: every window call (`mem_map`, `mem_unmap`, `mem_protect`,
  `mem_discard`) needs host-page aligned addresses, offsets and lengths
  inside its range and is refused with `-EINVAL` otherwise; `--host-page
  16384` makes the Linux host enforce 16 KiB pages as an Apple host does
  (the default is the system's page). Kernel mappings are never executable.
  The host counts the window calls and the refusals
  (`van_kernel_host_get_stats()`), logs each of the first 16 refusals
  (`van-kernel: refused <call>(...)`) and, when the kernel returns, the
  totals (`van-kernel: window calls: N map, N unmap, N protect, N
  discard; N refused`); a kernel that keeps the bridge's rules makes no
  refused call.
- Threads: the kernel runs on a vCPU thread of its own (8 MiB stack) that
  blocks every signal but the synchronous fault signals; the engine runs on
  a 512 KiB stack and the device models' entry points (init, start, stop,
  register reads and writes) on a 1 MiB stack of the host's, switched to by
  `van_call_on_stack()`, never on a task's 16 KiB kernel stack. A timer
  thread and the device runtime's threads block every signal.
- Interrupts: the table's pending word. The timer thread sets the timer
  bit at the armed deadline (with the guest-code bit while the vCPU is in
  an engine run, so the tick counts as user time), the device runtime's
  kick (`Runtime::set_kick_handler()`, at most once until the kernel's
  drain) the device bit; each then wakes the vCPU: the engine's pending
  IRQ bit ends a run at the next block boundary, and a futex wakes its idle
  wait (which returns at once when a bit is set, and after a second at the
  latest). An engine run with a bit already set ends at once.
- Faults: a `SIGSEGV` or `SIGBUS` handler on the vCPU thread's signal stack
  passes a fault whose pc lies in the kernel's text to the kernel's fault
  hook (pc, the fault address, the ESR of the signal frame, sp, x0-x30,
  V0-V31, FPSR and FPCR) and resumes at the pc, sp, general registers and
  V registers it returns, the platform register left as the host's; any
  other fault takes the default action.
- The rest of the table: monotonic and real-time clocks, the log (standard
  error), entropy (`getrandom`), the engine (`engine/`), the device runtime
  (this directory's C ABI, in engine mode, with physical memory the
  window), `fatal` (the reason to the log, then `abort()`); `vcpu_start`
  answers `-ENOSYS` (one vCPU until S1).

## Build and test

```sh
cmake --preset host -B .build/runtime -DVAN_ENABLE="devices;images;runtime"
cmake --build .build/runtime
ctest --test-dir .build/runtime -L unit --output-on-failure
```

`runtime-kernel-image` checks the freestanding image's format on synthetic
images: what the loader accepts and refuses, and the placement with its
relocations. `runtime-kernel-host` and `runtime-kernel-host-16k` (Linux)
run the host on a stand-in image linked like the kernel
(`tests/kernel_host/`): its relocated data, RAM aliased into the virtual
area, mappings and protections at 4 KiB granularity accepted at a 4 KiB
host page and refused at 16 KiB, the timer ending the idle wait, a fault
in the virtual area passed to its hook and resumed, and the host's count
of window calls and refusals. `van-kernel-table-test` (a test target that
`kernel/scripts/build.sh --test-extension` installs beside the launcher
and `kernel/tests/run-boot-test.sh --freestanding` runs on the real image)
loads the image with a window from 2^41 and one below 2^39 and checks that
its entry point refuses (`-EPROTO`, no slot called) a table with another
magic, ABI version or size, no pending word, a host page that is not a
power of two or is larger than 16 KiB, RAM off host pages or empty, no
virtual area, a window that is not the image's, one beyond 2^48, and one
below 2^39. `runtime-config` checks the option file and boot.json; `runtime-board`
checks device memory (on Linux also a host process's mapping of a block the
host took back, and the fault backing; `discard()`; a removal of external
memory waiting for an engine run in progress), shared slots and renderer
memory through the board's bus (one host page for the model, device memory
and a host process's mapping), the board on fake RAM, the kick
against device threads that raise lines while the kernel's side drains, the
adb forward's port line, and the C ABI as the kernel calls it.
`runtime-android` runs the Android extension in a runtime on fake RAM with
a stand-in renderer (`tests/android/fake_gfx.cpp`): the renderer's
threads, at start and at teardown, block SIGALRM and SIGIO although the
calling thread does not, and its DMA hook answers only ranges inside one
shared slot (not into the adjacent slot, the free space or past the area).
`runtime-scripts` (tooling) runs `run-android.sh` with a stand-in kernel:
`--stdin` reaches the kernel, without it the kernel reads nothing, and a
signal to the script stops the kernel and removes the scratch files. The board
boot test (`runtime-board-boot-{engine,ptrace,seccomp}`;
`kernel/tests/run-boot-test.sh --suite board`) runs the kernel against the
runtime on an aarch64 Linux host with `VAN_KERNEL_WORK`
(`kernel/README.md`); `runtime-board-boot-freestanding` runs it on the
freestanding image with `van-kernel` and 16 KiB host pages. The Android
boot test (`runtime-android-boot-{engine,ptrace,freestanding}`,
`tests/android-boot-test.sh`; `--freestanding`: the freestanding image of
common, android, board and freestanding fragments with `van-kernel` and
`--host-page 16384`, through `run-android.sh --launcher`)
needs `VAN_KERNEL_WORK`, an installed image (`-DVAN_ANDROID_IMAGE=<store
directory of the image>`), `vanimg` and `libvan_gfx.so` in the same build,
and Mesa's EGL; it boots with SELinux enforcing and checks the acceptance
of Running Android, then `screencap -p` in the guest against the
renderer's readback of the same screen, pixel for pixel
(`tests/png-compare.py`; the screenshot period is 1 s, and a capture
that differs while the screen changed is taken again). The guest asks for
a bug report soon after boot (`UwbServiceCore`, when the UWB HAL keeps
timing out on this board), and `dumpstate` then redraws the status bar
and holds SurfaceFlinger for minutes: the screencap stage waits until no
bug report is requested or running before each capture and takes a
capture again that failed or differed while one began. With
`--freestanding` the host must have refused no window call.

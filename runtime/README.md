# runtime

The host side of the User-Mode Linux kernel's device bridge. The kernel
(`CONFIG_UML_VAN_HOST`, `kernel/config/board.fragment`) links
`libvan_runtime.a` and `libvan_devices.a` into its host bundle and calls the
C ABI of [`include/van/um_host.h`](include/van/um_host.h) on its host thread.
The runtime owns the ranchu board of `devices/` (models, device tree, MMIO
windows, interrupt lines), the backends (disk files, console sinks, the adb
forward), the device-memory area and the device worker threads. It never
calls kernel code.

| Path | Contents |
|---|---|
| `include/van/um_host.h` | the C ABI the kernel calls (`VAN_UM_HOST_ABI_VERSION`) |
| `include/van/runtime/runtime.h` | `Runtime`, extensions, `start_host_thread()` |
| `include/van/runtime/config.h` | the option file and boot.json |
| `include/van/runtime/device_memory.h` | device memory (the goldfish_address_space area) |
| `src/` | the implementation; `host_io.*` holds console sinks, stdin and the adb forward |
| `tests/` | unit tests (`runtime-config`, `runtime-board`) and the test extension |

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
  disabled. None waits for the guest. A host API that waits for the guest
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
the file; the engine reads them at the arena's address.

- A block reads as zero when it is mapped: its pages are returned to the
  system (`FALLOC_FL_PUNCH_HOLE`, elsewhere a fresh anonymous mapping) when
  it is mapped and again when it is unmapped.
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
- Host memory that is not the arena's (`add_external()`, a renderer's) has
  no file; the ptrace and seccomp modes cannot map it.

## Extensions

`Extension {name, init, start, stop}`: the build links a list
(`van_runtime_extensions()`, weak and empty in the runtime), the option
file's `extensions` enables them by name. `van_runtime_test_extension`
(`tests/extension/`) is the board boot test's: pipe services `echo` and
`k4ctl` on the goldfish pipe and on vsock port 5000, and a goldfish_sync
host-wait handler. Only test kernels link it (`kernel/scripts/build.sh
--test-extension`).

## Build and test

```sh
cmake --preset host -B .build/runtime -DVAN_ENABLE="devices;images;runtime"
cmake --build .build/runtime
ctest --test-dir .build/runtime -L unit --output-on-failure
```

`runtime-config` checks the option file and boot.json; `runtime-board`
checks device memory (on Linux also a host process's mapping of a block the
host took back, and the fault backing), the board on fake RAM, the kick
against device threads that raise lines while the kernel's side drains, the
adb forward's port line, and the C ABI as the kernel calls it. The board
boot test (`runtime-board-boot-{engine,ptrace,seccomp}`;
`kernel/tests/run-boot-test.sh --suite board`) runs the kernel against the
runtime on an aarch64 Linux host with `VAN_KERNEL_WORK`
(`kernel/README.md`).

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
| `include/van/kernel_host.h` | the C ABI of the freestanding kernel's host (`van_kernel_host_run()`, `van_kernel_host_request_stop()`) |
| `include/van/vm.h` | the in-process guest's C API (`libvan_vm`, The in-process guest; its host peripherals, Host bridges; its files, The guest's files; adb on the network) |
| `include/van/kernel_package.h` | a kernel package's section and anchor (Darwin hosts) |
| `include/van/runtime/runtime.h` | `Runtime`, extensions, `start_host_thread()` |
| `include/van/runtime/port_endpoint.h` | `PortEndpoint`, the host end of a named console port (Console ports) |
| `include/van/runtime/config.h` | the option file and boot.json |
| `include/van/runtime/device_memory.h` | device memory (the goldfish_address_space area) |
| `src/` | the implementation; `host_io.*` holds console sinks, stdin and the adb forward; `port_models.*` the console ports' model endpoints (the modem, the UWB controller); `working_set.*` the boot's working set; `kernel_image.*` the freestanding image's format, `kernel_host.cpp` its host (the part every platform shares), `guest_clock.h` the guest's clock, `vcpu_qos.h` the vCPU's scheduling class, `kernel_host_platform.h` what differs, `kernel_host_linux.cpp` and `kernel_host_darwin.cpp` the platforms, `kernel_package.S.in` a kernel package, `call_on_stack.S` the stack switch, `van_kernel_main.cpp` the launcher, `van_run_main.cpp` the instance launcher, `instance.*` an instance's boot (boot.json to the kernel's command line and the option file, the instance's lock, van-run's and the in-process guest's; `van_runtime_instance`, not in the Linux-host kernel's bundle, whose C++ runtime has no streams), `kernel_cmdline.*` the kernel's command line as Linux splits it (quoted words), `vm.cpp` the in-process guest, `native_*` its native code (Native code), `vm_files.cpp` its file API (The guest's files), `vm_input.*` its input mapping, `vm_host.*` its host peripherals' checks and the cameras' latest-frame buffer, `host_audio.*` the host's audio rings, `adb_auth.*` and `adb_network.*` adb on the network (adb's authentication, the listener), `van_vm.exp` its exported symbols, `net_slirp.*` the slirp network (virtio-net's and the Wi-Fi's), `slirp_glib/` the GLib shim libslirp builds against (`third_party/libslirp/README.md`) |
| `android/` | the Android extension (`android_extension.cpp`), what an embedder gets from it (`android_host.h`), its decision on the guest's Vulkan driver (`guest_vulkan.h`), its adb client of the guest's adbd with the guest changes it makes (`guest_adb.*`: the guest settings, the Wi-Fi's rejoin, the keyboard haptics overlay; `overlays/`: the overlay's sources, its generator `build-overlay.py` and the generated APK `latinime_haptics_apk.inc`), the guest's files through it (`guest_files.*`: The guest's files), its plan for the guest's default overlays, the display cutout (`guest_cutout.*`), its reader of the guest's fingerprint requests (`fingerprint_requests.*`), its reader of Telecom's ring vibration (`ring_vibration.*`: Host bridges, the ring's end), its keyboard's writer of the guest's `show_ime_with_hard_keyboard` (`guest_keyboard.*`: Guest settings), the userdata filesystem's grow (`userdata_grow.*`: Growing the userdata filesystem) and its Bluetooth controller's port endpoint (`bluetooth.*`) |
| `tests/` | unit tests (`runtime-config`, `runtime-board`, `runtime-port-models`, `runtime-android`, `runtime-android-renderer`, `runtime-android-gpu`, `runtime-android-vulkan`, `runtime-vm-host`, `runtime-native`, `runtime-guest-adb`, `runtime-fingerprint-requests`, `runtime-ring-vibration`, `runtime-guest-files`, `runtime-audio-ring`, `runtime-net-slirp`, `runtime-adb-network`, `runtime-vm-adb-network`), `runtime-adb-network-adb` (integration, with Android's adb), the launcher's tooling test (`runtime-scripts`), the haptics overlay's (`runtime-haptics-overlay`), the test extension and the Android extension's stand-in renderer; `tests/bridges/` the bridges boot test's synthetic host (`van-run-bridges`), its checks and its guest probe; `tests/host_check/` the kernel host's checks as a framework for an iPhone (iOS); `tests/guest/` the Android boot test's guest probes (`vkprobe.c`; `gpuprobe.c`: EGL contexts, ES 3.1 compute, Vulkan device and memory, a video drawn as a SurfaceTexture's; built with the NDK) |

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
| `devices` | `none` or words of `rng net battery sync pipe address_space rtc vsock console console2 touchscreen keyboard sound wifi` (`sound`: virtio-snd on the process's audio rings, Sound; `wifi`: The Wi-Fi) |
| `console_ports`, `console2_ports` | the ports of the console and the second console, tokens as in the profiles (`images/README.md`): `hvc`, `hvc:<name>`, `port:<name>` or `-` (no port with this id), the id is the position; `console_ports` replaces boot.json's or `api_level`'s stock ports; the second console holds named generic ports only and needs them |
| `touchscreens` | 0..11 |
| `disk.vda`..`disk.vde` | a disk image path, or `none`; `disk.<slot>.read_only` a boolean; a read-write disk is locked (an exclusive `flock()`, not waited for) while the run holds it open, so a second run, or a grow of the userdata disk (images/README.md), on it fails (`disk vdc: <path>: in use: ...`) |
| `dt_fstab.<partition>.<property>` | `/firmware/android/fstab` properties, in order |
| `vsock.guest_cid` | 3..2^32-1 (default 77) |
| `console.<port>` | `null`, `stdout`, `stderr`, `file:<path>` (truncated when the runtime starts) or `append:<path>` (kept across the kernel's re-execution on a guest reboot) for a console port (`hvc0`, `hvc1`, ... or a port's name, `uwb`, `modem`, ...), on either console; default: Console ports |
| `console.input` | `stdin` (copied to hvc0) or `none` |
| `adb.forward` | `<IPv4 or localhost>:<port>` or `none`; port 0 picks a free port |
| `net.backend` | `none` (default: virtio-net's link is down) or a network backend linked into the build: `slirp` (The slirp network); needs the `net` device |
| `wifi.backend` | `none` (default: the Wi-Fi's access point is off, the radio finds no network) or a network backend linked into the build: `slirp`, the access point's uplink (The Wi-Fi); unused (logged) on a board without the `wifi` device |
| `log` | `null`, `stdout`, `stderr` (default), `file:<path>` or `append:<path>` (both append) |
| `log.level` | `info` or `debug` |
| `battery.capacity`, `battery.ac` | 0..100; `online` or `offline` |
| `host_windows` | boolean (default true): read-only disks in host windows when the kernel's host offers them (Host windows) |
| `working_set` | path of the boot's working set file, or `none` (default): read ahead at start, recorded at boot completion (Working set) |
| `vcpu_qos` | boolean (default true): the freestanding kernel's host sets the vCPU thread's scheduling class from the kernel's hints |
| `engine_profile` | a directory, or `none` (default): the freestanding kernel's host profiles the engine and writes hot-set files there (The freestanding kernel, Engine profile) |
| `engine_stats` | boolean (default false): the same log lines of the engine's exits, times and counters without the block profile |
| `engine_units` | a page-set file (`engine/codegen/README.md`, Page sets), or `none` (default): on the Mac and Linux the freestanding kernel's host generates native units for its pages and registers them when it creates the engine (The freestanding kernel, Engine units) |
| `engine_units_map` | `pinned` (default) or `state`: the register map of those units |
| `extensions` | names of extensions linked into the build |
| `ext.<name>.<key>` | an extension's option |

Log lines start with `van-rt: `. With `adb.forward` the runtime logs exactly
one line `van-rt: adb: listening on <address>:<port> -> guest vsock port
<n>` with the port it got (the board boot test reads it).

## Console ports

Every port of the board's consoles (`console_ports`, the second console's
`console2_ports`) gets a host end when the board is built: the option
file's `console.<hvcN>` or `console.<name>` sink when there is one;
otherwise hvc0 writes to stdout, a named port has the endpoint added for
its name if any, and every other port is read and discarded (the guest's
writes complete; nothing answers). hvcN counts the first console's console
ports in id order. A port name is on one console only.

An endpoint (`PortEndpoint`, `van/runtime/port_endpoint.h`) is a device
model's host end of a port, added by name with
`Runtime::add_port_endpoint()` from an extension's `init` (before
`start()`): a `ConsolePortHandler` (guest bytes, the guest's open and
close, buffer space after a short write; under the console's transport
lock, never blocking) that `attached()` hands its port, which it may write
to from any thread until its `stop()` returns. `Runtime::stop()` calls
`stop()` of every endpoint after the extensions' `stop` and after the
board's workers stopped, whose tasks run the console's queues (so no
handler callback comes after it), and before the board goes. Adding fails for a name no port has, a port the option file
gives a sink, or a port that has an endpoint. The runtime adds none of its
own; the Android extension adds the stock HALs' (Android extension): the
modem and the UWB controller (below) and the Bluetooth controller on
`bluetooth` (Bluetooth, below).

`ModelEndpoint` (`src/port_models.h`) is the endpoint of a byte-stream
protocol of `devices/` (bytes in, reply bytes out): the guest's bytes go
to the model as they come, in pieces of at most 256 bytes, and its
replies go to the port in order from the callback that completed them.
Replies the port has no room for (the guest reads nothing) wait in the
endpoint; while more than 16 KiB wait it takes no more guest bytes (a
generic port's guest writes wait, a console port buffers them) until the
port has room again. The guest's open of the port restarts the model's
framing and drops the replies still waiting; after its close the guest
bytes still held are read and dropped. From `stop()` on it answers
nothing and logs its counts once. `ModemEndpoint` holds devices'
`AtModem` (with the virtual SIM where the Android extension's `sim` is
on; with `log.level = debug` each command line and its reply in the log
as `android: modem: <line> -> <reply>`, a dialled number, a PIN or
password, a USSD string, an SMS PDU and the calls' numbers left out),
`UwbEndpoint` its `UciController`. A model may also speak first
(`host_push()`: from a host thread that holds no lock the callbacks take,
its bytes under the console's transport lock, then the endpoint's, as a
callback's): `ModemEndpoint`'s calls (devices' `calls.h`) run their timed
changes (a simulated call's alerting and answer, a ringing call's RING
every 3 s, an unanswered call's end after 30 s) on a `devices::Timer` of
the scheduler its `CallHooks` give (the device models' event loop), take
the host's side (an incoming call, a hand-off's state, the other side's
hang-up, the outgoing calls' choice) the same way, and hand the modem's
events (a call handed to the host, the guest's end of one) to
`CallHooks::events` under both locks (posted on; never blocking); each
call change is a line of the log (`android: modem: call <index>
(outgoing, simulated): alerting (the other side rings)`, no number).

The board's Wi-Fi slot holds the runtime's virtio mac80211_hwsim radio
(The Wi-Fi).

## Sound

`sound` in the device set (boot.json's, from the API 33+ profiles) puts
the runtime's virtio-snd (`devices/README.md`, `VirtioSound`) in the
board's sound slot, after the keyboard: the guest's card 0, device 0,
one output and one input stream. It is paced on a loop of its own
(`van-sound`, the runtime's `Clock`: no other model's work delays its
timers) and its backend is the process's
audio rings (`src/host_audio.h`, `HostAudioBackend`): a stream's START
starts the ring's direction (the embedder's `audio_stream` callback hears
it when the run's `van_vm_host` takes that direction), output frames go
into the ring the host drains with `van_vm_audio_read()` (what does not
fit is dropped: the guest never waits for the host) and input frames come
from the one it fills with `van_vm_audio_write()`, silence where it has
none. A direction the host does not take, or a run without an embedder
(`van-run`, `van-kernel`), plays to and records paced silence. The
device goes with the board at the runtime's stop, after the extensions' stop detached the
rings (the balanced off); the runtime log then has each direction's
counts (`sound: output: N starts, F frames (H to the host, D dropped), G
gaps, K holds, L late (at most M ms)`, the input's with the host's silent
frames).

The speaker ring's host side keeps its fill (at each of the host's calls)
near a target: 20 ms (`kOutTargetMs`), or the host's largest call of the
last 1 to 2 s plus 15 ms when that is more (a host whose IO buffer is
larger than the 5 ms the application asks for; 60 ms at most), so the
host plays what the device completed that long after, not after
whatever the ring held when the host's engine started or has drifted to
(the device completes on the host's clock, the host's audio hardware
pulls on its own): at each `van_vm_audio_read()`, a fill more than 40 ms
above the target (the host's engine started late, or stalled) is cut to
the target (the oldest frames go); above the target's band (5 ms), the
digital silence at the ring's head is skipped down to the target; a mean
fill (over about a second) outside the band is corrected by one frame in
1000 at most (0.1 %: one frame more or less taken, spread over the call by
linear interpolation, the call's first frame the ring's next). Still real-time
safe. The Android extension logs at the run's end `android: host speaker:
N frames read, S short, calls of K frames at most; fill F ms (mean, last
stream; target T ms), M ms at most; Q frames of silence skipped, C cut
(resync); D frames dropped, R repeated (0.1 %)`. The guest's own report of its sound (the image's audio HAL's
presentation position, a nominal clock that leaves out ALSA's buffer and
the device's completion at a message's end) is about 43 ms early at the
device (measured on the build server's guest: AAudio's timestamps against
the host's arrival of each sound); that part is the image's and stays.

## Lifecycle, threads and signals

- `van_um_host_init()` (in `setup_arch()`, before the kernel's allocator):
  reads the option file, registers RAM (guest-physical 0 is the kernel's
  physmem) with the models, builds the board and its device tree, opens the
  backends, runs the extensions' `init`. No thread starts.
- `van_um_host_start()` (core_initcall, before drivers probe): starts the
  two device loops (`van-virtio`: the transports' queue work; `van-devices`:
  the models' scheduler and executor), the adb forward, the network
  backends (`net.backend`, `wifi.backend`), the stdin pump and the
  extensions' `start`.
- `van_um_host_stop()` (the kernel's exit path; idempotent): extensions'
  `stop`, forwards, the network backends, the loops, then the board (and
  the Wi-Fi radio after it, which logs its counts), then disk flushes.
- `Runtime::pause()` and `resume()` (the in-process guest's pause, with
  its kernel's vCPUs parked): the three device loops (`van-virtio`,
  `van-devices` with the pipe services' timers, the sound card's) hold,
  keeping what is posted and armed for the resume, and their threads
  wait without waking up (`runtime: paused: 3 device loops hold
  (virtio, devices, sound)`, the loops held; `Runtime::loop_runs()`, the
  loops' tasks and timer callbacks run, does not move meanwhile); the
  host's ends that are no loops (the adb forward, the network backends,
  the console sinks, the stdin pump) go on, and what they pass to the
  guest meanwhile waits in its queues. `stop()` of a held runtime lets
  the loops run again first, so the stop's work runs as for a guest
  that runs.
- `destroy_current()` (the freestanding kernel's host, when a run ended):
  stops the runtime if the kernel did not and deletes it, so the next run
  of the process makes a new one. `current_lock()` guards `current()`
  for callers outside the kernel's thread (the in-process guest's input
  and clipboard): shared while they use it, exclusive while it is made
  and deleted.
- Every runtime thread runs with every signal blocked
  (`start_host_thread()`, `host_thread_signal_mask()`): the kernel's host
  signals reach only its own thread. The synchronous fault signals
  (SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGTRAP) are the exception once
  `set_host_thread_faults(true)`, which the freestanding kernel's host
  sets at each run and the in-process guest before it starts its boot
  thread (which calls the state callbacks between runs too): blocked, a
  fault runs no handler and its report would be missing (Linux kills the
  process, on Darwin the thread takes the fault again for ever and the
  process hangs). The thread that calls `van_kernel_host_run()`
  (`van-run`'s main thread, the in-process guest's boot thread) has them
  unblocked for the run, whatever its own mask; the boot thread already
  has them from its start, so that changes nothing there. A library's
  thread inherits the mask of the host thread that starts it and must not
  block the fault signals itself: gfxstream's threads (render threads,
  the sync thread) keep them as inherited by `gfx/patches/0006`
  (`gfx-fault-signals`).
- The ABI's functions run on the kernel's thread with its signals
  disabled; `init`, `start`, `stop` and the register reads and writes run
  on a 1 MiB host stack of the kernel's shim (`van-host.c`), not on the
  task's 16 KiB kernel stack. None waits for the guest. A host API that waits for the guest
  (`GoldfishSync::create_timeline()`, `create_fence()`) runs on a thread of
  its own, never on a vCPU and never on `Runtime::loop()`, whose timers the
  guest's reply may need.

## Host windows

With the freestanding kernel (`KernelServices`, set by its host before
`van_um_host_init()`), every read-only disk's file is mapped read-only
into the kernel's files area (`KernelServices::map_file()`: guest-physical
memory after RAM that the kernel reserves, `van/kernel_bridge.h`
`files_end`; the host sized it from the option file's read-only disks
before the window was made), logged as `van-rt: disk vda: host window at
0x..., N bytes`. The device tree names the range on the disk's
virtio_mmio node (`van,host-window`, `devices/README.md`), the device
models read it as read-only guest memory, and the kernel maps file data
of the read-only partitions from it (`kernel/README.md`, Read-only
partitions from host files): the pages count as the host's clean file
cache, not in the process's footprint. `host_windows = false` turns them
off; the Linux-host kernel has none.

## Working set

`working_set = <file>` (van-run: `<vm>/working-set` unless `--working-set`
says otherwise) records the boot's working set when the guest reports its
boot completed (`Runtime::guest_boot_completed()`, from the Android
extension), once per run: the 16 KiB granules of the read-only disks the
virtio-blk model read, those of the host windows the host's cache holds
(`mincore()`), and the host pages of RAM that are resident (format in
`src/working_set.h`; written to `<file>.tmp`, then renamed; `van-rt:
working set: recorded ...`). At the next start a thread of its own reads
the disk ranges ahead into the host's cache (`F_RDADVISE` on Darwin,
`POSIX_FADV_WILLNEED` on Linux; only for a disk with the same slot,
path, size and modification time) and faults the RAM ranges in through
the kernel's host (`KernelServices::prefault_ram()`: Darwin wires and
unwires them, Linux `MADV_POPULATE_WRITE`, without changing them or
counting them twice), while the kernel boots (`van-rt: working set: read
ahead ...`). A file of another format, RAM size or host page is ignored.

## The instance's lock

A start holds its instance's lock, `flock(2)` of `<instance>/instance.lock`
(exclusive, never waiting; images/README.md, Snapshots), while its runs use
the instance's disks: `van_vm_start()` takes it after planning the start
and fails while another holder has it (`the instance <dir> is in use (its
snapshot is being taken or restored, or another guest runs it)`), and the
boot thread lets go of it after the last run, before it reports `STOPPED`
or `FAILED` (an embedder may prepare the instance as soon as it reads
them), once no vCPU of the runs is left (a run whose vCPU never stopped
keeps it for the process, as it keeps `kernel.log` open). `van-run` holds it
while it runs, and its kernel process holds it too: the spawn puts a copy of
the lock's descriptor on descriptor 10, which stays across the kernel's exec
at a guest reboot, so the instance stays locked until both have exited, also
when `van-run` itself is killed (`src/instance_lock_spawn.h`). So the
images library's prepare, snapshots and userdata grow, retry and cancel
refuse to write, take, restore or resize an instance's storage while its
guest runs, also between its runs (`src/instance.h`, `lock_instance()`;
`runtime-config`). The runtime's own grow of the userdata filesystem
(Growing the userdata filesystem) reads, updates and deletes the grow's
record and clone itself under the start's lock; it calls none of the images
library's functions, which would refuse it.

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
  removal is in progress on any vCPU (each vCPU's runs are tracked apart;
  bounded: 2 s, then it logs), so the owner may free the memory after it. The arena needs no wait: a stale view of a block
  reads zero.

## Extensions

`Extension {name, init, start, stop}`: the build links a list
(`van_runtime_extensions()`, weak and empty in the runtime), the option
file's `extensions` enables them by name. An extension's `init` or
`start` may add pause handlers (`Runtime::add_pause_handler()`): each
hears `true` at a pause, after the device loops hold, and `false` at its
end (a resume, before they run again, or the stop of a paused run), on
the pausing thread; they must not wait for the guest or a loop. `van_runtime_test_extension`
(`tests/extension/`) is the board boot test's: pipe services `echo` and
`k4ctl` on the goldfish pipe and on vsock port 5000 (host actions and
observations, among them device memory: a pattern both ways, a host
thread that answers a word the guest stores, the model's slot counts,
host memory of its own shown as a renderer's, and the keyboard's rumbles
as its model reported them), a goldfish_sync
host-wait handler, and echo endpoints on the console ports `bluetooth`
and `modem` when the board has them. Only test kernels link it (`kernel/scripts/build.sh
--test-extension`).

## The slirp network (`net.backend`, `wifi.backend` = `slirp`)

`net.backend` and `wifi.backend` name a `HostNetBackend`
(`include/van/runtime/runtime.h`: virtio-net's `NetBackend` with a
`start()` and `stop()` the runtime calls with its own) from the build's
list (`van_runtime_net_backends()`, weak and empty in the runtime), made
with a `HostNetOptions`: the device it serves (`net` or `wifi`) and the
first address its DHCP server leases. `van_runtime_net_slirp`
(`src/net_slirp.*`) lists `slirp`, linked whole into `van-kernel`,
`van-run`, `van-run-bridges` and the in-process guest (`libvan_vm`,
`VanVM.framework`); the Linux-host kernel's bundle does not link it. No
board has a network by default. It is built only when
`VAN_LIBSLIRP_SOURCE` names the tree that `third_party/libslirp/fetch.sh`
extracts (the default: that script's default destination, when present);
`libvan_vm` without it refuses `van_vm_host.network` (Host bridges).

The backend runs libslirp (`third_party/libslirp`), a user-mode TCP/IP
stack: the guest's connections become ordinary sockets of the process, so
it needs no tun device and no privilege. The guest's network is the stock
emulator's: 10.0.2.0/24, the host 10.0.2.2 (its loopback: a connection to
10.0.2.2 reaches 127.0.0.1), DNS 10.0.2.3, DHCP leases from 10.0.2.15 for
virtio-net and from 10.0.2.16 for the Wi-Fi, as the stock emulator gives
them (`SlirpOptions`, the router 10.0.2.2, DNS 10.0.2.3, a /24 mask). Each
device with a network has a backend (a libslirp instance) of its own.

- The host's loopback through 10.0.2.2: every TCP and UDP port the host
  listens on, but the runtime's own adb forward (`refused_host_ports`:
  the guest's SYNs to its port are dropped, counted and logged once,
  `net: slirp: refused the guest's connection to the host's port N`),
  since this image's adbd takes the forward's connections without
  authentication, as the shell user, which a guest app must not become.
  Every other service on the host's loopback is the guest's to reach, as
  with the stock emulator; an adb forward bound to another address than
  the loopback (`adb.forward`) is reachable by that address. adb on the
  network (below) refuses connections from the host's own addresses, the
  guest's way out.

- Outbound TCP and UDP to any address; ICMP echo: 10.0.2.2 and 10.0.2.3
  answer themselves, other addresses through an unprivileged ICMP socket
  where the host allows one (else libslirp's UDP echo, port 7, which is
  rarely answered). No inbound connections (adb is the vsock forward's),
  no IPv6, no TFTP, no exec or guest forwards (the GLib shim refuses to
  spawn).
- DNS: an A query (class IN, one question) to 10.0.2.3 or 10.0.2.2 port 53
  is answered from `getaddrinfo()`, the host's resolver (on iOS and macOS
  the system's: its hosts file, mDNS, VPN and per-interface DNS; no
  `/etc/resolv.conf` read), loopback answers as 10.0.2.2, TTL 60 s, at most
  16 answers; AAAA gets an empty NOERROR answer; each lookup runs on a
  thread of its own (16 at once; more A queries go to libslirp). Any other
  query goes to libslirp, which sends it to the host's first nameserver
  (Apple: `res_ninit()`; Linux: `/etc/resolv.conf`).
- Threads and locks: one thread (`start_host_thread()`) makes
  the backend's libslirp calls, polling libslirp's sockets and a wake pipe
  (at most 1 s at a time); every libslirp call in the process holds one
  lock (libslirp has process-wide state). A write to a socket whose peer
  closed fails with EPIPE, never a SIGPIPE (Apple: `SO_NOSIGPIPE` on each
  of libslirp's sockets; Linux: the signal is the thread's, which blocks it). `send()` (the virtio thread,
  under the transport lock) copies the frame into a queue of at most 1024
  (more are dropped and counted) and wakes the thread. Frames reach the
  guest from that thread and from the DNS lookups, never under a lock
  `send()` takes; `stop()` and `attach(nullptr)` wait for those in
  progress (10 s, then abort). `stop()` joins the thread and waits up to
  2 s for DNS lookups; one still running then ends on its own, after
  `stop()` and after the backend is gone too, and delivers nothing (it
  holds only its own shared state; `HostNetBackend::stop()` allows such
  detached helpers). The slirp thread clears the wake flag only after it
  drained the wake pipe, so a `send()` never finds the flag set with no
  wake pending (its frame would wait for the poll's timeout).
- libslirp's messages reach the runtime log as `<device>: slirp: Slirp
  <level>: ...` (debug and info only with `log.level = debug`); the
  backend logs `<device>: slirp 10.0.2.0/24, host ..., DNS ..., DHCP from
  ... (libslirp <version>)` at start and at stop its counts per hop: the
  frames and bytes each way, the slirp thread's polls (and how many ended
  at their timeout), the guest frames that waited more than 10 ms for the
  slirp thread and the device's `receive()` calls that took more than
  10 ms (each with the longest), on Apple systems the slirp thread's QoS
  class (`<device>`: `net` or `wifi`). On Apple systems each of the
  guest's TCP connections that stayed open at least 5 s or whose host
  socket received at least 256 KiB is logged at its close from that
  socket's `TCP_CONNECTION_INFO` (`<device>: slirp: a host connection
  received N KiB|MiB, its bytes arriving over S s (R KB/s); open T s; RTT
  ...; receive window ... on average, under two segments in A of B
  samples; ... out of order, ... sent again`): its bytes' arrival is timed
  at the slirp thread's polls that found the socket readable and its
  received count grown (and at the once-a-second samples, for a socket not
  polled for reading while the guest's side is full), S from the first
  such poll to the last and R the bytes after the first over S ("within
  1 ms" or "no bytes arrived" instead where S is shorter or there were
  none); the window and the RTT are sampled once a second. A remote, or its path, that sends slowly
  shows a wide receive window, a guest or backend that reads slowly a
  narrow one.

## The Wi-Fi (`devices wifi`, `wifi.backend`)

The board's `wifi` device (on from API 31 in the profiles, with
`androidboot.qemu.virtiowifi=1`: the image's `ranchu-net` makes one
mac80211_hwsim radio, `wlan0`, which the kernel's built-in driver gives
this device's virtqueues) is the runtime's `VirtioWifi`
(`devices/README.md`, virtio mac80211_hwsim) in the slot after the
keyboard, with the board's `Scheduler` for its beacons and the runtime's
log for its joins and leaves (`wifi: station <MAC> joined the access
point`, `... left the access point`):

- With `wifi.backend` (`slirp`) its access point "AndroidWifi" (open,
  channel 6, BSSID 02:15:b2:00:00:01) is on, with that backend as its
  uplink: the guest's first-boot setup saves the network, Android joins it
  and gets 10.0.2.16 from the backend's DHCP, the slirp network's DNS
  (10.0.2.3) and the host's loopback through 10.0.2.2. The runtime logs
  `wifi: access point "AndroidWifi" on channel 6 (BSSID ...), uplink
  slirp`.
- Without it the access point is off: the radio is there and finds no
  network (`wifi: the radio finds no network`); `van-run` passes none
  unless asked (`--option wifi.backend=slirp`), nor does the Linux-host
  kernel's bundle, which has no slirp network.
- At the run's end the runtime logs the radio's counts (`wifi: N frames
  from the radio (A acknowledged), M messages to it (D dropped), B
  beacons, U frames to the uplink, F from it (X dropped)`).

Android validates a network with its own probes
(`http://connectivitycheck.gstatic.com/generate_204` and
`https://www.google.com/generate_204`): where the host cannot reach
Google the network stays unvalidated (`PARTIAL_CONNECTIVITY` when only
the HTTP probe answers), and a network that never validated is disabled
for good (`NETWORK_SELECTION_DISABLED_NO_INTERNET_PERMANENT`), so Android
no longer joins it from the next boot on. With the uplink the Android
extension therefore turns validation off (`captive_portal_mode` 0, as
it does for the virtual SIM's mobile data) and joins a network left
disabled that way again where that changes nothing else of it (Guest
settings). The
in-process guest sets `wifi.backend = slirp`
for `van_vm_host.network = 1` (Host bridges); eth0 (virtio-net) keeps its
own `net.backend`, none by default: this image's eth0 is the radio's data
link, which the in-process guest gives a slirp network of its own for
`van_vm_host.cellular = 1` (the virtual SIM's mobile data: the radio HAL
sets the modem's data call settings on eth0, 10.0.2.15/24 through
10.0.2.2 with DNS 10.0.2.3, the slirp network's, without DHCP).

## Android extension (`extensions = android`)

`van_runtime_android` (`android/android_extension.cpp`) gives a stock image
the host side the board's models do not: it installs the AndroidPipe
services of `services/` (`qemud`, `QemuMiscPipe`, `clipboard`,
`multidisplay`) on the pipe core at `init`, with the boot properties of
`services` followed by boot.json's `qemud_props` and the display density,
adds the Bluetooth controller on the console port `bluetooth` (Bluetooth,
below), and at `start` loads the host renderer of `gfx/` (`libvan_gfx.so`) with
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
| `gfx_vulkan` | the renderer's Vulkan library for a guest with a Vulkan driver (Vulkan, below): a path, or a file name beside gfxstream; absent: `libMoltenVK.dylib` on Apple hosts, none elsewhere; `none`: none |
| `gfx_log` | `error`, `warning` (default), `info` or `debug` |
| `screenshot`, `screenshot_period` | write the frame last posted on display 0 as a PNG to this path, checked every period (seconds, default 30) and written when it changed |
| `sensors_min_period` | fastest sensor report period in ms (default 10) |
| `host_codecs` | the decoder of the host video decoding that boot.json's androidboot properties switch on (Host video decoding, below): `auto` (default: VideoToolbox on Apple hosts, none elsewhere), `synthetic` (the protocol's stand-in, for boots on hosts without a decoder) or, on Apple hosts, `videotoolbox` |
| `sim` | `on`: the modem's virtual SIM (devices/README.md, `AtModem`: "Virtual Network", 310 260, registered at home; mobile data on eth0 through `net.backend`; calls simulated or handed to the host: Host bridges, calls; SMS are taken and dropped); `off` (default): no SIM card, "No service" (an emergency number's call still goes to the host) |
| `webview_webgpu` | WebGPU in the guest's web views (Guest settings: WebView's command-line file): `off`: the file written where the guest has none and it has an effect; `on`: the runtime's file removed; absent (default): the file neither read nor changed. The app gives it from the device's Web views switch (`van_vm_options.options`) |

The renderer is created and torn down on host threads
(`start_host_thread()`), so all of its threads block the kernel's host
signals (with the freestanding kernel's host, not the fault signals:
the host reports their faults), and every callback into it from the
kernel's thread (pipe callbacks, goldfish_sync's host-wait trigger) runs
with the same mask. The services' writes into the area (`address_space_write`,
camera frames) go through `host_range()` too. Before loading it the extension
puts the C library's `libm.so.6` into the global scope (llvmpipe's JIT
resolves the math functions of shaders with `dlsym(RTLD_DEFAULT)`). The
renderer needs a dynamically linked kernel (`kernel/config/renderer.fragment`).
The runtime log has `android: renderer <GL_RENDERER> ..., read color buffer
DMA on|off, Vulkan <device>|off` once it runs and `android: guest boot
completed` when `QemuMiscPipe` reports it. Vulkan:

- A guest whose bootconfig names its Vulkan driver
  (`androidboot.hardware.vulkan`, the `vulkan` launch option:
  images/README.md) gets a renderer with Vulkan: the run's renderer is
  given `gfx_vulkan`'s library (`VanGfxConfig.vulkan_library`; on Apple
  hosts MoltenVK beside the renderer, gfx/README.md, Vulkan), and the run
  does not start when the renderer has no Vulkan afterwards
  (`VanGfxInfo.vulkan` 0: no library, `none`, or its Vulkan did not
  start; the error names the driver and the library), since that driver's
  first call never gets an answer and every app that draws (on the guest's
  ANGLE) or probes Vulkan would hang. A guest without a driver gives the
  renderer no library.
- The renderer is the process's: one started without Vulkan serves later
  guests without a driver, and a guest with one is refused before its
  display is given to it ("this process's renderer started without
  Vulkan"; `renderer_serves_vulkan()` gives the same answer before a boot,
  which the in-process guest asks in `van_vm_start()`); one with Vulkan
  serves both. The app's switch thus applies at the next start of the app
  when the renderer of this process ran without Vulkan.
- The guest's OpenGL ES with the launch option is the image's ANGLE on that
  Vulkan (OpenGL ES 3.1 on MoltenVK), every process's (its EGL refuses no
  context attribute an engine passes, unlike the image's emulation EGL);
  SurfaceFlinger and HWUI draw through it too.
`gfx_features=HasSharedSlotsHostMemoryAllocator:disabled`
turns read color buffer DMA off (gralloc then uses the host-memory
allocator, and `screencap` aborts in mapper.ranchu). The services are not
destroyed at stop (the board may still hold guest pipes); the next run's
`init` destroys them, after that run's board is gone, before it installs
its own.

Console ports: at each `init` the extension adds the endpoints of the
ports the stock HALs speak on, on the ports the board has (Console ports,
`src/port_models.h`): `ModemEndpoint` on "modem" (the radio HAL of API 36
and 37.0, on the second console's `vport9p1`: no SIM, "No service"; with
`sim` on the virtual SIM, logged as `android: modem: virtual SIM on
network 310260 (Virtual Network), mobile data on eth0 through net.backend
<name>`, or `no mobile data (virtio-net has no network: net.backend
none)`; its calls as Host bridges, calls has them, logged as `android:
modem: calls simulated|simulated, the outgoing ones to the host|none
without a SIM; emergency numbers to the host|no host takes calls (an
emergency call fails at once)`) and
`UwbEndpoint` on "uwb" (hvc2, the UWB HAL of 36+: the stack's
initialization succeeds, so it requests no bug report). A port the option
file gives a sink keeps it (`android: console port <name>: the option
file gives it a sink`). The runtime log has `android: console port
endpoints modem uwb` (the names added) at `init` and each endpoint's
counts at the run's stop (`android: modem: <n> commands (not supported
<m>), radio on|off`, with the virtual SIM `; virtual SIM: <d> data calls,
<c> dials, <s> SMS taken`, after any call `; calls: <s> simulated, <h>
handed to the host (<e> emergency), <r> refused, <i> incoming (<a>
answered)`, `android: uwb: <n> commands (resets <r>, rejected <j>)`).

Runs and the renderer: the pipe services are a run's; the renderer is the
process's (one per process, gfx/README.md). Without an embedder, or with
one that does not keep it (`Embedder::keep_renderer`, `van-run-bridges`'),
it is torn down at stop, as the process ends after the kernel. With the
in-process guest's (`android/android_host.h`) it stays and serves the
next run's board; a run whose display (size or density) differs gives
the renderer its display at its start, before its guest runs
(`van_gfx_set_display()`, gfx/README.md: the last run's guest connections
are gone with its board), and the runtime log has `android: renderer <name>
of an earlier run, display WxH at D dpi (was W0xH0 at D0 dpi)`. A display
the renderer takes in no case (0, or over `VAN_GFX_MAX_DISPLAY` either
way), a renderer torn down, another renderer library, or another display
for a renderer without `van_gfx_set_display()` or with guest connections
of an earlier run still open, cannot serve a run: its start fails, and
`renderer_serves()` gives the same answer before a boot (the in-process
guest asks it in `van_vm_start()`). A renderer is not
made again in a process (gfx/README.md): the display follows the run
instead. Its callbacks (goldfish_sync, DMA, renderer memory, the log)
reach the run in progress and nothing between runs. The embedder gets the frames (`present_surface`
on Apple hosts, else `present`), the guest's clipboard and its boot
completion, passes the host's clipboard to every run
(`clipboard_to_guest()`; `clipboard_delivered()`: the guest's monitor
read it), and gives the host's peripherals (`Embedder::host` and the
pushes: Host bridges).

### Host video decoding

boot.json's `androidboot.qemu.hwcodec.avcdec` and `hevcdec` at `2`
(prepare's `host_codecs` launch option: images/README.md) switch on the
image's `c2.goldfish.h264.decoder` and `c2.goldfish.hevc.decoder`, which
decode through goldfish_address_space's media sub-device
(devices/README.md) on the host. A run with either property serves that
sub-device (`android/host_codecs.h`): at `start`, before the guest runs,
the board's device gets a `services::media::MediaCodecService`
(services/README.md, Host media codecs) whose decoders are the host's
(`host_codecs`: VideoToolbox on Apple hosts, hardware where
`VTIsHardwareDecodeSupported`; none elsewhere: black pictures, with a
warning in the log), limited to the families switched on. Requests run
on the pinging vCPU; a picture for a host colour buffer (the guest's
surface playback) goes to the renderer's `van_gfx_update_color_buffer()`
(gfx/README.md) on the extension's upload thread, a host thread, and the
request waits for it at most 1 s (the stock guest driver writes `PING`
under its device-wide lock, so the guest's other users of
goldfish_address_space wait as long). A picture still queued then is
never written (the colour buffer keeps its content); one the renderer
already has may still land, and until it has, later pictures are dropped
at once (as are pictures past 4 queued). A pause
(`van_vm_pause()`; iOS also takes the hardware sessions of an
application in the background) releases the decoders' sessions; their
pictures are black until the stream's next key frame. The stop detaches
the service from the device (at most 2 s for the requests in progress)
before the renderer goes, drops the queued pictures and waits at most 1 s
for the one the renderer has (then leaves the upload thread to end on its
own); a request still running after the 2 s keeps the service and its
decoders for the process's life (logged; they log nothing more). The
guest's reboot or a codec process's end drops its decoders with its
handle. `androidboot.qemu.hwcodec.vpxdec`
at `2` (host VP8/VP9, not served) fails `init`, as do the properties on a
board without goldfish_address_space or an unknown `host_codecs`: the
guest's decoders would find no host and its codec service would fault.
Without the properties nothing changes (the guest's software decoders).

The runtime log has `android: host video decoding of H.264, HEVC with
VideoToolbox (in hardware: H.264 yes, HEVC yes), pictures to colour
buffers through the renderer` at `start`, a line per decoder made and
gone (`media: H.264 decoder N WxH, VideoToolbox, to colour buffers`;
`... gone: P pictures, B blanks, E errors, R session resets, D dropped;
...`), `android: host video decoding: the decoders' sessions released for
the pause` at each pause and at the stop `android: host video decoding
(<decoder>): N decoders (R refused), P pictures, B black, E errors, S
session resets, Z pauses (U decoder suspends); C to colour buffers (L
late, D dropped, F failed), G to guest memory; Q requests, X bad`, and
`media: a picture for colour buffer N dropped: the renderer has not
finished an earlier one` (the first four). `runtime-android-host-codecs`
(unit) checks the plan, a run's service on the board's device (a picture
into a colour buffer through the renderer on a host thread, a version 100
decoder's picture in the block's guest memory, the pause's suspend of
each decoder, the handle's close, the report), a run without the
properties (the media sub-device refused), host VP8/VP9 refused, the
uploads with a renderer that is behind (late, dropped, a queued picture
never written, the end bounded) and a run's end with a request still
running (the service kept, silent).

### Bluetooth

At `init` the extension adds the Bluetooth controller of `devices/`
(`van/devices/bluetooth/hci_controller.h`; `devices/README.md`,
Bluetooth) as the endpoint of the console port `bluetooth` (vport8p3 of
the stock port sets of API 31 and later), where the guest's
`bt_vhci_forwarder` joins it to `/dev/vhci` (the kernel's `BT_HCIVHCI`;
`kernel/README.md`), so the guest's kernel, Bluetooth HAL and stack get
`hci0`: a dual-mode Bluetooth 4.2 controller. Its timers run on the
runtime's device loop; its writes go to the port, and what the port does
not take waits in the controller until the port's `on_writable()`. The
guest's open and close of the port start and end an H4 stream.

- Without the host's Bluetooth (no `van_vm_host`, or `bluetooth` 0) the
  controller has no radio: scans find nothing, connections fail with
  page timeout (classic) or wait until cancelled (LE).
- With `van_vm_host.bluetooth` 1 the host's LE central is behind it
  (`android/bluetooth.h`; devices' `LeHost`): the guest's LE scans,
  connection attempts and GATT requests reach the host's
  `bluetooth_scan`, `bluetooth_connect` and `bluetooth_gatt`, each posted
  to the device models' event loop and called there, one at a time and
  in order, while the run forwards them (from its init to its balanced
  off); the host's pushes (`van_vm_bluetooth_*()`, ABI 9; android_host.h,
  `bluetooth_*()`) are checked and copied (`vm_host.h`,
  `to_advertisement()`, `to_database()`, `to_reason()`) and posted to the
  same loop, where they reach the run's controller (dropped, -1, without
  a run that has the host's Bluetooth). The guest sees each host
  peripheral as an LE device with a random static address of its own,
  made per run (the host's ids never reach the guest), its
  advertisement rebuilt into legacy advertising data (31 bytes and 31 of
  scan response: what fits in neither is dropped), and its GATT database
  as a GATT server's (the GAP and GATT services the runtime's own): the
  guest is the central and a GATT client. Only the LE central role:
  classic Bluetooth (BR/EDR: inquiries, pairing of headsets, A2DP,
  HFP) still finds nothing, and the guest's own advertising and GATT
  server reach no device (iOS gives an application the LE central role
  and no classic Bluetooth). Pairing: the guest's SMP is refused (Pairing
  Not Supported); a characteristic that needs encryption is read or
  written through the host, which pairs by itself where the peripheral
  asks (on iOS its system alert); a host refusal reaches the guest as the
  ATT error.
- The balanced off (Host bridges) calls the host's scan and every
  connection asked for off; nothing reaches the host after it.

The log has `android: bluetooth: controller on console port bluetooth
(Bluetooth 4.2, no radio|the host's LE central)` (or `no controller:
<why>`: no such port, below API 31; the option file gives the port a
sink), a line at each open and close of the port by the guest, each of
the host's scans and connection requests on and off (`android: host
bluetooth scan on (active)`, `... connect <id> on`), and at the run's
end the controller's counts (commands, unknown ones and the last,
resets, inquiries started and ended, pages, events and dropped ones,
dropped data packets) and, with the host's central, its LE counts
(`android: bluetooth: LE: <n> scans, <n> reports ..., <n> connects (<n>
connected, <n> failed), <n> disconnections, ACL packets, ATT requests
(to the host, errors), notifications, pairings refused`). The guest's
stack turns Bluetooth on at boot by itself (its persisted state); the
runtime changes no guest setting for it.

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
runtime/scripts/adb.py --runtime-log <logs>/runtime.log --timeout <s> wait-boot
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
  `--launcher <out>/van-kernel [--host-page 16384] [--vcpus N]`; the script then runs
  `van-kernel --host-page <n> --vcpus <N> <image> ...` without the host-file console
  arguments (engine mode only), and `kernel.log` is the kernel's hostlog
  console.
- These runs turn host composition off (`HostComposition:disabled`):
  SurfaceFlinger composes every frame itself (client composition) and the
  composer posts its client target with `rcFBPost`. With host composition
  (the renderer's default, the in-process guest's) the composer hands the
  layers to the renderer, which composes them and posts the result on
  display 0 (`gfx/README.md`, Frames).
- The renderer's EGL driver is chosen by glvnd: Mesa's llvmpipe with
  `__EGL_VENDOR_LIBRARY_FILENAMES` as above (CPU, deterministic), otherwise
  the first vendor (the NVIDIA EGL device on the build server).
- `adb.py` speaks the adb protocol on the forwarded port itself (the image
  sets `ro.adb.secure=0`; no Android SDK on the server) and takes the port
  from the runtime's `adb: listening on` line; `push <file> <guest path>`
  copies a file with mode 0755 (the sync service's `SEND`), `service
  <name>` opens another service (`root:`, `unroot:`) and prints its
  answer.
- The kernel's console (`console=hvc0`) is the image's `/dev/console`; a
  debuggable image starts its console shell there, which `--stdin` feeds
  from the script's stdin (a pipe or a file: the kernel runs in a process
  group of its own, so a terminal would stop it).

## Running Android with `van-run` (macOS and Linux)

`van-run` (`src/van_run_main.cpp`) is the launcher of the freestanding
kernel for an instance, with the Android extension linked in; it does what
`run-android.sh --launcher` does, without a shell, so it runs on macOS:

```sh
van-run --kernel <image> --vm <instance dir> --logs <dir> [--options <file>] [--mem MiB]
        [--timeout S] [--adb-port N] [--extensions "<names>"] [--ext <name>.<key>=<value>]...
        [--option <key>=<value>]... [--working-set <file>|none]
        [--append "<kernel arguments>"] [--max-reboots N] [--stdin] [--host-page N] [--vmalloc-mib N]
        [--vcpus N] [--low-window]
```

- The image is a kernel package on Darwin and the ELF on Linux. `--vcpus N`
  offers the kernel N vCPUs; the default is 4 where the host has at least 4
  cores, else 1 (`van_kernel_host_default_vcpus()`,
  `src/kernel_host_platform.h`: Darwin counts its physical cores,
  `hw.physicalcpu`, performance and efficiency cores alike, Linux its
  online CPUs: a vCPU's carrier thread runs on any core, so an iPhone's 2
  performance and 4 efficiency cores run 4 vCPUs, which boot faster there
  than 1 (docs/optimization-history.md); 1 and 4 are the counts the boot
  tests cover). boot.json
  (format 2) gives RAM (`--mem` overrides it), the command line and the
  initrd; the kernel gets `initrd=<path> umlmode=engine mem=<MiB>M
  vanrt=<option file> console=hvc0 <boot.json's command line> <--append>`,
  a path with whitespace in double quotes (`vanrt="<path>"`), as Linux's
  parameter parsing reads them (`src/kernel_cmdline.h`; a path with a
  double quote or a control character other than a tab is refused).
- The option file is `--options <file>` as given, or `<logs>/vanrt.conf`
  written as `run-android.sh` writes it (boot.json, hvc0 to
  `console.log`, hvc1 to `logcat.log`, `runtime.log`, the adb forward on
  127.0.0.1, the extensions and `--ext` options, `working_set` (the
  instance's `working-set` file unless `--working-set` names another or
  `none`) and the `--option` lines). The kernel's own log
  (the hostlog console, the host's `van-kernel:` lines) is `kernel.log`;
  `command.txt` has the command and the end. The logs are emptied first
  and appended to across guest reboots.
- The kernel runs in a child process of its own process group (the same
  executable with an internal first argument), which executes itself
  again on a guest reboot. After `--max-reboots` reboots (default 0;
  counted by the runtime's `van-rt: board:` lines) `van-run` stops it and
  exits 3, after `--timeout` seconds (default 3600) it exits 124, and on
  SIGTERM, SIGINT or SIGHUP 128 + the signal; stopping is SIGTERM, then
  SIGKILL 30 s later. Otherwise the exit status is the kernel's.
  `--stdin` gives the kernel van-run's standard input (`console.input =
  stdin`), otherwise it reads nothing. The kernel process ignores SIGPIPE.

## The in-process guest (`van/vm.h`, `libvan_vm`)

An application that cannot fork or exec (iOS) runs the guest inside its
own process: `libvan_vm` (a dylib on macOS, `VanVM.framework` on iOS,
exporting only `van_vm_*`, and pack's C API `van_pack_*`,
`pack/include/van/pack.h`, for the application's native-code packs)
plans an instance as van-run does (`src/instance.*`: boot.json, the option
file with the logs, the Android extension with the renderer, whose host
composition is on) and runs `van_kernel_host_run()` on a boot
thread of its own. One guest per process. Its paths may have whitespace
(an application's "Application Support"): the initrd and the option file
go on the kernel's command line quoted, as van-run's.

- Guest RAM: `van_vm_options.ram_mib`, else boot.json's. On an iPhone,
  where the system ends the process at its memory limit, it is at most what the
  process may use at `van_vm_start()` (`os_proc_available_memory()`) less
  1536 MiB for the renderer, the engine's translation cache and the host,
  in 256 MiB steps (`src/instance.h`, `fit_guest_ram()`; `runtime.log`
  says so when it lowers it: `van-vm: guest RAM N MiB of the M MiB
  asked`); a start with less than 1024 MiB for the guest fails. With
  increased-memory-limit (6136 MiB available at launch) the API 37
  default of 4096 MiB fits unchanged. A start soon after a stop may get
  less (the process still holds some of the last run's memory): it keeps
  the earlier run's window, whose reservation holds the smaller layout,
  and so does a later start with up to that window's RAM again; only a
  start with more RAM than the window holds reserves another, and the old
  one stays reserved (The freestanding kernel, below). The iOS
  Simulator's processes have no such limit (`os_proc_available_memory()`
  is 0 there): no cap.
- vCPUs: `van_vm_options.vcpus` (0: `van_kernel_host_default_vcpus()`, 4
  where the host has at least 4 cores, else 1) for every run
  of the guest; `van_vm_info` gives them and how many the run in progress
  (or the last) started.
- Reboots are in-process: the guest's reboot (`VAN_BRIDGE_REBOOT`) makes
  the boot thread run the kernel again in the same process (state
  `REBOOTING`, then `BOOTING` with the run number); the window and the
  renderer stay, the device runtime and the pipe services are made anew.
- A stop (`van_vm_stop()`) asks the kernel's host to leave
  (`van_kernel_host_request_stop()`): every vCPU parks at its next idle
  wait, engine run or timer change, all of them leave the kernel once all
  are parked at once (The freestanding kernel, below), and the host stops
  the device runtime and flushes the disks; the guest gets no shutdown (a
  power cut for its file systems). The guest's RAM then leaves the
  process's footprint, and the engine goes with the run; the renderer
  stays. `van_vm_start()` then boots again in the same process.
- A pause (`van_vm_pause(timeout_ms)`; an application in the background)
  holds the run where it is, as a phone's suspend to RAM: the kernel's
  host parks every vCPU (`van_kernel_host_pause()`, The freestanding
  kernel, below), then the device loops hold (`Runtime::pause()`); no
  guest code runs and the threads of the guest wait without waking up
  (the renderer's threads are the guest's work: without posts they
  wait; no frame comes, the last one stays). The guest's monotonic
  clock stands still; at `van_vm_resume()` (the device loops first,
  then the vCPUs) its boot and real-time clocks gain the time paused
  (the guest's log: `host suspended for N s: the boot and real-time
  clocks gained it`). The state stays the run's (`BOOTING`, `RUNNING`);
  `van_vm_info` says `paused`, counts the pauses since the start, their
  time, the vCPUs' engine runs and the device loops' runs (neither moves
  while paused). The
  host peripherals' pushes (sensors, location, camera frames) are
  dropped while paused; the audio rings stay as they are. The adb
  forward and adb on the network keep listening; what they pass to the
  guest waits in its queues (a connection may wait for the resume, or
  time out on the computer's side). A pause refused changes nothing:
  `VAN_VM_PAUSE_E_NOT_RUNNING` (stopped, failed, stopping),
  `VAN_VM_PAUSE_E_LOADING` (starting, a run's own end or between the runs
  of a reboot: the caller may ask again; a run that ended for good, a
  halt or a failure, is `NOT_RUNNING` at the next ask),
  `VAN_VM_PAUSE_E_TIMEOUT` (not every vCPU parked at once in time: the
  guest runs on); a second pause returns 0.
  A stop while paused ends the run as from running, and the run's end
  ends the pause. Nothing of the guest's settings or data changes.
- The renderer's GPU gate (`van_vm_gpu_pause(timeout_ms)`,
  `van_vm_gpu_resume()`, `VAN_VM_ABI_VERSION` 12; gfx/README.md, The GPU
  gate), independent of a pause and before it: an iOS application closes
  it before iOS stops its GPU access (app/README.md, Background). The
  Android extension passes it to the renderer (`android_host.h`,
  `gpu_pause()`): no render thread takes another batch of the guest's
  commands, the compositor and the process cleanup wait, no frame and no
  readback (`van_vm_read_screen()` fails), the host decoders' pictures are
  dropped (their uploads refused), and the call waits at most `timeout_ms`
  for what the GPU was given to finish: 0, `VAN_VM_GPU_E_BUSY` (closed,
  the bound passed first) or `VAN_VM_GPU_E_NONE` (a renderer whose state
  says it has no gate: a host other than Apple's; nothing paused, the
  renderer not asked), with the reason. The guest runs on
  (its graphics wait: the guest's pipes fill and its writers wait). The
  gate holds across runs and before the renderer exists, which then
  starts with it closed (`runtime.log`: `android: the renderer starts
  with its GPU gate closed`). `van_vm_get_gpu_info()` gives whether it is
  closed (or held for the renderer to come), its closes, the last close's
  time, the refused readbacks and pictures, whether the renderer's probe
  has its context (`probe`: without it the closes do not wait for the
  GPU), and a lost GPU context with its reason.
- A lost GPU context (the renderer's probe finds its context reset:
  ANGLE's Metal device lost, gfx/README.md, The GPU gate) cannot be
  restored in the process (the renderer is once per process): the
  extension logs `android: the renderer's GPU context was lost (<reason>)`,
  the run in progress leaves the kernel as at a stop and ends `FAILED`
  with `the renderer's GPU context was lost (<reason>); Android cannot draw
  again in this process: open the app again` in `van_vm_info.error`
  (instead of a framework whose GL answers nothing restarting in a loop),
  and every later `van_vm_start()` of the process fails with the same
  words. A loss found while no run was in the kernel (loading, between
  two runs) ends the next run of the renderer at its start (`android: the
  renderer's GPU context was lost before this run`). A stop asked meanwhile is a stop (`STOPPED`, its error as it
  was); a run whose stop left a vCPU in the kernel fails with the
  kernel's error and the lost context's words after it (`vm_run_end.h`,
  `runtime-vm-run-end`).
- Displays: each start's display is its instance's (boot.json's skin
  and density, as prepare made them); the process's renderer takes it at
  the run's start (Android extension, above), so a start after a stop, in
  the same process, may have another display than the run before.
- Failures are the run's, not the process's: a start the process's
  renderer cannot serve (`android::renderer_serves()`: a display it takes
  in no case, torn down, another library, a display it cannot change to)
  fails in `van_vm_start()`,
  before the boot, with `the display WxH cannot start: <reason>`, and so
  does a guest with a Vulkan driver on a renderer that started without
  Vulkan (`android::renderer_serves_vulkan()`; Android extension, Vulkan);
  a run
  that ends in the kernel's panic (The freestanding kernel, below: an
  extension's init or start that fails is one, as the kernel panics on it)
  reports `FAILED` with `the kernel panicked: <message>` in
  `van_vm_info.error`. Either way the process lives on and a later
  `van_vm_start()` boots again. What still ends the process: the kernel
  host's cases (The freestanding kernel, below), the bounded waits of a
  run's teardown that would otherwise go on into freed memory (a device
  model's host call, transport task, timer callback or Bluetooth write
  still running 10 s into the board's destruction, an event loop's
  thread not stopped within 10 s, the network backend's receive still
  running 10 s into its detach: devices/README.md, Threading rules) and
  the engine out of memory (`van engine: out of memory`).
- Callbacks: the state (`STOPPED`, `STARTING`, `BOOTING`, `RUNNING` when
  QemuMiscPipe reports the boot completed, `REBOOTING`, `STOPPING`,
  `FAILED`), frames (on Apple hosts the IOSurface of the renderer's ring:
  gfx/README.md, Frames; only after guest posts), the guest's clipboard.
- Input: touches in display pixels to the virtio touchscreen's units
  (`vm_input.h`: the nearest unit whose pixel in Android's mapping is the
  point), Linux key codes of the stock qwerty2.kl to the virtio keyboard;
  on API 33 and 34, whose images lay that keyboard out with their own
  `qwerty.kl` (no COPY, PASTE, CUT, MOVE_HOME, MOVE_END, FORWARD_DEL and
  585), COPY to MOVE_END as the shortcuts of the same actions in a
  TextView: Ctrl+C, Ctrl+V, Ctrl+X, Alt+Left and Alt+Right (`vm_input.h`,
  `layout_events`; the paste key below too), and KEY_DELETE at its press
  through the guest's shell, `cmd input keyevent` with Android's
  KEYCODE_FORWARD_DEL (`shell_keycode`, `files::keys` in the files' quick
  lane: it returns once the focused window's key was dispatched); 585,
  which the app never sends, gives nothing there. API 33's `qwerty.kl` has no Ctrl
  either: there COPY, PASTE and CUT go through the shell as KEYCODE_COPY,
  KEYCODE_PASTE and KEYCODE_CUT, and the runtime keeps the Ctrl and Shift
  keys' state (`KeyRouter`, fresh at each start): a letter pressed while
  a Ctrl key is down goes through the shell with it, `cmd input
  keycombination` with KEYCODE_CTRL_LEFT, KEYCODE_SHIFT_LEFT when a Shift
  key is down, and the letter (the app's Select All, Ctrl+A; a hardware
  keyboard's Ctrl+Z), its up to nowhere. Committed text (`van_vm_text()`, an input method's): ASCII characters of
  the US layout as key presses (Shift around the shifted ones; one stroke
  at a time, the next once the guest's driver passed the last one's events
  on to evdev and 16 ms later: a burst overruns evdev's buffer of 64
  events for qwerty2 before Android's InputReader reads it), everything
  else (CJK, accented letters, emoji) through the guest's clipboard and
  the paste key (`KEY_PASTE`, a TextView's paste): the guest's clipboard
  service is set, and once the guest's clipboard monitor read the text,
  and 300 ms more for it to set the clip (it sends no echo), the key is
  pressed (`van_vm_paste()` does the same for any text). The guest's clip
  changes one at a time (a paste's, `van_vm_clipboard_set()`'s;
  `vm_input.h`, `ClipGate`), each no sooner than 1 s after the last paste
  key: the focused field reads the clip when it handles the key, and
  nothing tells the host when (text committed character by character
  would otherwise paste a later character twice). The 1 s is a fixed time,
  not a confirmation: a field that handles the key later than that reads
  the next clip. The stock image
  has no key path for such text (its input method is LatinIME, the
  emulator's ADB keyboard is not in it, and `input text` takes no
  non-ASCII text), so the paste is the input-method-safe way; the guest's
  clipboard keeps the text.
- The guest's keyboard: `van_vm_host.keyboard` at each start,
  `van_vm_set_keyboard()` at any time, returning at once (Guest settings).
- The guest's notifications: `van_vm_host.notifications` at each start,
  `van_vm_set_notifications()` at any time, returning at once, each
  message to `van_vm_host.notification`, a tap back with
  `van_vm_notification_open()` (Host bridges; Guest settings: the
  notification helper).
- The clipboard both ways: `van_vm_clipboard_set()` to the guest (kept for
  later runs; in its turn after a paste's clip), the guest's copies to the clipboard callback; each side's
  text is compared with what that side holds (services/README.md), so a
  host text the guest copied earlier is sent again once another replaced
  it, and the guest's copy reaches the host again after a host text.
- The kernel's log goes to `<logs>/kernel.log` (`van_kernel_host_options.log`);
  the other logs are van-run's. After a run whose vCPU did not leave the
  kernel on a stop (`VAN_VM_FAILED`, no run again in the process) the file
  stays open for the process, also after `van_vm_destroy()`: the vCPU's
  carrier may still log.
- The boot thread runs with the synchronous fault signals unblocked from
  its start (the state callbacks between runs included): a fault there
  takes the host's report (after a run) or the system's default action.

`van-vm-probe` (`tests/vm/`) drives the C API line by line with a
headless present sink; `runtime-vm-darwin` (integration, macOS,
`tests/vm/vm-test.py`) boots the installed image of `-DVAN_ANDROID_IMAGE`
through it and checks, with the guest's tools over the adb forward: the
boot and the launcher; the last frame's IOSurface equal to the renderer's
readback pixel for pixel; frames only after posts (in 10 s windows no
more frames than SurfaceFlinger presented, from its TimeStats' total
frames, but two of posts at a window's edges; none in a window of a
static screen, in which neither count moved, or, when the guest never
stayed still for four windows, none with the display off, where
SurfaceFlinger's count is not checked: TimeStats count frames that reach
no display; frames again after it); host composition (scrolling
Settings' list: at most a quarter of the frames SurfaceFlinger presented
composed by its client, from TimeStats' `clientCompositionFrames`, and the
host's composed frame of the settled list, `readback` of the probe, equal
to the guest's `screencap` in 98 % of the pixels within 16 per channel);
a tap on an empty spot of the home
screen in `getevent` with the mapped units and BTN_TOUCH and in the
dispatcher (`dumpsys input`) at its pixels; a tap on the launcher's Phone
icon opening an activity; KEY_HOME from the keyboard; every key
character of the US layout typed at once into the Settings search field
(all of them in the field, no input buffer overrun in logcat), text typed
over the selection with MOVE_HOME and MOVE_END moving the caret, CJK text
through the paste, the host's clipboard
pasted, the field's text copied back to the host's clipboard (Ctrl+A
from the keyboard, as the app's Select All sends it, `KEY_COPY`), the same copy again after a host text, a paste of that copy
after the guest's clipboard held another text, not replaced by a host
text set right after it (in a fresh, focused search
activity; up to three times, again only after a failure while logcat shows
the activity's window relaunched: a configuration change of the young
system recreates it); an in-process reboot and a second
boot; a stop within its bound that gives the guest's RAM back (the
probe's footprint falls by at least 512 MiB) and a start in the same
process; every boot on all of its vCPUs (`--vcpus`, default the runtime's;
the test runs with that default). `runtime-vm-test-script` (tooling) checks the script's frame
windows, its reading of the search field, its retry rule and its end of a
wait at once when the probe ended (a process that aborts) or the run ended
`FAILED` (with `van_vm_info.error`) on stand-ins.
With `--host` the probe gives the guest a synthetic `van_vm_host` (Host
bridges, below; with `--keyboard guest` its `keyboard` is the guest's),
and the test also checks that the ranchu camera provider
lists its camera (`vendor.qemu.sf.fake_camera` none), that its
acceleration is in the recent events of the guest's sensor service, that
`dumpsys battery` follows `van_vm_battery_set()`, that its network (1)
gives the guest's Wi-Fi the access point (`wifi: station ... joined`),
10.0.2.16/24 on `wlan0` and 64 KiB from an HTTP server on the host's
127.0.0.1 through 10.0.2.2, and that every host callback a run turned on
is off before the run's `REBOOTING` and `STOPPED` states, and the guest's
keyboard through the C API (Guest settings): the start's guest keyboard
wrote `show_ime_with_hard_keyboard` 1 (its log line; the shell its writer),
`van_vm_set_keyboard()` refuses 3 and sets the shell's 1 back to 0 within
60 s with the host's, the in-process reboot's run keeps the host's (the 0
read and left), and the start after the stop takes `van_vm_host.keyboard`
again (1).
`runtime-vm-darwin-display` (integration, macOS, `vm-test.py
--display-change`) starts the instance prepared at 720x1280 (320 dpi),
stops it, prepares it at 1080x1920 (420 dpi, its data kept) and starts it
in the same process, then at 720x1280 again: each run boots with the
first run's renderer at its display (`van_vm_info`'s display, the frames
and the surface of that size equal to the readback, `wm size` and `wm
density` in the guest, the runtime log's line of the renderer of an
earlier run), and the probe lives through all three.
`runtime-vm-darwin-pause` (integration, macOS, `vm-test.py --pause 30`)
pauses a booted guest for 30 s: a pause before the start refused as
`NOT_RUNNING`; the pause holds (`van_vm_info` paused, state `RUNNING`), a
second one answers at once; over the 30 s the probe's process takes at
most 0.3 s of CPU time (`getrusage`, every thread; about 0.03 s on an M2
Max, against about half a core running), no engine run starts, the
device loops run nothing (`van_vm_info`'s `loop_runs`) and no frame
comes; after the resume the pause is counted (one, its time), adb
answers, the guest's boot clock (`/proc/uptime`) gained the host's time
within 3 s and its monotonic clock (`/proc/timer_list`, adbd as root)
left the pause out within 3 s, `kernel.log` has the host's pause and
resume and the kernel's `host suspended for N s` with N the time paused,
`runtime.log` the hold of the three device loops (`3 device loops hold
(virtio, devices, sound)`) and their run, and they run again; a tap
brings a frame; a
stop while paused stops the guest, and a pause after it is refused.
`runtime-vm-darwin-ring` (integration, macOS, `vm-test.py --ring`) boots
a fresh instance with the probe's `vibrate` (each call logged with the
host's realtime) and virtual SIM; the shell's lines of Telecom's tag
(`STOP_VIBRATOR` in the system and the main log, `START_VIBRATOR`) give
no line of the runtime's reader; it rings four simulated incoming calls
(`van_vm_modem_incoming_call()`): answered (`KEYCODE_CALL`, then hung up),
rejected (`KEYCODE_ENDCALL`; at the runtime's hold of its stop the guest
paused 35 s), silenced by `KEYCODE_VOLUME_DOWN` (at the hold a vibration
of the shell's, 350 ms, 250 ms off, 350 ms) and then rejected, and
unanswered (the modem's 30 s); 3 s after each call's end `dumpsys input`
has the keyboard's vibrator not vibrating, and against Telecom's own
`START_VIBRATOR` and `STOP_VIBRATOR` (`logcat -v epoch --uid=1000`, the
guest's realtime moved to the host's by the fastest of 20 exchanges with
a guest shell's `$EPOCHREALTIME`, at most 20 ms each) the ring's plays
are `vibrate(1000, 255)` 2 s apart (within 150 ms); the runtime's hold of
each `STOP_VIBRATOR` (its log line, the host's time at which a watcher of
`runtime.log` saw it, every 20 ms) comes within 2 s of it, the host's
vibration ends within 100 ms of the hold and no play of the ring comes
after the hold (12 s watched; a play that the guest stepped between the
stop and the hold is noted), another vibration reaches the host after
the unanswered call's stop (the missed call's notification), and each
vibration that the guest's service forwarded to the input devices but
the ring's and the silence's (`dumpsys vibrator_manager`: the shell's and
the missed call's notification's, both wanted) has a host play from 0.25
s before to 0.5 s after it; the runtime's silence never failed, and one
waited for the guest's pause.
`runtime-vm-darwin-gpu` (integration, macOS, `vm-test.py --gpu-cycles 10
--metal-refuse <gfx/tests' metal_refuse library>`) checks the GPU gate
across 10 background stays of a booted guest kept drawing by swipes, with
Metal refusing the probe's command buffers in the background as iOS does
(the library inserted with `DYLD_INSERT_LIBRARIES`): odd stays as the
app's (`van_vm_gpu_pause()`, the refusal, `van_vm_pause()` 2.5 s later,
back after 2 s), even ones a background right after the foreground (0.4
s, no pause); no command buffer reaches Metal in the background, none
fails on the GPU, `runtime.log` has no `Failed to create EGL fence sync`,
logcat no RenderThread crash, the crash buffer no new fatal signal, the
GPU context is kept, the gate closed 10 times, the renderer's probe
has its context (`probe=1`) and at least 20 of the frames
SurfaceFlinger presented through the stays were host composition's (its
TimeStats' frames less its client composition's); then one command buffer
that fails on the GPU ends the run `FAILED` with the lost GPU context's
words and a later start is refused with them. `--no-gate` runs the stays
without the gate: buffers reach Metal in the background and the check
fails (on an M2 Max 737 in the first stay, a GPU timeout, the frames
stopped).
`runtime-android-gpu` (unit) checks the extension's side of the gate with
the stand-in renderer: a pause before the renderer held and the renderer
started with its gate closed, a resume, a close's bound and its reason
(`VAN_VM_GPU_E_BUSY`), the state in `gpu_info()`, a lost GPU context to the
run's log and the embedder once and in `gpu_lost()` for the rest of the
process, and to the embedder again at a later run's start;
`runtime-android-gpu-none` (unit) a renderer without the gate: never asked
to close, a pause `VAN_VM_GPU_E_NONE` with that reason, nothing paused.
`runtime-vm-run-end` (unit) checks how the boot thread ends a run: a
halt, a reboot, a run the lost context ended, a stop meanwhile and a stuck
vCPU with their states and errors.
`runtime-vm-darwin-image-pause` and `-pause-stuck` (integration, macOS,
`tests/vm/test_vm_image.cpp`) check the same API on the kernel host's
stand-in image: refused before a start, `LOADING` or held right after
it, held during the boot (`BOOTING`) with no engine run and no CPU time,
resumed and counted, stopped while paused; a pause of vCPUs that never
reach a stop point fails with `VAN_VM_PAUSE_E_TIMEOUT` and its reason,
the guest running on; `-pause-end`: a pause while a run ends by itself
(the image's end mode, which asks for a reboot) is `LOADING` with `the
run ends by itself`, as is every ask over the reboots that follow.
`runtime-android-vulkan` (unit) checks the renderer's Vulkan for the
guest's driver with the stand-in renderer and an embedder that keeps it: a
guest with a driver gets the host's default library (MoltenVK on Apple
hosts, an option's library elsewhere) and starts with the device in the
log, a guest without one then gets the same renderer;
`runtime-android-vulkan-refused` (unit) a renderer whose Vulkan does not
start: the run is refused with the driver and the library named, the
renderer kept for a guest without a driver, `renderer_serves_vulkan()`
refusing a guest with one and the run's start refusing it before its
display reaches the renderer (a renderer with Vulkan serves both).
`runtime-android-renderer` (unit) checks the extension's side with the
stand-in renderer: the display given to the kept renderer once per change,
`renderer_serves()`, a refused display failing the run's start, a display
the renderer takes in no case and another display while guest
connections of an earlier run are open failing it before the renderer is
asked, a torn-down renderer.
`runtime-vm-input` (unit) checks the touch units against Android's mapping
back, the US layout's keys (each one of qwerty2.kl's), the text plan and
the clip's turns (one change at a time, none sooner than the hold after a
paste key, from another thread too).

## The guest's files (`van_vm_files_*`, `van_vm_install_apk`)

`android/guest_files.*` reaches the run's files through the guest's adbd
over the board's vsock (its port of the adb forward, 5555; the image sets
`ro.adb.secure=0`, so no authentication), as adb's host side does, and
`src/vm_files.cpp` is `van/vm.h`'s C API on it (from `VAN_VM_ABI_VERSION` 4).

- What it reaches: adbd runs every operation as the shell user (uid 2000,
  SELinux domain `shell`, the groups `sdcard_rw`, `ext_data_rw` and
  `ext_obb_rw` among others): the shared storage
  (`/storage/emulated/0`, which `/sdcard` names too, through the guest's
  FUSE daemon, so the media provider sees the changes), what the shell
  user may read elsewhere (`/system`, `/product`: an APK of the image's),
  and `/data/local/tmp`. A folder it cannot read (`/data`, another app's
  data) fails with `no access`. The writes (push, mkdir, rename, remove)
  stay within the storage, which itself is never renamed or removed.
- Paths: absolute, in UTF-8 (the guest's bytes), without `.` or `..` or a
  NUL, at most 1024 bytes; a push's folder somewhat less (adbd takes at
  most 1024 bytes for SEND's argument, the hidden file's path, a comma and
  its mode: a longer one fails with `the folder's path is too long for a
  push` before anything is sent). Names with spaces, quotes, `$`, CJK
  pass unchanged (the sync protocol takes them as bytes; the shell's
  commands single-quote each path); names the storage's FUSE daemon
  refuses (`" * : < > ? \ |` and control characters, newlines among
  them) fail a push with `the storage refused the name`, and mkdir and
  rename with the guest tool's words.
- Transport: adb's (`guest_adb.h`'s messages: CNXN, OPEN, WRTE answered
  by OKAY with one WRTE in flight per stream, CLSE). Listings, stats and
  transfers are the file sync service (`sync:`; AOSP
  `packages/modules/adb` `SYNC.TXT`): LIST or LIS2 (DENT, DNT2 and DONE),
  STAT or STA2 (the v2 records, with 64-bit sizes and an errno, where the
  guest's banner lists `stat_v2` and `ls_v2`; links followed with STA2),
  SEND (DATA chunks of at most 64 KiB, DONE with the host file's time,
  OKAY or FAIL) and RECV (DATA chunks, DONE or FAIL), QUIT. The rest are
  commands of the shell service, each ending in its exit status
  (`{ <command>; } 2>&1; echo @rc=$?`): `mkdir`, `mv` (refused when
  anything has the new name), `rm -rfv` (a line of `.` for every 64
  entries it removed, so a long removal stays within the bound without
  progress; its errors pass, and anything left fails it with `some of it
  could not be removed`), `df -k` (the free space: the shell user's
  available blocks), `pm`.
- A push writes a hidden `.van-partial-<pid>-<n>` beside its target and
  renames it over the target at its end (a folder of that name refuses
  it; a file it replaces stays whole until then); a failed or cancelled
  push removes it, also when the storage refuses the target's name at
  that rename (one left by the run's stop stays). A pull writes
  `<host>.partial` and renames it.
- An install (`van_vm_install_apk()`): the host's APK pushed to
  `/data/local/tmp/van-install-<pid>-<n>.apk`, or a guest file copied
  there in the guest (the installer cannot read the FUSE storage's
  files; that `cp` has `pm install`'s bound, as it says nothing until it
  ends); `pm install -r -t <copy>` (a newer or the same version replaces
  an installed one; test packages allowed), the copy removed in the same
  shell command and again after a failure. The result: pm's text without
  a Java stack's frames (`Success`, `Failure [INSTALL_FAILED_...: ...]`,
  or a parser's exception), its `INSTALL_FAILED_...` /
  `INSTALL_PARSE_FAILED_...` code, the package (the one of `pm list
  packages -f` that is new or has a new code path), its `versionName`
  (`dumpsys package`) and its dexopt status (`pm art dump`'s primary
  ABI's `[status=...]`; on Android 13, which has no `pm art`, the same
  line of its `dumpsys package` Dexopt state).
- Big APKs: installd ends dex2oat after 570 s whatever
  `ro.hw_timeout_multiplier` says, and on the iPhone's emulated CPU a
  large app's `speed-profile` compile (an APK with a baseline profile)
  runs past it, which leaves the package `run-from-apk` (every start
  then verifies its classes at run time). `VAN_VM_INSTALL_VERIFY` makes
  this one install's dexopt `verify` (`pm install
  --dexopt-compiler-filter verify`): no compiled code, but verified dex
  that starts without that cost. It is a per-install option of the
  package manager from API 35 on; before (Android 13 and 14, whose `pm
  install` refuses the option as unknown) the install takes the guest's
  own filter, which for such an APK may run to installd's limit, and the
  runtime then compiles the one package with `pm compile -m verify -f`
  (its log line; `getprop ro.build.version.sdk` tells the level): there
  the flag does not shorten the install itself (no option of their `pm
  install` skips or limits its dexopt; their `pm.dexopt.install` is
  `speed-profile`, which compiles only with a profile the level reads:
  the image's 178 to 194 MiB WebView APK, without one, installs as
  `verify` in 2 to 3 s on the build server; not measured on an iPhone). The
  guest's `dalvik.vm.*` and `pm.dexopt.*` defaults
  stay as the image has them, and the guest's own background dexopt
  later compiles the package as it compiles any other. On the Mac the
  image's 215 MiB WebView APK installs with it in 6.8 s (`verify`), its
  push takes 0.8 s and its pull 1.7 s (`runtime-vm-darwin-files`); not
  measured on an iPhone.
- Baseline profiles (`android/apk_profile.*`): a host APK built by the
  Android Gradle plugin carries the profile of its startup code as
  `assets/dexopt/baseline.prof` (ART's profile version 010; its
  `baseline.profm` is not read: the type ids 015 needs come from the dex
  headers). Before the push the runtime reads the guest's API level
  (`getprop ro.build.version.sdk`), checks the profile against the APK's
  own `classes*.dex` (each profile dex matched by its checksum, the zip
  entry's CRC-32, and its method ids, as profman matches them; classes and
  methods within the dex's ids), writes it in the version that ART reads
  (010 on API 28-30, 015 from API 31; no dex metadata before 28) as the one
  stored entry `primary.prof` of a zip, and pushes that `.dm` beside the
  APK. The two go in one install session: `pm install-create -r -t`
  (with `--dexopt-compiler-filter verify` under `VAN_VM_INSTALL_VERIFY`,
  from API 35 on),
  `pm install-write -S <size> <session> base.apk <copy>` and `base.dm`,
  `pm install-commit`. The package manager keeps `base.dm` beside the
  installed APK and the install's dexopt makes it the package's reference
  profile: `pm art dump` says `[status=speed-profile] [reason=install-dm]`
  (without a `.dm`: `[status=verify] [reason=install]`, as the profile
  exists only after the app's own runs). Under `VAN_VM_INSTALL_VERIFY`
  that install stays `verify`; the guest's later background dexopt
  (`speed-profile`) takes the `.dm`'s profile as it would a profile of the
  app's runs, and a compile that installd ends keeps the `verify`
  artifacts. The app asks for it on an iPhone or iPad for every host APK
  with a baseline profile (app/README.md, Apps): the install-time
  `speed-profile` compile was measured on a Mac and the build server only,
  and one that installd ended at a first install would leave the package
  `run-from-apk`; there the `.dm` changes a start only once the background
  dexopt compiled the package. A session that fails before its commit, or
  a commit that refuses the `.dm` (`INSTALL_FAILED_BAD_DEX_METADATA`),
  installs again without it. No `.dm` for a guest file, an APK without a profile, one
  whose profile matches none of its code or cannot be read, an unknown
  API level, or an install under `VAN_VM_INSTALL_VERIFY` before API 35,
  whose install keeps the guest's own filter and would compile the
  profile's methods (`without a .dm (the verify filter before API 35)`;
  the verify compile after it, as for big APKs). The log says which, with the profile's counts and the
  result's dexopt status: `android: files: install of a 10.7 MiB APK with
  a .dm of its baseline profile (profile 015: 1 dex files, 10018 hot,
  10858 startup, 10859 post-startup methods, 2937 classes): copied in
  1.1 s, pm install 8.4 s: Success` and `android: files: installed
  com.fsck.k9 25.0: dexopt speed-profile` (else `without a .dm (<why>)`).
  `van-apk-dm <apk> <api level> [<out.dm>]` (host tool) prints what an APK's
  gets. Measured: docs/optimization-history.md.
- Lanes (`VAN_VM_ABI_VERSION` 8): two per process, sharing no lock with
  each other or with the runtime's other guest shells (the fingerprint
  requests' stream, the settings, the cutout check), each operation on adb
  connections of its own (the guest's adbd takes every vsock connection
  as a transport of its own; it sets no limit on their number).
  - Quick operations: list, stat, space, mkdir, rename and the removal of
    anything that is not a folder (its `lstat`: a link is no folder). Up
    to 4 run at once (`kQuickMax`); another waits up to 30 s for a slot,
    then fails with `too many file operations of the guest at once`.
    They never wait for a transfer.
  - Transfers: push, pull, install and the removal of a folder. One at a
    time, in the order of their calls (a ticket queue): a later one waits
    for the ones before it, each bounded by its own waits, and its
    progress gets `VAN_VM_FILES_QUEUED` (done: the transfers ahead of it,
    the running one included) once it has to wait, at each new place and
    every 250 ms; its cancel takes it out of the queue before anything of
    it reached the guest. A removal takes its place in the queue at its
    call, before its `lstat` says whether it is a folder's (a push called
    while that `lstat` runs comes after it), and gives the place up when
    it is not. A transfer without progress (`NULL`, or a folder's removal,
    which has none) has no cancel and no deadline of its own in the queue:
    it waits as long as the ones ahead of it run, or until the run's stop.
  - The lanes are not ordered with each other: a caller keeps its quick
    operations off the paths of its running and queued transfers and the
    folders they are in. A push writes a hidden `.van-partial-*` file in
    its target's folder and renames it over the target at its end
    (`mv -f`): a rename of that folder (or of one above it) while it runs
    fails the push and leaves the partial file in the moved folder (a
    folder's removal is a transfer and waits for it), and an entry
    made at the target before its end is replaced (a folder there fails
    the push). The application refuses such operations while its queue
    holds the transfer (`app/README.md`, Guest screen: Transfers).
- Bounds: every wait 30 s without progress (the guest's bytes, credit or
  answer), `pm install` up to 30 minutes; the caller's progress (at least
  every 250 ms, and at an operation's start and end) cancels it; the
  extension's stop (`android_stop()`, before the board goes) refuses new
  operations, cancels the ones in progress and the queued ones (`the
  guest stopped`) and waits up to 10 s for their end (they see it within
  50 ms; one still running then aborts the process, as it would use the
  freed vsock). Before the guest's init started adbd an operation fails
  with `the guest's adbd is not listening yet`; without a run, `the guest
  is not running`.
- Log lines (`runtime.log`): `android: files: pushed N MiB in S s`,
  `pulled`, `install of a N MiB APK (verify filter): copied in S s, pm
  install S s: Success`.

`runtime-guest-files` (unit) checks the records against SYNC.TXT's
layouts written out by hand at every split, paths, quoting and the tools'
output, and every operation over a guest's vsock driver (devices/tests/
support) with a fake adbd that serves `sync:` from an in-memory file
system and `shell:` by running the commands' branches and cleanups as
written (an `if`'s tests, `mv` that refuses the storage's refused names,
`rm`, pm's tail; v2 and v1 banners, odd names, a link, a size over 4 GiB,
an unreadable folder, a FAIL, a refused name without a partial file left,
a SEND over 1024 bytes, a removal longer than the bound kept going by its
heartbeat, never two WRTEs in flight, a cancel, the run's stop, a silent
guest, no run) and the lanes, the fake serving each connection on its
own: every quick operation within a second while a 200 MiB push runs
(before its end; 32 MiB under the sanitizers), the transfers in the order
of their calls with their
places, a queued one's and a running one's cancel, a folder's removal in
the order of its call (a push called while its `lstat` waits for the
guest runs after it), a file's removal holding its place only until its
`lstat`, the stop ending running and queued ones, at most 4 quick
operations at once and one that waited past the bound refused; the order
these cases check waits on the fake guest's events, never on time, and
their bounds scale under the sanitizers (`host-asan`, ThreadSanitizer).
`runtime-vm-darwin-files` (integration, macOS, `vm-test.py --files`)
checks them on the booted image against the guest's own tools (module
docstring), the lanes too: `/sdcard` listed 5 times alone, then every
200 ms while 200 MiB are pushed: at least 3 listings end before the push
does, nine in ten within a second and each within 3 s (a listing behind
the push would wait for its end); the median, the 90th percentile and the
most of both sets are logged.

## Host bridges (`van_vm_host`)

The guest's peripherals that an application's bridges feed (`van/vm.h`,
`VAN_VM_ABI_VERSION` 3 and later): one versioned struct, `van_vm_host`
(`VAN_VM_HOST_VERSION` 8: version 1's fields, then `vibrate` (2), then
`fingerprint_request` (3), then `keyboard` (4), then `bluetooth` and its
callbacks (5), then `cellular` (6), then `outgoing_calls` and
`call_handoff` (7), then `notifications` and `notification` (8)), says
what the host offers, and pushes feed the run in progress. The
application's
host bridges build it at each start (`app/README.md`, Host bridges);
without a `van_vm_host` the guest sees the stock emulator's defaults (the
sensors at rest, no location, its own test-scene camera, boot.json's
battery).

- `van_vm_set_host()` checks and copies it while no run is in progress
  (`src/vm_host.*`, `copy_host()`: a version other than 1 to
  `VAN_VM_HOST_VERSION`, a size below that version's, a sensor bit past
  the last sensor or of one the guest's sensor HAL lacks (15 rgbc light,
  18 heading, 19 off-body detect: its list has an empty entry for the
  first and none for the others), more than two cameras, a camera
  without a size or with a size that is odd or above 1280 on a side, a
  bad facing, orientation, audio, network, keyboard, cellular or
  outgoing calls value, `VAN_VM_OUTGOING_HOST` without `call_handoff`,
  and a `bluetooth` other than 0 or 1 or of 1 without all three of its
  callbacks, are refused with the reason); `van_vm_start()` takes it for
  all of that start's runs.
  The caller's `size` is its `sizeof`: the runtime reads the fields up to
  it and the rest as 0 (a version 1 caller's struct ends before `vibrate`,
  which is then NULL, a version 2 caller's before `fingerprint_request`,
  which is then NULL, a version 3 caller's before `keyboard`, which is
  then `VAN_VM_KEYBOARD_DEFAULT`, a version 4 caller's before
  `bluetooth`, which is then 0, a version 5 caller's before `cellular`,
  which is then 0, a version 6 caller's before `outgoing_calls`, so its
  calls are simulated and none reaches it: an emergency call fails at
  once, a version 7 caller's before `notifications`, which is then
  `VAN_VM_NOTIFICATIONS_DEFAULT` without a `notification`), not the bytes
  past its own struct, and a later version only appends fields;
  `notifications` past `VAN_VM_NOTIFICATIONS_ON`, or `ON` without
  `notification`, is refused.
- The Android extension takes it at each run's init through the embedder
  (`android/android_host.h`, `Embedder::host`) and gives the pipe services
  (`services/`, `VanServicesHost`):
  - sensors: the mask `kDefaultSensorsMask | host.sensors` (the stock set,
    ids 0-10 and 17, and the host's); the guest's enables and periods
    (the union of its clients, at least `sensors_min_period`) go to
    `sensor_enable` only for the host's sensors, an uncalibrated twin's
    (9, 10, 17) as its calibrated sensor's (2, 1, 0) when the host feeds
    that one and not the twin (`host_sensor_for()`: on while either is,
    at the faster period); `van_vm_sensor_event()` sets a sensor's values
    (a calibrated one also sets its uncalibrated twin), which the services
    report at the guest's period;
  - location: with `host.location` the guest's GNSS HAL's start and stop
    go to `location_enable`; `van_vm_location_update()` gives the fix,
    which the services send as `$GPGGA` and `$GPRMC` and repeat each
    second (the API 37 GNSS HAL takes the fix from these two alone and the
    framework's gps provider reports it, with 0 satellites, a fixed 5 m
    accuracy whatever `horizontal_accuracy_m` is (that sets only the HDOP)
    and speed and bearing as measured, 0 when unknown);
  - cameras: `host.cameras` are the qemud camera list (so the boot
    property `qemu.sf.fake_camera` is `none`, the ranchu provider lists
    them and Google's emulated camera lists none); the guest's start at
    one of a camera's sizes goes to `camera_start` (-1 fails the guest's
    open; a second guest client at the same size shares the start; a
    size the camera does not list fails without a call), its stop to
    `camera_stop`; `van_vm_camera_frame()` copies a frame of the
    started size (NV21, full range) into the camera's latest-frame buffer
    (`vm_host.h`, `LatestFrame`: one copy under a short lock; another size,
    or none started, is dropped), from which the services read each frame
    the guest asks for, so no application code runs for a frame (the
    same frame again until the next; `android_host.h`, `camera_counts()`:
    the frames pushed, dropped, read and read new since the start);
  - the battery: `van_vm_battery_set()` updates the board's
    goldfish_battery now and at every later run's start (after boot.json's;
    `battery_state()`: a percent below 0 is unknown, shown as 100 % on
    external power; charging implies external power);
  - the fingerprint: `van_vm_fingerprint_touch()` to the guest's
    fingerprint HAL;
  - the guest's fingerprint requests: with `fingerprint_request`, the
    host hears when the guest waits for a finger (`android/
    fingerprint_requests.h`). The stock HAL (API 37's
    `android.hardware.biometrics.fingerprint-service.ranchu`, AIDL
    `IFingerprint/default`) sends nothing on its qemud
    `fingerprintlisten` channel when a session starts or ends an
    authenticate or an enroll (one `listen` per session, then only the
    host's touches), but logs each step at debug level under its tag;
    and the lock screen authenticates while the display sleeps as well (a
    rear sensor wakes it), so a request counts only while the guest is
    awake. Android 13 (API 33) has a HIDL HAL instead
    (`android.hardware.biometrics.fingerprint@2.1-service`), which logs
    no session's steps: there the host hears no request (the app's Face
    ID automatically says it is not available). From the guest's boot
    completion on, a thread of the
    extension's runs one long-lived `logcat -b main,system -v tag -s
    fingerprint-service.ranchu:V PowerManagerService:I
    BiometricStateCallback:D` through the
    guest's adbd (`android/guest_adb.h`, `guest_shell_stream()`), again
    after a stream that ended (5 s, doubling up to 60 s), cancelled by
    the run's stop (seen within 250 ms: once a stream's history is over
    its thread wakes for the guest's lines and 4 times a second); no
    polling and no guest setting. A session's request
    is `authenticate` from `AUTHENTICATING operationId=`, `enroll` from
    `ENROLLING_START hat.userId=`, and none again at a success, the
    enrolment's last step (`left=0`), a lockout, `onError(...)` (but a
    refused call: `incorrect state`, `` `hat` is invalid ``),
    `DETECTING_INTERACTION`, a new or terminated session; a wrong finger
    (`onAuthenticationFailed`) keeps it. The HAL's lines name no client:
    Settings' fingerprint list authenticates only to show which print a
    touch matched, and again within 0.1 s of each identified touch, so an
    authenticate whose client the framework started just before it, not
    finished, is the list's is its identify and no request: the
    framework's `State updated from <a> to 4, client {...
    .FingerprintAuthenticationClient, ..., owner=com.android.settings,
    ...}` (4: neither the lock screen's 2 nor a BiometricPrompt's 3; a
    later start or `Client finished` ends it, one authenticate takes it).
    The guest is awake from its boot
    and from `Waking up from` to `Going to sleep due to` or `Sleeping
    (uid`. The host's request is the last changed session's while awake,
    else none; each connection's history (what the logs still hold) is
    applied without a call (until 500 ms quiet, 5 s at most), then each
    change is one call `fingerprint_request(kind)` (enum
    `van_vm_fingerprint_request`: 0 none, 1 authenticate, 2 enroll), on
    that thread, a few ms to a second after the HAL's change. Settings'
    enrolment is two enroll sessions (its find-sensor step cancels after
    the first touch; the enrolling step starts 0.2 s later), the stock
    HAL's enrolment two touches. The runtime log has `android: fingerprint
    request <none|authenticate|enroll>`, `android: fingerprint requests:
    the guest's log read (connection <n>: ...)` and, for each identify of
    the list after a connection's history, `android: fingerprint
    requests: Settings' fingerprint list listens to identify a touch: no
    request`;
  - audio: `host.audio`'s directions to the process's rings
    (`src/host_audio.h`); network: 1 adds `wifi.backend = slirp` to the
    start's option file (The Wi-Fi: the access point on the slirp
    network; the guest's `captive_portal_mode` 0, Guest settings), 0
    leaves the access point off; `van_vm_set_host()` refuses 1 in a build
    without libslirp;
  - cellular: 1 adds `net.backend = slirp` and `ext.android.sim = on` to
    the start's option file (the modem's virtual SIM: Android 17's radio
    HAL finds a SIM, "Virtual SIM" on "Virtual Network" (the stock
    emulator's network code, 310 260, the one whose data APN the image
    has), registered at home over LTE with four bars; its data calls
    take eth0, virtio-net, on a slirp network of its own, the host's
    network as the Wi-Fi's, also with `network` 0 (the guest's
    `captive_portal_mode` 0 as with `network` 1: Guest settings); its
    calls as below; an SMS is taken and dropped, shown
    sent; devices/README.md, `AtModem`), 0 no SIM card ("No service");
    `van_vm_set_host()` refuses 1 in a build without libslirp;
  - calls (version 7; devices/README.md, `AtModem` and `Calls`): on the
    virtual SIM's network the guest's calls are simulated: an outgoing
    one dials for 1 s, alerts (the other side rings) for 3 s, then is
    active until the guest ends it; `van_vm_modem_incoming_call(vm,
    number)` (any thread; NULL or "" an unknown caller, else '+' and up
    to 20 digits, or up to 20 digits) rings the guest (RING every 3 s)
    until it answers or rejects it, or 30 s pass (a missed call); hold,
    resume, a waiting call, a conference and its split, mute and DTMF as
    Android drives them (the radio HAL's AT+CHLD, ATA, ATH, AT+CMUT,
    AT+VTS). The other side is silent (no audio reaches the call; it is
    for testing apps). `van_vm_modem_incoming_call()` is -1 without a run,
    without the virtual SIM registered (cellular 1, the guest's radio on),
    while another call rings or is being set up, with 7 calls (the
    modem's state at the call, `android: modem: the host's incoming call
    refused ...`) or for a bad number; a change of the guest's in the
    moment before the modem takes it still drops it (logged). A call is
    handed to the host instead (`call_handoff(opaque, VAN_VM_CALL_DIAL,
    id, number, emergency)` on the device models' event loop; the number as Android
    dialled it, valid during the call) when it is to an emergency number
    (always, whatever `outgoing_calls` says, with the virtual SIM or
    without: one of 110 119 120 122 112 911 999 000 08 118, or any
    number Android dials through its emergency path, the radio HAL's
    `ATD<number>@<categories>,#`: Android's emergency number database
    for the network's country, its defaults and the SIM's; the image has
    no `ril.ecclist` and the virtual SIM no EF_ECC), or when
    `outgoing_calls` is `VAN_VM_OUTGOING_HOST` (every outgoing call; the
    calls stay simulated without `call_handoff`); the guest's call dials
    until the host's `van_vm_modem_handoff_state(vm, id, state)`:
    `VAN_VM_HANDOFF_ACTIVE` makes it active, `VAN_VM_HANDOFF_ENDED` ends
    it (the host's call ended, or its user cancelled it: Android shows a
    normal end, as its radio HAL reports no cause), `_DIALING` changes
    nothing. The guest's end of a hand-off (or the run's end) is
    `call_handoff(opaque, VAN_VM_CALL_GUEST_ENDED, id, NULL,
    emergency)`: the host's call, if any, goes on (no host API ends a
    phone call). Without `call_handoff` an emergency call fails at once
    (it is never simulated). `van_vm_modem_set_outgoing_calls(vm,
    outgoing)` changes the choice for the run in progress at once and
    for the start's later runs. The log has each hand-off without its
    number (`android: call hand-off <id>: the guest dialled[ an
    emergency number], to the host`, `...: the host's call
    dialling|active|ended`, `...: the guest ended its side`);
  - vibration: the guest's oneshot and step waveform vibrations reach
    `vibrate(duration_ms, amplitude)`. Android sends vibrations to
    input-device vibrators when its Settings.System
    `vibrate_input_devices` is 1, and its InputManager plays only oneshot
    and step waveforms there: prebaked effects (click, tick: touch haptic
    feedback), primitives and a long press's feedback never reach the
    host, and the image's own vibrator (AOSP's example HAL) drives no
    device. The keyboard's key presses reach it through the keyboard
    haptics overlay (Guest settings: LatinIME's are a 12 ms oneshot);
    the rest of touch haptic feedback stays prebaked, as no overlay in
    the guest's data reaches system_server's mapping of it (its resources
    are the image's own). The virtio keyboard has
    one (EV_FF FF_RUMBLE, our kernel's `virtio_input` force feedback:
    `kernel/README.md`, `devices/README.md`), whose rumble plays and stops
    the extension turns into calls on the device models' event loop
    (`vm_host.h`, `Vibrator`): a play is its duration (`UINT32_MAX` for
    one until stopped) at the larger magnitude's high byte, at least 1
    (Android's 0-255 amplitude, which EventHub sends as `a << 8`,
    exactly), replacing the one before; a
    stop of the vibration that plays, before its end, is `vibrate(0, 0)`
    (Android's own stop at the end is no call). A step waveform reaches
    the host step by step: each on step a play of its length, an off step
    no call (the play before it ends by its length), so Telecom's ring (0
    ms off, 1000 ms at 255, 1000 ms off, repeating from the second step)
    is `vibrate(1000, 255)` every 2 s. With `vibrate`, the
    extension sets the guest's `vibrate_input_devices` to 1 where the
    guest's data never had it and installs the keyboard haptics overlay
    where it has none (Guest settings).
  - the ring's end (`android/ring_vibration.h`; API 31 on, where Android
    forwards vibrations to input devices): Android's vibrator service
    ends its record of a vibration it forwarded at once, its cancel
    (Telecom's stop of the ring among them) never reaches the input
    device's vibrator, and InputReader steps a repeating waveform by
    itself until another vibration of the input devices replaces it.
    With `vibrate`, from the guest's boot completion one long-lived
    logcat of Telecom's `START_VIBRATOR` and `STOP_VIBRATOR` lines is
    read: the system log, only the lines that uid 1000 (system_server)
    wrote (`--uid=1000 -v brief -v uid`: any app or the shell may log
    Telecom's tag, which is no event), through the guest's adbd, on a
    thread of its own, again after a stream that ended (5 s, doubling up
    to 60 s). Before API 35 the silence below runs as root: where `su 0`
    gives none (a user build, the Play Store images) the reader does not
    start and the ring vibrates on after its stop as without it
    (`android: ring vibration: not read: before API 35 the ring's end
    needs root, ...`). At a stop (answered, rejected, missed, silenced by
    a key, the caller gone) while no hold is in effect (`RingHolds`; a
    stop while held is part of that hold) the host's vibration is held
    (`Vibrator::hold()`): the ring's shapes are those of its plays before
    the latest (since 2 s before its start was read; the latest's alone
    where it is the only one); where the latest is of another shape, a
    vibration that replaced the loop already (a missed call's
    notification that came before the stop was read), nothing is held;
    otherwise the ring's play in progress gets `vibrate(0, 0)`, its
    loop's plays meanwhile are no call, and a play of another shape plays
    and ends the hold (it replaced the loop in the guest). 1 s after the
    stop (a vibration that comes in that time, a missed call's
    notification's 0.4-0.8 s after the stop, ends the hold itself) the
    silence's thread vibrates the input devices once with one step of 1
    ms at amplitude 0 (`cmd vibrator_manager synced -f -d van-ring-end
    waveform -a 1 0`, as root before API 35), which replaces InputReader's
    loop: tries of at most 10 s, 1 s apart, 3 that count, at most 20 in
    all; a try that the guest's pause (`van_vm_pause()`, the app in the
    background) overlapped does not count and the next waits for the
    resume. Then, or when the silence failed (logged: the guest's ring
    may then vibrate on), plays reach the host again; a `START_VIBRATOR`
    (the next call's ring replaces the loop), a play of another shape or
    the run's stop end a hold before it, its silence then not sent, or
    cancelled. The stop is read 0.02-0.9 s after Telecom wrote it on the
    Mac (the longest in a stall of the whole guest; unmeasured on an
    iPhone): a play of the ring's loop that the guest steps before that
    reaches the host and the hold stops it. A ring-shaped vibration that
    starts in the hold (from the stop as read to the silence's end: 1 s
    and the silence's time, 0.15-0.55 s on the Mac, unmeasured on an
    iPhone) is dropped with the loop's, and a vibration that starts while
    the silence is in the guest's adbd (a late notification's, the next
    call's ring) may be replaced by it. It changes no setting: the silence
    is one vibration of the shell in `dumpsys vibrator_manager`'s recent
    vibrations. The log has `android: ring vibration: <call> stopped
    ringing, the host's vibration held` (or `...; a vibration of another
    shape replaced the ring's already, the host's vibration not held`),
    `...: the guest's input-device vibrators silenced in N ms (tries T,
    the guest's pauses since the stop P)` and the release with the plays held
    back, or `<call>: the silence not sent (<why>)`. Other repeating
    vibrations whose only end is a cancel (an alarm's, an insistent
    notification's) leave no trace in the guest's logs and still vibrate
    until a later vibration replaces them.
  - the display cutout (`android/guest_cutout.h`): an embedder that
    draws the display under a sensor housing names overlays of the image
    in the boot's default overlays, boot.json's
    `androidboot.vendor.overlay.theme` (`;`-separated package names; a
    prepare `props` option; app/README.md, Guest screen: the framework's
    emulator cutout, which Android's overlay manager enables at the boot
    as a default overlay, and SystemUI's status bar padding, which has no
    category and is not); the guest keeps an enabled overlay enabled in
    its data. The window manager and SystemUI lay out with the overlays'
    state at the boot's start, except that the data's first boot lays
    out with the overlay manager's default overlays and SystemUI with what
    was enabled before its process started: an overlay enabled later takes
    effect at the next boot (disabling one early in a boot takes effect at
    once). The extension keeps the boot's overlays in effect, by the
    record `<instance>/guest-cutout` (the overlays in effect for the data:
    `<overlay>;<overlay> userdata=<device>:<inode>`) and whether the
    userdata disk was ever mounted (an ext4 superblock as prepare writes
    it: its magic, no mount time or count): a boot whose overlays the
    record has for this userdata changes nothing; another boot that names
    overlays, from the run's start on a thread of its own, one try a
    second (up to 30 minutes, cancelled by the run's stop) through the
    guest's adbd (`guest_adb.h`), as soon as the guest's overlay service
    answers (`cmd overlay list`): turns off the recorded overlays it does
    not name, enables those it names that are off (`cmd overlay enable`,
    noting whether SystemUI runs yet: `pidof`), writes the record of the
    overlays then in effect (one the overlay service refused to enable
    stays out of it and one it refused to turn off stays in, so the next
    boot tries again; no record when none is in effect), and boots the
    guest once more 3 s later (`svc power reboot`; the next
    run's record has them) when one came too late for this boot: on the
    data's first boot one enabled while SystemUI ran, on a later boot one
    the overlay manager (its `Enabling default overlay '<overlay>'` in the
    log) or the check enabled at this boot. A boot that names none turns
    the recorded ones off in the same way and drops the record (keeps the
    ones the service refused to turn off); a record of
    another userdata (a data reset) goes at init. Only overlays a boot
    named are changed, never Developer options' Display cutout choices
    (another category); one the image lacks is logged and left alone. The
    runtime log has `android: guest overlays <list>: ...` with the plan at
    init, and `android: guest overlay <overlay>: on since the boot's
    start`, `enabled at this boot by the overlay manager`, `enabled before
    SystemUI started`, `enabled while SystemUI ran`, `turned off`, `off
    already`, `not in this image` or `refused by the overlay service` with
    the try's number.
    After the boot (`cutout::Verify`; the window manager's display
    listener may drop the late cutout's change, which leaves it without
    one and SystemUI's status bar at its default height, under the
    housing): a run whose boot names overlays and keeps them (no reboot
    asked for; also a boot whose record has them, and the boot after the
    extension's reboot), once the guest reports its boot completed
    (QemuMiscPipe's `bootcomplete`, once per kernel boot), on the
    overlays' thread checks through the guest's adbd (uid shell) the
    built-in display's cutout (`dumpsys display`, its
    `DisplayDeviceInfo`), and of display 0 the window manager's
    (`dumpsys window displays`, `mDisplayCutout`), the status bar's frame
    (`type=statusBars`; on API 33 `type=ITYPE_STATUS_BAR`) and the
    rotation (`mRotation`). A miss is a
    display with a cutout and a window manager with none, or at rotation
    0 a status bar laid out shorter than the cutout's top; it is checked
    again 2 s later, then repaired once with `cmd activity update-appinfo
    0 android` (the framework's overlays applied again, as an overlay
    change applies them: the window manager's display and every
    process's configuration, which no activity relaunches for; it
    persists nothing; a command that did not run is tried once more a
    second later) and checked every second, 15 times at most. A
    status bar SystemUI has not laid out yet (none, or 0 high: until some
    15 s after the boot completed) is waited for, a check every 2 s, 45
    at most (before and after a repair); a display with no cutout is
    checked 5 times 2 s apart, an output that does not say 3 times; then
    the check ends. A restart of the guest's framework in the same boot
    (its system server's crash or watchdog, `am restart`: the guest's
    clipboard monitor connects again after the boot completed,
    services/README.md; QemuMiscPipe sends no second `bootcomplete`) is checked in
    the same way once its window manager enabled the screen (`dumpsys
    window windows`: `mSystemBooted=true mDisplayEnabled=true`, polled
    every 2 s, 10 minutes at most); a check under way when the framework
    starts again ends at once, without a line. One repair per start of
    the framework at most, never a reboot; cancelled by the run's stop.
    The runtime log has one line at the end of each check, `android:
    guest cutout: the window manager and the status bar have it`, `the
    display has none`, `the window manager missed it, repaired`, `the
    window manager missed it, not repaired`, `the window manager missed
    it, the repair did not run`, `the status bar did not show` or `not
    read`, with the last check's values, the checks and the seconds since
    the boot completed (`the restarted framework enabled the screen`);
    before a repair `android: guest cutout: the window manager missed it
    (<values>): the framework's overlays applied again (<command>)`, and
    `the repair did not run: <reason>` for a command that did not run;
    at a restart `android: guest cutout: the guest's framework started
    again (...): checked once its window manager enabled the screen`
    (`the restarted framework did not enable the screen within 600 s, not
    checked` when it does not). Its overlays and its repair are in
    Guest settings' one list of the guest changes.
  - the keyboard: `keyboard` is the guest's keyboard at the start
    (Guest settings, below), `van_vm_set_keyboard()` (`VAN_VM_ABI_VERSION`
    6) changes it at any time.
  - Bluetooth LE: with `bluetooth` 1 the Bluetooth controller's LE
    central is the host's (Bluetooth, above): `bluetooth_scan`,
    `bluetooth_connect` and `bluetooth_gatt` get the guest's scans,
    connection attempts and GATT requests, and the pushes
    `van_vm_bluetooth_advertisement()`, `_connected()`,
    `_disconnected()`, `_gatt_result()` and `_notification()`
    (`VAN_VM_ABI_VERSION` 9) bring the host's answers; 0: the controller
    has no radio.
  - notifications (`android/guest_notifications.h`): `notifications` is
    the start's (enum `van_vm_notifications`: `DEFAULT`, never chosen,
    leaves the guest's helper alone; `OFF`; `ON`), and
    `van_vm_set_notifications()` (`VAN_VM_ABI_VERSION` 11) changes it for
    the run in progress and the start's later runs (`ON` only where the
    start's host has `notification`). One worker per run, as the
    keyboard's, from the guest's boot completion on: with `ON` it makes
    sure of the notification helper (Guest settings: installed, allowed)
    and then keeps the helper's channel open: adbd's `localabstract:`
    stream (`guest_service_stream()`, `guest_adb.h`: the adb protocol's
    OPEN of the service, both ways, one WRTE at a time) to the helper's
    abstract socket `virtualandroidnext.notifications`, which the helper
    listens on while Android has its listener bound (SELinux: adbd may
    connect to an app's socket, `allow adbd appdomain:unix_stream_socket
    connectto`, and is `mlstrustedsubject`; the helper takes only peers of
    uid 2000 or 0, adbd's). The protocol (frames of a 4-byte big-endian
    length, up to 256 KiB, of fields of a 2-byte big-endian length and
    UTF-8): the helper's `hello <protocol> <version>` (protocol 1; another
    is not read: the state unavailable), every notification Android shows
    at the connection (`posted` with the history flag), `synced <count>`,
    then each `posted <key> <package> <app> <title> <text> <post time>
    <flags> <image id> <image kind> <sender> <avatar id> <conversation>
    <group> <group icon id> <conversation id> <participants>` (flags:
    silent, Android shows it without alerting; history; alert once; helper
    version 1 sends no image fields and versions before 6 no
    conversation's, which a post may lack: the seven are read together,
    or none) and `removed <key> <reason>`
    (Android's `REASON_*`); `image <id> <bytes>` (one field of the image's
    bytes, at most 65535, `kMaxImage`; its id the first 16 bytes of its
    SHA-256 in hex) before the first post that names the id on the
    connection, later posts naming the id alone: the helper remembers the
    last 16 ids it sent, the worker keeps the last 32 images it was sent or
    named (`kImageCache`, a least-recently-used cache per connection), so
    it has each one named; a post whose id it does not have goes without
    the image (logged once per id). A post's image is the first the
    notification has of: a big-picture notification's picture (a JPEG of
    at most 480 px a side, else 320, quality 85; kind `picture`), its
    large icon (`large`), the avatar of the sender of a conversation's last
    message from another person (MessagingStyle, API 30 on: Android's
    public reader of its messages; `sender`), the posting app's icon (`app`:
    from the ApplicationInfo Android puts into the notification's
    extras, so no visibility of the app is needed, an adaptive icon drawn
    with its mask; kept per app until the configuration changes), each an
    icon PNG of at most 144 px a side (else 96), never enlarged, its shape
    kept; never the small icon (a status bar glyph); an icon given as a
    URI only as `content:` of a provider that runs as the system (uid
    1000, the package manager's record of its authority: Android 17 hands
    a big picture over as `content://com.android.bitmapoffload/...`, the
    `android` package's), never another app's provider or a `file:`
    (Android's `Icon` reads a URI on the listener's thread, with no
    deadline: the next source instead); none where it cannot be drawn or
    does not fit. A MessagingStyle notification's conversation fields
    (API 30 on; empty for another notification, and for one with only the
    user's own messages): the sender, the name of the last message's
    sender that is not the user (a message without a sender, or the
    user's Person, told by its key where both have one, else by its name,
    is the user's own), on one line, at most 128 characters; its avatar,
    the sender's Person's icon, else in a one-to-one conversation the
    notification's large icon (Android's conversation layout shows it as
    the conversation's picture); the conversation's title; the group flag
    (`EXTRA_IS_GROUP_CONVERSATION`, or for an app that targets an API
    before 28 a title of its own, `MessagingStyle.isGroupConversation()`'s
    rule); a group's icon, the conversation's icon where the extras have
    one (`android.conversationIcon`), else the large icon; the
    notification's shortcut id; and the other senders of its current and
    historic messages, each once, the most recent first, at most 8
    (`kMaxParticipants`), one per line; the images drawn as icons with
    the same rules (an image that is several of them is drawn and sent
    once: one id). CallStyle's person and the people list
    (`EXTRA_PEOPLE_LIST`) are not read. The helper
    queues at most 4096 frames or 8 MiB for the host (its writer thread
    started before the history goes): past that a host that stopped
    reading loses the connection. The worker checks an image's bytes (a PNG's
    IHDR or a JPEG's frame header, sides 1 to 4096; others refused) and
    logs each one it gets (`image <id>: PNG|JPEG <w>x<h>, <n> bytes`). The
    host's `open <key> <ticket>` (a tap), answered with
    `ready <key>`, after which the runtime runs `input keyevent
    KEYCODE_WAKEUP; am start -n <helper>/.OpenActivity --es ticket
    <ticket>` through the guest's shell (the shell may start an activity
    at any time; the activity requires `android.permission.DUMP`, which
    the shell holds and apps do not get), and the helper's `opened <key>
    <result>` (`sent`: its content intent fired; `gone`, `no-intent`,
    `locked`, `canceled`, `refused`, `expired`: the activity claimed its
    ticket more than 30 s after the open), 180 s at most (`no answer`;
    the claim's 30 s and the unlock's 120 s fit in it). The
    helper's transparent `OpenActivity` claims the ticket as it starts and puts the helper in front for the
    moment it sends the notification's PendingIntent with its sender's
    background-start privilege (`MODE_BACKGROUND_ACTIVITY_START_ALLOW_IF_VISIBLE`):
    from a background app Android 17 blocks it ("Background activity
    launch blocked"); on a locked guest it shows over the lock screen and,
    once it has the window focus (asked during the lock screen's occlude
    transition the bouncer is cancelled), asks for the unlock
    (`requestDismissKeyguard`), as the shade does, and waits up to 120 s
    for it (a PIN's entry): `locked` when the user cancels or does not
    unlock within them; an auto-cancel notification is cancelled after its
    intent (Android's `removed` with reason 10). The helper passes what
    Android gives a listener (an app or channel the user blocked in Android
    sends nothing; Android redacts sensitive content from untrusted
    listeners) and skips ongoing, foreground-service, local-only and
    group-summary notifications, media sessions, those without a title or
    text and its own. The channel is made again after it ends (1 s,
    doubling to 30 s) with the helper's state read again each time: a
    helper whose access the user turned off in Android's Settings gives
    the state revoked and is never allowed again, an uninstalled one
    unavailable, one that is no longer the embedded APK (its file's
    SHA-256, Guest settings) is replaced and the mode applied again
    before the next connection. Each message reaches `notification(opaque,
    van_vm_notification)` on the worker's thread (strings and the image
    valid during the call): kind `POSTED` (with its `image`, `image_size`,
    `image_id` and `image_kind`, enum `van_vm_notification_image`; NULL,
    0, "" and none without one; a conversation's `sender`,
    `conversation`, `conversation_id`, `participants`, `avatar`,
    `avatar_size`, `avatar_id`, `group_icon`, `group_icon_size`,
    `group_icon_id` and `VAN_VM_NOTIFICATION_GROUP` in
    `conversation_flags`, each from the channel's cache as the image, "",
    NULL and 0 without; appended to the struct, whose `size` says which
    fields a host may read, the ABI version unchanged), `REMOVED`, `SYNCED` (a host's copy of another
    key is gone), `OPENED` (`van_vm_notification_open()`'s outcome) or
    `STATE` (`van_vm_notifications_state`: none, connected, connecting,
    revoked, unavailable, with a detail). `van_vm_notification_open(key)`
    passes a tap to the channel (-1 while it is not up). `notification`
    has no off: after the balanced off no call comes (the worker stops
    with the run, also at a reboot; `stop_host_peripherals()` cancels it
    as the keyboard's). The runtime log has `android: guest
    notifications: on|off|untouched` at each init and `android:
    notifications: ...` lines (the helper's outcome, `state <state>`,
    `channel up (<n> shown)`, `channel ended (...)`, `open <package>
    #<hash>: <result>`, `image <id>: ...`); no notification's content, no
    name of a conversation and no key (a key's tag is the posting app's own string, so the helper's
    logcat, the runtime's and the app's logs name a key by its package and
    the 8 hex digits of its FNV-1a, `notification_key_label()`).
- Threads: the callbacks run on the pipe services' thread with the pipe
  lock held, on the sound device's, or (`vibrate`, `bluetooth_*`,
  `call_handoff`) on the device models' event loop, or
  (`fingerprint_request`) on the extension's thread that reads the
  guest's requests, or (`notification`) on the notifications worker's
  thread; they must return at once and may call the pushes.
  The pushes take any thread and never wait for the
  guest; without a run they are dropped (-1), but the battery, which
  later runs take too.
- Balanced off: when a run stops (a stop, a failure, a guest reboot
  between two runs), the extension's stop calls every callback still on
  off, on the stopping thread, before the boot thread reports `STOPPED`,
  `FAILED` or `REBOOTING`; a run that cannot stop (a vCPU left in the
  kernel) keeps its device runtime, and the boot thread calls them off
  (`stop_host_peripherals()`, which also ends its keyboard worker's
  work: Guest settings) before `FAILED`. That is each started
  camera's `camera_stop` (its buffer freed and its counts logged:
  `android: host camera <i> stopped at the run's end: N frames pushed (M
  dropped), K read (F new)`), `location_enable` with 0, `sensor_enable`
  with 0 for each host sensor on, `audio_stream` with 0 for each stream,
  `vibrate(0, 0)` for a vibration not at its end (and the run's count of
  `vibrate` calls logged), `fingerprint_request(0)` for a request still
  open (`android: fingerprint request none at the run's end`),
  `bluetooth_scan(0, 0)` for a scan and `bluetooth_connect(<id>, 0)` for
  every peripheral asked for and not yet off (`android: host bluetooth
  scan off at the run's end`, `... connect <id> off at the run's end`,
  and the run's counts of the host's calls),
  `call_handoff(VAN_VM_CALL_GUEST_ENDED)` for each hand-off whose guest
  side is still open (`android: call hand-off <id> ended at the run's
  end`; within 2 s, as the fingerprint's); from then on the pushes are dropped and the guest's own late stops are
  not passed on. The offs take the pipe lock within 2 s
  (`PipeCore::try_lock_for()`): a guest call that holds it longer (a
  vCPU stuck in a callback) leaves them uncalled, logged (`android: the
  pipe lock stayed held ...`), and the stop or failure is reported all
  the same; no callback starts after it either way. The runtime log has each on and off (`android: host camera
  <i> started at WxH`, `android: host location on`, `android: host sensor
  <id> on`, ...).
- Audio (`src/host_audio.h`, `HostAudio`): one single-producer,
  single-consumer ring of int16 samples per direction, 100 ms of the
  stream (8-48 kHz, 1 or 2 channels), lock-free and allocation-free on the
  host's side (`van_vm_audio_read()` drains what the guest played,
  `van_vm_audio_write()` fills what it records, in whole frames of the
  stream's channels). The board's virtio-snd (Sound) is the other side,
  through `HostAudioBackend`: `start(dir, rate, channels)` at a stream's
  START (true when the host takes that direction, so the device moves
  frames through the ring; false: it paces silence itself), `stop(dir)`
  500 ms after its STOP or RELEASE unless it starts again in the same
  format (ALSA's xrun recovery keeps the host's stream), `device_write()`
  and `device_read()` as its messages complete; the extension
  attaches the run's directions and `audio_stream` at each start and
  detaches at its stop, which stops each stream still on. Each start is a
  new stream generation: neither side reads what the ring holds of the
  last one.

`van-run-bridges` (`tests/bridges/test_host.cpp`, a test target) is
`van-run` with a synthetic host at the embedder level (vm.h is Apple's
only): a back camera of NV21 full-range colour bars at 30 frames a
second (and its latest-frame counts each second), gravity turning in the
x-y plane with the matching gyroscope, a
fixed magnetic field and pressure, a fixed GPS fix, battery steps every
15 s (held at 80 % once the file `VAN_BRIDGES_BATTERY_HOLD` names
exists), a 1 kHz tone at a quarter of full scale to the microphone at the
stream's rate in real time, the speaker drained, each half second of it
logged with its RMS, the share of its power at 1 kHz, its silent runs
and its 20 ms windows of the tone, the network (its uplink is the option
`wifi.backend = slirp`, which the boot test passes with `--wifi on`, its
default, as libvan_vm does for `van_vm_host.network = 1`), the
virtual SIM (`ext.android.sim = on` with `net.backend = slirp`, which the
boot test passes with `--sim on`, its default, as libvan_vm does for
`van_vm_host.cellular = 1`),
a `vibrate` that logs each call with the host's realtime, the guest's
fingerprint requests answered as the app answers them after Face ID,
with the app's prompts (`fingerprint_request`: a line `fingerprint:
prompt for <kind>` when a request begins, but for an enroll within 5 s
of the end of an enroll it touched and for an authenticate within half a
second of the end of a request finger 1 answered or of such a re-request
(the app's rule with the app and the guest screen always there), which
get no prompt and an authenticate no touch; a prompted authenticate one
touch of half a second (`fingerprint_touch()`) half a second after it
began, with the finger `VAN_BRIDGES_FINGER_FILE` names then (1 without
it), and no other for that request; an enroll touched with finger 1,
half a second down and a second lifted, until it ends; each new content
of `VAN_BRIDGES_TOUCH_FILE`, a finger id, one touch of half a second, as
the guest screen's fingerprint key gives it), and the guest's keyboard (`VAN_BRIDGES_KEYBOARD`:
default, host or guest at the start, as `van_vm_start()` gives it; each
new content of `VAN_BRIDGES_KEYBOARD_FILE` a live change, as
`van_vm_set_keyboard()` makes it), the modem's calls (version 7:
`call_handoff` logs each hand-off with its number and answers a dial as
the app's user would, cancelled (`VAN_VM_HANDOFF_ENDED` 1.5 s after it,
the default) or connected (`_DIALING` at once, `_ACTIVE` 1.5 s after
it); `VAN_BRIDGES_OUTGOING` host or simulated (the default) is
`outgoing_calls`; each new content `<serial> <command>` of
`VAN_BRIDGES_CALL_FILE` is an incoming call from a number, the simulated
calls' other side hanging up, a live change of the outgoing calls, how
the next dials are answered, or the end of the host's calls), and the
host's Bluetooth LE central (unless `VAN_BRIDGES_BLUETOOTH=off`, the
app's switch off: then none, the controller without a radio) with two
peripherals while the guest scans, advertised every 200 ms: "VAN Pulse"
(connectable: the Heart Rate service and a 128-bit test service, TX
power, manufacturer data, so its name and that data spill into the scan
response) and a beacon (not connectable, manufacturer data only); VAN
Pulse connects 300 ms after the guest asks, with its database (Heart
Rate Measurement notifying, Body Sensor Location 1, the Heart Rate
Control Point taking 1 and refusing anything else with the service's
0x80, the test characteristic of 100 bytes at first, then what the guest
wrote, with a User Description), every GATT request answered from its
feeder thread and a measurement notified every second while
notifications are on; a connection to the beacon fails; its
callbacks keep vm.h's rules (no I/O: its feeder thread writes their
lines). The bridges boot test
(`tests/android-bridges-test.sh`, `runtime-android-bridges-freestanding-smp`
on an aarch64 Linux host with `VAN_KERNEL_WORK`, `-DVAN_ANDROID_IMAGE`,
`vanimg` and `libvan_gfx.so`) boots the stock image with it on 4 vCPUs in
the iPhone's low window with the app's defaults (no hardware timeout
multiplier) and SELinux enforcing, and checks with the guest's tools
(`tests/bridges/bridges-check.py`; on API 33 to 35 the stages those
levels have, which `--stages` names: no modem, cellular, calls, uwb and
keyboard stages, on 33 no bluetooth and fingerprint stages either: the script's header):

- bluetooth (first, by default): the controller (Bluetooth, above) turned
  on by the stack's own enable at boot (`dumpsys bluetooth_manager`:
  State ON, `mEnable` true, crashed 0 times, within 120 s of boot
  completion); each step of the adapter's start (`BluetoothAdapterState`:
  BLE_TURNING_ON to BLE_ON, TURNING_ON to ON) within the stack's limit,
  4 s with the app's defaults (8 s times `ro.hw_timeout_multiplier` where
  one is set), and the least margin printed; Settings' pairing page starts
  a discovery that runs to its end (the inquiry's 12.8 s); 5 minutes after
  boot completion Bluetooth is still on, the HAL and the app are the same
  processes, and there is no Bluetooth tombstone, FORTIFY abort, init
  restart, "keeps stopping" or ANR dialog, the guest opened the
  controller's port once and never closed it; at the run's end (the offs
  stage) the controller's counts show the stack's enable and an inquiry
  that ended;
- bluetooth-le (with `--bluetooth on`, the default; `--bluetooth off`
  boots with the synthetic host's Bluetooth off and leaves this stage out
  of the default stages): the BLE probe (`tests/bridges/bleprobe`: an
  instrumentation of Android's own Bluetooth API, built by
  `build-probe.py` with the Android SDK, the generated APK checked in as
  `bleprobe.apk.b64`), installed on the fresh instance with its Bluetooth
  permissions granted and removed after the stage, scans 15 s and finds
  both peripherals (one connectable); then on VAN Pulse it connects, sets
  the MTU (247: the host's), discovers the services, reads Body Sensor
  Location and the 100-byte test value (a long read), writes the Control
  Point (taken, and refused with the peripheral's own 0x80), writes 300
  bytes (a prepared write) and reads them back, gets 3 notifications of
  the Heart Rate Measurement, turns them off and disconnects, each step
  `ok`; the synthetic host's lines show each of these answered (the 300
  bytes as one write and one read) and the runtime's log the host's scan
  and the connection on and off; the Bluetooth HAL and app are the same
  processes and the crash log has no Bluetooth crash; at the run's end
  (the offs stage) the controller's LE counts show the scan, the
  connection, the ATT requests and notifications, and the host's scan and
  connection are not left on;
- camera: `vendor.qemu.sf.fake_camera` is `none`; the ranchu provider
  (its VINTF instance; on API 33 a HIDL provider in the vendor's own
  `manifest.xml`) has 1 device and Google's 0; Camera2, with its
  camera and location permissions granted and its first-run prompt
  answered with photo locations on, shows the bars in its preview
  (`screencap`, every bar within 3 per channel), the preview stream makes
  at least 20 frames a second and at least 20 of the host's frames a
  second reach the guest new (the host's counts: a preview that repeats
  one frame does not pass) in one of up to six 10 s windows, and a
  photo has full-range levels (0-255), the bars within 8 and the host's
  fix as its EXIF position (none fails);
- sensors: `guest_probe.c`, built at test time with `clang
  --target=aarch64-linux-android30` and the system's `ld` against the
  running guest's own `libc.so` and `libandroid.so`, reads the host's
  accelerometer, gyroscope, magnetometer and barometer values, and
  `dumpsys sensorservice` meanwhile has them in its recent events;
- gps: Camera2's location request starts the GNSS HAL (the host's
  location on) and the gps provider's last location in `dumpsys
  location` is the host's fix;
- battery: `dumpsys battery` goes through the host's steps in order; then
  the host holds 80 % discharging (from the start without this stage), so
  no low-battery or charging sound or vibration of the guest mixes into
  the later stages;
- audio-out: the guest probe (`guest_probe.c`, linked against the
  guest's `libaaudio.so` and `libm.so` too) plays 4 s of a 1 kHz tone
  through AAudio, the host's speaker gets at least 3 s of the tone in its
  20 ms windows over the tone's span (its first tonal half second to its
  last; a sound of the guest's own, such as a notification, mixed in
  breaks windows up), `dumpsys media.audio_flinger` meanwhile has the speaker's
  output thread out of standby, and the audio HAL never fell back to its
  null sink or tone source (logcat);
- audio-in: the probe records 4 s through AAudio (as the shell, or as root
  where the shell's capture is refused or silenced) while the host feeds
  its microphone tone: the capture is the tone (RMS of at least 1000, at
  least 1 s of it in 20 ms windows), an input thread on the built-in
  microphone is out of standby, and no HAL fallback;
- wifi (with `--wifi on`, the default; `--wifi off` boots without the
  access point's uplink, as the app's Wi-Fi network switch off, and
  leaves this stage and webview-net out of the default stages): the
  guest's Wi-Fi joins the access point (`wifi: station ...
  joined the access point`), `wlan0` has 10.0.2.16/24 and `cmd wifi
  status` the connection to "AndroidWifi"; `localhost.` (absolute, so
  not the guest's hosts file) resolves through 10.0.2.3 to 10.0.2.2 (the
  host's resolver's loopback answer); 100 KiB from an HTTP server on the
  host's 127.0.0.1 reach the guest's `toybox nc` whole through 10.0.2.2;
  when the host reaches `http://example.com/`, so does the guest, by
  name; the Wi-Fi is the default network in `dumpsys connectivity`;
  wifi-validated: the guest's `captive_portal_mode` is 0 (Guest settings)
  and the network `VALIDATED` within 60 s of boot completion (at least 30
  s after the stage's start) whether or not the host reaches Google; the
  stage reports the host's answers from Google's probe addresses, the
  runtime's setting and Wi-Fi lines and NetworkMonitor's probe results
  (`dumpsys network_stack`);
- webview-net: WebView Shell (`org.chromium.webview_shell`, a WebView)
  loads a page from an HTTP server on the host's 127.0.0.1 through the
  guest's Wi-Fi (`http://10.0.2.2:<port>/`, no internet needed): the
  server serves it and the page's text shows in the window hierarchy
  (`uiautomator dump`) within 90 s; until the shell's stop WebView's
  sandboxed renderer started and logcat has no `Sanity checks are
  failing` (SIGSYS, as the boot test's webview stage), no death of the
  shell or the renderer and no tombstone of either;
- vibrate: the runtime set the guest's `vibrate_input_devices` to 1 (the
  test's fresh data never had it); three vibrations of 300 ms through
  VibratorManagerService (`cmd vibrator_manager synced -f oneshot -a 300
  200`; before API 35 as root, as those levels give the shell command's
  vibrations the usage TOUCH, which the service ignores from a process in
  the background, as the shell is), which forwards them to the input
  devices, each reach the host's
  `vibrate()` as 300 ms at the amplitude asked for (200) within 100 ms of the
  service's record of the vibration (`dumpsys vibrator_manager`; the
  guest's realtime is the host's), and the keyboard's event device
  (`getevent -t`) shows each rumble's play (after a SYN_REPORT the stage
  writes as root, `sendevent`: Android writes the plays without one, and
  Linux passes queued events to the device's readers only at the next);
  a prebaked click (`prebaked 0`, touch haptic feedback) gets
  InputManager's warning that input devices do not support it (the
  documented limit); the runtime installed and enabled the keyboard
  haptics overlay on the fresh data (its log line; `cmd overlay list
  com.android.inputmethod.latin` shows it `[x]`) without a write of
  Android's input method settings from the overlay's install on (every
  Settings.Secure name with `input_method` in it, in the secure table's
  history of `dumpsys settings` from the time of the overlay's APK on,
  taken 2 s after the runtime's line by a watcher from the boot, as
  SettingsProvider keeps a table's latest 20 operations only; the
  history's times read in UTC or the guest's zone, whichever puts
  them in the boot: system_server's zone at its start, UTC on a first
  boot; a force-stop of LatinIME, the selected input method, would
  make InputMethodManagerService write the selection anew), and 4 taps on letter
  keys of LatinIME's soft keyboard (in Settings' search field,
  `show_ime_with_hard_keyboard` 1 for the stage, put through the shell
  once the runtime's keyboard logged its boot decision and restored
  after; the keyboard's area is its window's touchable region in `dumpsys window`,
  and the host's calls are counted from 2 s after it showed, past the
  vibration of its creation) are each LatinIME's 12 ms step, forwarded
  to the input devices (`dumpsys vibrator_manager`), and a 12 ms call of
  the host's `vibrate()`;
- keyboard (the start's keyboard from `--keyboard`, default the
  default), once the runtime logged the haptics overlay's outcome (its
  stop of LatinIME closes a keyboard shown then for a moment): on the
  Settings search field, focused and tapped (its
  activity started again while it is not resumed: a young system kills
  its process when a provider it depends on dies), never chosen the
  fresh instance's `show_ime_with_hard_keyboard` is the image's 0
  (`dumpsys settings`: written by `android`, or by `com.android.shell`
  after an earlier vibrate stage, which puts its own 1 and the 0 back
  through the shell) and the runtime neither read nor wrote it, and
  LatinIME's view stays hidden although the field asked for the input
  method (`dumpsys input_method`: the manager's
  `mInputShown=true`, LatinIME's `mWindowVisible` and `mIsInputViewShown`
  not both true); the guest's keyboard, at the start or live, makes it 1
  written by `com.android.shell`, LatinIME's view shown (after a live
  change within 20 s on the field that has the focus) and on the next
  focus, and a tap on its g (its window's touchable region) types g
  (up to 3 tries, each on a new focus: a young system may report the
  view shown before its window is drawn); a
  live change to the host's sets the shell's 1 back to 0 within 60 s and
  the view hides on the focused field within 20 s and on the next focus;
  then another writer's 1 (`su 0 settings put`: `root`, as the user's own,
  which this image's Settings offer no toggle for) is left by both
  keyboards, LatinIME shown with it, and set back to 0 by the same
  writer; with adbd as root (`adb.py service root:`, as `adb root`) the
  guest's keyboard's 1 is still written by `com.android.shell` and the
  host's keyboard sets it back to 0, then adbd is the shell's again
  (`unroot:`); Android's input method selection (`default_input_method`,
  `enabled_input_methods`) is at the stage's end what it was after the
  first decision; Camera2, which the stage takes out of the front, is
  started again by a later stage;
- notifications (with `van_vm_host.notifications` `ON` in the synthetic
  host, `VAN_BRIDGES_NOTIFICATIONS`, for a run that has the stage): the
  runtime installed the helper (its log line, `pm list packages
  --show-versioncode`) and allowed its listener (the notification
  service's allowed and user-set lines, `enabled_notification_listeners`),
  the host's state connected and Android's keyboard notification
  ("qwerty2 configured") at the host; no launcher activity of the helper
  (`cmd package query-activities` of MAIN/LAUNCHER) and its label on none
  of the launcher's app list's screens (`uiautomator dump`, scrolled
  through: no icon, no "app details" one); a shell post (`cmd
  notification post`, with Chinese in its title and text) at the host
  with its package, app, title, text and flags 0 and the app's icon as
  its image (`image_kind` app, a PNG of 48 to 144 px a side), which one
  runtime log line shows received once while a second post of the app
  names the same id; a large icon (`-I data:base64,` of a 200 x 100 PNG)
  as a PNG of 144 x 72, one given as a URI (`-I file:///data/local/tmp/...`
  of a readable PNG) not read, the app's icon instead, a big picture
  (`-S bigpicture`, 800 x 400, which Android 17 hands over as a URI of
  its bitmap offload provider) as a
  JPEG of 480 x 240, a conversation (`-S messaging`, its sender without an
  avatar) with the app's icon, its sender's name and no avatar; the test's
  conversation poster (`tests/bridges/poster`, a receiver that `am
  broadcast` starts, built by its `build-poster.py` with the helper's
  pinned toolchain, installed with `pm install -g` and uninstalled at the
  end, its notifications removed with it) through Android's
  `MessagingStyle`: one-to-one (its sender's
  Person with a bitmap icon, a large icon, a shortcut id): the sender's
  name, no title, not a group, the shortcut id, the avatar a PNG apart
  from the image (the large icon, another id); a group (a sender without
  an icon, one of the user's own, then a sender with a bitmap icon, a
  large icon): the last sender's name and avatar, the title, the group
  flag, the other sender alone as a participant, the large icon as the
  group's icon (the image's id); no sender's name in the runtime log or
  the helper's logcat; the first post's removal (`cmd
  notification snooze`: reason 18); a tap of the keyboard notification
  (the synthetic host's open file, as `van_vm_notification_open()`
  asks): `opened ... sent`, its removal with reason 10 (the auto-cancel),
  Settings' page in front within 30 s and the helper's task not among
  Recents' visible tasks; a tap of a key that is gone: `gone`; no key in
  the runtime log or the helper's logcat lines (`open android #<hash>:
  sent`); a tap on a locked guest (a PIN set with `locksettings`, the
  screen's timeout raised for it, the guest put to sleep) whose PIN is
  entered 40 s later: no answer before the unlock, then `no-intent` (a
  shell post), the PIN and the timeout restored; the user's turn-off (`cmd
  notification disallow_listener`, which Android records as Settings'
  toggle does): the state revoked, after 65 s (two reconnections) still
  not allowed and user-set, never connected, no grant in the runtime log;
  turned on again by hand (`allow_listener`): connected; off (a live
  change, the synthetic host's notifications file): the helper
  uninstalled, no record of its listener left, the state none; on again:
  installed, allowed, connected; no crash or ANR of the helper. API 33
  posts no keyboard notification and a shell post cannot carry a content
  intent (`cmd notification post -c`: the shell may not send as package
  `android`): there the tap is of a shell post, `no-intent`, the post
  kept and the helper's task not among Recents' (`open com.android.shell
  #<hash>: no-intent`), and the history at a connection is a shell post
  left in place across the off and on, at the host after the on;
- fingerprint: the guest's fingerprint requests at the host and its
  answers with the app's prompts, no touch of the test's own but the
  panel key's: with a PIN set (`locksettings set-pin`), Settings'
  fingerprint list (`android.settings.FINGERPRINT_SETTINGS`: its PIN
  check, then without a print its enrolment, its introduction) ends the
  enrolment within 240 s with one print in
  `dumpsys fingerprint`, the host having heard `enroll` and its end and
  touched by itself, no `authenticate` (a screen that is not Settings'
  twice in a row, such as the keyguard that a PIN set while the first
  boot's keyguard settles keeps over it, and its sleep after 10 s: the
  guest woken, the keyguard dismissed with the PIN, the list started
  again when it is no longer in front, 3 times at most; each screen kept
  as `out/fingerprint-enrol-<n>.xml`, a failed dump as uiautomator's
  message); back on the list for 20 s, two touches of the panel's key
  (`VAN_BRIDGES_TOUCH_FILE`) identified by the HAL, the runtime's lines
  of the list's identify and of its two after the touches (the guest's
  HAL and framework client lines kept as
  `out/fingerprint-list-logcat.txt`), no request
  heard and no touch of the host's on it, and one prompt since the
  enrolment began, its own (its second enroll session without one); the
  display off: no request while
  the guest sleeps; on: `authenticate` within 15 s, answered once with
  finger 2 (the HAL's `onAuthenticationFailed`, the keyguard stays, no
  second touch); off (`none`) and on (`authenticate`) again, answered with
  finger 1 after one prompt: unlocked within 15 s
  (`onAuthenticationSucceeded`) and the request ended (`none`); the
  runtime's logcat runs once in the guest (its CPU time printed); the PIN
  is cleared after it;
- modem: from 240 s of guest uptime on, and 60 s after its first
  capture, the radio HAL runs on the extension's modem:
  `vendor.qemu.vport.modem` is `/dev/vport9p1`, `vendor.radio-ranchu`
  started once and has the same pid (the properties read as root: the
  vendor services' `init.svc.*` are not the shell's), no tombstone of
  it, `gsm.sim.state` is LOADED with the virtual SIM (ABSENT with
  `--sim off`), `sys.init.updatable_crashing` is not set for it, and
  `com.android.phone` neither ANRs nor waits for the radio services;
- cellular (the virtual SIM, `--sim on`): from 240 s of guest uptime on,
  the SIM loaded (310260; its operator name the carrier configuration's,
  T-Mobile US's, which overrides the SIM's) on "Virtual Network" 310260
  over LTE, voice and data in service (`dumpsys telephony.registry`);
  the guest's Wi-Fi off (`svc wifi disable`; with `--wifi off` it finds
  no network and is left on): within 90 s a cellular network the default
  with 10.0.2.15/24 on eth0, `localhost.` through its DNS the host's
  10.0.2.2, 100 KiB over HTTP from the host's loopback through 10.0.2.2
  whole, example.com by name when the host reaches it;
  cellular-validated: the runtime wrote the guest's `captive_portal_mode`
  0 on the fresh data (Guest settings: for the Wi-Fi's uplink, or for
  the virtual SIM's mobile data alone with `--wifi off`), the guest's
  mode is 0 and the cellular network `VALIDATED` (within 30 s) whether
  or not the host reaches Google (the stage reports the host's answers
  from Google's probe addresses, the runtime's setting line and
  NetworkMonitor's validation lines); with `--wifi on` the Wi-Fi on again
  and joined; a dial (`am start` of a CALL) answered by
  the modem (a simulated call) and, after the end call key, no call left
  (`mCallState=0`), an SMS (ISms through the shell) taken (SEND_SMS
  with error code 0); the radio HAL the same pid as at the stage's start,
  no tombstone, crash or ANR of it or of `com.android.phone`;
- calls (the modem's calls, `--sim on`; the synthetic host's version 7
  and its call file): from 240 s of guest uptime on with voice in
  service, with fictional numbers (NANP 202-555-01XX) and one emergency
  number that only the host gets: a simulated outgoing call (`am start`
  of a CALL with the shell's CALL_PHONE) dialling, alerting and active in
  the radio log's call lists, off-hook, ended by the end call key; the
  host's incoming call ringing (call state 1; another of the host's
  meanwhile refused at once: `van_vm_modem_incoming_call()` -1 and the
  runtime's `the host's incoming call refused` line, the ringing one going
  on), answered by the call key,
  active, ended; an unknown caller's (no number) ringing and rejected by
  the end call key; with the outgoing calls changed live to the host, a dial
  reaching `call_handoff` with its number and the host's cancel (iOS's
  prompt's) ending the guest's call; a hand-off the host connects active
  in the guest and the guest's end reaching the host; with the outgoing
  calls simulated again, 112 through Android's emergency path (a
  CALL_PRIVILEGED as root: the radio HAL's emergency dial, the radio
  log's `EMERGENCY_DIAL` answered without an error and the modem's
  `dialling (the HAL's emergency dial)`) reaching the host as an
  emergency number, cancelled and ended; Telecom's records of
  the six calls (`dumpsys telecom`'s own list, not the earlier dumps it
  saves after an emergency call: dialling or ringing, active or not,
  disconnected), no number in the runtime log, the radio HAL the same
  process, no tombstone, crash or ANR of it or of `com.android.phone` and
  no line the HAL could not parse;
- uwb: from 240 s of guest uptime on, the UWB stack initialized on the
  extension's controller (`UwbServiceCore: Initialization success`,
  `vendor.uwb_hal` running), no bug report, no SIGSYS of
  `media.c2.goldfish`'s HAL;
- health: no tombstone, ANR, crash or ANR dialog, restart loop or bug
  report but the known failures of items still open (`media.c2.goldfish`'s
  SIGSYS, which any native-stack dump brings), which it lists, and no
  process that keeps more than half a vCPU busy over 30 s
  (`/proc/<pid>/stat`, from 90 s after boot completion on; a busy loop
  such as the Bluetooth HAL's with the kernel's Bluetooth but no
  controller, 0.57 to 0.98 of a vCPU);
- offs: with the camera and location on, a vibration of a minute
  playing and a fingerprint request open (an `authenticate` from one line
  of the HAL's format in the guest's log, `log -t
  fingerprint-service.ranchu`, as a real request would take the front from
  Camera2; finger file 0: no touch), a stop request (the synthetic host's
  `VAN_BRIDGES_STOP_FILE`: `van_kernel_host_request_stop()`, as
  `van_vm_stop()` asks; the guest gets no shutdown and closes nothing)
  ends the run, whose end turned all three off (`vibrate(0, 0)`) and
  ended the request (`android: fingerprint request none at the run's
  end`, one `none` at the host after the stop), and nothing the run
  turned on is left on (a guest reboot would not test it: the guest's
  pipes close when its kernel restarts, so the guest stops everything
  first); after the calls stage, a call handed to the host and connected
  there before Camera2 starts is still open at the stop: the run's end
  ended it (`android: call hand-off <id> ended at the run's end`) and
  the host heard `VAN_VM_CALL_GUEST_ENDED` of it after the stop.

`runtime-guest-notifications` (unit) checks the channel's frames (as
written out by hand; split byte by byte and joined; a length of 0 or
past 256 KiB, a field past its frame refused; a field cut at a UTF-8
character's start), the helper's messages (each kind; missing fields
and numbers refused, a later protocol's extra fields ignored; a post's
image id and kind, those that are not one ignored; a conversation's
fields, a group's and one-to-one, read only all together with a group
flag of 0 or 1, an id that is no id none, empty names dropped and at
most 8 kept; an image refused
without a hex id or with bytes that are no PNG or JPEG of at most 65535
bytes), images' formats and sides (a PNG's IHDR; a JPEG's frame header
past other segments, a DHT and fill bytes; truncated, zero, oversized and
other bytes none), the image cache (the least recently used of 32
dropped), the
guest's state of the helper from API 37.0 r6's dump lines and
sha256sum's lines of its files (fresh data, allowed, turned off in
Settings, uninstalled, other listeners and users, the component's short
form, no lines; the embedded APK, another, a split beside it, a file that
cannot be read), its install, allow and removal against a model of the
guest's packages, files and listeners across boots (fresh data installed
byte for byte and allowed; kept; a turn-off in Settings kept and never
allowed again; an older version updated keeping its access; the same
version with other bytes, a split beside ours and a newer version
replaced and never allowed while not ours, a grant and a turn-off kept;
another signer's uninstalled first, its user's turn-off recorded again
after the uninstall, also by the next try when that was lost; an install
leaving another APK and an unreadable file never allowed; off the
uninstall alone, read back, Android's record gone so a later on allows it
again, an uninstall that fails or keeps the package leaving the access
as it was; an image older than API 28 skipped; a failed read, install,
lost install answer or allow left to the next try; a key's log label),
the worker on a
scripted shell and channel (the messages in order, a post and a removal,
a tap through ready, the ticket's `am start` and opened, a tap without an
answer, the taps' log lines without keys, the turn-off in Settings told
and the channel's return once it is on again, a helper changed in the
guest replaced before the next connection, off removing the helper at
once and on installing it again,
untouched doing nothing, failed reads giving up, another protocol not
read, a stop within 1 s and nothing delivered after it, posts with their
images: sent once and named, one never sent going without and logged
once, each image's log line, a new connection's cache empty; a
conversation's avatar and group icon from the cache, one never sent
going without, no name in the log) and the adb
service stream (`ServiceSession`'s messages; `guest_service_stream()`
both ways over a guest's vsock driver with a scripted adbd and helper,
refused at once where nothing listens, cancelled within its slice);
`runtime-bridges-check` (tooling) runs those checks on synthetic captures,
each also failing (the keyboard haptics': LatinIME's prebaked clicks, a
host call too few or of amplitude 0; the input method settings': a
force-stop's writes of the default input method, its subtype and their
history after the overlay's install, a history that does not reach back
to it; the soft keyboard's area: its
window's touchable region, not its whole-screen frame, and a hidden
keyboard's bar or no region refused; the Wi-Fi's: another SSID, no
lease, another default network, a cut body, a failed external fetch, an
unresolved name or another address, a network not or only partially
validated, a captive portal mode other than 0; a `VALIDATED` of a
request is not the network's; the keyboard's: a field that did not ask,
the wrong state either way, no LatinIME window, another value or writer
of the setting; the BLE probe's: too few devices, none connectable, a
failed step, a step not reached, no result; the host's side: a write not
whole, a refused database, no runtime lines; the LE counts: too few
notifications, none; a Bluetooth connection left on at the run's end;
the cellular stage's: a dial refused or not answered, a cellular network
not or only partially validated, a captive portal mode other than 0, no
runtime write of it on the fresh data; the calls': a
call missing, a rejected call, a cancelled hand-off or the emergency
call active, no alerting or no answer in the radio log, a hand-off
missing, an emergency number as an ordinary one, 112 as a plain DIAL,
an EMERGENCY_DIAL refused or unanswered, no modem dial in the emergency
form, a hand-off not cancelled, the guest's end not at the host, no
incoming call or no unknown caller's, a number in the runtime log, no
plan line, the radio HAL restarted, a line it could not parse, an ANR
or a tombstone); `runtime-bleprobe` (tooling) the probe's generated APK:
the APK its digests name, of the sources they name, a zip with its
manifest (package, Bluetooth permissions, instrumentation) and its dex,
signed; `runtime-poster` (tooling) the conversation poster's generated
APK the same way (its manifest's package, POST_NOTIFICATIONS and
receiver; every entry stored); `runtime-vm-host` (unit) checks `copy_host()` (version
1's struct without `vibrate`, version 2's without `fingerprint_request`,
version 3's without `keyboard`, a keyboard past the guest's refused,
version 4's without `bluetooth`, a `bluetooth` of 2 or of 1 without its
callbacks refused, version 5's without `cellular`, a cellular past 1
refused, version 6's without `outgoing_calls` and `call_handoff`,
outgoing calls past `VAN_VM_OUTGOING_HOST` and `VAN_VM_OUTGOING_HOST`
without `call_handoff` refused, version 7's without `notifications`,
notifications past `ON` and `ON` without the callback refused, version
8's without `native_certificate` and `native_sign`, one of them alone
refused), the
Bluetooth pushes' values as the controller's (an advertisement, a GATT
database, a reason, each bad one
refused), the
battery mapping, the fix and sensor checks, the latest-frame buffer (also
from two threads) and the `Vibrator`'s calls (also the rumbles of
EventHub for Telecom's repeating ring: 1 s on, 1 s off; its hold at the
ring's stop, in an on step and an off step, the release, an effect played
until stopped, an erase, an effect uploaded again while it plays, the
run's end while held; the ring's shapes: its plays before the latest
since its start, a play of another shape before the hold, which makes
none, and in it, which ends it, a ring stopped at its first play, none
in the window); `runtime-ring-vibration` (unit) Telecom's
`START_VIBRATOR` and `STOP_VIBRATOR` lines of the API 37 image as uid
1000 wrote them (another writer's, other events and tags none), the
stream's lines across pieces and its ready line, the reader's command,
the silence per API level and the check for root before 35, and the
holds (`RingHolds`: a stop while held part of the hold; a start, a
replacement and the run's stop end it; a try that a pause overlapped
does not count); `runtime-guest-adb` (unit) the adb client's messages
and a shell command over a guest's vsock driver with a scripted adbd
(refused, silent and cancelled too; a command longer than the adbd's
maximum payload refused), a streamed command's pieces as they come, its
ticks until it wants no more (then its cancel within its idle slice), its
end at a cancel and at an open timeout, the guest settings' table (which
a run keeps, in which order: the captive portal mode with the Wi-Fi's
uplink, the virtual SIM's mobile data or both, not with eth0's network
or the SIM alone; their commands, which values differ), each
setting against a model of the guest's settings across boots
(`vibrate_input_devices`: fresh data set, the next boot and a user's 0
kept, reset data set again; `captive_portal_mode` the same with a user's
1; a failure or an answer that is no decimal integer sets nothing) and
both over the vsock, the Wi-Fi's saved network (its state and choices in
`dumpsys wifi`'s lines; disabled for no internet in the configured
networks, not for another reason, another network or outside that block;
joined again once against a model of `connect-network` with its choices
carried and nothing else of it changed, also after the recheck; API 37.0
r6's own lines; left as it is with the guest's Wi-Fi off, its
Auto-connect off, unmetered, another field the command saves at another
value or a line the dump lacks; a read that fails read again, up to 3
tries, and a join sent once; a network not among the saved ones, or a
dump without their block, said so; nothing after a cancel or 3 failed
reads), and the haptics overlay against a model of the guest's packages
and overlays across boots (fresh data installed, the embedded APK byte
for byte, and enabled with LatinIME's process stopped by `am stop-app`
after the enable, never a force-stop; kept at the next boots; a
user's disable kept, also of an older version; installed again over an
older enabled version and after a data reset; skipped without LatinIME
or where pm refuses its signer; a failed read, install or enable leaves
it to the next try, whose job's install, also one whose answer was lost,
it then enables; a later boot keeps an install whose enable never came
disabled) and once over the vsock, the guest's default overlays' plan
and command (`guest_cutout.h`; the command also run by a shell against
`cmd overlay list` with the haptics overlay beside the cutout's two, each
in every state: only the cutout's own overlays change and count for its
record), and the cutout's check after the boot (its command and lines as
good and bad boots give them, what is a miss, the steps: one repair at
most, every path bounded, a repair command that did not run never logged
as a repair; the steps over a run, `run_verify`, with their commands and
log lines, also over a scripted adbd; after a restart of the guest's
framework the wait for its window manager); `runtime-haptics-overlay` (tooling)
the embedded APK (Guest settings); `runtime-fingerprint-requests` (unit)
the requests from the HAL's, the power service's and the framework's
client lines of a boot of the API 37 image (Settings' two enroll
sessions, Settings' fingerprint list listening again after each
identified touch without a request while the lock screen's authenticate
is one, the clients that are requests: a BiometricPrompt, another
package's, a face client, a list client that finished first; the lock screen's
authenticate while asleep and awake, a wrong finger, a lockout, a
detectInteraction on its own, a lone `Sleeping (uid`, refused calls,
sessions, other tags) and the stream's history and reports (a line cut at
4 KiB); `runtime-guest-keyboard`
(unit) the keyboard's decision on the setting's value and writer, its
commands and the parse of their output, and the worker on a scripted
shell that writes where the command's own case pattern matches the
setting's row (nothing before the boot, never chosen reading nothing,
the user's own 1 left by both keyboards, the shell's 1 undone on a row
without a default, another writer's 1 right after a decision's command
left, with adbd as root the runtime's 1 still the shell's and undone
(without the image's `su` nothing written, each try logged), retries and
give-ups logged, a lost answer decided anew, coalesced
changes, a change during a retry's wait, a stop and a cancel in the
middle of a decision within 1 s, changes from several threads); `runtime-android-init` (unit, a process of
its own) extension inits that fail after and before they made the run's
keyboard worker, with keyboard changes from two threads after each
reaching no worker of a failed init (under AddressSanitizer on the build
server, a use after free otherwise); `runtime-audio-ring` (unit) the ring's units,
limit, wrap and generations, an order-keeping producer and consumer, the
streams' listener and balanced off, both sides on threads of their
own while streams restart, and virtio-snd's backend on the rings
(`HostAudioBackend`); `runtime-android` (unit) the extension with a
host of two cameras through the guest's pipes, its Bluetooth controller
on the port (not where the option file gives the port a sink or the
board has none) with its counts at the run's end, with a host's
Bluetooth LE its LE central (the host's pushes reaching the run from its
init to its end, a pushed connection nobody asked for answered with the
host's connect off on the device models' loop, bad values refused, the LE
counts and the host's calls logged at the end, a host without the three
callbacks refused), a run that ends while
its keyboard worker is in a decision (ending within 2 s, a change after
it reaching no worker, the next run's init taking the latest keyboard)
and a run that could not stop (its worker's decision ended, no change
reaching it), and the modem's calls through the extension (the init's
plan from the host's `call_handoff` and outgoing calls; the pushes posted
to the run's modem and logged: a live change of the outgoing calls, a
hand-off state of an id the guest has no call of, an incoming call
refused while the radio is off, a remote hang-up without a call; every
push refused without a run and for bad values; no `call_handoff` without
a hand-off open; without `call_handoff` no host takes calls; without the
SIM no calls but the host's emergency numbers); these three,
`runtime-guest-keyboard` and `runtime-android-init` also under
ThreadSanitizer on the build server.

## Guest settings

The guest changes the runtime makes, each approved by the user; this is
their one list. No image, partition or init script is changed (a
`qemu.settings.*` boot property does not reach the guest's settings on
API 37), and nothing else is written. What the user does in the guest
through the runtime is the user's, not in the list: the files and
packages the embedder writes, moves, removes or installs on the user's
request (`van_vm_files_*`, `van_vm_install_apk` with the `.dm` of an
APK's baseline profile, which the package keeps: The guest's files), and
what a computer the user allowed does through the guest's adbd (adb on
the network). Each change stays in the guest's data (which a data reset
clears, after which the next boot makes it again); the runtime undoes
only the display cutout's overlays, at a later boot that no longer names
them, the keyboard's `show_ime_with_hard_keyboard`, which the host's
keyboard sets back to 0 where the 1 is the shell's (its row), and the
notification helper, which notifications off uninstalls (with
Android's record of its access; its row); only the cutout's overlays
(`<instance>/guest-cutout`) and a pending grow of /data
(`<instance>/userdata-grow.json`, the images library's, which the
runtime deletes once /data grew) have a record on the host.
The virtual SIM (Host bridges, cellular) is no guest change: Android
keeps the SIM's subscription in its own data, as for a SIM card put in,
and its data APN is the image's own (the stock emulator's network).
Host video decoding (Android extension, Host video decoding) is no guest
change either: its `androidboot.qemu.hwcodec.*` properties are boot
inputs of prepare's launch option, in no guest data; a boot without them
has the image's software decoders as before.

| Change | When | Undone or kept | Approved | What it costs |
|---|---|---|---|---|
| Settings.Global `captive_portal_mode` 0 (`CAPTIVE_PORTAL_MODE_IGNORE`: Android's network validation off, so a network validates without Google's probes) | the host gives the guest a network: through the Wi-Fi, its access point with an uplink (`wifi.backend`; the in-process guest's `van_vm_host.network`, the app's Wi-Fi network switch), or through the virtual SIM, its mobile data on eth0 (`ext.android.sim = on` with a `net.backend`; `van_vm_host.cellular`, the app's Virtual SIM switch), also without the Wi-Fi's uplink; written only where the guest's data never had it (once per instance's data, whichever of the two networks the run has); a network Android joined before the write validates with the old mode, from its next join on with 0 | kept, also in runs without either network; a mode set since (a user's `settings put global captive_portal_mode 1`) is kept | by the user: 2026-11-25 for the Wi-Fi where Google is unreachable; 2026-11-26 ("也关掉", off too) for the virtual SIM's mobile data without the Wi-Fi's uplink | no captive portal detection in the guest (iOS handles a portal of the iPhone's network) |
| the Wi-Fi's saved network "AndroidWifi" joined again | with the Wi-Fi's uplink (not for the virtual SIM's mobile data alone) and `captive_portal_mode` 0, once per boot at most, where Android disabled it for no internet (its validation failed before the mode was 0), the guest's Wi-Fi is on and the join changes nothing else of the network (not with its Auto-connect off, unmetered, or another field `cmd wifi connect-network` saves at another value) | kept: the network stays enabled and saved anew; the user's own Wi-Fi off and Auto-connect off are left as they are | by the user, 2026-11-25, with the captive portal mode: their choice "turn the detection off" (the Wi-Fi then connects by itself and shows as connected) covers a join that makes the Wi-Fi connect, as long as it changes nothing else of the saved network and keeps the user's own Wi-Fi off and Auto-connect off | the network saved anew by `cmd wifi connect-network` with the same values (its metered, hidden and MAC randomization choices carried, every other field it saves already at the command's value): the shell then is its last modifier and the join marks it as the user's choice |
| WebView's command-line file `/data/local/tmp/webview-command-line` with the one line `virtualandroidnext --disable-features=WebGPUService` (mode 644, the shell user's; WebView takes the first word for the program's name and skips it, so the runtime's own first word tells its file from one written by hand): Android's WebView 143 to 145 ends an app's process when one of its pages asks for a WebGPU adapter on this renderer's ES 3.0 (ANGLE on Metal: its in-process GPU thread asks for ES 3.1, which the guest's EGL refuses, and aborts in `gl_version_info.cc`; WebGPU's decoder makes that ES 3.1 context on native EGL from M143, Chromium 32b9dbde1d77, before only with `--use-webgpu-adapter=opengles`; Chromium fixed the abort in M146, eb16ea292048); with the feature off WebView gives the page no adapter, as M146 does here | `ext.android.webview_webgpu` `off` (the app's Device tab, Web views: "Turn off WebGPU in web views", on by default, for every image but a Play Store one): written where the guest's data has no such file (no file, directory or link at the path), `ro.debuggable` is 1 and `ro.build.type` userdebug or eng (WebView reads the file only on debuggable builds) and the current WebView provider's versionName (`dumpsys webviewupdate`) is 143 to 145 (an older one makes no ES 3.1 context: the API 33 to 35 default images' 101, 113 and 124 get nothing); at each start where the file is missing, also after the user removed it (the switch is what keeps it away); WebView reads it at each start of a WebView in an app's process (an app running at the write takes it at its next start) | undone by `ext.android.webview_webgpu` `on` (the switch off, at the next start): removed where its content is exactly the line and its line ending (`cmp`), any other content kept; a file there is kept as it is with either value (the runtime's line as the runtime's; another line, the same switch with another first word (`_ --disable-features=WebGPUService`, as one writes it by hand), more switches, the line without its line ending: the user's, never removed); a data reset clears it, and the next boot with `off` writes it again; without the option (the macOS viewer, `van-run`) nothing is read or written | by the user, 2026-11-28: the automatic workaround for apps whose WebView pages close them on this renderer (a game's login page), written where the file is missing and only where it has an effect, a file that exists kept, a switch on the Device tab to turn it off, which removes the runtime's file | no WebGPU in any WebView of the guest while the file is there (Dawn's GLES backend needs ES 3.1, so this renderer has no WebGPU adapter anyway); WebGL 1 and 2 unchanged; Chrome-based browsers the user installs read their own files, not this one |
| Settings.System `vibrate_input_devices` 1 | the host vibrates (`van_vm_host.vibrate`; the app gives it in every run); written only where the guest's data never had it | kept; a user's 0 (any decimal integer) is kept | by the user, for the guest's vibrations at the host | none beyond its purpose: the guest's vibrations also go to its input devices' vibrators, the virtio keyboard's rumble (Host bridges, vibration) |
| the keyboard haptics overlay `org.virtualandroidnext.latinime.haptics`: a resource overlay (RRO) of LatinIME (`com.android.inputmethod.latin`, the image's keyboard) installed into the guest's /data and enabled, whose one value, LatinIME's default keypress vibration (`array/keypress_vibration_durations` = `HARDWARE=.*,12`), makes a key press a 12 ms oneshot instead of the prebaked click that input devices refuse | the host vibrates and the guest has LatinIME signed with AOSP's test key "shared" (the test-keys images; the default 37.0 r6): installed where the guest's data has none, or an older version enabled, and enabled by the boot's job that installs it | kept installed and enabled; a user's disable (`cmd overlay disable`) is kept, also at a newer `kHapticsOverlayVersion` (the disabled overlay is not replaced); a user's uninstall, like a data reset, leaves the guest's data without it, so the next boot whose host vibrates installs it again | by the user, 2026-11-25: a guest overlay for touch and keyboard haptics, added where it works (the keyboard; no overlay reaches touch haptic feedback, Host bridges) | LatinIME's key presses vibrate 12 ms (untuned) at the guest's default amplitude (255) where LatinIME's own "Keypress vibration duration" is unset (a value set there wins); LatinIME's "Vibrate on keypress" and Settings' touch feedback still turn them off; LatinIME also vibrates 12 ms once when a process of it shows its first keyboard (its emoji palette's set-up calls the key-press feedback; not at later shows or a rotation); LatinIME's process is ended once after an install or enable (`am stop-app`), so that its next process reads the value: a keyboard shown just then closes and comes back from that process, which InputMethodManagerService binds at once with the selection as it was; never a force-stop, which Android takes for the loss of the selected input method: it would choose the default input method and its subtype anew; on API 33 its install, like any package change there, makes Android record the selection, unchanged, in Settings.Secure `input_methods_subtype_history` (the fresh data's `<ime>;-1` becomes `<ime>;<subtype>`: No input method selection is changed, below) |
| the notification helper `org.virtualandroidnext.notifications` ("VirtualAndroid notifications", zh-CN "VirtualAndroid 通知同步"; `android/helpers/notifications/`, ours): an app installed into the guest's /data as the shell user, no root, whose listener (`.NotificationsListener`) is allowed as a notification listener (`cmd notification allow_listener <component> 0`, which Android records as the user's choice), so that Android's notifications reach the host (Host bridges, notifications) | `van_vm_host.notifications` `ON` (the app's Notifications to iPhone switch, off by default), at each boot and at once on a change (`van_vm_set_notifications()`): installed where the guest's data has none or another APK than the runtime's (the package's files' SHA-256 against the embedded APK's: a newer versionCode, other bytes or a split are replaced too, so no other app of that name is ever allowed; `pm install -r`; another signer's or a newer versionCode is uninstalled first: the helper keeps no data), allowed where the user never set its access | undone by `VAN_VM_NOTIFICATIONS_OFF` (the switch off; also a start without the switch): `pm uninstall`, which drops Android's record of its access too (one that fails leaves the access as it was; Android 13 and 14 keep its user-set record, which the next `ON`, finding no helper before its install, takes for none and allows); a user's turn-off in Android's Settings (Notification access) is kept and never undone (the state revoked: the app's state line), also over a replacement that uninstalls; a user's uninstall, like a data reset, leaves the data without it, installed and allowed again at the next boot with `ON`; `VAN_VM_NOTIFICATIONS_DEFAULT` (never chosen, the macOS viewer) changes nothing | by the user, 2026-11-26: a helper app with a notification listener, installed and allowed automatically, without a launcher icon, the user's own turn-off respected | Android's Settings list it under Apps and on the Notification access page (hiding it there would need a system app, an image change); no launcher icon: it requests no permission and has no launcher activity (Android 10 on shows an "app details" icon only for an app that requests a permission and whose manifest enables a launcher activity by default, one hidden at run time: `LauncherAppsService.shouldShowSyntheticActivity`; the helper meets neither condition); its process runs while Android binds the listener (Android's own lifecycle for listeners); a tap of the host's copy starts its transparent activity for a moment (not in Recents) |
| Settings.Secure `show_ime_with_hard_keyboard` 1 (Android's input method, LatinIME on the stock images, shows its view on a focused field although the board's virtio keyboard is a hardware keyboard) | the guest's keyboard (`van_vm_host.keyboard` `VAN_VM_KEYBOARD_GUEST`, `van_vm_set_keyboard()`): in the app by default (every device whose keyboard the user did not choose) and with the Android keyboard chosen; written unless the value is 1 already (whoever wrote it), one decision command at each boot and at once on a change during the run; never read or written with `VAN_VM_KEYBOARD_DEFAULT`, the runtime's default for an embedder that does not choose (the macOS viewer) | undone only by the host's keyboard (`VAN_VM_KEYBOARD_HOST`, the app's iOS keyboard chosen): 0 where the value is 1 written by `com.android.shell` (the runtime's own, or a user's `adb shell settings put`); another writer's 1 (root, an app holding WRITE_SECURE_SETTINGS, Settings where it offers the toggle) and any 0 kept; nothing recorded on the host (SettingsProvider names each value's writer) | by the user, only for the keyboard option (the app's Android keyboard); as the app's default by the user's decision of 2026-11-25 | LatinIME's view covers the display's lower part on every focused field (Back hides it until the next focus); it types Latin letters only (Chinese: the iOS keyboard from the panel, or an input method the user installs in Android and picks there); the iOS keyboard sets a user's own shell-written 1 back to 0; Android's input method selection is never changed |
| the boot's emulation overlays enabled: the display cutout's, `com.android.internal.display.cutout.emulation.emu01` and `com.android.systemui.emulation.pixel_8_pro` (persist in the data) | a boot that names them, early in it; at most one more guest boot when one came too late for it | turned off early in a later boot that names none (the record dropped) | by the user, for Fit this screen's display cutout (the app names them: app/README.md, Guest screen) | at most one more guest boot (`svc power reboot`) on a boot whose overlays came too late for it; the record `<instance>/guest-cutout` on the host; only overlays a boot named are changed, never Developer options' Display cutout choices or another overlay |
| /data's ext4 grown online to the userdata disk's size (`resize2fs`, as root through `su`; the filesystem becomes `meta_bg` where it had no reserved descriptor blocks) | after the boot completed, in a run whose instance has a pending grow (`userdata-grow.json`): one try per boot, up to 3 | kept: a filesystem does not shrink; a cancel before it grew shrinks the disk back on the host (images/README.md) | a grow the user asks for (the app's Storage sheet, `vanimg grow`) is the user's action; a test grows only a scratch instance (docs/testing.md), never the user's data without the user's approval | the new groups' inode tables are written, about 1/64 of the growth allocated on the host; a pending grow keeps the disk's clone from before it until the filesystem grew |
| `cmd activity update-appinfo 0 android`, a runtime action that persists nothing | after a boot that keeps its overlays, or a restart of the guest's framework in that boot, when the window manager or the status bar missed the cutout; once per start of the framework | nothing to undo | with the display cutout's overlays | the framework's overlays applied again (the window manager's and every process's configuration; no activity is relaunched) |

No input method selection is changed: the runtime never writes
`default_input_method`, `enabled_input_methods` or the input method
subtypes, never runs the guest's `ime` command (enable, disable, set)
and never force-stops an input method's package (InputMethodManagerService
takes a force-stop of the selected input method's package, its
`PACKAGE_RESTARTED`, for the input method's loss and writes the selection
anew: it clears it and chooses a default input method and subtype;
`am stop-app`, the haptics overlay's stop of LatinIME, ends the process
without it; `repository-input-method-selection` checks every source;
the bridges test's vibrate stage reads the settings' history; on API 33
any package change, the haptics overlay's install and enable or the
notification helper's install as an app's install, update or removal,
makes InputMethodManagerService record the selection, unchanged, in
`input_methods_subtype_history`, whose fresh data's `<ime>;-1` then
becomes `<ime>;<subtype>`: Android 13 takes the subtype it parses anew
for another one, an identity compare that 14 replaced with `equals`; the
vibrate stage passes that change or the value before the overlay and
nothing else), so an input
method the user installs and picks in Android stays theirs, and
`show_ime_with_hard_keyboard` = 1 shows its view as it shows LatinIME's.

The notification helper is its worker's (`android/guest_notifications.h`,
one per run from the guest's boot completion on, as the keyboard's), each
decision up to 3 tries of 60 s, 5 s apart: one read of the guest's state
(`pm list packages --show-versioncode <helper>`, the notification
service's listener lines: `dumpsys notification p <helper>`'s
"Allowed notification listeners" to "All notification listeners", user
0's primary list and its "Has user set" record, and `sha256sum` of each
file `pm path <helper>` names, which the shell may read); the guest's
helper is the runtime's when it has one file whose SHA-256 is
`kNotificationHelperApkSha256` (the embedded APK); with `ON`, any other
(none, an older or newer versionCode, other bytes, a split beside it) is
installed over (`echo '<base64>' | base64 -d | pm install -r -S <size>`,
as the haptics overlay, which keeps Android's record of its access;
`INSTALL_FAILED_UPDATE_INCOMPATIBLE`, another signer's, and
`INSTALL_FAILED_VERSION_DOWNGRADE`, a newer versionCode: `pm uninstall`
and the install again; `INSTALL_FAILED_OLDER_SDK`: skipped, unavailable)
and read back (the embedded APK, else the try fails: nothing else is
ever allowed; a file that cannot be hashed fails it too), then allowed
(`cmd notification allow_listener ...` and the state read back: allowed)
where it is not allowed and not user-set; installed, not allowed and
user-set is the user's turn-off (Android records the shell's
`allow_listener` and Settings' toggle alike as user-set): kept, the
state revoked, also when a replacement uninstalled first (which drops
the record: `cmd notification disallow_listener ...` records it again
once the runtime's helper is installed, carried to the next try where
that try fails); with `OFF` an installed helper is uninstalled (alone:
a failed uninstall leaves no user-set turn-off behind) and the state read
back (still installed: a failure). The worker reads the state again after
each channel's end and replaces a helper that is no longer the
runtime's before it connects again. The runtime log has `android:
notifications: helper installed and allowed (the guest's data had
none|version <n>[, another APK])`, `... helper version <n> allowed
(installed, not allowed)`, `...: installed and allowed in the guest's
data, kept`, `...: its access is off in Android's Settings, kept so[ (it
replaced the guest's version <n>)]`, `... uninstalled (Android's record
of its access with it)`, `... not installed, nothing to remove`, `the
guest's helper is no longer the runtime's APK: the mode applied again`,
each try's failure and `not applied after 3 tries`.

The helper's APK is generated output: `android/helpers/build-helper.py`
builds `android/helpers/notifications/` (its manifest, its two labels in
`res/values` and `res/values-zh-rCN`, its Java sources) with the pinned
toolchain, a JDK 21's javac (`--release 11` against the SDK's
`platforms/android-36`) and the Android SDK's build-tools 36.0.0 (d8
`--release --min-api 28`, aapt2, zipalign, apksigner; another JDK, such as
17, or other build-tools give other bytes: without them the generator
fails, `--any-toolchain` takes the newest found with a warning),
javac's classes first checked against the platform's
`data/api-versions.xml` (`api_problems()`: each reference to an API above
API 28 sits in a method that compares `Build.VERSION.SDK_INT` with that
level or a higher one, a lambda's also in a method that makes it; none
to a removed or non-public API), every entry stored at a fixed time, signs it with APK Signature Scheme v2
alone with AOSP's public test key "testkey" (`build/target/product/security`,
its two files pinned by SHA-256: one key every build machine fetches, so
builds agree; an app that is not an overlay may have any key) and writes
`notification_helper_apk.inc` (its toolchain, the APK's SHA-256 as
`kNotificationHelperApkSha256` and the digest of the sources and the
generator in its header), which `guest_notifications.cpp` includes;
the same sources and toolchain give the same APK. A change of the
sources or the generator is followed by the generator and, so that guests with the old
helper get the new one, by a higher versionCode and
`kNotificationHelperVersion` (the Java side's `VERSION`).
`runtime-notification-images` (tooling) compiles the helper's `Wire.java`,
`ImageRules.java`, `Outbox.java` and `ConversationRules.java` (they use
no Android class) with a
JDK's javac and runs `tests/notification_images/ImageRulesCheck.java` on
the host's JVM: the sizes tried and the fit, the one-field bound, the id
against Python's SHA-256, the ids sent against a model of the worker's
cache of 32 (each id a post names is there, also with three ids a post),
an image's frame, the icons
drawn (one given as a URI only as `content:` of the system's provider),
the writer's queue (8 MiB or 4096 frames at most, in order) and a
conversation's rules (the sender, the user's own messages, the other
senders, a group, the avatar's and the group icon's sources, a name's
line and length); and that `kMaxImage`, `kImageCache` and
`kMaxParticipants` agree with the
Java side; skipped without a JDK (the build server has none).
`runtime-notification-helper-api` (tooling) compiles the helper's sources
against the SDK's platform 36 (the pinned one, else the newest from 36 on) and runs `api_problems()` on
them (none) and on probes it must fail (API 30's
`getMessagesFromBundleArray` unchecked or checked against 29, a newer
class, field, method reference and inherited method) or pass (checked,
in a lambda made under the check, API 28's), and checks that
`ImageRules`' Icon types and system uid are `android.jar`'s; skipped without a JDK or
the platform (the build server has neither). The drawing and encoding are the bridges
test's notifications stage's.
`runtime-notification-helper` (tooling) checks that the `.inc` is the
generator's output of the current sources and generator (a changed byte
of `build-helper.py` changes the digest), that it names the pinned
toolchain (and this README names it), its APK SHA-256 constant, the APK's stored entries and
aligned table, its v2 signature with the one pinned certificate, no
permission requested and no activity with an intent filter in the
manifest (no uses-permission in the APK's), both labels in its table, and
the names, version, protocol and frame limit `guest_notifications.h` and
the Java sources share.

The Android extension makes `captive_portal_mode`, `vibrate_input_devices`,
WebView's command-line file, the Wi-Fi's rejoin and the keyboard haptics
overlay after the guest's
boot completed, in one job on a thread of its own, through the guest's adbd over the
board's vsock (`android/guest_adb.h`, a minimal adb client; a command
waits for the guest in 50 ms slices that see the run's stop, and one
longer than the adbd's maximum payload, its CNXN's, fails), in this
order, each command waiting up to 60 s, each setting, the WebView file
and the overlay with up to 3 tries 5 s apart, the Wi-Fi's reads too, its join sent once
(a join whose answer was lost may have run, and a second one would save
the network anew while the first connects), all cancelled by the run's
stop (so on the boot that writes the captive portal mode with the
Wi-Fi's uplink, the Wi-Fi's 45 s recheck below comes before the
overlay).
The guest's fingerprint requests are read on a thread of their own
beside it (Host bridges). `show_ime_with_hard_keyboard` has a worker of
its own per run (`android/guest_keyboard.h`, below), which decides at the
boot and at each keyboard change. Nothing is recorded on the host: the
guest's own state says what to do, so a boot of data that has them all
does one read of each.

- each setting (`guest_settings_for()`, `ensure_guest_setting()`):
  `settings get <namespace> <name>` first, whose one line is the guest's
  value (`null` for a name never set: fresh data, or a data reset); only
  where it is `null`, `settings put <namespace> <name> <value> &&
  settings get <namespace> <name>`, whose read-back must be the value.
  Each of these settings is an integer: a value, a decimal integer (the runtime's
  of a boot before, a user's), is kept; any other answer (the settings
  tool's error line among them) fails that try. The runtime log has
  `android: guest setting <name> = <value> (the guest's data had
  none)`, `... the guest's data has <value>, kept` or the failure.
  `captive_portal_mode` comes first: NetworkMonitor reads the mode when
  Android joins a network, so a network joined before the write
  validates with the old mode.
- with `ext.android.webview_webgpu`, WebView's command-line file
  (`ensure_webview_webgpu()`, up to 3 tries): one read of the guest's
  state (`getprop ro.debuggable`, `ro.build.type`, `dumpsys
  webviewupdate`'s current package line and the file's first 4097 bytes,
  or that no file or something other than a regular file is there);
  with `off`, where nothing is there and WebView reads the file (above)
  and is 143 to 145, `set -C; printf '%s\n' 'virtualandroidnext
  --disable-features=WebGPUService' > <file> && chmod 644 <file>` (the
  shell's noclobber: never over a file that appeared since the read)
  and the mode and content read back; with `on`, where the content is
  exactly the runtime's line, `rm` after `cmp` (a file changed since
  the read is kept) and the path read back. A read whose dumpsys gives
  no current package line fails the try (the write's condition), but not
  the removal. The runtime log has `android: guest WebView:
  /data/local/tmp/webview-command-line written (virtualandroidnext
  --disable-features=WebGPUService; <provider> <version> is one of 143 to
  145: WebGPU off in web views)`, `... has the runtime's line (...),
  kept`, `... is not the runtime's (<n> bytes: '<first line>'|more than
  4096 bytes|not a regular file), kept as it is`, `... the runtime's
  ... removed (WebGPU in web views as WebView has it)`, `... no ...,
  nothing to remove`, `... not written: <why>` (`ro.debuggable is '0',
  ro.build.type 'user': WebView reads no command-line file`, `<provider>
  <version> is older than 143 (its WebGPU asks for no ES 3.1 context)`,
  `<provider> <version> has WebView's own fix (146 and later)`, `the
  guest has no WebView provider`), each try's failure and `...: nothing
  done after 3 tries`.
- with the Wi-Fi's uplink and the guest's `captive_portal_mode` 0
  (written or kept; another mode, set since, logs `android: guest Wi-Fi:
  captive_portal_mode is <mode>, not 0: AndroidWifi left as it is`), the
  saved network
  (`rejoin_wifi_if_disabled()`): the Wi-Fi's state and Android's
  configured networks (`dumpsys wifi`: `Wi-Fi is <state>`,
  WifiConfigManager's block) read; where "AndroidWifi" has
  `mNetworkSelectionDisableReason
  NETWORK_SELECTION_DISABLED_NO_INTERNET_PERMANENT` (or `_TEMPORARY`),
  `cmd wifi connect-network AndroidWifi open` with the network's own
  choices the command carries (`wifi_connect_command()`: `-m` where it
  is metered, `-h` where it is hidden, `-r
  none|persistent|non_persistent|auto` for its MAC randomization). The
  command saves the network anew from its arguments (WifiConfigManager
  copies a fresh configuration's BSSID, flags, carrier and subscription,
  connect choice, BSSID allowlist, "Send device name" and Wi-Fi 7 over
  the saved ones) and the shell becomes the network's last modifier, then
  it enables the network and joins it as the user's choice; now
  validated, Android joins it by itself again, once its store has the
  enable (a run stopped within seconds, with no guest shutdown, loses it,
  and the next boot joins it again). The network is left disabled where
  the guest's Wi-Fi is not `enabled` (the user turned it off; turned on
  later in that run, Android does not join the network until a later
  boot joins it again or the user picks it), its Auto-connect is off (the
  join would override it), it is to be treated as unmetered (no option
  carries that), one of those other fields has a value other than the
  command's (`SavedWifiNetwork::other_field`: the header's `BSSID: null`,
  `HOME-PROVIDER-NETWORK: false`, `CarrierId: -1`, `SubscriptionId: -1`
  and `SubscriptionGroup: null`, the flags `trusted` and none of
  `restricted`, `oemPaid`, `oemPrivate`, `carrierMerged`, `meteredHint`,
  `repeaterEnabled`, no `connect choice`, `bssidAllowlist unset`,
  `mIsSendDhcpHostnameEnabled: true`, `setWifi7Enabled=true`), or the dump
  lacks one of those lines. On the
  boot that wrote the mode, a network found enabled (or not yet saved)
  is read once more 45 s later: one joined just before the write is disabled only once its
  validation, with the old mode, fails (about 20 s after the join); the
  join enables it, but Android does not join a network it is on anew, so
  it validates at its next join (the next boot). The runtime log has
  `android: guest Wi-Fi: AndroidWifi was disabled (<reason>): joined
  again (<command>)`, `... AndroidWifi is disabled (<reason>; <why>),
  left as it is`, `... AndroidWifi not disabled`, `... AndroidWifi is
  not among the saved networks (<n> bytes of dump)` (the user forgot it,
  or a dump whose lines are not WifiConfigManager's: `, without
  WifiConfigManager's configured networks`) or the failure (a failed
  join is not tried again in that boot).
- where the host vibrates, the keyboard haptics overlay
  (`ensure_haptics_overlay()`): one read of the guest's state (`pm path
  com.android.inputmethod.latin`, `pm list packages --show-versioncode
  <overlay>`, `cmd overlay list com.android.inputmethod.latin`); without
  LatinIME it is skipped; at `kHapticsOverlayVersion` (its versionCode)
  or later and enabled (`[x]`) it is kept; installed and disabled (`[ ]`,
  any version) it is kept so, as the user's disable (an install whose
  enable did not come in its boot, the run stopped between the two or
  each enable failing, is then taken as such: `cmd overlay enable --user
  0 org.virtualandroidnext.latinime.haptics` or a data reset brings it
  back); absent, or older and enabled, it is
  installed as the shell user, no root (`echo '<base64>' | base64 -d |
  pm install -r -S <size>`: an overlay of LatinIME must share its
  signer, so pm's refusal for different certificates, an image whose
  LatinIME has another key, skips it); then enabled (after up to 5 s for
  OverlayManagerService to list it: `cmd overlay enable --user 0
  <overlay> && am stop-app com.android.inputmethod.latin`, as LatinIME
  reads the value once per process: the stop ends its process and
  services without `PACKAGE_RESTARTED`, and InputMethodManagerService
  binds LatinIME's next process with the selection as it was; a
  force-stop would make it choose the input method anew; an `am`
  without `stop-app` leaves LatinIME's process, which keeps the old
  value until it ends) and read back as `[x]`; a later try
  of the job whose install was sent (also where its answer was lost)
  enables the overlay it finds disabled. The runtime
  log has `android: guest overlay <overlay> installed and enabled (the
  guest's data had none|version <n>)`, `... enabled (installed, not
  enabled)`, `...: enabled in the guest's data, kept`, `...: version
  <n>, disabled in the guest's data, kept`, `... not
  installed: <why>` (no LatinIME, another signer) or the failure.

The display cutout's overlays and its repair are the cutout's thread's,
from the run's start (Host bridges, the display cutout; `guest_cutout.h`).
Each of the two jobs names only its own overlays (`cmd overlay enable`
and `disable` of a package by its name, never a category, a target or
`enable-exclusive`): the cutout's never changes the haptics overlay and
the haptics job never changes the cutout's, and the cutout's record has
only the cutout's overlays in effect, from the markers its command writes
for each of them (`[x] <overlay>` or `[ ] <overlay>` in `cmd overlay
list`, whole lines). Every user of the guest's adbd (these two jobs, the
keyboard's worker, the notifications' worker, the fingerprint requests, the guest's files, and the run's adb forward with
one for each connection it accepts, adb on the network's relayed
computers among them) opens its own vsock connections and waits on no
other's lock.

The overlay's APK is generated output: `android/overlays/build-overlay.py`
builds `android/overlays/latinime-haptics/` (its manifest and the one
array) with the Android SDK's build-tools (aapt2, zipalign, apksigner)
against platform 36, signs it with APK Signature Scheme v2 alone with
AOSP's public test key "shared" (fetched from AOSP's
`build/target/product/security`, its two files pinned by SHA-256) and
writes `latinime_haptics_apk.inc` (the APK's base64 and size, the
sources' digest), which `guest_adb.cpp` includes; the build is
reproducible (the same APK from the same sources and build-tools). A
change of the sources is followed by the generator, and, so that guests
with the old overlay get the new one, by a higher versionCode and
`kHapticsOverlayVersion`. `runtime-haptics-overlay` (tooling) checks
that the `.inc` is the generator's output of the current sources, the
APK's stored and aligned resource table with LatinIME's value, its v2
signature (the contents' digest and the signer's RSA signature) with the
one pinned certificate, and the names `guest_adb.h` uses.

### Growing the userdata filesystem

The images library grows an instance's `userdata.img` while no run
holds it and records the grow in `<instance>/userdata-grow.json`
(images/README.md, Growing the userdata disk); a grow the user asks for
is the user's action. The stock images mount /data as ext4 (the vendor
fstab's `/dev/block/vdc /data ext4 ... fileencryption=...,keydirectory=
/metadata/vold/metadata_encryption`): on API 30 and later through
metadata encryption, a dm-default-key device that vold makes at every
boot with the disk's current size, so the larger disk reaches the guest
by itself, and the filesystem is grown online with the image's own
`/system/bin/resize2fs` (`EXT4_IOC_RESIZE_FS`; a filesystem without
reserved descriptor blocks, as prepare writes it, becomes `meta_bg`).
The stock emulator grows the image with a host `resize2fs` instead,
which cannot read a disk under metadata encryption.

The Android extension plans the grow at `init` (`android: userdata grow:
/data grows to the disk's N bytes after the boot (try n of 3)`) where the
instance has a record with a try left and boot.json names its userdata
disk, and runs it once the guest's boot completed, on a thread of its own
through the guest's adbd (`android/userdata_grow.h`), as root through the
image's `su` (a debuggable image's; without one each try fails with "the
image has no su"; the images library refuses to grow the Play Store
images, user builds without su):

1. a probe (60 s, up to 3 tries 5 s apart where adbd does not answer):
   /data's mount, its device, the device's size, its device-mapper layer
   (name, the disks beneath it, its table), the filesystem's block count,
   block size and blocks per group (`tune2fs -l`), `df -k /data`;
2. the decision: /data must be ext4 on the userdata disk itself or on one
   `default-key` target over the whole of it, and the guest must see the
   disk's whole size (a dm-crypt device of full-disk encryption, a second
   target, another disk or a smaller device fail the try); a filesystem
   as large as its device (to the block) fills it already;
3. `resize2fs <device>` (15 minutes at most: it writes the new groups'
   inode tables, about 1/64 of the growth, through the guest's
   encryption), then the block count and df again: the filesystem must
   reach the device's last group and df must show more than before; a
   resize2fs that succeeds and leaves the filesystem as it was, with less
   than a group of the device left (a rest too small for a group's
   metadata, which resize2fs leaves out), fills the disk as well.

`grow::run_job()` keeps the record (images/README.md has its members).
Before resize2fs runs the try counts (`attempts`) and the record says
`resized` (never cleared, also not by the library's retry and new grows),
`reason` `interrupted`, the error "the run ended during resize2fs" and an
unmeasured filesystem (`fs_bytes` 0), so a try the run's end interrupts
counts and a cancel keeps the disk's size. A failed try leaves the guest
running and the record with its error (English), its kind (`reason`:
`no_su`, `no_root`, `no_answer`, `unsupported`, `resize_failed`) and the
filesystem's size where measured (a measurement since the last resize2fs
stays where the try measured none); after 3 tries the runtime gives up
until the app retries or cancels the grow (`try 3 of 3 failed: <why>;
given up`, and `android: userdata grow: given up after 3 tries (...)` at
the next `init`). Success, and a filesystem that fills the disk already,
delete the clone from before the grow and then the record. The runtime
log has `android: userdata grow: resize2fs <device> (...)`, `/data grew
(from A to B; df /data X -> Y KiB in N ms); the record and the copy from
before it deleted`, `/data fills the disk already (...)`, or `try n of 3
failed: <why>`. On the API 37 image a grow from 2 to 10 GiB takes under a
second; vold's e2fsck at the next boot finds the filesystem clean.
`runtime-userdata-grow` (unit) checks the record, the commands, the
decisions on the image's answers and the job's record transitions with a
scripted guest shell; `runtime-vm-darwin-grow` (integration) grows a
booted instance's disk between two starts.

### `show_ime_with_hard_keyboard` (the guest's keyboard)

The board's virtio keyboard (`qwerty2`, `qwerty2.idc` `keyboard.builtIn =
1`) is a built-in hardware keyboard to Android, so while the setting is
0 (the image's value on fresh data: API 37.0 r6, `dumpsys settings`
`value:0` by `android`) the image's input method (LatinIME) keeps its
view hidden on a focused field (`dumpsys input_method`:
`mIsInputViewShown=false`); with 1 it shows it, and Back hides it without
changing the setting. The keyboard (`van/vm.h`, `enum van_vm_keyboard`):

- `VAN_VM_KEYBOARD_DEFAULT` (0, also a caller's of host version 3 or
  earlier): never chosen; the setting is neither read nor written. It is
  the runtime's default,
  for an embedder that does not choose (the macOS viewer, which keeps the
  Mac's keyboard); the default keyboard is the embedder's decision, and
  the app passes `VAN_VM_KEYBOARD_GUEST` for every device whose keyboard
  the user did not choose (app/README.md, Keyboard).
- `VAN_VM_KEYBOARD_GUEST` (2): the setting is read and, unless it is 1
  already (whoever wrote it), set to 1.
- `VAN_VM_KEYBOARD_HOST` (1): the setting is read and set back to 0 only
  when it is 1 written by the runtime; any other value or writer is left.

On API 33 to 35 the image's own value on fresh data is 1 (its default,
`pkg:android`; `dumpsys settings` `default:1`): the guest's keyboard finds it set
(`1 already (... set by android, left as it is)`), and the host's leaves
it (`untouched (the host's keyboard; its 1 was set by android, not the
runtime)`), so Android's keyboard shows beside the host's there; the app
says so at its keyboard choice for those levels (app/README.md,
Keyboard). Turning the image's own 1 to 0 would be a guest change of its
own, not in Guest settings.

The runtime keeps no record of its own for it: the guest's
SettingsProvider names each value's last writer (`dumpsys settings`,
`pkg:`, kept across reboots), the runtime's writes go through the guest's
shell (`com.android.shell`), and any other writer is named as itself
(`root`, an app holding WRITE_SECURE_SETTINGS, the guest's Settings on
images whose Settings offer the toggle; API 37.0's Settings and input
method switcher offer none). While adbd runs as root (`adb root`, the
`root:` service, which a computer allowed on ADB over the network may
send too) the guest's shell is uid 0, whose writes are `root`'s, so each
put runs as the shell's uid through the image's `su 2000` (a debuggable
image's, which `adb root` needs); where there is no `su` the put fails
and the decision is retried as any failed try. Each decision is one shell
command (`decision_command()`): it checks the shell's uid (`id -u`), reads
the value (`settings get secure
show_ime_with_hard_keyboard`) and the setting's line of `dumpsys settings
2>/dev/null | grep -m 1 ' name:show_ime_with_hard_keyboard '` (user 0's
secure table), prints both, and only where the decision's condition holds
in the guest then (the guest's keyboard: the value is not 1, read last;
the host's: it is 1 on a line of `pkg:com.android.shell value:1`, at the
line's end, as on a row without a default (after a `settings delete`),
or before a space, the line read last) runs `settings put ... &&
settings get ...`, whose read-back must be the value written; a try
whose answer was lost decides anew. A user's own `adb shell settings
put` is the shell's too, so the host's keyboard sets such a 1 back to 0;
a shell write of the same value over another writer's 1 makes it the
shell's, so the runtime never writes 1 over a 1; and another writer's
change in the fraction of a second between the command's last read and
its put is still written over (Android's settings have no
compare-and-set).

One worker per run (`android/guest_keyboard.h`), started once the boot
completed, on a thread of its own, through the guest's adbd as the job
above (each decision up to 3 tries of 60 s, 5 s apart): it gets changes from the end of an init that succeeded to the
run's stop, which cancels a command in progress and joins it; changes
coalesce (the last one wins, one during a retry's wait takes over at
once; a command that runs ends in the guest first); a decision given up
is tried again at the next change or run. Every end of a run whose
device runtime stops stops its worker the same way: a stop, a reboot,
and the kernel's panic (the run then ends as a stop does: The
freestanding kernel); the next run's worker applies the process's
keyboard, the latest change, once its boot completed. A run that could
not stop keeps its device runtime but not its worker's work: with its
host peripherals (`stop_host_peripherals()`, before `FAILED`) no change
reaches its worker any more and a command in progress is cancelled, as
no push reaches the run.
The keyboard is the process's: `van_vm_start()` gives it
`van_vm_host.keyboard` (`VAN_VM_KEYBOARD_DEFAULT` without a host), and
`van_vm_set_keyboard()` changes it for the run in progress and the later
runs of the start (a guest reboot). A change during a run reaches the
field that has the focus within seconds (Android applies the setting to
the input method that is up; on the build server the write ends about 1 s
after the change) and every later focus. The runtime log has `android:
guest keyboard: <keyboard>` at each init and `android: guest setting
show_ime_with_hard_keyboard ...` for each decision: `= 1 (the guest's
keyboard; it was 0)`, `= 0 (the host's keyboard; the runtime's 1
undone)`, `: 1 already (...; set by <writer>, left as it is)`, `:
untouched (the host's keyboard; its 1 was set by <writer>, not the
runtime)`, `: untouched (the host's keyboard; it is 0)` or `: untouched
(no keyboard chosen)`, each try that failed and `: not applied after 3
tries`.

## adb on the network (`van_vm_adb_network_*`)

The in-process guest's adb for computers on the host's network (`adb
connect <address>:<port>`): a listener of the process's guest
(`src/adb_network.*`, `van/vm.h`, `VAN_VM_ABI_VERSION` 5,
`van_vm_adb_network` version 1; Apple hosts, in `libvan_vm`), in front of
each run's loopback adb forward. The image's adbd asks for no
authentication (`ro.adb.secure=0`), so the listener does adb's
authentication itself (`src/adb_auth.*`, written from adb's protocol
description and Android's documented key format) and lets a computer
reach adbd only after it:

- Handshake: the computer's CNXN is answered with AUTH TOKEN (20 random
  bytes per token, `arc4random_buf()`); an AUTH SIGNATURE (RSA PKCS#1 v1.5
  of the token as a SHA-1 digest, verified with Security.framework) by a
  trusted key lets it in; any other signature gets a new token; AUTH
  RSAPUBLICKEY (a 2048-bit key in Android's record, base64 and its
  `user@host`) of a key that is not trusted is a question to the host
  (`key_request`: the key, its comment as printable ASCII of at most 128
  bytes, its MD5 fingerprint as Android's prompt shows it, its SHA-256 and
  the computer's address). Allowed (once, or always), the computer must
  still sign a new token with that key, and only that key's signature
  counts (proof that it holds the private key, which adb's client does as
  it tries its keys again); a computer that sent another's public key
  never gets in. Denied, it gets no answer and stays (adb shows it as
  unauthorized) for 60 s. Allowed always, the key is
  trusted for the listener's later connections once the computer signed;
  the host keeps it and passes it again as `trusted_keys` at the next
  start. A real adb client reports `failed to authenticate` to `adb
  connect` while the host decides, as with a phone, and comes online once
  it is allowed.
- Then its connection goes to `127.0.0.1:<adb forward>` of the run in
  progress (connected without blocking the listener's thread, within 10
  s), its CNXN first as the computer sent it, and both ways as they come
  (at most 256 KiB held per direction; the forward's end or the
  computer's closes both). `van_vm_adb_network_connections()` lists the
  computers in (id, address, fingerprint, the name it asked with, and
  whether a trusted key, an allow once or an allow always let it in);
  `van_vm_adb_network_disconnect()` closes one.
- Refused at once (counted in `refused`): connections from this host's own
  addresses (its loopback and every interface's: the guest's own network
  leaves through them, so a guest app could otherwise ask to become adb's
  shell user) unless `VAN_VM_ADB_NETWORK_THIS_HOST`, an address with 5
  failed attempts within 60 s (a timeout, a bad message, a signature
  limit, a failed proof, a computer that left), a denial or a question
  left without an answer, for 60 s, more than 8 connections
  authenticating or 16 open, and every connection while no run is in
  progress. A handshake has 10 s (the answer 120 s: then the connection
  closes, the question ends as expired and its address is refused as
  after a denial, so one computer cannot keep the question busy); a
  message of the handshake at most 4 KiB of data (more, or a bad magic,
  ends it at once); 10 tokens per connection; one question at a time:
  another computer with an unknown key waits for its turn (one per
  address, a second of it is refused; at most 120 s) and is asked once
  the question before it ended; at most 64 trusted keys
  (`VAN_VM_ADB_NETWORK_MAX_TRUSTED`; more fail with
  `VAN_VM_ADB_NETWORK_E_KEYS`, nothing changed), compared whole in
  constant time.
- Its address: `address` (the app gives the Wi-Fi's IPv4) or every
  interface; port 5555, else the next free one up to 5585, or `port`. Its
  thread (`start_host_thread()`) runs every socket and its callbacks;
  `van_vm_adb_network_set_trusted()` replaces the trusted keys and closes
  the connections a removed key let in; `van_vm_adb_network_stop()` (and
  `van_vm_destroy()`) closes every connection and ends a question in
  progress (gone) before it returns. A failed start or trusted-key change
  says why (`error`) and of what kind (`VAN_VM_ADB_NETWORK_E_PORTS`: no
  free port; `_E_ADDRESS`: not this host's address; `_E_KEYS`; `_E_OTHER`).
  The log lines (`log`) name the computer's address, the key's fingerprint
  and each decision, not the name a computer gives itself.

`runtime-adb-network` (unit, Apple hosts) checks adb's framing (split
streams, a bad magic, data over the bound), keys (an `adbkey.pub` line of
a Security.framework key written out from Android's record, malformed and
non-canonical base64, other sizes, exponents and an even modulus refused,
the comment's limits, the fingerprints of a fixed record against values
computed outside), signatures (a changed token, signature or key fails;
the signature as PKCS#1 v1.5 of a SHA-1 digest, checked with a bignum of
its own), the handshake (an allowed key proven by its own signature only,
not a trusted key's), and the listener with fake computers in front of
a fake adbd: a trusted key in without a question and its CNXN replayed
byte for byte, allowed once and asked again, allowed always and not asked
again until its key is no longer trusted (then disconnected), a denial
held and its address refused for the block time, a public key without its
private key never at adbd, bad signatures up to the limit, truncated,
oversized and malformed messages, the timeouts (a question without an
answer: expired, its address refused), the connection limits, no run,
this host's own address, one question at a time (a second computer waits
for its turn, is asked and let in), the computers in and a disconnect of
one, a stop ending the question, an adb forward that does not take the
connection (the listener serves others meanwhile), the next free port and
the start's failures by kind. `runtime-vm-adb-network` (unit, macOS)
checks the C API of `libvan_vm` without a run: bad sizes, versions,
ports, flags and trusted keys refused (`_E_KEYS`), a taken port
(`_E_PORTS`) and an address not this host's (`_E_ADDRESS`), a start at a
port and its info, a second start replacing the first (its port free), a
connection refused while no run is in progress and, without
`VAN_VM_ADB_NETWORK_THIS_HOST`, as this host's own address, an answer to
no question refused, no computers in and a disconnect of none refused,
and `van_vm_adb_network_stop()` and `van_vm_destroy()` freeing the port.
`runtime-adb-network-adb` (integration,
macOS, with Android's platform tools' `adb`, `VAN_ADB`, found in the SDK
by default) runs Google's adb on a private server against the listener
and a fake adbd: allowed once, `adb shell getprop ro.build.version.sdk`
answers 37 (the key asked about is `adbkey.pub`'s) and the next connection
asks again; allowed always, in again without a question; an
`ADB_VENDOR_KEYS` key trusted, in without one; denied, `adb devices` shows
it unauthorized and it never reaches adbd.

## Native code (`van_vm_native_*`)

The in-process guest makes native host code for the guest pages it runs
most (`engine/README.md`, Native units), on the device, and runs it in
place of the engine's gadgets: it profiles the guest, generates units
with `van_codegen` from the bytes of the frames the engine translates,
writes them as a pack (`pack/README.md`, Native-code packs), signs it
with the application's identity (`van_vm_host` version 9), loads it with
`dlopen` and registers its units with the engine. The guest is never
changed: units match pages by their bytes, so whatever runs where a unit
has no match, a mismatch or a failure runs on gadgets with the same
result. Off by default (`van_vm_native_configure()`).
`src/native_code.*` is the pipeline, `src/native_profile.*` its profile,
`src/native_store.*` the packs' directory, `src/native_packs.*` making,
signing and loading packs, `src/native_hooks.h` what the kernel's host
tells it (`van_kernel_host_options.native`).

- Profile: while native code is on, the kernel's host maps the guest pc
  of every IRQ and budget exit of an engine run (the timer's ticks and
  every 2^20 instructions: samples of where the vCPUs spend their time) to
  its frame with the kernel's page walk, still in the run's state, and
  puts the frame, the word and whether the page is writable into the
  vCPU's ring (8192 events, no lock, no allocation; a full ring drops
  them, counted); it stays on while native code is, as it costs a page walk
  at exits the run has anyway (optimization history: about 0.1 % of the
  process's CPU on the vCPUs' threads). The pipeline's thread (`van-native`, utility QoS, every
  250 ms, waiting while the guest is paused) counts each frame's samples
  (halved every 5 minutes; at most 32768 frames, the coldest dropped) and
  the words sampled, which are block starts, the generator's entry hints.
  A frame the kernel frees or writes (its `engine_invalidate_code`)
  starts again from nothing.
- Examination: a sampled frame's bytes are copied (only RAM and the files
  area's mapped part, while the run lasts) and its index and digest
  computed: a loaded unit with them covers it (its samples at covered
  words are counted: the status's covered share), else it is a candidate.
- What is never generated: code the guest writes. A frame on which the
  guest ran `IC IVAU` (the engine's `code_invalidated`: ART's JIT cache,
  other JITs, self-modifying code) is left out until the kernel frees or
  writes it; so is a frame sampled through a mapping writable and
  executable at once (an RWX JIT region), however it is mapped elsewhere
  (a unit made from another frame with the same bytes still matches it, as
  units match bytes and the engine invalidates them like translations).
  Anonymous executable memory that is neither (a JIT's execute-only view
  of code it writes through another mapping) is left out from its first
  `IC IVAU`, which JITs issue before they run new code. File-backed
  code is generated wherever it comes from: the image's partitions and
  APEX payloads, and the third-party apps' native libraries and their
  `odex`/`oat` code under `/data` (their pages are page-cache frames like
  the system's), since a unit matches a page by its bytes.
- Generation (`van_vm_native_generate()`, or automatically): the hottest
  candidates with at least 2 samples, up to 2048 units, 64 MiB of code
  or the budget per pack (each unit's share of the file and a pack's fixed
  part bounded beforehand, so no pack outgrows the budget; one that holds
  no pack of the hottest page makes none, `VAN_VM_NATIVE_DISK`), each from
  a fresh copy of its frame (a torn copy is bytes no
  page has, which matches nothing; one whose bytes changed since its
  examination waits for the next) with its sampled words as hints and the
  pinned map, every emitted word checked (`VAN_CODEGEN_F_LINT`); the pack
  places their hot parts together, the hottest first, and their cold parts
  after them (`pack/README.md`). The
  automatic one waits until the run has lasted 60 s, 16 candidates are
  hot, 120 s passed since the last, and the guest is idle (fewer than 150
  samples a second over the last 10 s); a backlog older than 10 minutes
  goes without idleness.
- The pack: `pack-<n>.dylib` (the next number, above every pack this
  process loaded) under `<instance>/native/<image key>/`, the key the first
  16 hex digits of `van_code_hash()` of the image's build fingerprint
  (boot.json's image's `build.prop`: `ro.build.fingerprint`, else
  `ro.system.build.fingerprint`, else the store id and revision); its
  header names the unit ABI, the map, the CPU profile, the fingerprint,
  the generator (`van_codegen_abi_version()`, `van_codegen_version()` and
  the build of the image
  that holds the generator: its `LC_UUID`; on Linux, whose tests make
  packs, its GNU build id) and the signing certificate.
  It is signed with the host's identity (macOS without one: ad hoc; an
  iPhone without one makes nothing), written atomically (a temporary
  file, `F_FULLFSYNC`, rename, the directory's sync) and only when at least
  1 GiB of disk stays free, then loaded and registered at once.
  `state.json` beside the packs keeps each pack's last use, the next
  number and the last generation.
- Loading (before each run, and a new pack at once): a pack's header is
  read alone and compared first; then a marker `<pack>.attempt` is
  written, the pack `dlopen`ed, every page of its code read once (the
  system checks a page's hash as it maps it, so a page that fails does it
  here), every unit checked (`van_pack_native_read_loaded()`), and the
  marker removed. A marker found at the next start means the load ended
  the process: that pack is deleted (`VAN_VM_NATIVE_KILLED`). A pack is
  never closed while an engine may run its code; packs whose files went
  are closed before the next run.
- Invalidation, before each run: the directories of other images (an
  image update changes the fingerprint) and leftovers go; a pack whose
  header names another format, unit ABI, map, CPU profile, image or
  generator is deleted; a pack signed with another certificate than the
  identity's (a renewal, another account, the first identity after ad
  hoc packs) has its header's certificate rewritten and is signed again
  with the identity (no unit is made again), one that cannot be is
  deleted; an expired identity signs nothing (`VAN_VM_NATIVE_IDENTITY_EXPIRED`,
  its end in the status beforehand, so the application warns).
- Budget: the image's packs take at most `van_vm_native_config.budget`
  bytes (default 256 MiB); past it the least recently used packs (a
  pack is used when one of its units covers a frame the profile finds)
  are deleted and their units unregistered (their frames candidates again,
  their samples no longer covered). More than 8 loaded packs are merged
  into one (their units copied, each pack's in its code's order, signed again;
  the next run loads it); the
  free disk is checked before the merged pack is built and signed, and a
  merge that failed waits 10 minutes (a new identity ends the wait).
- Fallback: no identity, an identity that cannot be read or has expired,
  a pack the system refuses (deleted), a load that ended the process
  (deleted), low disk (retried after 10 minutes), a budget that holds no
  pack, a generator or build error, an unreadable image: each is the
  status's `problem` and `error` and a log line; the guest runs on (on
  gadgets where no unit matches); none ends the run.
- Threads: the pipeline's thread is started and joined under one mutex of
  its own, so `van_vm_native_configure()` from the application's thread,
  the boot thread's run start and the host's run end may meet.
- The API (`van/vm.h`): `van_vm_native_configure()` (on or off, the
  budget; on during a run checks, loads and registers the packs and starts
  the profile at once, with the checks of a run's start: a load marker, the
  identity's problem, the activity profiling,
  off stops profiling and generation, units registered stay until the
  run ends), `van_vm_native_get_status()` (activity, problem and error,
  packs on disk and loaded, units, bytes, budget, the last generation,
  the identity's end, samples and covered samples of the run, hot pages
  not covered, region entries, the vCPUs' time taking samples and the
  pipeline thread's CPU time in the run), `van_vm_native_generate()` (now, from the
  run's profile) and `van_vm_native_forget()` (every pack of the instance
  deleted, the run's units unregistered). The identity is
  `van_vm_host.native_certificate` and `native_sign` (version 9), taken
  at each start.
- Log lines (kernel.log, during runs): `van-native: on|off`, `loaded
  <pack>: N units, M MiB of code, in T ms`, `registered N units of M
  packs`, `made <pack>: N units (I guest instructions), M MiB of code, D
  MiB on disk; generated in T ms, built and signed in T ms, written in T
  ms, loaded and registered in T ms`, `signed <pack> again for the
  current identity`, `deleted <pack>: <reason>`, `merged N packs ...`,
  `the run ended: N samples (C at covered words, W in code the guest
  writes, X in writable pages), F frames profiled; the vCPUs took S
  samples in T ms (P ns each), the pipeline's thread ran T ms` (the cost
  of profiling on the guest's threads and of the pipeline).
- Platforms: macOS and iOS on arm64 make and load packs; Linux and the
  iOS Simulator report `VAN_VM_NATIVE_UNSUPPORTED` (Linux's tests make
  packs and keep the directory, but load none).
- `runtime-native` (unit): on every host the profile (counts, hints, a
  changed frame, decay, the frame limit, the bounded rings), the
  directory (other images', leftovers, a load marker, headers of another
  generator, image or number, a pack of format 1 (an earlier app's),
  damaged files, the budget's order kept in
  `state.json`, low disk, forget) and the fingerprint; on macOS on arm64
  the whole path on an engine of its own: a guest page's samples, a pack
  made, signed ad hoc, written, loaded and registered, the guest's code
  then run in units with the gadgets' result, the next launch loading it
  from disk, on and off during a run, forget; a loaded pack's header of
  another image or certificate refused after `dlopen`; code the guest
  writes not generated until its frame changes; low disk, an unreadable or
  expired identity, one whose key is not RSA, an unsigned pack (refused and
  deleted), a load marker, another image, each leaving the gadgets' result; a throwaway identity made at
  test time signing an ad hoc pack again; a merge on low disk failing once
  and waiting, then merged and loaded by the next run; no pack larger than
  the budget; a pack deleted for the budget leaving its frames candidates
  that are made again; and on every host the worker started and stopped
  from three threads at once.
- `runtime-vm-darwin-native` (integration, macOS, `vm-test.py --native`):
  the same path in the booted guest of `van-vm-probe` (its `native`,
  `native-status`, `native-generate` and `native-forget` commands): off by
  default, on during the run, a pack generated from the run's profile,
  loaded and registered while the guest runs, its units entered with the
  guest healthy, the next start of the process registering it again, the
  next launch (a new process) loading it from disk, off and forget.

## The freestanding kernel (`van-kernel`)

```sh
van-kernel [--host-page N] [--vmalloc-mib N] [--vcpus N] [--low-window] <image> [kernel arguments...]
```

`van_kernel_host_run()` (`include/van/kernel_host.h`; Linux and macOS)
runs a freestanding kernel image in this process and returns its halt
status, 256 when the guest asks for a reboot, or 257 when it left on a
stop request (`van_kernel_host_request_stop()`); the launchers
(`van-kernel`, with the Android extension when `services/` is built;
`van-kernel-test`, with the test extension, a test target; van-run's
kernel process) then execute themselves again with the same arguments, as
the Linux-host kernel does; the in-process guest runs it again in the same
process, on the vCPUs that run asks for. A run ends with every carrier
joined, the timer and heartbeat threads joined, the device runtime
stopped and deleted (`destroy_current()`), the engine destroyed with the
kernel's address spaces and its vCPUs (the next run makes its own), and
the window's RAM given back: the files area and the virtual area reserved
again and RAM's memory object freed with its linear mapping (Linux: the
shared memory file closed; Darwin: the memory entry and the host's view
of it, so that its compressed pages go too), logged as `van-kernel: the
window's RAM given back in N ms`; a stopped guest holds none of it. The
next run reuses the window when the image (its path), the host page and
the placement (low window) are the same and the window's reservation
holds the run's layout (RAM, files area and virtual area from its base,
together no larger than the layout the window was reserved for: less
RAM, as the in-process guest's under an iPhone's memory limit may be,
keeps it; RAM made anew, the writable segments placed again), else
reserves another (the old one stays reserved). The guest's clock goes on
across runs: the time between them and the system's sleep then are not
suspended time (`GuestClock::resume()`).
A stop request makes every vCPU park at its next stop point: its idle
wait, engine run or timer change (none of them holds a host lock). A
vCPU parked waits up to 2 ms for the others; once every vCPU that runs
the kernel (started, its entry neither returned nor left) is parked at
the same time, no kernel code runs anywhere and each one leaves the
kernel (`siglongjmp` back to its carrier's start); one that waited in
vain goes back to the kernel (an idle wait returns at once, an engine run
returns `VAN_BRIDGE_EXIT_IRQ` without running, a timer change is made)
and parks again at its next stop point, since another vCPU may need it
there (an IPI it answers, a kernel lock it holds across a stop point).
20 s after the request a vCPU leaves at its stop point without waiting;
a carrier that has not left 30 s after the request ends the run with an
error (`van-kernel: a vCPU still runs; the kernel cannot run again in this
process`), and the window, the engine and the device runtime stay
(`van_kernel_host_running()` stays nonzero). The kernel's state is
discarded.
A pause (`van_kernel_host_pause(timeout_ms)`, any thread, one call at a
time with the resume) parks every vCPU at the same stop points: a vCPU
parked waits up to 2 ms for the others and otherwise goes back to the
kernel to park again at its next stop point, as for a stop; once every
vCPU that runs the kernel is parked at the same time the pause holds and
each one stays parked, running no kernel code, until
`van_kernel_host_resume()` (`van-kernel: paused: N vCPUs parked in N
ms`). Meanwhile the guest's monotonic clock stands still (below), the
platform timer is disarmed, and the heartbeat and the stall watchdog
wait without waking up, so the kernel's host takes no CPU time; the
device runtime is the caller's (the in-process guest pauses its loops:
The in-process guest). The pause waits at most `timeout_ms` for the hold;
otherwise it takes the request back, the vCPUs run on and it fails with
`N of M vCPUs parked at once within T ms` (`van-kernel: no pause: ...;
the kernel runs on`; `VAN_KERNEL_HOST_PAUSE_E_TIMEOUT`); it also fails,
changing nothing, with no kernel running (`_NO_RUN`), before the
kernel's entry (`_STARTING`, `the kernel has not started`), once a stop
was asked for (`_STOPPING`, `the kernel is stopping`: a request or the
kernel's fatal end) and when the run ends by itself, its vCPUs gone from
the kernel before they parked (`_ENDING`, `the run ends by itself`: a
halt, a reboot); a second pause returns 0. The resume counts the time
since the pause as suspended time (`van-kernel: resumed after N ms
paused (M ms suspended in all)`), arms
the timer again and raises `VAN_BRIDGE_PENDING_RESUMED`. A stop request
while paused ends the run as from running: the parked vCPUs take it at
their stop points (`van-kernel: the run ended while paused, N ms after
the pause`). A pause right after a resume holds as well: a vCPU that has
not left its stop point since the resume is parked for it.
`van_kernel_host_get_stats()` counts the pauses, their time, the vCPUs'
engine runs of guest code and the vCPUs parked for a pause now.
The kernel's fatal end (the bridge's `fatal()`, which a panic reaches:
UML's panic notifier calls `os_dump_core()`) ends the run, not the
process, when it comes on a vCPU outside an engine run: the host logs
`van-kernel: the kernel's fatal end on vCPU N: <message>; the run ends`,
asks for a stop, which the other vCPUs take at their stop points (the
panic stopped them already: the secondaries return to their carriers,
vCPU 0 idles), and that vCPU stays parked until every vCPU in the kernel
is parked or gone, then leaves; the run ends as a stop's does, within its
bounds, and `van_kernel_host_run()` returns -1 with `the kernel panicked:
<message>` (the message of the kernel's `Kernel panic - not syncing:`
line; without one, the reason `fatal()` was given), and the process may
run a kernel again. The launchers exit 1 with it. What still ends the
process: a fatal end inside an engine run (the kernel's page provider
runs in the middle of the engine's run), a vCPU that waited 120 s for
another one's run to end (a TLB shootdown, `van-kernel: fatal: vCPU N
waited ...`), and a fault outside the kernel's text (host code: the
runtime, the device models, the renderer, the engine), which the host
reports (`van-kernel: fatal SIGSEGV ...`) before the default action.
`van_kernel_host_options.log` takes the host's and the kernel's log lines
(else standard error), also those of a carrier that still runs after
such a run returned. The
image is the kernel ELF on Linux and a kernel package on Darwin (Kernel
packages, below). The kernel arguments are the command line (`mem=`,
`initrd=`, `vanrt=` and the rest as for the Linux-host kernel, without its
host-file options), each one word: van-kernel puts an argument with
whitespace in double quotes (`vanrt="/a b/c"`; one with a double quote
goes as written), and the host reads `mem=`, `initrd=` and `vanrt=` as
the kernel does, as Linux's `next_arg()` splits a command line
(`src/kernel_cmdline.h`). `src/kernel_host.cpp` is what both hosts share;
`src/kernel_host_platform.h` names what differs, which
`src/kernel_host_linux.cpp` and `src/kernel_host_darwin.cpp` implement.
The bridge's errors are Linux errno values on both.

- Image: `src/kernel_image.*` checks the format (`kernel/README.md`, The
  freestanding image) for the host page size and gives the plan: the
  read-only part `[0, mem_start)` is mapped in place from the image's same
  bytes (so every read-only segment lies at its address in the file, and
  no writable segment's bytes lie there), the writable segments are copied
  into RAM at their link addresses and the `R_AARCH64_RELATIVE`
  relocations of `DT_RELA` applied there (an image with any other
  relocation table, initializers or a dynamic tag the loader does not know
  is refused); the image's `VAN_BRIDGE_NOTE_ABI` note must name this
  host's `VAN_BRIDGE_ABI_VERSION`.
- Window: reserved once without access, never released
  (`kernel_host_platform.h`, `place_window()`): from 1 TiB up inside
  `[2^39, 2^48)`, and where the host has no room there (an iPhone, whose
  address space ends at 2^39) or with `van_kernel_host_options.low_window`
  (`--low-window` of van-kernel and van-run, the iPhone's placement on
  any host) from 2^38 up, 1 GiB aligned, inside `[2^38, 2^48)`; the
  kernel's user address space ends at the window's base (rounded down to
  1 GiB, at most 2^39: `VAN_BRIDGE_USER_TOP_*`), and its page tables reach
  2^48. The host logs `van-kernel: window at <base>, <N> MiB; the kernel's
  user address space ends at <top>`. `[0, mem_start)` the text, read-only
  and executable (a reused window keeps it: iOS refuses to replace an
  executable mapping); `[mem_start, ram_end)` RAM, one memory object mapped
  writable; RAM's size is `mem=` (64 MiB without it) rounded up to the
  host page; `[ram_end, files_end)` the files area: room for every
  read-only disk of the option file (`vanrt=`, read before the window is
  made; each file in whole host pages; none with `host_windows = false`),
  where the runtime's host windows map the files read-only, shared and
  never executable (`mmap`, Darwin also `VM_INHERIT_NONE`);
  `[files_end, end)` the kernel's virtual area (`--vmalloc-mib`, default
  4096), reserved until the kernel maps RAM there. Linux: `mmap`
  `PROT_NONE`, the text mapped from the image file, RAM a shared memory
  file (memfd). Darwin: `vm_map` of no object with current and maximum
  protection none (`VM_FLAGS_ANYWHERE` searches from the address it is
  given), the text an alias of the package's section (`vm_remap` without
  copy, current and maximum protection `r-x`: no executable memory is
  made and the pages keep their code-signing validation), RAM one named
  memory entry (`mach_make_memory_entry_64`, `MAP_MEM_NAMED_CREATE`) that
  every view maps (`VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE`, maximum
  read-write); an unmapped range is reserved again, never deallocated;
  every reservation carries the VM tag `VAN_KERNEL_HOST_DARWIN_VM_TAG`
  (`van/kernel_host.h`, Application Specific 1 in `vmmap`).
- Host pages: every window call (`mem_map`, `mem_unmap`, `mem_protect`,
  `mem_discard`) needs host-page aligned addresses, offsets and lengths
  inside its range and is refused with `-EINVAL` otherwise; `--host-page
  16384` makes the Linux host enforce 16 KiB pages as an Apple host does
  (the default is the system's page, 16 KiB on Apple hosts). Kernel
  mappings are never executable. A discard reads as zero afterwards in
  every view, whatever their protection (Linux: `FALLOC_FL_PUNCH_HOLE`;
  Darwin: `MADV_ZERO` on a read-write view of RAM the host keeps outside
  the window, as `MADV_ZERO` refuses a range that is not writable, then
  `MADV_FREE_REUSABLE` on the linear mapping, which takes the pages out of
  the footprint, page by page where part of it is read-only, where it
  refuses). The
  host counts the window calls and the refusals
  (`van_kernel_host_get_stats()`), logs each of the first 16 refusals
  (`van-kernel: refused <call>(...)`) and, when the kernel returns, the
  totals (`van-kernel: window calls: N map, N unmap, N protect, N
  discard; N refused`); a kernel that keeps the bridge's rules makes no
  refused call.
- vCPUs and threads: the bridge offers `van_kernel_host_options.vcpus`
  vCPUs (0 for 1, at most 64; van-kernel's `--vcpus`, default 1; van-run's
  and the in-process guest's default is `van_kernel_host_default_vcpus()`). Each runs on a carrier thread of
  its own (8 MiB stack): vCPU 0's calls the kernel's entry, `vcpu_start`
  starts the others' (each once), which call the entry the kernel names
  and end when it returns; the host joins them after vCPU 0's entry
  returned (waiting at most 10 s, then reporting one that did not end). A
  carrier blocks every signal but the synchronous fault signals and the
  stall watchdog's `SIGURG`, has a signal stack of its own, and records
  its identity (for the fault handler) before the kernel runs on it. Every
  vCPU has its own engine state (`van_cpu`: TLBs, return ring, pending
  bits), a 512 KiB engine stack and a 1 MiB stack for the device models'
  entry points (init, start, stop, register reads and writes), switched to
  by `van_call_on_stack()`, never on a task's 16 KiB kernel stack;
  translations are the address space's, shared. A timer thread, the
  watchdog thread and the device runtime's threads block every signal.
- TLB shootdowns concern one address space: `engine_flush_tlb` on a vCPU
  marks a flush of the space in progress (no run of it starts meanwhile:
  a run waits for it), posts `VAN_PENDING_STOP` to the vCPUs inside a run
  of the space and waits until they have left it (spinning, then
  yielding; a wait of 5 s on the guest's clock is logged, one of 120 s
  ends the process), has the engine check the range's translations again
  before their next use (`van_aspace_flush_tlb_deferred()`), and records
  the range in the space's flush log (its last 16 ranges) under a new
  generation. Each vCPU knows the generation its TLB bank of a space has
  seen (for the last eight spaces it ran) and, before a run of the space,
  drops the ranges logged since from that bank (`van_cpu_flush_tlb_range()`;
  everything of the space when it is further behind or does not know).
  A vCPU running another address space, or one that keeps a bank of the
  space without running it, is neither stopped nor held. The flush's mark
  and its reads of the vCPUs' run states, and a run's store of its run
  state and its reads of the mark and the generation, are sequentially
  consistent, so a vCPU entering a run either sees the flush or is seen
  in its run. A vCPU stores its selection before it enters a run.
  `engine_flush_cpu_tlb` drops one vCPU's own entries, of every address
  space it keeps a bank of, between its runs (`van_cpu_flush_tlb()`; the
  kernel calls it when the device memory changed). The counts of
  shootdowns, of the runs they stopped and of the logged ranges vCPUs
  dropped before runs are in `van_kernel_host_get_stats()` (the first
  two) and in the host's last lines (`van-kernel: vCPUs: N of M started;
  TLB shootdowns N, N runs stopped, N ranges dropped before a run`).
- Clocks and the timer: the host clock is Linux's `CLOCK_MONOTONIC` and
  Darwin's mach absolute time (neither counts system sleep), in ns. The
  guest's monotonic clock (`time_monotonic`, `src/guest_clock.h`) is the
  host clock without the time the process was suspended (stopped, or not
  run at all, as an iOS application in the background): a heartbeat
  thread looks at the clock every 100 ms and every reader looks too, so a
  gap of more than a second since the last look is a suspension, less
  one heartbeat; the clock never goes backwards. A suspension is logged
  (`van-kernel: the host was suspended for N ms (M ms in all)`), added to
  `time_suspended` and raised as `VAN_BRIDGE_PENDING_RESUMED`, and the
  kernel adds it to its boot and real-time clocks. The system's sleep is
  in no gap: the heartbeat also reads the continuous clock
  (`CLOCK_BOOTTIME`, mach continuous time), and the growth of the
  continuous clock less the host clock, in steps of at least 10 ms, is
  the system's sleep, logged (`van-kernel: the host's system slept for N
  ms (M ms in all)`), added to `time_suspended` and raised the same way
  (M is `time_suspended`). The time before the heartbeat starts
  (loading) is not watched. A pause is a suspension the host knows of, as
  a phone's suspend to RAM: from the pause the guest's monotonic clock
  reads the time of the pause and no gap is looked for, and the resume
  adds the host time since the pause to `time_suspended` and raises
  `VAN_BRIDGE_PENDING_RESUMED` (the kernel's boot and real-time clocks
  gain it, its monotonic clock does not), once, also when the process was
  suspended during the pause (an iOS application in the background); the
  system's sleep during a pause is the continuous clock's, as always. Every vCPU has its own timer (`timer_set`
  takes the vCPU); one platform timer is armed at the earliest deadline
  of them all and, when it fires, raises the timer bit of every vCPU
  whose deadline the guest's clock has reached (a period moves that
  vCPU's deadline on by it, from the deadline) and is armed again. The
  deadlines and the idle wait are on the guest's clock (a deadline armed
  before a suspension is armed again on the host time it has after it);
  the timer thread waits on a condition variable (Linux) or a kqueue
  with one absolute `EVFILT_TIMER` on mach absolute time without
  coalescing (`NOTE_MACHTIME | NOTE_ABSOLUTE | NOTE_CRITICAL`, Darwin).
- A vCPU's scheduling class: the kernel's hint of what a vCPU runs
  (`vcpu_hint`, on that vCPU) sets its carrier's class (`src/vcpu_qos.h`,
  Darwin QoS; nothing on Linux) at a context switch, when the class
  changes:
  nothing to run, user-initiated; a real-time policy, user-interactive;
  `SCHED_IDLE` or nice 19, background; the background, system-background
  and restricted cpusets, utility (user-initiated from nice -4 down);
  nice -4 and below, user-interactive; top-app, user-interactive to nice
  0, user-initiated to nice 9, utility from 10; nice 10 and above,
  utility; foreground or a negative nice value, user-initiated; the rest
  (nice 0 to 9, kernel threads), default. `vcpu_qos = false` keeps the
  default class. At boot completion the host logs `van-kernel: boot
  completed: N of M vCPUs started; vCPU QoS: N changes; s in
  user-interactive ... (summed over the vCPUs); TLB shootdowns N (N runs
  stopped, N ranges dropped before a run); suspended N times, the system
  slept N times, M ms in all`
  (`KernelServices::report()`).
- Interrupts: each vCPU's pending word (`pending[n * 16]`, 128 bytes
  apart). The timer thread sets the timer bit at a vCPU's armed deadline
  (with the guest-code bit while the vCPU is in an engine run, so the
  tick counts as user time), the device runtime's kick
  (`Runtime::set_kick_handler()`, at most once until the kernel's drain)
  the device bit and a resume the resumed bit, both of vCPU 0; the kernel
  sets bits 16..31 of another vCPU's word itself and kicks it
  (`vcpu_kick`). Each then wakes the vCPU: the engine's pending IRQ bit
  ends a run at the next block boundary, and a wait on the pending word
  (a futex on its low 32 bits, which hold every bit; Darwin:
  `os_sync_wait_on_address`) ends its idle wait (which returns at once
  when a bit is set, and after a second at the latest). An engine run
  with a bit already set ends at once.
- Stalls: interrupts are polled, so a kernel loop that never takes them,
  an engine run that misses its bit or a lost wake-up stops a vCPU. A
  watchdog thread looks at every running vCPU's pending word and beats
  (the clock, the timer, the idle wait, the end of an engine run, a wait
  for a shootdown) every quarter of its threshold (`stall_ms` of the
  options, default 10 s; at most every second); from the kernel's entry
  on, when a vCPU's interrupts have stayed pending without the word
  becoming empty, or it has not beaten, for the threshold, it logs
  `van-kernel: stall: vCPU N: <what> for N ms` and five samples of that
  vCPU 200 ms apart (`SIGURG` to its carrier, whose handler copies its
  registers): in the kernel or in an engine run (with the guest
  pc the run began at), the pc, lr and up to 12 return addresses of the
  frame chain (read without faulting: `process_vm_readv`, Darwin
  `vm_read_overwrite`), kernel addresses as offsets in the image
  (`kernel+0x...`, `addr2line -e <image>`), host ones as offsets in their
  module; again every minute while the stall lasts (ten reports at most).
  It only reports; `van_kernel_host_get_stats()` counts the stalls and
  gives the innermost kernel frame of the last one's first sample.
- Faults: a `SIGSEGV` or `SIGBUS` handler on a carrier's signal stack
  passes a fault whose pc lies in the kernel's text to the kernel's fault
  hook (pc, the fault address, the ESR of the signal frame, sp, x0-x30,
  V0-V31, FPSR and FPCR, and the vCPU; Darwin: the frame's exception,
  thread and NEON states) and resumes at the pc, sp, general registers
  and V registers it returns, the platform register left as the host's;
  any other fault takes the default action, after the host wrote one
  report of it to standard error (`van-kernel: fatal SIGSEGV at pc ...,
  address ..., code ..., on vCPU 0x<n>|on a host thread (thread <system
  id> "<name>"); lr ..., sp ..., frames <return addresses of the frame
  chain>`, the kernel text's range, then on Linux `/proc/self/maps` to map
  the addresses to their modules); a second thread's fatal fault waits up
  to 2 s for the first one's report. Every host thread of the run leaves
  the fault signals unblocked (`set_host_thread_faults()`), and so does
  the thread that called `van_kernel_host_run()` until it returns (its
  mask restored then), so a fault of the device runtime's or the
  renderer's threads, or of the calling thread's loading and clean-up
  (also where its caller started it with them blocked), is reported too; a
  thread whose stack overflowed without an alternate signal stack (the
  renderer's own threads have none) cannot run the handler and dies
  unreported.
- Engine profile (`engine_profile = <dir>`): the engine is created with
  `VAN_ENGINE_F_PROFILE` (block entry counts by content hash,
  `engine/README.md`), and the host counts each vCPU's runs' exits by kind
  and times its engine runs and idle waits. At boot completion
  (`KernelServices::report()`, before the next engine run of any vCPU,
  outside its run state) and when the kernel returns it logs `van-kernel:
  engine profile at boot|exit: ...` (seconds since the start, in the
  engine and idle, summed over the vCPUs; runs by exit kind: syscall,
  page fault, irq, budget, other; the engine's counters, `van_stats`,
  summed over the vCPUs: the reporting vCPU's as they are, another's as of
  the end of its last run, every one's final counts at the return, but
  the blocks invalidated counted once each by the engine,
  `van_engine_blocks_invalidated()`; then
  `<n> vCPUs, <s>/<s>/... s in the engine`, each vCPU's engine time) and
  writes the profile as a hot-set file
  `<dir>/boot.<n>.hotset` or `<dir>/exit.<n>.hotset` (n the first number
  not taken; counts since the start), logged as `van-kernel: engine
  profile: wrote <path>`. The table's `engine_files` is set then: the
  kernel names the file of every mapping of a file on a read-only mount
  that is executable when it is mapped or its range changes (not one that
  `mprotect()` makes executable later, until its range changes;
  `engine_map_file`: its range, file offset and path as the mapping task
  sees it) and forgets every file mapping that goes or changes
  (`engine_unmap_file`); the host declares them to the engine
  (`van_aspace_map_file()`) with the file id `van::hotset::path_id()` of
  the path, so blocks there carry the file and the offset, and lists the
  files in the hot-set files (`file <id> <path>`), which
  `van_hotset.py check --root <guest root>` checks against the image's
  files.
  `engine/tools/van_hotset.py` merges and shows them. `engine_stats = true`
  logs the same line (`van-kernel: engine stats at ...`) with an engine
  that does not profile, and writes no file.
- Native code (`van_kernel_host_options.native`, the in-process guest's
  pipeline: Native code): the host tells it the engine's creation (with
  guest RAM and which frames may be read), sets the engine's
  `code_invalidated` hook to it, and while it samples maps the guest pc of
  each IRQ and budget exit of a run to its frame (the kernel's page walk,
  before the run state ends, on the engine stack) and tells it; it tells
  it the frames the kernel frees or writes and, once every carrier ended
  and before the device runtime goes, the run's end.
- Engine units (`engine_units = <page set>`; macOS and Linux builds only,
  for development and measurement, never iOS): when the host creates the
  engine it generates a native unit for every page of the page set with
  `van_codegen` (`engine_units_map`: the register map), places them in a
  MAP_JIT (macOS) or mmap (Linux) arena that outlives the engine and
  registers them (`van_engine_register_units()`), logging `van-kernel:
  engine units: <n> units of <m> pages ...`, or why it runs on gadgets
  only. A unit matches a page by its bytes, so the page set needs no file
  identity. With `engine_stats` or `engine_profile`, each report is
  followed by `van-kernel: engine units at boot|exit: ...` (the region
  counters of `van_stats`).
- The rest of the table: the log (standard error), entropy (`getrandom`;
  Darwin: `arc4random_buf`), the engine (`engine/`; the page provider is
  called with the vCPU whose run asks), the device runtime (this
  directory's C ABI, in engine mode, with physical memory the window; a
  vCPU's engine runs are reported with its number), `fatal` (the reason
  to the log, then `abort()`).

## Kernel packages (Darwin)

A Darwin host runs the kernel only from signed code: the image ELF is the
16 KiB-aligned section `__TEXT,__van_kernel` of a Mach-O image that holds
nothing else but the anchor function `van_kernel_package_anchor`
(`include/van/kernel_package.h`), by which the host finds the section
(`dlopen()`, `dladdr()`, `getsectiondata()`). `van_kernel_package(<target>
<image>)` (`CMakeLists.txt`) assembles one from an ELF
(`src/kernel_package.S.in`, `.incbin`); the linker signs it ad hoc and an
application signs it with its own identity. With `-DVAN_KERNEL_IMAGE=<the
kernel ELF>` the macOS build makes `libvan_kernel.dylib`:

```sh
cmake --preset host -B .build/host -DVAN_KERNEL_IMAGE=<kernel-build>/linux
cmake --build .build/host --target van-kernel van_kernel_package
.build/host/runtime/van-kernel .build/host/runtime/libvan_kernel.dylib mem=512M console=hvc0
```

and the `ios-device` build `VanKernel.framework` (`FRAMEWORK <Name>` of
`van_kernel_package()`, `cmake/VanFramework.cmake`: a flat iOS framework,
install name `@rpath/VanKernel.framework/VanKernel`), which an application
embeds and signs (`app/scripts/build-core.sh --runtime`).

The image is built on the Linux build server (`kernel/README.md`, The
freestanding image); it is the same file for every host.

## iOS

The `ios-device` preset (iOS 17.4, the idle wait's `os_sync_wait_on_address`)
builds the runtime's libraries for an iPhone: `van_kernel_host` with the
Darwin platform (`kernel_host_darwin.cpp`, as on macOS), `van_runtime`,
`van_runtime_instance`, `van_runtime_android`, the kernel package and
`van_vm` as `VanVM.framework` (exporting only `van_vm_*` and `van_pack_*`); not the
launchers (`van-kernel`, `van-run`: an application can neither fork nor
exec). The `ios-simulator` preset builds the same libraries and
frameworks for the iOS Simulator (`app/scripts/build-core.sh --runtime
--gfx-prefix-simulator`, Release): its processes are macOS processes, so
the host's macOS rules hold there (the window from 1 TiB up, no memory
limit and so no cap on guest RAM, macOS's code signing;
docs/architecture.md, Darwin host on iOS). `van_host_check`
(`VanHostCheck.framework`, a test target, with `VanKernelTestText` and,
with `-DVAN_KERNEL_TEST_IMAGE`, `VanKernelTestImage`) carries
`runtime-kernel-host-darwin`'s and `-darwin-image`'s checks
(`tests/test_kernel_host_darwin.cpp`, `tests/test_kernel_host.cpp`, their
`main()` named by `VAN_TEST_MAIN`) as the functions of
`tests/host_check/van_host_check.h`, for the device check of
`tools/spikes/ios-host-check`.

```sh
cmake --preset ios-device -B <build> -DVAN_ENABLE="engine;images;devices;services;gfx;runtime" \
    -DVAN_GFXSTREAM_PREFIX=<prefix-iphoneos> -DVAN_KERNEL_IMAGE=<kernel ELF> \
    -DVAN_KERNEL_TEST_IMAGE=<van_kernel_test_image of a Linux build>
cmake --build <build>
```

On an iPhone the window lies at `0x70_0000_0000`, in the top 64 GiB of the
task's address space, which ends at 2^39 with
`com.apple.developer.kernel.extended-virtual-addressing` (at
`0x71_8000_0000`, 6 GiB above the system's reservations, without it): the
guest's user address space is 448 GiB there (docs/architecture.md, Darwin
host on iOS).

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
of window calls and refusals (on Linux also `fault_write()` on a synthetic
frame: every register the hook's but the platform register), with a
`pthread_create()` that stores the
vCPU's identity 300 ms late (the vCPU's first faults reach the hook all
the same) and a stall threshold of 1 s that nothing reaches;
`runtime-kernel-host-stall` runs the image's stall mode (1.5 s in a loop
that never takes the timer's pending bit), which the watchdog reports
once, its first sample in that loop; before that three child processes
with a faulting host thread must die of SIGSEGV with the host's report
of the fault: a thread of the process and a thread started by a thread
of the runtime's (`start_host_thread()`), as a renderer starts its own,
while the image spins, and the thread that runs the kernel, started with
every signal blocked, when the host logs the run's end; the last two
named in the report; a sanitizer's report in a child (a ThreadSanitizer
build's data race of the fault handler, which reads the kernel's text
range a load publishes in atomics) fails it, with the child's standard
error shown. `runtime-kernel-host-smp` (16 KiB host pages)
runs the image's smp mode with four vCPUs: the other three started (a
start of vCPU 0, of one beyond the count and a second start refused),
each one's idle wait ended by a kernel bit in its pending word and a
kick, each one's own timer, and 200 TLB shootdowns from vCPU 0 while
vCPU 1 runs a guest loop on the engine that loads from a page whose
mapping each shootdown changes (the page it mapped before is
overwritten at once): after every shootdown the loop's next stores hold
the new page's value, its runs ended with `STOP`, vCPU 2, which runs the
same space for a load after each shootdown and then another space (so its
bank of the first is kept, not in use, at the next shootdown), loads the
new value every time, and every carrier returned; the host counts 200
shootdowns. `runtime-kernel-host-darwin` (unit, macOS)
checks the Darwin platform piece by piece without an image: a kernel
package of two pages of instructions (`tests/kernel_host/make_text.py`)
found by its anchor, aliased into the window, run there, `r-x` for current
and maximum protection and never writable, kept when it is mapped again
for the same image; the window as `place_window()` places it, without
access, the iPhone's placement (`low`) and the end of the user address
space for a base; RAM's memory entry, a second and a read-only view of it,
protection and back, unmapping to the reservation, a 4 KiB offset refused by the
system, a discard reading zero in every view (also with a read-only page
of the linear mapping in its range); the clocks, the kqueue timer
(one shot, re-armed later, periodic, disarmed) and the idle wait (its
timeout, at once, woken); the fault frame (pc, FAR, an EL0 data-abort ESR,
x0-x30, V registers in; pc, x0 and V registers out, the frame's platform
register kept whatever the hook's copy says); errno translation,
entropy, the executable's path and the stacks' guard; a file mapped in a
window (its contents, never writable, not in the footprint, a change of
the file seen); RAM faulted in ahead (resident, unchanged, read-only
pages skipped, counted once); the thread's QoS class for each class.
`runtime-kernel-host-darwin-image` (integration, macOS) runs the whole
host on the stand-in image of `runtime-kernel-host`, built on Linux and
named by `-DVAN_KERNEL_TEST_IMAGE=<van_kernel_test_image of a Linux
build>`, packaged here, with the 16 KiB refusals, and
`runtime-kernel-host-darwin-image-stall` and `-smp` its stall and smp
modes. `van-kernel-table-test` (a test target that
`kernel/scripts/build.sh --test-extension` installs beside the launcher
and `kernel/tests/run-boot-test.sh --freestanding` runs on the real image)
loads the image with a window at 2^41, one at `0x70_0000_0000` (where an
iPhone's host places it) and one below 2^38 and checks that its entry
point refuses (`-EPROTO`, no slot called), for each of the first two, a
table with another magic, ABI version or size, no pending word, a host
page that is not a power of two or is larger than 16 KiB, RAM off host
pages or empty, no virtual area, a window that is not the image's or one
beyond 2^48, and the window below 2^38. `runtime-host-lifecycle` (unit) checks the guest's clock on a host clock
the test moves (no gap while running, a 10-minute stop left out and
reported once, gaps before the heartbeat starts ignored, never backwards
with readers on four threads), the platform timer armed again from its
own callback, every vCPU hint class's QoS class, the default vCPUs of
fake core counts (1 to 3 cores: 1, 4 and more: 4) and of the host's, the
working set file's format and refusals, the granule trace and RAM
residency. `runtime-net-slirp` (unit, offline) puts a stand-in guest's
frames through the slirp backend: DHCP DISCOVER, OFFER (10.0.2.15, and
10.0.2.16 with `dhcp_start` so, the mask, router, DNS and server), REQUEST
and ACK; ARP and ICMP echo of 10.0.2.2 and 10.0.2.3; DNS A of `localhost`
from the host's resolver (10.0.2.2) and AAAA with EDNS (empty), with
correct checksums; a UDP datagram to a socket on the host's loopback
through 10.0.2.2 and its answer; a TCP connection to a listener there, a
request one way and 20000 bytes and the close the other; a download of
16 MiB from a listener there, directly and through the Wi-Fi's access
point, intact and at more than 1 MB/s (optimized builds: hundreds and
tens of MB/s, a debug build on a heavily loaded Mac 2.3 through the
radio; a frame that waits for the slirp thread's poll timeout makes it
0.2 MB/s or less), at most 10% of the guest's frames waiting over 10 ms
for the slirp thread (a lost wake: about half), on Apple systems the host connection's summary
(under AddressSanitizer 512 KiB without the rate, within 60 s: libslirp's
64 KiB frame buffer on the stack costs milliseconds per frame there); on
Apple systems the host connections' summaries: none for a quick
connection of 64 KiB, one for 256 KiB, and one for 24 KiB in three
pieces 0.6 s apart on a connection open 5.3 s, whose bytes arrived over
1-2.5 s at 6-17 KB/s (1.2 s, 14 KB/s unloaded); ten bursts of
200 datagrams sent back to back, none waiting more than 250 ms after the
one before it at the host's socket, none lost (a lost wake would hold
the rest of a burst for the poll's timeout); a refused host port, whose listener sees no connection
while another port connects; a Wi-Fi station through the access point
(`VirtioWifi` driven as Linux's mac80211_hwsim, `devices/tests/support/
hwsim_guest.h`, with the backend as its uplink): authentication,
association, the lease of 10.0.2.16, DNS and a TCP connection through
10.0.2.2, then its transport destroyed while the backend runs; frames after `stop()` dropped and no second start; and `net.backend` and `wifi.backend` through
`Runtime::create()` and the option file (default: the link down; an unknown
backend or one without the net device refused; the Wi-Fi's access point
on with its backend, virtio-net's link still down). `runtime-slirp-fetch`
(tooling) runs `third_party/libslirp/fetch.sh` with a stub `curl`: the pin,
a wrong archive refused, a tree of the pin kept without a download.
`runtime-config` checks the option file and boot.json (the
second console, sound and Wi-Fi switches, the port tokens and
`net.backend` and `wifi.backend` among them; a boot.json without those
keys reads them as off); `runtime-board`
checks device memory (on Linux also a host process's mapping of a block the
host took back, and the fault backing; `discard()`; a removal of external
memory waiting for an engine run in progress), shared slots and renderer
memory through the board's bus (one host page for the model, device memory
and a host process's mapping), the board on fake RAM (also with the
second console at virtio9, endpoints added by name and stopped once,
virtio-snd at a004800 after the keyboard, and the Wi-Fi radio after the
keyboard, at a004a00 after virtio-snd with both, with its access point
off without `wifi.backend`, a backend the build lacks refused), the
console ports' host ends driven by a guest
on both consoles (the option file's sinks, endpoints, every other port
read and discarded), the kick
against device threads that raise lines while the kernel's side drains, the
adb forward's port line, and the C ABI as the kernel calls it.
`runtime-port-models` drives the model endpoints with the devices'
console guest: the modem on a generic port and the UWB controller on a
console port answer byte for byte in any split of the guest's writes,
garbage gets its error and the stream stays framed, replies wait while
the guest reads nothing and, past the endpoint's bound, the guest's
write waits too, until all flows once it reads; the guest's close drops a
partial command, the waiting replies and the bytes it left; `stop()`
answers nothing more and logs once, also when another thread stops the
endpoints while the guest talks. The modem's calls on the port, with a
scheduler the test turns: a simulated call's RINGs from its timer, the
other side's hang-up, an incoming call and a hand-off's states from a
host thread (nothing pushed before the port is attached; with the port
closed the model changes and nothing is sent), whether an incoming call
fits (not with the radio off, nor while a call dials or alerts), the
hand-off's events to
the host's hook, the user's cancel ending the guest's call, the calls'
lines in the log with no number in them or in the trace, and after
`stop()` the timer cancelled and every push refused.
`runtime-android` runs the Android extension in a runtime on fake RAM with
a stand-in renderer (`tests/android/fake_gfx.cpp`): the renderer's
threads, at start and at teardown, block SIGALRM and SIGIO although the
calling thread does not, and leave SIGSEGV unblocked
(`set_host_thread_faults(true)`), and its DMA hook answers only ranges inside one
shared slot (not into the adjacent slot, the free space or past the area);
a guest without a Vulkan driver gives the renderer no Vulkan library;
`android/guest_vulkan.h` alone: the renderer's Vulkan library for a guest
with a driver (the option's, the host's default, `none`) and the guest's
driver waiting only without the renderer's Vulkan.
With an embedder's `van_vm_host` of two cameras (the front one refusing
its start), the acceleration and a hinge angle, through the guest's pipes
(`services/tests/support/fake_pipe.h` on the pipe core): both cameras
listed and `qemu.sf.fake_camera=none`; the refused start failing the
guest's, and a start at a size the camera does not list failing without
a call; the back camera's frame read from its latest-frame buffer (one of
another size, or of a camera not started, dropped; read twice, counted
new once); the sensor mask the stock set and the hinge angle; only the
acceleration's enables forwarded, its uncalibrated twin's included (on
while either is, at the faster of two clients' periods), and its pushed
values in the guest's report; the GNSS client's start
forwarded and the fix in its NMEA; the fingerprint touch; the battery on
the board; at the run's stop the camera, the location and the
acceleration called off once, nothing passed on afterwards (the guest's
late closes neither); the next run's battery the host's and its camera
started and stopped anew; a host with three cameras refused at init; a
balanced off while another thread holds the pipe lock gives up within 2
s, calls nothing and passes nothing on afterwards. On the API 37 board
with its second console the extension's modem and UWB endpoints take
their ports (no other endpoint fits) and log their counts at the run's
stop; a port the option file gives a sink keeps it; a board without the
ports gets none. The Bluetooth
controller is the endpoint of `bluetooth` on API 37 and 33 boards (a
second endpoint for the port refused) and logs its counts at the run's
end; not with an option file sink for the port or on an API 30 board,
which has no such port (the log says why). A run that ends while its
keyboard worker is in a decision (its boot completed through
QemuMiscPipe's `bootcomplete`, no guest answering) ends within 2 s, a
change after it reaches no worker, and the next run's init takes the
latest keyboard; a run that could not stop (`stop_host_peripherals()`)
ends its worker's decision, and a change after it starts no guest
command.
`runtime-scripts` (tooling) runs `run-android.sh` with a stand-in kernel:
`--stdin` reaches the kernel, without it the kernel reads nothing, and a
signal to the script stops the kernel and removes the scratch files.
`runtime-boot-test-script` (tooling) runs `tests/android-boot-test.sh
--kernel --launcher` with a stand-in launcher, vanimg and adbd: a guest
that stops answering adb fails it at once as unresponsive, with the host's
stall lines shown; `--host-page` reaches the launcher; a kernel process the
launcher left behind is stopped; a large answer read by `grep -q` passes
its stage (with SIGPIPE at its default and ignored); a launcher that exits
with status 139 before boot completion, nothing answering adb, fails it at
once with the launcher's last line. The board
boot test (`runtime-board-boot-{engine,ptrace,seccomp}`;
`kernel/tests/run-boot-test.sh --suite board`) runs the kernel against the
runtime on an aarch64 Linux host with `VAN_KERNEL_WORK`
(`kernel/README.md`); `runtime-board-boot-freestanding` runs it on the
freestanding image with `van-kernel` and 16 KiB host pages. The Android
boot test (`runtime-android-boot-{engine,ptrace,freestanding}`,
`tests/android-boot-test.sh`; `--freestanding`: the freestanding image of
common, android, board and freestanding fragments with `van-kernel` and
`--host-page 16384`, through `run-android.sh --launcher`; `--vcpus N`,
default 1 or `VAN_TEST_VCPUS`, the vCPUs of a freestanding boot, which
must all have started at boot completion)
needs `VAN_KERNEL_WORK`, an installed image (`-DVAN_ANDROID_IMAGE=<store
directory of the image>`), `vanimg` and `libvan_gfx.so` in the same build,
and Mesa's EGL; it boots with SELinux enforcing and checks the acceptance
of Running Android, then `screencap -p` in the guest against the
renderer's readback of the same screen, pixel for pixel
(`tests/png-compare.py`; the screenshot period is 1 s, and a capture
that differs while the screen changed is taken again). odrefresh must
have found the image's artifacts up to date (Android 13's compiles only
the 32-bit boot class path, which its 64-bit-only image lacks), and
logcat must have no failed check of the vendor interface
(`VintfObject.verifyWithoutAvb() returns` non-zero: system_server's
"internal problem with your device" dialog). Its webview stage
(once no bug report runs) requires `ro.boot.hardware.vulkan` empty (the
instance names no guest Vulkan driver) and `ro.hardware.vulkan` empty,
or the probe below given where the image's vendor names a driver itself
(API 33 and 34's `build.prop`: `ranchu`, which answers it), opens
Settings' third-party licences (`am start -a android.settings.LICENSE`,
HTML Viewer's WebView), requires `Displayed com.android.htmlviewer` within
20 s and no `am_anr` of HTML Viewer or WebView in the 15 s after, and with
`--vkprobe <file>` (`-DVAN_TEST_VKPROBE`, or `VAN_TEST_VKPROBE`: a guest
build of `tests/guest/vkprobe.c`, pushed to `/data/local/tmp`)
`vkEnumerateInstanceVersion` answered within 1 s; without it the stage
says that it skipped the probe. Until HTML Viewer's stop, WebView's
sandboxed renderer (`com.android.webview:sandboxed_process*`) started and
logcat has no `Sanity checks are failing after receiving SIGSYS`
(Chromium's seccomp sandbox: its Trap handler's check of the system call's
address, `kernel/README.md`), no death of HTML Viewer or the renderer
(`ActivityManager: Process ... has died`) and no tombstone of either. A hung WebView fails a different leg at
each multiplier: Android's input ANR comes 5 s times the multiplier
after the hang, so the ANR leg sees it only at a multiplier of 0 to 2
(HTML Viewer is then displayed all the same), while at the default 20 the
hang shows as HTML Viewer not displayed within 20 s; the probe and
`ro.hardware.vulkan` catch it at any multiplier.
`--hw-timeout-multiplier N` prepares the
instance with `ro.hw_timeout_multiplier` N (default 20; 0: none, as the
application). A bug report the guest
asks for (`UwbServiceCore` asked for one soon after boot while nothing
answered the UWB HAL's port; any app's ANR may) makes `dumpstate` redraw
the status bar and hold SurfaceFlinger for minutes: the screencap stage
waits until no bug report is requested or running before each capture
and takes a capture again that failed or differed while one began. With
`--freestanding` the host must have refused no window call and reported
no stall (the stall report's kernel locations are resolved with
`addr2line` when the image is an ELF). adb.py failing twice in a row (a
timeout, a refused or closed connection) fails the test at once: the
guest is unresponsive; so does a kernel (or launcher) that exits before
`sys.boot_completed` (the launcher's last line: its exit status).
With `--kernel` and `--launcher` the read-only disks are in host windows
and vda's must be reported by the runtime and the kernel (`--host-windows
off` boots without them); `--working-set <file>` gives van-run a working
set (default none); `--suspend S` then stops the kernel process
(`SIGSTOP`) for S seconds after the other checks, continues it and
requires the guest to answer adb within 60 s, the same system_server and
`sys.boot_completed` still 1 a minute later; in what the logs gained
since the stop (`tests/suspension-check.py`) no watchdog kill, ANR or
fatal exception of the system process (system_server's pid or the name
`system`; other processes' ANRs are listed, as boots without a
suspension have them), the host's report of the suspension, and the
kernel's first line that it added a suspension to its boot and real-time
clocks, S to S + 30 s, with its timestamp (monotonic) less than 30 s
after the kernel log's last one before the stop; the guest's boot time
(`/proc/uptime`) grown by at least S, and its real time within 10 s of
the host's. `--engine-profile <dir>` boots with `engine_profile = <dir>`
and requires the host's profile line at boot completion and the boot's
hot-set file there, which `engine/tools/van_hotset.py check` accepts, with
blocks in files the kernel named; `--profile-root <dir>` (a guest root of
the image, `make_android_sysroot.py`) checks their words against those
files. `--engine-units <page set>` boots with `engine_units` (and
`engine_units_map` from `--engine-units-map`, default `pinned`) and
`engine_stats`, and requires the host's line that it registered a unit for
every page of the set (none refused, none with other words) and its units
line at boot completion with units entered.
`runtime-android-boot-darwin` (macOS) runs the same test with `--kernel
<image> --launcher <van-run>`: the freestanding image of
`-DVAN_KERNEL_IMAGE` (common, android, board and freestanding fragments,
built on the build server) as `libvan_kernel.dylib`, nothing built, booted
by `van-run` with `libvan_gfx.dylib` on ANGLE Metal
(`-DVAN_GFXSTREAM_PREFIX` with ANGLE, `-DVAN_ANDROID_IMAGE`) with host
pages of `--host-page` (default 16384); the same mode runs on Linux with
the ELF and Mesa, where the host then enforces 16 KiB pages too. With
`-DVAN_TEST_GPUPROBE`, `runtime-android-boot-darwin` (not its `-smp`,
suspend or tier variants) also requires an H.264 video decoded by the
guest's software decoder and drawn by the emulation GLES as a
SurfaceTexture's, every frame as sent (`gpuprobe video
c2.android.avc.decoder`, as root; `--gpuprobe` without `--vulkan`).
`runtime-android-suspend-darwin` (macOS) is that boot with `--suspend
600`; `runtime-android-boot-darwin-vulkan` (macOS) with `--vulkan` (the
`vulkan` and `host_codecs` launch options), on a gfxstream prefix with
MoltenVK and with `-DVAN_TEST_GPUPROBE` (a guest build of
`tests/guest/gpuprobe.c`): besides the GPU probe, an H.264 video decoded
by the host's decoder and by the guest's software one and drawn by the
guest's ANGLE on Vulkan as a SurfaceTexture's, every frame as sent
(`gpuprobe video`, as root). As sent: every channel within 8 of the
colour as BT.601 limited range gives it, on both paths. `-DVAN_ANDROID_TIER_IMAGES=<store directories>` (a list of
installed images of the older supported levels, 33 to 36;
images/README.md, Support) registers the same test of each:
`runtime-android-boot-api<level>` (the freestanding kernel of
`VAN_KERNEL_WORK`, aarch64 Linux) and `runtime-android-boot-darwin-api<level>`
(macOS), on 4 vCPUs with SELinux enforcing; API 33 and 34 need
`-DVAN_TEST_VKPROBE` (their vendor's Vulkan driver).

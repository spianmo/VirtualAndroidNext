# Architecture

VirtualAndroidNext runs a stock Android emulator system image, of any API
level the user picks (default Android 17), inside an iOS application. This
document states the decisions and the cross-component contracts. Exact values
live in the file named beside each rule.

## Execution model

The Linux kernel is ported to User-Mode Linux (UML) with an arm64
subarchitecture and runs as native, signed code inside the application
process. Only guest userspace (EL0) is emulated, by the A64 engine. A guest
system call, page fault or undefined instruction makes the engine return to the
kernel on the same host thread; there is no ptrace, no host child process and
no host signal on that path. Interrupts are pending bits per virtual CPU,
raised by host devices and polled by the kernel and the engine.

```text
app (SwiftUI, IOSurface display, host bridges; the macOS viewer)
  -> runtime (kernel loader, host bridge, vCPU carriers, run lifecycle)
       -> kernel   UML/arm64 Linux 6.18.y, native code, linked into the process
       -> engine   A64 EL0 execution: gadget interpreter, software MMU, (JIT later)
       -> devices  ranchu board models behind the MMIO-call bus
       -> images   catalog, per-API profiles, installer, boot inputs
       -> pack     native-code packs: Mach-O dylib writer, code signature
```

Dependency direction is strictly downward; `engine`, `devices`, `images` and
`pack` do not depend on one another or on `runtime`. The freestanding kernel
reaches the engine and the devices only through the runtime's bridge table;
the Linux-host kernel builds, the references, link them directly (see
Kernel).

## Kernel

- Base: upstream Linux 6.18.y LTS, pinned by tag and tarball digest
  (`kernel/source.env`). Changes are a generated patch series
  (`kernel/patches/`), never an edited tree in the repository.
- Android pieces come from the Android Common Kernel `android17-6.18`
  (dm-default-key, dm-bow, dm-user) and the goldfish drivers from
  `virtual-device` `android17-6.18`; the SELinux `memfd_class` capability is
  backported from Linux 6.19 (094e94d13b60). ashmem is the C
  driver from `android15-6.6` (later ACK lines are Rust-only).
- 4 KiB guest pages on every host (the Apple host page is 16 KiB), 39-bit
  user address space (the freestanding kernel's ends at its host's window,
  `0x70_0000_0000` on an iPhone: Darwin host on iOS), no AArch32: every
  default arm64 image from API 21 to 37 is 64-bit only.
- BPF: `HAVE_EBPF_JIT` with `BPF_JIT=y`, `BPF_JIT_ALWAYS_ON=n`, and a non-zero
  reported `jited_prog_len` for interpreted programs. API 34+ `bpfloader`
  writes the JIT sysctls and API 36+ rejects programs that report no JIT
  length; either failure reboots the guest forever. Callbacks run on the
  interpreter through compiled-in trampolines: on a kernel newer than
  6.6.117 the API 37 netbpfload loads `dscpPolicy@funcs.o`, whose mandatory
  program calls `bpf_for_each_map_elem`, and stops the boot if it fails.
- Module sink: `init_module`/`finit_module` answer `-EEXIST`, so first-stage
  init, `dlkm_loader` and `modprobe` accept the stock `.ko` lists unchanged.
- SMP: the freestanding kernel runs on every vCPU its host offers (up to
  8; `--vcpus`), each on a carrier thread of the host; its own SMP, not
  Linux 6.19's UML SMP, which serializes a process's threads in their
  stub (`kernel/README.md`, SMP of the freestanding kernel). The
  Linux-host builds stay uniprocessor; they have cpusets (the series
  drops their SMP dependency; every cpuset holds CPU 0), which Android's
  init mounts. UCLAMP needs cpufreq's schedutil and is absent, so those
  `task_profiles.json` actions fail without effect.
- Tracepoint BPF programs load (perf events without a PMU, `BPF_EVENTS` on
  UML); raised irq_work runs before the return to userspace.
  The SMP kernel keeps the running vCPU's `struct um_cpu` in x28
  (`-ffixed-x28`; the host's ways in set it): its task, number, pending
  word, interrupt flag and deferred bits. Interrupts between vCPUs are
  the kernel's bits of the target's pending word and a kick, taken where
  the host's are. The engine state (TLBs, return ring, stacks) is per
  vCPU, translations per address space. A TLB flush of a user mm is
  synchronous: the host's shootdown holds new runs of the address space
  off, stops the vCPUs in a run of it (`VAN_PENDING_STOP`) and waits
  (bounded) until they have left it, and logs the range under a new
  generation of the space, which each vCPU drops from its TLB bank of the
  space before its next run of it (vCPUs running other spaces, or keeping
  a bank of it without running it, go on); a vCPU's own flush after a
  device-memory change drops its entries of every space it keeps; then
  the kernel waits until no CPU is inside a user access of the mm (the walk and the access are one critical section,
  as through a hardware TLB). The page provider walks page tables only
  inside an engine run, which the shootdown waits for, and sets the
  access and dirty bits with a compare-and-exchange, so every
  read-modify-write of a user entry is atomic.
- The arm64 tagged-address ABI (`PR_SET/GET_TAGGED_ADDR_CTRL`, untagging in
  uaccess, untagged `si_addr`) is implemented. Fault addresses are
  `untagged_addr(FAR)` in every mode (the top byte is cleared only when bit 55
  is clear), as on native arm64.
- Userspace modes: `umlmode=engine` (default when `CONFIG_UML_ENGINE` is
  built in) runs EL0 on the A64 engine inside the kernel's host thread;
  `ptrace` and `seccomp` run it natively on a Linux aarch64 host and are the
  references. User page tables carry an execute-never bit.
- Engine and host bridge: the freestanding kernel
  (`CONFIG_UML_FREESTANDING`, `kernel/config/freestanding.fragment`) is an
  image that links no library and makes no system call. Its one entry
  point, `van_kernel_entry()`, takes the bridge table
  (`runtime/include/van/kernel_bridge.h`, `VAN_BRIDGE_ABI_VERSION` 5, also
  in the image's ELF note): the window (RAM, the files area of read-only
  host files, the virtual area; the user address space ends at its base,
  rounded down to 1 GiB, at most at 2^39, and it lies at or above 2^38)
  and its mappings in whole host pages,
  clocks (with the host's suspended and slept time), the timer, the
  idle wait, the log, entropy, the engine (init with the kernel's page
  provider, address spaces, TLB flush, code invalidation, run with budget and single step,
  kick, the files of executable mappings for its profile), the device runtime (`um_host.h`'s calls), vCPU start and hints
  of what a vCPU runs, the fault hook and the fatal end; every slot that
  acts on a vCPU (pending word, timer, idle wait, engine run, TLB flush,
  device-memory run) names it, each vCPU runs on a host carrier thread of
  its own, and a TLB flush is a synchronous shootdown in the host. Every slot takes and returns 64-bit scalars and pointers
  only and nothing variadic (Darwin's calling convention differs from
  AAPCS64 for both). Interrupts are bits the host sets in a vCPU's
  pending word and the kernel polls (when it enables interrupts, in
  `cpu_relax()`, at every voluntary preemption point, after an engine run
  and the idle wait); no host signal reaches the kernel except a
  synchronous fault of its own code, which the host passes to the fault
  hook, and the host's stall watchdog reports a vCPU that stops taking
  them. The host (`runtime/`: the loader, the bridge, the engine's
  stack, allocator and C++ runtime, the device runtime, the vCPU thread;
  `van-kernel`, `van-run`) runs on Linux and macOS (Darwin host); the Linux-host builds, which link the
  engine (`arch/arm64/um/os-Linux/engine-host.c` with `libvan_engine.a`
  and `libstdc++.a`, the C library's allocator) and the runtime into the
  kernel, stay as references, with ptrace and seccomp. The Linux-host
  builds map physical memory executable and check that the temporary
  directory allows it (`check_tmpexec()`); the freestanding kernel maps
  nothing executable.
- Read-only partitions from host files (K4): the freestanding kernel's
  host maps every read-only disk's file read-only into the files area
  after RAM (`files_end`), which the kernel reserves (struct pages the
  page allocator never owns; they take about size/64 of RAM, written at
  boot), and names it on the disk's virtio-mmio node
  (`van,host-window`). The disk gets a DAX device, device-mapper's
  linear target passes it through without `FS_DAX` (which needs
  `ZONE_DEVICE`), and ext4 on a read-only mount maps file data from it
  (`vm_insert_page()`, so `get_user_pages()` pins it) and reads from it,
  instead of copying it into the page cache (`kernel/README.md`, Read-only
  partitions from host files). Android's system, system_ext, product and
  vendor are such mounts; the host counts their pages as its clean file
  cache, not as the process's memory. System_dlkm (EROFS) and APEX
  payloads (loop devices) keep the page cache.
- Device memory (a PFN mapping outside physmem, such as the
  goldfish_address_space area at `0x8_0000_0000`): the runtime backs each
  block with its arena (`runtime/README.md`). In engine mode the page
  provider maps a block's host memory with the permissions both the entry
  and the device allow; in the ptrace and seccomp modes `phys_mapping()`
  maps the arena file. A page no block backs is `SIGBUS` in every mode. The
  runtime's device-memory generation changes on every map and unmap; before
  userspace runs again the kernel drops the engine's TLB, or in the other
  modes maps the mm's device-memory entries again. A block reads as zero
  when it is mapped. Every view of a block (the engine's, a stub's file
  mapping, the renderer's DMA through the goldfish_address_space model) is the
  same host memory; nothing is copied. The renderer's DMA and the services'
  writes reach only the allocation behind an access
  (`GoldfishAddressSpace::host_range()`). Host memory without a file (the
  renderer's own, gfxstream's `map_user_memory`) is mapped by the engine only
  (the ptrace and seccomp modes map the fault backing there: `SIGBUS`); the
  engine reports each run's start and end (`van_um_host_devmem_enter`/`leave`),
  so such memory is freed only after the runs that could reach it through the
  TLB.
- With the Android extension the Linux kernel is linked dynamically
  (`kernel/config/renderer.fragment`) so the runtime can `dlopen()` the
  renderer.
- `CONFIG_BOOT_CONFIG` is required: API 31 and later read every
  `androidboot.*` property from the bootconfig appended to the initrd.
- Files imported from Linux or ACK keep their upstream SPDX identifier
  (`kernel/scripts/series_common.py`); new files are GPL-2.0-only.
- Bring-up order: (1) arm64 UML subarch in ptrace mode on a Linux aarch64
  host (in that mode `AT_HWCAP` is the profile limited to the host's
  features), (2) engine backend replacing the ptrace stub, linked into the
  kernel on that host (done), (3) freestanding kernel image with the host
  bridge table, loaded by the runtime on Linux with 16 KiB host pages
  enforced (done), (4) Darwin host (done on macOS: Darwin host, below),
  (5) iOS packaging (the kernel package and the renderer in the signed
  application).
- Host pages: the freestanding kernel keeps 4 KiB guest pages; its host maps
  only whole 16 KiB pages (the Apple page). Guest user memory needs no host
  mapping (the engine translates 4 KiB pages); the linear map is the host's
  RAM. vmalloc allocates aligned blocks of four contiguous frames and every
  vmalloc and vmap area starts on 16 KiB, so the kernel's page table sync
  maps its virtual area in whole host pages (calling the host only for host
  pages whose entries changed); a host page whose entries are not all
  present and one 16 KiB page of RAM (`vmap()` of scattered pages or of a
  count that is not a multiple of four, `vm_map_ram()`: BPF ring buffers,
  EROFS LZ4 decompression, almost all of the accesses) stays unmapped, and
  the fault hook emulates the kernel's loads and stores there on the linear
  map (counted and logged). The image may hold only loads and stores the
  emulation decodes, and of the operations by address only DC ZVA, which
  arm64's `memset()` uses (`check-freestanding.py`); the kernel's string
  routines are arm64's optimized ones.

## Darwin host

The freestanding kernel image is one ELF for every host (built on the
Linux build server); the Darwin host (`runtime/src/kernel_host_darwin.cpp`)
runs it in-process on macOS, and the same code builds for iOS (P2; Darwin
host on iOS, below). Measured by `tools/spikes/darwin-m0` (results in its
README) on macOS 26 and on an iPhone (iOS 27.2).

- Kernel package: the image ELF is the 16 KiB-aligned section
  `__TEXT,__van_kernel` of a signed Mach-O that holds nothing else but an
  anchor function (`runtime/include/van/kernel_package.h`; on macOS the
  dylib `libvan_kernel.dylib`; an own `r-x` segment of the application
  executable also works, beside code in the executable's `__TEXT` it
  cannot pass 128 MiB).
- Loading creates no executable memory and copies no text: the read-only
  part is mapped into the window with `vm_remap(copy=FALSE)` from the
  section, which keeps the signed VM object and its validation, with
  current and maximum protection `r-x` (a dylib's `__TEXT` arrives with
  maximum `rwx`); the writable segments are copied into RAM and relocated
  there. This runs under iOS's page-level code-signing enforcement
  (`CS_ENFORCEMENT | CS_HARD | CS_KILL`, the spike), where anonymous or
  unsigned file pages made executable kill the process.
- Window: reserved once per process (`vm_map` of no object, protection none
  for current and maximum, `VM_INHERIT_NONE`), searched from 1 TiB up and,
  where the task's address space has no room there (an iPhone's), from
  2^38 up, 1 GiB aligned; the guest's user address space ends at the
  window (at 2^39 at most). Never returned while the process lives;
  mappings replace parts of it with `VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE`
  and a released part is reserved again, never deallocated (each
  reservation with the host's VM tag, `VAN_KERNEL_HOST_DARWIN_VM_TAG`); the text's
  alias stays in a reused window (iOS refuses to replace an executable
  mapping). Layout: the image (guest-physical 0), RAM directly after it,
  the files area, the vmalloc area. No fixed link address (macOS 26
  reserves varying ranges below 1 TiB).
- RAM is one named memory entry (`mach_make_memory_entry_64`,
  `MAP_MEM_NAMED_CREATE`) from the image's first writable page: data, BSS
  and guest RAM; the kernel's views map the same entry. `phys_footprint`
  charges every mapping that touched a page, so a view maps only what it
  uses. Discard is `MADV_ZERO` (zero in every view without faulting pages
  in) on a read-write view of the entry the host keeps outside the window
  (`MADV_ZERO` and `MADV_FREE_REUSABLE` refuse a range that is not
  writable, and the kernel protects parts of its linear mapping), then
  `MADV_FREE_REUSABLE` on the linear mapping, page by page where part of
  it is read-only, which takes the pages out of the footprint (only on the
  view that touched them; `MADV_DONTNEED` and `MADV_FREE` lower nothing on
  entry memory).
- Host pages are 16 KiB: every map, unmap, protect and discard in the
  window is in whole 16 KiB pages at 16 KiB-aligned addresses and entry
  offsets, and the bridge refuses anything else (4 KiB requests fail with
  `EINVAL` or silently act on the whole host page); the kernel's host-page
  rules (Kernel) are the ones the Linux host enforces with `--host-page
  16384`.
- Faults in kernel code: one `SA_SIGINFO | SA_ONSTACK` handler for
  `SIGSEGV` and `SIGBUS` (a reserved page raises `SIGBUS`, a hole
  `SIGSEGV`) passes pc, FAR and ESR from the signal frame's exception
  state, and the thread and NEON states, to the kernel's fault hook and
  resumes at the pc it returns (fixup, emulated access, or retry after
  mapping); about 2 us per fault. No Mach exception port is installed for
  them, but an attached debugger gets each one first as a Mach exception
  (`EXC_BAD_ACCESS`), whatever the signal mask, and stops on it unless
  told to pass it on (app/README.md, The guest on the Simulator: the
  scheme's LLDB init file). The vCPU thread never blocks the two signals
  (a blocked synchronous fault hangs).
- Time: mach absolute time (uptime: it stops in system sleep, as Linux's
  `CLOCK_MONOTONIC`), a kqueue timer thread with an absolute
  `EVFILT_TIMER` on it without coalescing, the idle wait
  `os_sync_wait_on_address` on the pending word (macOS 14.4, iOS 17.4).
  The guest's monotonic clock also leaves out the time the process was
  suspended (iOS suspends a background application; macOS `SIGSTOP`):
  every thread's look at the clock, and a heartbeat thread's every
  100 ms, find such a gap, and the kernel adds it to its boot and
  real-time clocks as time asleep, so Android's watchdogs and ANR timers
  see no stall after a resume. The system's sleep, which mach absolute
  time leaves out, is added the same way: the heartbeat follows mach
  continuous time less mach absolute time (`runtime/README.md`, Clocks
  and the timer). A pause of the guest (`van_vm_pause()`: the iOS app 2 s
  into the background) parks every vCPU at its stop points and holds the
  device loops, so the process takes no CPU time before iOS suspends it;
  the pause is suspended time the host knows of, added the same way at
  the resume.
- vCPU scheduling: the kernel's hint of what the vCPU runs (nice value,
  policy, Android cpuset) sets the vCPU thread's QoS class at a context
  switch (`runtime/src/vcpu_qos.h`): the foreground application and
  display or audio priorities user-interactive, background cpusets
  utility, `SCHED_IDLE` and nice 19 background.
- Files: a read-only disk's host window is a shared read-only `mmap` of
  the image file in the files area, clean file pages the system may drop
  and read again; the boot's working set (disk ranges and resident RAM)
  is recorded at boot completion and read ahead (`F_RDADVISE`) and
  faulted in on the next launch (`runtime/README.md`, Working set).
- In-process guest (`runtime/include/van/vm.h`): an application runs the
  kernel in its own process (iOS can neither fork nor exec), on the
  vCPUs it asks for (default 4 where the host has at least 4 cores of any
  kind, else 1): a guest reboot runs the kernel again in the same process
  (the window and the renderer stay, the device runtime, the engine and
  RAM are made anew), a stop parks every vCPU at a safe point and all of
  them leave the kernel once all are parked; every run gives its RAM back
  when it ends (runtime/README.md, The in-process guest). The
  application's peripherals reach the guest through one versioned struct,
  `van_vm_host` (cameras, sensors, location, audio directions, the
  network; version 2: vibration; version 3: the guest's fingerprint
  requests, read from its log through its adbd; version 4: the guest's
  keyboard), and pushes; the runtime calls every enable still on off and
  ends a request still open when a run ends (runtime/README.md, Host
  bridges).
  Through the guest's adbd the Android extension makes the guest changes
  the user approved (runtime/README.md, Guest settings, their one list):
  each where the guest's data does not have it yet, and kept, with the
  host's network (the Wi-Fi's uplink or the virtual SIM's mobile data)
  Settings.Global `captive_portal_mode` 0 (and, with the Wi-Fi's, its
  saved network joined again where validation had disabled it and the
  join changes nothing else of it), with the host's vibration
  Settings.System `vibrate_input_devices` 1 and the keyboard haptics
  overlay (a resource overlay of LatinIME, in the guest's data); with
  the app's Web views switch (`ext.android.webview_webgpu`) WebView's
  command-line file with WebGPU off where WebView 143 to 145 reads it
  (at each start where it is missing), its own file removed once the
  switch is off; on a boot
  that names them the display cutout's two emulation overlays
  (`com.android.internal.display.cutout.emulation.emu01`,
  `com.android.systemui.emulation.pixel_8_pro`), enabled early in it, at
  most one more guest boot where they came too late for it, and turned off
  early in a later boot that names none (the one record on the host,
  `<instance>/guest-cutout`), with `cmd activity update-appinfo 0 android`
  where the window manager or the status bar missed the cutout; with the
  guest's keyboard (the app's default, the Android keyboard)
  Settings.Secure `show_ime_with_hard_keyboard` 1 unless it is 1 already,
  at each boot and at once on a change, which the host's keyboard sets
  back to 0 where the 1 is the shell's (its own worker; Android's input
  method selection is never changed). The files and packages the user
  writes or installs through the runtime (the guest's files) and what a
  computer the user allowed does over adb are the user's, not the
  runtime's. The image itself is never changed.
- x18: Darwin sets it to zero on every system call, signal and preemption;
  the kernel and everything linked into it use `-ffixed-x18`, and the fault
  frame's x18 is never written back. Bridge calls pass 64-bit scalars and
  pointers only, never variadic arguments; the bridge's errors are Linux
  errno values (Darwin's differ).
- VM calls come from `<mach/vm_map.h>` (`vm_map`, `vm_remap`, `vm_protect`,
  `mach_make_memory_entry_64`); `<mach/mach_vm.h>` is unavailable on iOS.
- Renderer: the same gfxstream pin and glue as on Linux (`gfx/`), with
  ANGLE on Metal (WebKit's ANGLE subset) loaded beside it; the guest gets
  GLES 3.0.

### Darwin host on iOS

The same host and contracts as above, measured on an iPhone
(`tools/spikes/darwin-m0`, Results on an iPhone; `tools/spikes/ios-host-check`)
where iOS differs or adds a rule. The measured processes were signed
with a development certificate and profile (Automatic signing) and
launched by `devicectl`, not debugged: with `get-task-allow` (code-signing
flags `0x22003305`), and for the M0 probes (without the 1024 MiB section)
and `VanHostCheck`'s `darwin`, `image` and `kernel`, and `VanHostCheckFull`
(both entitlements) also re-signed without it (`build.sh
--no-get-task-allow`, `0x22003301`), with the same results. On the iPhone
the whole host passes the macOS tests' checks (4 vCPU carriers, TLB
shootdowns, the RAM given back, the stop) and the freestanding Android
kernel runs on 4 vCPUs to the mounting of root
(`tools/spikes/ios-host-check`, Results).
A distribution-signed export (App Store, ad hoc: a distribution
certificate and profile) has not been measured; the rules below are the
shipping app's contract only once one is:

- Entitlements: the application has both
  `com.apple.developer.kernel.extended-virtual-addressing` and
  `com.apple.developer.kernel.increased-memory-limit`. With either one the
  task's address space ends at 2^39 (`0x80_0000_0000`), without them at
  `0x71_8000_0000`; the system's reservations end at `0x70_0000_0000`, so
  the largest free range is the top 64 GiB, `0x70_0000_0000` to 2^39 (6
  GiB of it without the entitlements). The window lies there, at
  `0x70_0000_0000` (the host's search from 1 TiB fails, the one from 2^38
  finds it), and the guest's user address space is
  `[0, 0x70_0000_0000)`, 448 GiB (512 GiB on macOS and Linux). An Android
  instance's window (RAM, the files area of its read-only disks, 4 GiB of
  virtual area: about 10 GiB for the API 37 default of 4 GiB of RAM)
  needs the 64 GiB; only a kernel without disks and with less than about
  1.5 GiB of RAM fits the 6 GiB without the entitlement: besides its
  window (RAM and 4 GiB of virtual area) the host maps a view of RAM of
  its own elsewhere in the address space (`VanHostCheck`'s kernel step
  with `mem=1280M`: the 5376 MiB window and the view are placed and the
  kernel boots to the root-mount panic; with `mem=1536M` the 5632 MiB
  window is placed and the view finds no room, `RAM's host view:
  (os/kern) no space available`).
- Memory: increased-memory-limit raises the jetsam limit from about 3.3
  GiB of footprint to about 6 GiB (6136 MiB available at launch;
  `os_proc_available_memory()` and `TASK_VM_INFO` `limit_bytes_remaining`
  agree); the process is killed when it reaches it. Every view that
  touched a page of RAM is charged (one view: killed at 6080 MiB of RAM
  committed, two views: at 3008 MiB), so a page the kernel also maps in
  its virtual area counts twice; the host's own read-write view of RAM is
  only discarded through, never read. The read-only disks' file windows
  (K4) are not charged: a 4 GiB file mapped and read in full left the
  footprint and the available memory as they were, also under the 3.3 GiB
  limit. The budget under the limit: guest RAM (4096 MiB by default, all
  of it charged once the guest's page cache fills it) and 1536 MiB for
  the renderer, the engine's translation cache (at most 256 MiB) and the
  host; the in-process guest lowers guest RAM to fit it
  (`runtime/README.md`, The in-process guest). The renderer's share on an
  iPhone is not measured yet.
- Packaging: the kernel package is an embedded framework
  (`VanKernel.framework`, `van_kernel_package(... FRAMEWORK VanKernel)`),
  signed by the application's identity with the rest of the app. Under
  iOS's enforcement (`CS_ENFORCEMENT | CS_HARD | CS_KILL`, TXM, no
  debugger attached) the alias of its `__TEXT` section executes, for sections of
  16, 256 and 1024 MiB; nothing else may become executable: an unsigned
  file's `PROT_EXEC` mapping fails with `EPERM`, executing anonymous memory
  kills the process.
- 16 KiB pages, the fault frame (`SIGBUS` for a reserved page, `SIGSEGV`
  for a hole, FAR and ESR in the frame, resume at a modified pc, about
  1 us per fault), the platform register cleared on every system call,
  signal and preemption, `MADV_FREE_REUSABLE` as the only discard that
  lowers the footprint: as on macOS. `vm_remap` with
  `VM_FLAGS_OVERWRITE` over the text's executable alias fails
  (`KERN_PROTECTION_FAILURE`): a reused window keeps its alias.
- Deployment target iOS 17.4 (the idle wait's `os_sync_wait_on_address`),
  for the runtime's libraries (`cmake/toolchains/apple-ios.cmake`) and the
  app; the launchers (`van-kernel`, `van-run`) are not built for iOS, the
  in-process guest (`VanVM.framework`) is the only entry.
- Renderer: gfxstream builds for iOS with `gfx/patches/ios/` (no AppKit,
  IOKit or desktop OpenGL; the EGL translator on ANGLE), beside ANGLE for
  `iphoneos`; the app embeds `libvan_gfx`, gfxstream's backend and ANGLE
  as loose dylibs in `Frameworks`, and the notices of every embedded binary
  (the kernel's with its source) in `Acknowledgements/`
  (`app/README.md`, The guest's frameworks).

The iOS Simulator runs the same host, built for its SDK (the
`ios-simulator` preset, ANGLE and gfxstream for `iphonesimulator`), in a
process that is a macOS process, so macOS's rules hold where the iPhone's
differ (measured on an M2 Max with the iOS 26.1 Simulator): the task's
address space is the Mac's, so the window lies from 1 TiB up and the
guest's user address space is 512 GiB; there is no memory limit
(`os_proc_available_memory()` is 0) and the in-process guest does not cap
guest RAM; the app is signed ad hoc, without entitlements, and the alias
of the kernel package's section executes under macOS's code signing; the
Mac's cores count for the default vCPUs; ANGLE renders on the Mac's GPU;
the guest's adb forward listens on the Mac's loopback. The Simulator
checks the app (its screens, input and UI tests), not the iPhone's limits.

## Guest images

- Source: Google's SDK repository (`sys-img2-*.xml` under
  `https://dl.google.com/android/repository/`), with a configurable mirror
  base URL. Every archive is verified by its SHA-1 from the index.
- Default: `system-images;android-37.0;default;arm64-v8a`, the newest 4 KiB
  revision. Android 17 is API 37.0.
- The catalog lists every arm64-v8a image. 16 KiB-page images
  (`page_size_16kb`, e.g. 37.1, 37.2, canaries) are listed as unsupported until
  the kernel offers a 16 KiB guest page. Previews are hidden unless asked for.
- Licences: the image's licence text is shown and accepted before download;
  images are never bundled. `android-sdk-arm-dbt-license` (google_apis,
  playstore, atd) and the preview licence restrict the devices ARM code may run
  on, and the application warns accordingly; `default` images use the plain SDK
  licence.
- A per-API profile (`images/profiles/`) states everything that varies by
  version: how boot properties reach init (kernel command line, bootconfig,
  device-tree fstab), pipe transport (vsock port 5000, `/dev/goldfish_pipe`,
  `/dev/goldfish_pipe_dprctd`), binder (binderfs or device nodes), SELinux mode,
  required filesystems, disk layout of the archive, default RAM, and the
  support tier: 1 = API 33-37, 2 = 30-32, 3 = 28-29, unsupported below.

## Virtual hardware

The guest sees the stock emulator's `ranchu` board, because the vendor
partition's fstab, ueventd rules and SELinux `genfscon` hard-code its sysfs
paths:

| Device | Address | Notes |
|---|---|---|
| virtio-mmio slots | `0xa000000 + n*0x200`, SPI 32+n | rng a003200 (virtio0), net a003400 (virtio1; link down unless the option file names a network backend, runtime/README.md, The slirp network), disks a003600..a003e00 (virtio2..6); extra devices only after a003e00 |
| extra virtio devices | a004000.. (virtio7+) | vsock (CID 77; port 5000 pipe services, others RST), console (hvc0, hvc1, "uwb" on 36+, "bluetooth"), `virtio_input_multi_touch_1`, `qwerty2` (`devices/README.md`); after the keyboard virtio-snd where the profile sets `sound` (API 33+: card 0, device 0, on the host's audio rings, `devices/README.md`), then from API 31 virtio mac80211_hwsim (the Wi-Fi: the guest's `wlan0` radio and the host's open access point "AndroidWifi", bridged to the slirp network; runtime/README.md, The Wi-Fi); a slot that is off until a profile turns it on: a second console after the first (the stock board's "modem" port, vport9p1; from API 36); a named console port's host end is the option file's sink, the endpoint an extension added for its name (the Android extension's: the modem on "modem", the UWB controller on "uwb", the HCI controller of `devices/` on "bluetooth": H4, a Bluetooth 4.2 controller without a radio, or with the host's LE central behind it where the embedder offers one (van_vm_host.bluetooth: LE scans, connections and GATT through the host), which the guest's `bt_vhci_forwarder` joins to `/dev/vhci`, `devices/README.md`, Bluetooth), or read and discarded (`runtime/README.md`, Console ports) |
| disks | vda system, vdb cache, vdc userdata, vdd metadata, vde vendor | `/dev/block/vdc` and `platform/a003c00.virtio_mmio/by-name/metadata` are in the fstab |
| goldfish_battery | `0xa040000` | upstream driver |
| goldfish_pipe | `0xa060000` | every tier: API 34+ only the graphics pipes (opengles, GLProcessPipe, refcount) as `/dev/goldfish_pipe_dprctd`; API 31-33 also the fallback of the other services; API 28-30 every service and adb |
| goldfish_sync | `0xa070000` | `/dev/goldfish_sync`; the guest driver is patched so it cannot overrun its 32-entry `to_do[]` (`devices/README.md`) |
| goldfish_address_space | `0xa080000`, area at `0x8_0000_0000` (8 GiB) | platform device `van,goldfish-address-space`, `/dev/goldfish_address_space`, host-memory allocator and shared-slots sub-devices (types 5 and 6) |
| RTC | `pl031@9010000` | AMBA `rtc-pl031`; the kernel makes its resource claim nest under the `logic_iomem` regions (`amba_device_add()` with `insert_resource()`) |
| interrupt controller | DT node `intc` | `van,uml-intc`, GIC SPI specifier format (`devices/README.md`) |
| `/firmware/android` | DT node | `hardware = "ranchu"` |

Device registers are reached through the kernel's `logic_iomem` function-call
bus: stock drivers keep `ioremap`/`readl`/`writel`, and each access is a direct
call into the host device model. The host generates the device tree from the
board model; the runtime sets the board's device switches and DT fstab
entries from the image profile. Guest-physical layout: UML physmem (kernel
image at 0, RAM after it) may span the device-window addresses
`0x09000000..0x0b000000` (`logic_iomem` cookies, not memory) and stays below
the goldfish_address_space area; the device tree has no `/memory` node. userdata is created by the host as an
empty, formatted ext4; vold encrypts it in place on first boot.

The graphics pipes (opengles, GLProcessPipe, refcount) always use the
goldfish pipe device. On API 31 and later every other pipe service (qemud,
QemuMiscPipe, clipboard, multidisplay, ...) uses vsock port 5000 (guest CID
77, host CID 2), as in the stock emulator: API 31-33 fall back to
`/dev/goldfish_pipe`, API 34 and later do not; API 28-30 have no vsock client
and use the goldfish pipe for everything. Every other vsock port is refused.
A host renderer is mandatory: the image has no guest-only GL or Vulkan driver.
Graphics is the gfxstream host renderer over that pipe, built from the pinned
commit with our patches (`gfx/patches/`: every guest DMA access is bounded by
the guest memory behind it); on the build server it runs on Mesa llvmpipe
(the boot tests with host composition off: SurfaceFlinger composes in the
guest), on Apple hosts it draws with ANGLE on Metal and hands out every guest post as an IOSurface it blitted on the GPU, only after posts (gfx/README.md, Frames). The in-process guest
composes on the host: HWC passes SurfaceFlinger's layers to the renderer,
which composes them and posts the result. The
renderer reads and writes gralloc's CPU copies in goldfish_address_space
memory in place (read color buffer DMA over the shared-slots allocator), so
CPU reads of GPU buffers (`screencap`) work.

## Engine

- Threaded gadget interpreter: a translated block is a stream of
  `{gadget, operand}` words; every gadget ends with a load-and-branch to the
  next. Gadgets are hand-written assembly produced by a generator, identical on
  Darwin and Linux.
- Host registers: x20 CpuState, x21 stream cursor, x22 operand, x23/x24 read
  and write TLB, x25 vCPU block, x26 budget, x27 current block stream, x28
  indirect-target table, x19 the result an instruction forwards to the
  next; x18 is never named anywhere (Darwin clears it;
  `repository-no-x18` and the engine's bank check enforce it), x29 stays a
  valid frame pointer.
- The register file begins with Linux `struct user_pt_regs`; the kernel's
  `uml_pt_regs` and the engine's `van_cpu_state` are one layout, agreed in
  `engine/include/van/engine.h`.
- Software MMU: per-vCPU read and write TLBs of `{tag, addend}` entries,
  kept for the last four address spaces a vCPU selected (every flush of a
  space reaches its kept banks too); a hit is pointer arithmetic, a miss
  or a page-crossing access leaves the stream.
  Top-byte-ignore is always on (Android tags heap pointers).
- Same ISA: guest FP/SIMD/crypto instructions execute as host instructions
  with the guest's FPCR/FPSR installed; atomics and exclusives map to host
  atomics of the same width and ordering.
- Blocks chain through data-only links (no executable memory is written);
  indirect branches go through a return ring and per-address-space target
  table. An address space copies another's block of the same code page at
  the same PC instead of translating it again.
- Code identity for invalidation is the provider's host page. IC IVAU and
  `van_engine_invalidate_code()` drop translations in every address space and
  may run while vCPUs run; a killed block is freed only after every running
  vCPU has passed a quiescent point. The kernel's frame-free hook calls
  `van_engine_invalidate_code()`. `van_aspace_flush_tlb()` drops TLB entries
  and keeps translations, which are revalidated before reuse.
- Instruction fetch gives the architecture's cross-modifying-code guarantees
  and no more: a vCPU ordered after a completed IC IVAU (by entering
  `van_run`, or by a flag and ISB) runs the new code; otherwise fetches of
  one location are not coherent (CoFF), as Arm ARM B2.2.5 allows.
- Misaligned acquire/release accesses fault (USCAT is not advertised), and
  loads and stores with an SP base fault when SP is not 16-byte aligned
  (SCTLR_EL1.SA0). `van_cpu_state` holds `user_fpsimd_state` at 0x200.
- CPU profile (`engine/include/van/cpu_profile.h`) is fixed, not copied from the
  host: `AT_HWCAP = 0x32BFFF` (fp asimd evtstrm aes pmull sha1 sha2 crc32
  atomics fphp asimdhp cpuid asimdrdm jscvt lrcpc sha3 asimddp sha512),
  `HWCAP2 = 0`; CRC32 is mandatory because `boot.oat` uses it. `CTR_EL0` has
  IDC = DIC = 0, so guests issue `IC IVAU`, where translations are invalidated.
- No JIT on iOS (no writable and executable memory): native host code for
  guest code comes only as signed packs (Native-code packs).

## Native-code packs

- A pack is a thin arm64 Mach-O dylib of generated host code and read-only
  tables that imports no symbol and needs no fixup, signed on the device:
  an iOS app may `dlopen` a dylib in its container that a certificate of its
  provisioning profile signed (with the user's development identity,
  imported into the app; the key stays in the app's keychain). `pack/`
  writes the dylib and its code signature (codesign's layout: one SHA-256
  CodeDirectory in 16 KiB pages, the requirements, a detached CMS with
  Apple's WWDR G3 and root certificates), the RSA signature coming from the
  caller's callback, and reads the provisioning profile and certificates
  the renewal check needs (`pack/README.md`).
- Signed code is immutable: everything that depends on where a pack lands
  or what it links to is read from data at run time.
- Format 2 (`pack/README.md`, Native-code packs): one image's packs are
  chosen by its build fingerprint; units are keyed by the page's
  `van_code_hash()` and a 128-bit digest, so a pack holds no guest byte;
  the header names the unit ABI and register map, the CPU profile, the
  generator and the signing certificate, and a pack that does not match the
  running engine, image, CPU or identity is set aside before `dlopen`.
  A unit's code is a hot and a cold part; a pack places its units' hot
  parts together (hottest first) and their cold parts after them.
- The pipeline (`runtime/README.md`, Native code; `van_vm_native_*`, off by
  default): the kernel's host samples the guest pc of each vCPU's IRQ and
  budget exits to its frame (a page walk per sample, no engine change); a
  utility-QoS thread counts the samples, generates units for the hot frames
  with `van_codegen` from the bytes the engine translates, builds the pack,
  has the host sign it (`van_vm_host` version 9: the certificate and an
  RSA PKCS#1 v1.5 SHA-256 signature; ad hoc on macOS), writes it
  atomically under `<instance>/native/<image key>/`, loads and registers it
  at once and at every start. Packs of another image, unit ABI, map, CPU
  profile or generator go; a new identity signs them again; a disk budget
  per image keeps the most recently used; every failure leaves the guest on
  gadgets with a status. The guest is never changed: file-backed code of the
  image and of third-party apps (their native libraries, their `odex`)
  is covered as it runs, code the guest writes (a frame it ran `IC IVAU`
  on: JIT caches) and writable executable pages never are.
- The app (`app/README.md`, Native code): Settings > Native code turns it
  on, shows its status, generates now and forgets; the user's development
  identity is imported from a `.p12` into the app's keychain (this device
  only), checked against the app's provisioning profile, and signs for the
  runtime through `SecKeyCreateSignature`.

## Platforms and products

| Product | Use |
|---|---|
| macOS arm64 | development, unit tests, performance work on Apple cores |
| Linux aarch64 (build server) | kernel builds, differential tests against native execution |
| iOS device arm64 | the product; needs increased-memory-limit and extended-virtual-addressing |
| iOS Simulator arm64 | UI work and the app's UI tests, with the guest (a macOS process: macOS's host rules) |

Performance measurements count only on Apple cores; the build server is for
correctness.

## Licensing

GPL-2.0-or-later, except where a file's SPDX header says otherwise. Code
derived from Linux or from GPL-2.0-only originals is GPL-2.0-only. Combining
the GPL-2.0-only kernel with Apache-2.0 components (gfxstream support code,
MoltenVK, the app's host bridges ported from the user's earlier
VirtualAndroid app, kept Apache-2.0 as the user decided:
`LICENSES/README.md`) and BSD-3-Clause ANGLE (with the xxHash, BSD-2-Clause, and
Chromium zlib wrapper, BSD-3-Clause, code it compiles in, and Apache-2.0
font data; `gfx/README.md`, Licensing) in one process needs a licensing
decision before distribution. The guest's user-mode network is libslirp
(BSD-3-Clause and MIT, fetched at build time from a pinned release by
`third_party/libslirp/fetch.sh`, linked into `VanVM.framework`) built
against the project's own GLib shim (`runtime/src/slirp_glib/`), so no
GLib (LGPL) is linked or shipped;
gVisor's netstack (Apache-2.0) and passt (Linux-only) are not used. The
device build carries the licences and
notices of everything it embeds, and the kernel's source location, in
`Acknowledgements/` (`app/scripts/notices.py`).

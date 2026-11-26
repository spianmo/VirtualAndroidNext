# kernel

The guest kernel: upstream Linux 6.18.y ported to User-Mode Linux (UML) with
an arm64 subarchitecture (`ARCH=um SUBARCH=arm64`). This directory owns the
pinned upstream base, the patch series on top of it, the configuration
fragments, and the scripts that build and test the kernel on an aarch64
Linux host. It keeps Kbuild and is not a CMake component; the kernel tree is
generated, never stored here.

Current milestone (roadmap K2, K3): on an aarch64 Linux host the kernel
runs userspace on the A64 engine (`engine/`) in its own host thread
(`umlmode=engine`, the default), or in UML's skas modes in host child
processes driven by ptrace or by the seccomp stub, which stay as
references. It boots a static busybox `/init` and runs the Android 37
image's toybox and mksh. With `android.fragment` it has the Android kernel
features that need no device bus: binder (binderfs, and the misc devices of
`binder.misc_devices=1`), ashmem, the BPF JIT facade, the module sink, the
tagged-address ABI, dm-default-key, dm-bow, dm-user, xt_quota2, the
compat mmap randomization sysctl of Android 9 to 13's init and the
fs-verity keyring of Android 13's odsign. With
`board.fragment` it links the device runtime (`runtime/`),
boots from the device tree of the runtime's ranchu board (`vanrt=`) and
drives its devices through stock drivers. With `freestanding.fragment` it
is the freestanding image that the runtime's launcher loads and runs in its
own process, without the C library and with userspace on the engine (see
The freestanding image); the Linux-host builds stay as references.

## Layout

| Path | Contents |
|---|---|
| `source.env` | pinned base: tag, tarball, sha256, git tree hash of the import |
| `patches/` | the series: one `git format-patch` file per topic and `series.tsv` (generated; never edit) |
| `config/common.fragment` | UML/arm64 basics; the configuration that boots |
| `config/android.fragment` | the Android-capable option set, with `# pending:` options |
| `config/board.fragment` | the host runtime's board: `CONFIG_UML_VAN_HOST` and the drivers of its devices |
| `config/renderer.fragment` | a dynamically linked kernel, for the runtime's Android extension, which loads the host renderer with `dlopen()` |
| `config/freestanding.fragment` | the freestanding image (`CONFIG_UML_FREESTANDING`), merged after common, android and board; turns off the host-file devices |
| `scripts/prepare-source.sh` | fetch, verify and import the tarball; apply the series |
| `scripts/export-series.py` | turn the topic commits of a work repository into `patches/` |
| `scripts/verify-series.py` | check `patches/` offline, or replay it and compare trees |
| `scripts/series_common.py` | the series rules both of them apply |
| `scripts/build.sh` | configure (defconfig + fragments + check), build the engine library, build `linux` |
| `scripts/check-config.py` | compare a `.config` with fragments (a later fragment's value of an option wins) |
| `scripts/check-freestanding.py` | check a freestanding image against the loader's format (`--tools`: also with `nm` and `readelf`) |
| `scripts/check-cpu-profile.py` | compare the kernel's copies of the CPU profile with the engine's |
| `scripts/make-test-rootfs.sh` | ext4 rootfs with static busybox, `k1test`, `k2test`, the applet cases and the test `/init`; optionally the Android programs; for the android suite also the `tests/k3/` programs and the BPF objects, for the board suite `k4test` and `k4.sh` |
| `scripts/android-subset.py` | copy programs of an Android root with their linker and libraries |
| `tests/rootfs.env` | the pinned busybox package (version, sha256) |
| `tests/init.sh`, `tests/k1test.c` | the boot test's `/init` and its user-ABI checks |
| `tests/k2test.c` | execute permission, code invalidation, preemption, user time, single steps, ID registers |
| `tests/smptest.c` | the threads of one process on several CPUs at once |
| `tests/applets.sh` | busybox applet cases, compared with their output on the build host |
| `tests/k3/` | the android suite: `k3.sh` (its part of `/init`) and the checks of the Android kernel features (`k3binder.c`, `k3ashmem.c`, `k3bpf.c` with `k3bpf_android.c`, `k3module.c`, `k3tagged.c`, `k3dm.c`, `k3misc.c`, `k3common.h`) |
| `tests/k4/` | the board suite: `k4.sh` (its part of `/init`) and `k4test.c`, the checks of the board's devices against the runtime's test extension |
| `tests/run-boot-test.sh` | the boot test (entry point) |
| `tests/test_kernel_scripts.py` | tooling test of the scripts that need no kernel tree |

## Source pinning and the patch series

- Base: `linux-6.18.64.tar.xz` from kernel.org, sha256 from the signed
  `sha256sums.asc` of `v6.x` (`source.env`). `KERNEL_MIRROR` may point at
  another copy of `.../kernel/v6.x/`; the digest is always checked.
- `prepare-source.sh --work <dir>` extracts the tarball into
  `<dir>/kernel-src`, commits it as tag `base` (its tree must equal
  `KERNEL_BASE_TREE`) and applies `patches/` with `git am`, one commit per
  patch, checking the tree hash after each one against `series.tsv`.
  `--base-only` stops after the base commit.
- Work on the kernel happens in that repository as topic commits on top of
  `base`, one topic per commit; then
  `export-series.py --src <dir>/kernel-src` rewrites `patches/` and
  `series.tsv` (patch, tree after it, subject). It refuses uncommitted
  changes, merges, a base with another tree, duplicate subjects, an author
  or committer other than the neutral identity of `source.env`, an author
  date outside `+0000`, new files without an accepted SPDX identifier:
  `GPL-2.0-only`, or for a file imported from Linux or the Android common
  kernel its upstream identifier, one of `GPL-2.0`, `GPL-2.0+`,
  `GPL-2.0 OR Apache-2.0` and `LGPL-2.0+ WITH Linux-syscall-note`
  (`SPDX_IMPORTED` in `series_common.py`), which only a file that a
  "Take <paths> from ..." paragraph of the commit message names may carry
  (`{a,b}` stands for each name), and added lines of C or assembly files
  (`.c`, `.h`, `.S`, `.s`) that name `x18` or `w18` outside a comment
  (`repository-no-x18` does not scan `patches/`). File names derive from
  the subject; patches are `--zero-commit --no-numbered --full-index`.
- Topics 1 and 2 change generic UML code only; `SUBARCH=arm64` builds from
  topic 3 on (topics 1 and 2 build for x86_64 UML), and every later topic
  builds on its own with `CONFIG_WERROR`.
- `verify-series.py` checks `patches/` against `series.tsv` without a kernel
  tree, with the same rules (`series_common.py`: `From:` the neutral
  identity, `Date:` in `+0000`, SPDX identifiers of new files and their
  provenance, no `x18`, names from subjects);
  `--src <repo>` replays the series in a temporary worktree of a work
  repository; `--work <dir>` replays from the tarball through
  `prepare-source.sh`.
- `prepare-source.sh` gives the work repository the neutral identity of
  `source.env`, so exported patches carry no personal data.
- Licence: kernel patches and the series' own new files are GPL-2.0-only.
  A new file derived from a Linux file names it and keeps its copyright
  lines; a file imported from Linux or the Android common kernel keeps its
  copyright lines and SPDX identifier, and its commit names the source
  branch and commit.

## Build

On the build server (aarch64 Linux, gcc, GNU ld, flex, bison, bc):

```sh
kernel/scripts/prepare-source.sh --work <work>
kernel/scripts/build.sh --src <work>/kernel-src --out <work>/kernel-build/common
kernel/scripts/build.sh --src <work>/kernel-src --out <work>/kernel-build/android \
    --fragment kernel/config/common.fragment --fragment kernel/config/android.fragment
```

`build.sh` builds the series only: the work repository must be clean and
its `HEAD` tree must be the final tree of `series.tsv` (`--dev-tree` accepts
any tree, for work on new topic commits). It runs `arm64_defconfig`, merges
the fragments, runs `olddefconfig`, then `check-config.py`, which fails if
any active fragment line did not take its value; then `make -j16 linux`
under `nice` and `timeout`. The build identity is fixed
(`KBUILD_BUILD_USER=kernel`, `KBUILD_BUILD_HOST=virtualandroidnext`,
`KBUILD_BUILD_VERSION=1`, the `HEAD` commit's date, `LOCALVERSION=`), so the
banner reads `Linux version 6.18.64 (kernel@virtualandroidnext) (...) #1
<date>`. `common.fragment` sets `CONFIG_WERROR` (which also makes the
host objects' warnings errors) and `CONFIG_FRAME_POINTER`.
The result is `<out>/linux`, a static host executable, and
`<out>/build-stamp` (source tree, fragment digests, engine and runtime
library digests).
`--no-build` stops after the configuration check.

With `CONFIG_UML_FREESTANDING` (`freestanding.fragment`) nothing is linked
into the kernel: make gets only `UML_RUNTIME_INCLUDE` (the bridge table's
header), and `build.sh` builds the image's host instead, the runtime's
launcher (CMake, Release, `<out>/van-host`: `van-kernel-test` with
`--test-extension`, `van-kernel` otherwise, with the Android extension and
`services/` with `--android-extension`), installed as `<out>/van-kernel`;
then `check-freestanding.py --tools` checks `<out>/linux`, and the stamp
records the launcher's digest. `renderer.fragment` does not apply (the
launcher is a dynamically linked host program).

`common.fragment` sets `CONFIG_UML_ENGINE`, so the kernel links the
userspace engine: `build.sh` builds `libvan_engine.a` from `engine/` of the
same checkout (CMake, Release, `<out>/van-engine`, with the kernel's code
generation: `-mno-outline-atomics -fno-stack-protector -U_FORTIFY_SOURCE`)
unless `--engine-lib <libvan_engine.a>` names one, and passes it with
`engine/include` to make (`UML_ENGINE_LIB`, `UML_ENGINE_INCLUDE`). With
`CONFIG_UML_VAN_HOST` (`board.fragment`) it also builds `libvan_runtime.a`
and `libvan_devices.a` in the same CMake tree and passes them with
`runtime/include` (`UML_RUNTIME_LIBS`, `UML_RUNTIME_INCLUDE`);
`--test-extension` adds `libvan_runtime_test_extension.a`, for the board
suite only, and `--android-extension` the runtime's Android extension
(`libvan_runtime_android.a` with `libvan_services.a`; the two exclude each
other), with `renderer.fragment` for Android runs (`runtime/README.md`,
Running Android). The build links the libraries, their shims
(`arch/arm64/um/os-Linux/engine-host.c`, `van-host.c`), the C++ runtime
support both need (`cxx-host.c`) and the parts of the compiler's
`libstdc++.a` and of the C library's `libm.a` they use into one
relocatable object (`van-bundle.o`). The kernel defines its own
`snprintf()`, `vsnprintf()`, `sprintf()` and `vsprintf()`, which would win
the link, so the bundle's calls are renamed to `cxx-host.c`'s, which call
the C library's. This bundle is specific to a Linux host (see
Limitations).

`# pending: CONFIG_X=v <reason>` lines name options Android needs that this
tree cannot enable yet. `check-config.py` reports each as "absent upstream"
or "dependencies not met" and fails once one becomes enabled, so the
fragment has to be updated. Pending in `android.fragment` today:

| Absent upstream (port from ACK or not needed) | Dependencies not met |
|---|---|
| FUSE_BPF, INCREMENTAL_FS, NETFILTER_XT_MATCH_QTAGUID, SDCARD_FS | UCLAMP_TASK, UCLAMP_TASK_GROUP (need cpufreq's schedutil) |

The peripherals' drivers, which the image loads as vendor modules that
the module sink drops, are built in: `android.fragment` has Bluetooth (`BT`,
`BT_BREDR`, `BT_LE`: the socket family and the HCI core of the Bluetooth
HAL; `BT_HCIVHCI`, the `/dev/vhci` that `bt_vhci_forwarder` joins to the
console port `bluetooth`, whose host end is the runtime's controller:
`devices/README.md`, Bluetooth) and
`MAC80211_HWSIM` (with its virtio transport, virtio ID 29, where the board
has virtio; the profiles pass `mac80211_hwsim.radios=0`, as the stock
emulator does, so it makes no radio of its own; `VIRT_WIFI` is off), and
`board.fragment` the sound card's (`SOUND`, `SND`, `SND_PCM`,
`SND_VIRTIO`, virtio ID 25; `SOUND` needs the board's I/O memory
emulation, `INDIRECT_IOMEM`, so a kernel without the board has no sound;
not `UML_SOUND`, the host-audio relay). The runtime's board has the
virtio-snd card where the image profile sets `sound` (API 33 and later)
and the Wi-Fi radio's device from API 31 (`devices/README.md`, virtio
mac80211_hwsim; the image makes its radio itself); the board boot test's
board has neither: the guest gets `/sys/class/sound` without a card and
the two virtio drivers. Without a controller on the port (a board without
the Android extension), `hci0`'s reset times out, `hci0` is never listed,
and the Bluetooth HAL re-reads the management socket's controller list
for it without end, about one vCPU.

`android.fragment` follows AOSP `kernel/configs`
`c/android-6.12/android-base.config` and `android-base-conditional.xml`; the
options it does not set are not available on UML (no USB, cpufreq,
joystick or magic SysRq; MAGIC_SYSRQ and INPUT_JOYSTICK depend on `!UML`),
toolchain options of a clang build, AArch32 options, ACK-only drivers
(UID_SYS_STATS, CPU_FREQ_TIMES), BPF_JIT_ALWAYS_ON (the JIT
facade keeps the interpreter), PREEMPT (the kernels run PREEMPT_NONE) and OF
(with the device bus). `common.fragment` leaves `CONFIG_MODULES` and
`CONFIG_SYSVIPC` to `arm64_defconfig` (off and on); `android.fragment` turns
modules on for the module sink and SYSVIPC off.

## The freestanding image (`freestanding.fragment`)

`CONFIG_UML_FREESTANDING` (needs `UML_ENGINE` and `UML_VAN_HOST`, selects
`SMP`, see SMP of the freestanding kernel) builds the kernel as an image
for a host that runs it in its own process:
the runtime's loader (`runtime/README.md`, The freestanding kernel) on
Linux and on macOS, where the same ELF runs from a kernel package (a
signed dylib section, `runtime/README.md`, Kernel packages), and iOS (P2)
later. It links no C library
and makes no system call; the host reaches it only through its entry point
and the host through the bridge table (`runtime/include/van/
kernel_bridge.h`).

- Entry: `int64_t van_kernel_entry(const struct van_bridge *)` (ELF
  `e_entry`) runs on the host's vCPU thread and returns when the guest
  halts (its status, 0..255) or asks for a reboot (256); `-EPROTO`, before
  it calls any slot, when it refuses the table (another magic or
  `VAN_BRIDGE_ABI_VERSION`, a smaller table, no pending word, no vCPU or
  more than 64, a host page
  that is not a power of two from 4 KiB to 16 KiB, RAM off host pages or
  empty, no virtual area, a window that is not host-page aligned, not
  where the image lies, below 2^38 or beyond 2^48 (the reach of the
  kernel's page tables)). The user address space (`TASK_SIZE`) ends at the
  window's base rounded down to 1 GiB, at most at 2^39
  (`VAN_BRIDGE_USER_TOP_*`), so the kernel's own addresses never look like
  user addresses: 2^39 on macOS and Linux, `0x70_0000_0000` on an iPhone,
  whose address space ends at 2^39. A window below 2^39 shares the page
  tables' first top-level entry with userspace; user page tables never
  copy that entry from `swapper_pg_dir` and the host-page sync reads
  `init_mm`'s tables only, so nothing there is shared. The command line
  is the table's, split into UML's arguments as Linux's `next_arg()`
  delimits words (whitespace inside double quotes belongs to the word)
  and without the quotes `next_arg()` leaves out of a parameter, so
  `vanrt="/a b/c"` gives the setup of `vanrt=` the path `/a b/c`; UML's
  `add_arg()` puts a word with whitespace on the kernel's own command
  line with its value in double quotes again (also in the Linux-host
  builds, whose arguments a shell split).
- Layout: `arch/arm64/um` and `arch/um/os-bridge/` replace `os-Linux/` and
  the host objects (`USER_OBJS` refuse to build). The host's window is
  physical memory: guest-physical 0 is the image's first byte
  (`uml_physmem`), RAM is one host memory object from the first writable
  page to the end the host made (`mem=` sizes it; the kernel takes the
  table's `ram_end`), the files area follows to the table's `files_end`
  (read-only host files the host maps there, see Read-only partitions
  from host files), and the kernel's virtual area (vmalloc) is the rest
  of the window (`VMALLOC_END`). Physical memory ends at `files_end`;
  the image and the files area are memblock-reserved (the files area's
  pages have struct pages the page allocator never owns). The page table
  sync maps host pages of RAM only, and the device runtime's physical
  memory is RAM and the files area.
- The image (`arch/um/kernel/freestanding.lds.S`, linked with `$(LD) -pie
  --no-dynamic-linker -z text -z norelro -z max-page-size=0x4000
  --no-undefined`): an aarch64 PIE at 0 with one read-only and executable
  segment, from the ELF headers and the bridge's ABI note (`PT_NOTE`, name
  `VirtualAndroidNext`, type 1) to the end of the text on a 16 KiB
  boundary, which the host maps in place and never writes; and one
  writable segment, everything else from the next 16 KiB page on (read-only
  data included, which `mark_rodata_ro()` protects later in 16 KiB pages,
  and the BSS), which the host copies into RAM. Its dynamic relocations are
  `R_AARCH64_RELATIVE` (and `R_AARCH64_NONE`), all in the writable
  segment: no `DT_TEXTREL`, `DT_RELR`, `DT_JMPREL`, `DT_NEEDED` or
  `PT_INTERP`, no dynamic tag but those of `DT_RELA`, the hash and symbol
  tables, `DT_DEBUG` and flags, no undefined symbol, no SVC instruction
  and no load or store the host-page emulation does not decode, nor a
  cache or zeroing operation by address but DC ZVA
  (`check-freestanding.py`, which mirrors its decoder). Empty writable input sections
  (`os-bridge/sections.S`) make the address tables of read-only data
  (`__ksymtab`, `__ksymtab_gpl`, `__param`, `__modver`) writable output
  sections, so `-z text` holds. Nothing patches the text at run time
  (no jump labels, dynamic ftrace, kprobes, static calls or alternatives).
- Interrupts without host signals: the host sets bits in the table's
  pending word of a vCPU (timer, timer during guest code, device kick;
  `pending[cpu * 16]`) and wakes the
  vCPU. `unblock_signals()` takes them (the device interrupt first, then
  the tick, as the Linux-host build replays signals), and so do
  `cpu_relax()`, every voluntary preemption point (`__cond_resched()` and
  the `__cond_resched_lock()` family call `arch_cond_resched_poll()`, an
  empty macro on other architectures: a loop that waits for another task
  with `cond_resched()` alone, as `shrink_dcache_parent()` does, needs the
  tick or that task's wake-up to let it run), the end of each engine run
  (the engine's run ends at the next block boundary when a bit is set) and
  the end of the idle wait. `irq_poll_selftest` on the command line runs a
  self-test at boot: a kthread sleeps 20 ms and sets a flag that an
  initcall waits for with `cond_resched()` alone, failing after 5 s
  (`interrupt polling self-test: ok (N ms)`). The
  device runtime's interrupt kick is the device bit; van-intc's handler
  drains and scans the lines as before. The delay loop is calibrated on the
  host's clock (`calibrate_delay_is_known()`): the generic calibration
  spins until a tick moves `jiffies`, which polling never delivers.
- Timer: the clock event device arms the host's timer (`timer_set`), the
  clock source is the host's monotonic clock, the persistent clock its
  real-time clock; idle is `idle_wait`. The host's monotonic clock leaves
  out the time the host process was suspended and the time the host's
  system slept (`time_suspended()` gives the total; the host raises
  `VAN_BRIDGE_PENDING_RESUMED` when it grows), so the guest's
  `CLOCK_MONOTONIC` stops as in suspend to RAM; the
  interrupt handler then queues a work item that adds the growth to the
  boot and real-time clocks (`timekeeping_inject_sleeptime64()`, needs
  `PM_SLEEP` and `RTC_HCTOSYS_DEVICE`: "host suspended for N s: the boot
  and real-time clocks gained it").
- vCPU hints: `__switch_to()` passes the next task's hint to the table's
  `vcpu_hint` of its vCPU when it differs from that vCPU's last one
  (`arch/um/os-bridge/hint.c`): nice value, scheduling policy (normal,
  batch, idle, real time), kernel thread, and the class of its cpuset by
  Android's names (`cpuset_task_class()`: top-app, foreground and
  camera-daemon, background, system-background, restricted; another name
  has its parent's class); the idle task's hint says the vCPU has nothing
  to run. The host maps it to its thread's scheduling class
  (`runtime/README.md`).
- String routines: `memcpy()`, `memmove()`, `memset()`, `memcmp()`,
  `memchr()`, `strlen()`, `strnlen()`, `strcmp()`, `strncmp()`,
  `strchr()` and `strrchr()` are arm64's optimized ones from
  `arch/arm64/lib` (`arch/arm64/um/asm/string.h`; the routines' MOPS
  variants are arm64-only), not `lib/string.c`'s byte loops, which the
  Linux-host builds keep; none of them names x18 or x28, and `memset()`
  zeroes with DC ZVA where `DCZID_EL0` allows it.
- Logging: the "hostlog" console writes to the host's log (standard error
  on Linux) from `console_initcall` on, whatever `console=` says; `os_info`
  and `os_warn` format in the kernel (nothing variadic crosses the bridge).
- Engine: the host owns the engine, its vCPU, its stack and its allocator;
  `os_engine_*` are bridge calls, and the kernel passes its page provider
  to `engine_init`. When the host profiles the engine (the table's
  `engine_files`) the kernel names the file of every file mapping that is
  executable when it is mapped or its range changes (`engine_map_file`:
  the VMA's range, its file offset and the file's `d_path()`) and forgets
  every file mapping that goes or changes (`engine_unmap_file`), through
  the hooks of `ARCH_HAS_VMA_FILE_HOOKS` (a topic of the series:
  `arch_vma_file_mapped()` and `arch_vma_file_unmapped()` where uprobes
  follows file mappings, and where mremap copies a VMA) and
  `arch_dup_mmap()` for a fork's copies; a mapping that `mprotect()`
  makes executable later is not named until its range changes (a change
  of flags alone calls no hook). Only files of read-only mounts (the
  image's partitions, APEX payloads) are named, so the names are the same
  in every boot. Devices: `os_van_host_*` are bridge calls (physical
  memory is the window, the kick is not a descriptor, device memory has no
  file). The fault hook (`arch/arm64/um/freestanding.c`) takes a
  synchronous fault of kernel code from the host's handler and runs
  `segv()` on it, as the Linux-host build's SIGSEGV handler does (kernel
  TLB sync, `__get_kernel_nofault()` recovery, exception-table fixup or a
  panic); a panic ends in the table's `fatal`.
- Not available: ubd, the line consoles (stdio, ssl, null, pty, tty, port,
  xterm), the stderr console, hostfs, mconsole, mmapper, the UML random and
  watchdog drivers, time travel, `--help`/`--version`/`--showconfig`,
  `iomem=`, `dtb=` (no host files; the host reads `initrd=` and passes it),
  vmap stacks, static linking, the ptrace and seccomp modes (`umlmode=` and
  `seccomp=` other than the engine stop the boot).
- Read-only partitions from host files (`freestanding.fragment`:
  `CONFIG_DAX`, `CONFIG_DAX_BLOCK_HOSTS`, `CONFIG_VIRTIO_BLK_HOST_WINDOW`,
  `CONFIG_EXT4_RO_DAX_MAP`): the host maps a read-only disk's file
  read-only in the files area and names the range on the disk's
  virtio-mmio node (`van,host-window = <base size>`, two address and two
  size cells). virtio_blk gives such a disk (read-only, page aligned, at
  least the disk's size, every page reserved; otherwise a warning and no
  window) a DAX device whose `direct_access` is `__va()` and the PFN of
  the window's page ("[vda] host window ...: DAX device"). The DAX core's
  block-device registry and device-mapper's linear pass-through build
  without `FS_DAX` (`DAX_BLOCK_HOSTS`; `FS_DAX` needs `ZONE_DEVICE`,
  which UML cannot have), so Android's logical partitions (dm-linear on
  `super`) get the DAX device too. ext4 on a read-only mount of such a
  device with 4 KiB blocks, for regular files without inline data,
  encryption or verity, maps file data from it instead of the page
  cache: `mmap()` is `VM_MIXEDMAP` and a read fault inserts the device's
  page and up to 16 more of the extent with `vm_insert_page()`
  (refcounted and in the rmap: `get_user_pages()` pins them, so the
  goldfish pipe and `process_vm_readv()` work on them), a copy-on-write
  fault copies from the device's page, `read()` copies from it, and
  `POSIX_FADV_WILLNEED` (and `MADV_WILLNEED`, `readahead()`) reads nothing
  ahead; holes and unwritten extents in mappings, and a last page with
  bytes past the end of the file that are not zero, stay in the page
  cache. `ext4.ro_dax_map=0` turns it off. Android 17's system,
  system_ext, product and vendor are such mounts (ext4 on dm-linear over
  `vda`, vendor also on `vde`); system_dlkm is EROFS and APEX payloads
  are on loop devices, both through the page cache. A mapping of such a
  file is not `mlock()`ed (`VM_MIXEDMAP` is `VM_SPECIAL`); the host's
  file pages are clean memory the host may drop and read again. The
  files area's struct pages (64 bytes per 4 KiB page, about size/64)
  come out of RAM at boot and are written there, so they are guest RAM
  the page allocator lacks and dirty host memory: 29.8 MiB for Android
  17's 1.86 GiB of read-only disks.
- 16 KiB host pages (`CONFIG_UML_HOST_PAGE_16K`, selected): the kernel keeps
  4 KiB pages, and the host maps its virtual area in whole 16 KiB pages.
  vmalloc allocates physically contiguous, aligned blocks of four pages
  (`ARCH_VMALLOC_MIN_ORDER_2`; split as usual, so `vfree()` and
  `vmalloc_to_page()` see single pages), rounds sizes to four pages and
  starts every vmalloc and vmap area on a 16 KiB boundary. The page table
  sync of `init_mm` works per host page and only on host pages with an
  entry marked for sync (`_PAGE_NEEDSYNC`; absent tables marked so unmap
  their range, unmarked ones are skipped whole), merging adjacent unmaps
  and contiguous maps into one host call: mapped when all its entries are
  present and name one 16 KiB page of RAM at matching offsets with one
  protection, unmapped when none is present; any other host page stays
  unmapped and is reported (`host page ...: its pages are not one host
  page of RAM`, counted, rate limited), so an address whose entry is
  absent never reaches memory. A failed host call is a warning, and the
  sync goes on; so is a refused protection of read-only data. A kernel
  access to an unmapped host page faults, and the fault hook emulates the
  load or store on the linear map of the frames the entries name
  (`arch/arm64/um/host_page_emul.c`: load/store register and pair with
  their addressing modes, general and SIMD&FP registers, PRFM, the
  exclusive and acquire/release single-register forms, and the AdvSIMD
  multiple and single structure forms, LD1-LD4, ST1-ST4 and LD1R-LD4R,
  and DC ZVA, the zeroing of the block of `DCZID_EL0`'s size that holds
  the address; an access not entirely in present pages, writable ones
  for a store, is not emulated and nothing of it done; logged at every
  power of two, `host pages: N kernel accesses emulated`).
  `host_page_selftest` on the command line runs every form at boot on a
  host page the host cannot map against the same instruction on ordinary
  memory (DC ZVA where the host allows it), and the string routines
  across the frames of such a host page against the same calls on
  ordinary memory, and checks that a partly present host page stays
  unmapped (`host page emulation self-test: N checks ok`; skipped with
  4 KiB host pages, where every present entry is mapped). `host_page_smp_selftest[=rounds]` (default
  500), with several CPUs online: a thread on every CPU maps four frames
  with `vm_map_ram()` per round, in order and scattered, checks a word of
  each through the mapping and the linear map, unmaps them, and
  increments a counter on a host page the host cannot map (`host page
  emulation SMP self-test: N CPUs, R rounds each: ok`: no increment
  lost). Users seen: the double mapping of BPF ring
  buffers (bpfloader) and EROFS LZ4 decompression into `vm_map_ram()`
  pages (API 37's first-stage mounts: 2^17 to 2^19 accesses, varying from
  boot to boot, within the first 2 s of uptime). Kernel stacks come from the linear map and
  per-CPU memory from the page allocator (percpu-km, also on the SMP
  kernel). No kernel user discards RAM (no balloon or page reporting); the
  bridge refuses a discard that is not in whole host pages.

## SMP of the freestanding kernel (`CONFIG_SMP`, `freestanding.fragment`)

The freestanding image runs on every vCPU its host offers, up to
`CONFIG_NR_CPUS` (8; the bridge allows 64): `van-kernel` and `van-run`
take `--vcpus N` (default 1), and the same image runs with one vCPU.
`UML_FREESTANDING` selects `SMP`: there is no uniprocessor freestanding
kernel. The Linux-host builds (the engine, ptrace and seccomp references)
stay uniprocessor (`NR_CPUS` 1, `SMP` off).

- Decision: an SMP implementation of our own for the freestanding
  kernel, not a backport of Linux 6.19's UML SMP (`arch/um/kernel/smp.c`
  of Tiwei Bie): that one signals host threads for interrupts between
  CPUs, keeps each process's userspace in its single-threaded stub and
  serializes a process's threads there (a turnstile), where Android
  needs the threads of one process in parallel. Its structure is used
  where it fits (`arch/um/kernel/smp.c` derives from it: the interrupt
  vectors, the bring-up through `__cpu_up()`, a clock event device per
  CPU with a per-CPU timer interrupt).
- vCPUs: each runs on a carrier thread of the host (`vcpu_start`, once
  per vCPU). Every possible CPU is present at boot (`prefill_possible_map()`
  in `setup_arch()`, the host's `ncpus`); `__cpu_up()` sets up the CPU's
  idle task and starts its carrier, which switches into it
  (`os-bridge/smp.c`). The boot CPU's carrier is the entry's thread.
- The running vCPU: the kernel is built with `-ffixed-x28`, and x28
  holds the vCPU's `struct um_cpu` (`asm/um_cpu.h`: its task, number,
  pending word, interrupt flag, bits taken but not handled, timer
  nesting, last hint, device-memory generation, user access in
  progress, the way back to its carrier). `current` is one load
  (`ldr [x28]`), `raw_smp_processor_id()` and the interrupt flag two;
  the per-CPU offset is `__per_cpu_offset[cpu]`. The host's ways in
  (`arch/arm64/um/bridge_entry.S`: the entry, a carrier, the page
  provider with the bridge's cpu argument, the fault hook with the
  fault's `cpu`) set x28 and give the host's back; `kernel_setjmp()` and
  `kernel_longjmp()` leave x28 alone, since a task that switched out on
  one vCPU may go on on another. Only those four thunks write x28 (the
  image's disassembly shows it). The alternatives, a block at the base
  of the 16 KiB kernel stack or the host's thread pointer, each need a
  load more and were slower (`docs/optimization-history.md`); x28 is
  free in the kernel because the engine, which uses it, saves it.
- Interrupts between CPUs: bits 16..31 of the target's pending word
  (`VAN_BRIDGE_PENDING_KERNEL`), set with an atomic OR followed by
  `vcpu_kick` (`os_send_ipi()`), taken where the host's bits are (when
  interrupts are enabled, in `cpu_relax()`, at voluntary preemption
  points, after an engine run and the idle wait): reschedule, function
  call (single and mask), stop. Nested in the timer's softirqs they run
  too (only a tick waits for the outer one). Device interrupts and the
  resume after a suspension go to CPU 0, each CPU's timer interrupt to
  that CPU (`handle_percpu_irq`).
- Stop, halt and reboot: `machine_power_off()` and `machine_restart()`
  (which `kernel_power_off()` and `kernel_restart()` run on CPU 0) stop
  the other CPUs (each goes back to its carrier, which returns to the
  host), run the exit calls and end the entry. On another CPU (an
  emergency restart) CPU 0 ends the entry once that CPU ran the exit
  calls; on a panic the host's `fatal` ends the process.
- CPU hotplug (`HOTPLUG_CPU`, which suspend to RAM needs): every CPU but
  CPU 0 can go offline (`/sys/devices/system/cpu/cpuN/online`); a dead
  CPU waits on its carrier (its pending word emptied, an idle wait at a
  time) until `__cpu_up()` sends it into its idle task again, which
  starts afresh (no task switch to finish; `new_thread_handler()` warns
  if an idle task arrives with one).
- Per-CPU memory from the page allocator (`NEED_PER_CPU_KM` on the
  freestanding SMP kernel: vmalloc'ed chunks would be scattered pages,
  which 16 KiB host pages cannot map), the first chunk embedded; queued
  spinlocks and rwlocks, the generic `rqspinlock` (arm64's waits with
  WFE). irq_work raised on a CPU runs before it returns to userspace
  (per CPU); for another CPU it arrives with a function call interrupt.
- TLB: a flush of a user mm (`flush_tlb_page()`, `flush_tlb_range()`,
  `flush_tlb_mm()`) is synchronous on every vCPU (`um_flush_tlb_user()`):
  the host's shootdown (`engine_flush_tlb`: the engines that run the mm
  stopped, and every vCPU's entries of the range dropped before its next
  run of the mm, `runtime/README.md`) and then a wait until no other CPU is
  inside a user access of the mm (a warning after 5 s, a panic naming
  both CPUs after 120 s, as the host's shootdown ends the process;
  `uaccess_wait_selftest` on the command line, with several CPUs online,
  checks at boot that a wait for another CPU held in an access gives up
  at its deadline and ends once the access does: `user access wait
  self-test: ok ...`). A user access (`skas/uaccess.c`) is a critical
  section from the walk of the page tables to the end of the access (the
  CPU's `uaccess_mm`, with full barriers, as an access through a
  hardware TLB), so the pages and page tables the flushing CPU frees
  next are reached no more; it uses a snapshot of the entry and
  faults until the entry allows the access, of RAM or the files area
  (device memory gives `-EFAULT`). User mms need no lazy sync (their
  entries are never marked); init_mm's host-page sync runs under a
  lock, any CPU marks its ranges under it, and an entry's sync mark is
  cleared only if the entry did not change meanwhile. A flush of a
  kernel range takes the lock also with no range pending (another CPU's
  sync may hold this CPU's change), and a kernel fault in the virtual
  area syncs a pending range under it or, with none, runs the access
  again once if the entries make its host page one the host maps;
  otherwise the access is emulated.
- Emulated kernel accesses (`host_page_emul.c`): an aligned access of 1,
  2, 4 or 8 bytes is one access of the linear map; a load-exclusive
  records its address and value on its CPU, and the store-exclusive is a
  compare-and-exchange against that value, failing when the memory
  changed or the CPU holds no record (the kernel's loop tries again).
- Page table entries: engines of other vCPUs set the accessed and dirty
  bits of present user entries with a compare-and-exchange, so every
  read-modify-write of a user entry is atomic and keeps the bits it does
  not change (`ptep_get_and_clear()` an exchange, `ptep_set_wrprotect()`,
  `ptep_test_and_clear_young()` and `ptep_set_access_flags()` a
  compare-and-exchange loop); the page provider tries an update that
  lost a race up to eight times before the access faults. Clearing the
  accessed bit flushes nothing (`ptep_clear_flush_young()`, as on x86:
  the bit is a hint, and an unmap flushes before the page is freed), nor
  does a spurious fault (the engine caches entries only with the
  permissions they had and asks again on a miss).
- Futex operations on user words are atomic (a compare-and-exchange loop),
  and `futex_atomic_cmpxchg_inatomic()` reports the value it compared.
- `/proc/cpuinfo` has a record per online CPU.

## Test

```sh
tools/dev/dgx --sync 'kernel/tests/run-boot-test.sh --work ../kernel-test --refresh --runs 3'
tools/dev/dgx --sync 'kernel/tests/run-boot-test.sh --work ../kernel-test --refresh --runs 3 --mode ptrace'
tools/dev/dgx --sync 'kernel/tests/run-boot-test.sh --work ../kernel-test --refresh --runs 3 --mode seccomp'
tools/dev/dgx --sync 'kernel/tests/run-boot-test.sh --work ../kernel-test --refresh --runs 3 --android-sysroot ../harness-sysroot-37'
tools/dev/dgx --sync 'kernel/tests/run-boot-test.sh --work ../kernel-test --refresh --runs 3 --suite android --android-sysroot ../harness-sysroot-37'
tools/dev/dgx --sync 'kernel/tests/run-boot-test.sh --work ../kernel-test --refresh --runs 3 --suite android --android-sysroot ../harness-sysroot-37 --mode ptrace --append binder.misc_devices=1'
tools/dev/dgx --sync 'kernel/tests/run-boot-test.sh --work ../kernel-test --refresh --runs 3 --suite board'
tools/dev/dgx --sync 'kernel/tests/run-boot-test.sh --work ../kernel-test --refresh --runs 3 --suite board --mode ptrace'
tools/dev/dgx --sync 'kernel/tests/run-boot-test.sh --work ../kernel-test --refresh --runs 3 --freestanding'
tools/dev/dgx --sync 'kernel/tests/run-boot-test.sh --work ../kernel-test --refresh --runs 3 --suite android --android-sysroot ../harness-sysroot-37 --freestanding'
tools/dev/dgx --sync 'kernel/tests/run-boot-test.sh --work ../kernel-test --refresh --runs 3 --suite board --freestanding'
tools/dev/dgx --sync 'kernel/tests/run-boot-test.sh --work ../kernel-test --refresh --runs 3 --suite board --freestanding --vcpus 4'
tools/dev/dgx --sync 'kernel/tests/run-boot-test.sh --work ../kernel-test --refresh --runs 3 --suite android --android-sysroot ../harness-sysroot-37 --freestanding --low-window'
kernel/tests/run-boot-test.sh --kernel <linux> --rootfs <image> [--android] [--launcher <van-kernel>] [--suite common|android|board] [--runs N] [--timeout S] [--mem SIZE] [--mode engine|ptrace|seccomp] [--append "<arguments>"] [--host-page N] [--vcpus N] [--low-window] [--scratch <dir>]
python3 -I -B kernel/tests/test_kernel_scripts.py      # any host with git
python3 -I -B kernel/scripts/check-cpu-profile.py      # any host
```

- Three suites: `common` (the default) boots the kernel of
  `common.fragment`; `android` boots the kernel of `common.fragment` and
  `android.fragment`, runs the same steps and then the checks of the
  Android kernel features (`tests/k3/`), and needs an Android root;
  `board` boots the kernel of `common.fragment`, `android.fragment` and
  `board.fragment` with the runtime's test extension
  (`build.sh --test-extension`) from the runtime's device tree, runs the
  same steps and then the board's checks (`tests/k4/`).
- `--freestanding` runs a suite on the freestanding image: one kernel of
  `common.fragment`, `android.fragment`, `board.fragment` and
  `freestanding.fragment` for all three suites
  (`kernel-build/freestanding/linux`, with `van-kernel` beside it, the
  launcher with the test extension), engine mode only, loaded with
  `--host-page` (default 16384, the bridge refusing every mapping that is
  not in whole 16 KiB pages). First `van-kernel-table-test` (built beside
  the launcher) must find every unusable bridge table refused. With no
  host-file disks or consoles every suite boots as the board suite does
  (an option file per run, the rootfs on `vda`, `console=hvc0`,
  `host_page_selftest`, `irq_poll_selftest`; in the common suite also
  `host_page_smp_selftest` and `uaccess_wait_selftest`); the test
  extension's services and the adb
  forward are configured in the board suite only. A run passes on the same
  markers as the suite's, with the runtime's `van-rt: stopped`, the
  host-page emulation self-test passed (skipped at `--host-page 4096`; in
  the common suite on several vCPUs also its SMP part), in the common
  suite on several vCPUs the user access wait self-test, the
  interrupt polling self-test passed (`irq_poll_selftest`), no
  window call refused and at most
  10000 maps and unmaps (`van-kernel: window calls: ...`; about 5000 in
  the android suite). `--vcpus N` (1 to 8; default 1) has the launcher
  offer N vCPUs and passes `k1vcpus=N` to `/init`; a run then also needs
  the kernel's `smp: Brought up 1 node, N CPUs`; every freestanding run
  the host's `van-kernel: vCPUs: N of N started` (N 1 without
  `--vcpus`), no vCPU whose carrier did not return and no stall report.
- `--work` takes a directory of its own (the server's work root holds
  development trees). Every run makes the inputs there from the tracked
  files: `kernel-src` from the tarball and the series when it is missing,
  `kernel-build/<suite>/linux` with `build.sh` (an incremental make; it
  refuses a `kernel-src` that is not the series, and `--refresh` recreates
  `kernel-src` instead), and `kernel-build/k1-rootfs.img`. `--rebuild`
  builds the kernel from scratch. `--android-sysroot <dir>` (an Android
  root made by `engine/harness/tools/make_android_sysroot.py`) makes
  `kernel-build/k1-rootfs-android.img` instead, with the Android programs;
  the android suite makes `kernel-build/android-rootfs.img`
  (`make-test-rootfs.sh --suite android`), the board suite
  `kernel-build/board-rootfs.img` (`make-test-rootfs.sh --suite board`).
- `make-test-rootfs.sh` takes busybox from the `busybox-static` package
  that `tests/rootfs.env` pins by version and sha256 (`apt-get download`,
  `dpkg -x`, no root) unless `--busybox` names one, builds `tests/k1test.c`,
  `tests/k2test.c` and `tests/smptest.c` statically with the host compiler, installs
  `tests/init.sh` as `/init`, runs `tests/applets.sh` with that busybox on
  the host into `/etc/applets.expected`, and checks the image with
  `e2fsck -fn`. With `--android-sysroot` it copies the image's
  `/system/bin/toybox` and `/system/bin/sh` (mksh) with `linker64` and the
  libraries they need, links included, to `/android`
  (`scripts/android-subset.py`; libraries are found in
  `apex/com.android.runtime/lib64/bionic`, `system/lib64`,
  `apex/com.android.runtime/lib64`), and records `toybox ls -l system/bin`
  and `toybox sha256sum` of three files, run natively through the copy's
  `linker64`, in `/etc/android/`. `--suite android` adds the programs of
  `tests/k3/` (static, built with the host compiler), `tests/k3/k3.sh` as
  `/etc/k3.sh` and the tethering APEX's BPF objects
  (`apex/com.android.tethering/etc/bpf/mainline/{netd,netd@funcs,offload,clatd,dscpPolicy,dscpPolicy@funcs}.o`)
  in `/android/bpf`; that image is 384 MB.
- Each run boots a fresh copy of the rootfs with
  `linux umlmode=<mode> mem=<mem> ubd0=<copy> root=/dev/ubda rw init=/init
  uml_dir=<scratch> con0=null,fd:1 con=null k1mode=<mode> <--append>`
  under `timeout` (common suite: 256M and 180 s, android suite: 512M and
  600 s), with `TMPDIR` and the umid directory in the scratch directory;
  `k1mode` reaches `/init`'s environment. The board suite (256M, 300 s)
  writes the runtime's option file per run (`vda` the disk copy, hvc0 to
  the console, hvc1 to a file, `battery.capacity = 77`,
  `adb.forward = 127.0.0.1:0`, `extensions = test`) and boots `linux
  umlmode=<mode> mem=<mem> vanrt=<file> root=/dev/vda rw init=/init
  console=hvc0 k1mode=<mode> k4battery=77 k4adb=5555 "k4words=two words"
  mac80211_hwsim.radios=0 <--append>` (`k4words` one argument with a
  space); a host
  client reads the forwarded port from the runtime's log line
  (`van-rt: adb: listening on 127.0.0.1:<port> -> guest vsock port 5555`)
  and exchanges `ping`/`pong` with the guest's listener, giving up when
  the kernel exits.
- A run passes when the kernel exits 0 after `reboot: Power down`, reports
  the requested userspace mode and the fixed banner, prints no panic, oops,
  `BUG:`, `WARNING:` and no `FAIL`, and prints these markers in order:
  `init-start mount-proc mount-sys mount-tmp dev-nodes uname cpuinfo
  ls-root fork-exec-loop pipeline-sort pipeline-md5 signal-trap
  signal-kill-child pipe-throughput pipe-fifo awk-fp rootfs-write k1test
  k2test timeout-busyloop smptest busybox-applets` (with `--vcpus` above
  1 `cpu-hotplug suspend` after `smptest`), with the Android programs
  (`--android`, implied by `--android-sysroot` and the android suite) also
  `android-toybox-uname android-toybox-ls android-toybox-sha256sum
  android-mksh`, in the android suite then `mount-cgroup2 mount-binderfs
  config binder ashmem bpf bpf-android module tagged dm misc mmap-rnd
  quota2 fsverity-keyring android-bionic`, in the board suite `board k4-peripherals k4-cmdline k4-pipe
  k4-sync k4-aspace k4-aspace-shared k4-aspace-renderer k4-vsock k4-input
  k4-battery k4-rtc k4-ports k4-adb k4-dmesg`, then `all-passed
  poweroff`. The board suite's kernel log ends after the board's console
  is shut down, so instead of `reboot: Power down` it requires the
  runtime's `van-rt: stopped` and the adb exchange. The exit status is non-zero
  unless every run passes. `/init` prints `K1-TIME: <step> <seconds>` for
  the fork/exec loop, k1test, k2test, the busy loop, smptest, the android suite and
  boot to `all-passed`; the script repeats them for the last run, with the
  summary lines of the android suite's programs.
- `timeout-busyloop`: `timeout 1 k2test --busyloop` (a loop without system
  calls) ends with status 143 after 0.9 to 3 s. `busybox-applets`:
  `tests/applets.sh` (60 deterministic cases: text tools, checksums,
  compressors, archives, file operations, shell) prints in the guest what it
  printed on the host. The Android checks run in a chroot to `/android`
  with `LD_LIBRARY_PATH` as above: `toybox uname` equals busybox's,
  `toybox ls -l system/bin` and `toybox sha256sum` equal the host run, and
  mksh forks and execs toybox applets in a pipeline with the expected
  output.
- `smptest` (with `--expect-cpus` from `k1vcpus=`) runs twice as many
  threads as the process may use CPUs (at least 4, at most 16) through
  cases that hold on a native arm64 Linux host (where it passes
  unchanged, also limited to one CPU) and on one CPU: as many spinning
  threads as CPUs seen on that many CPUs; LSE, LDAXR/STLXR and mutex
  counters exact; futex ping-pong in pairs without a lost wake-up;
  signals to threads that spin in user code, each handled; a page moved
  with `mremap` over the one readers load from, and a code page over the
  one they call: after they saw a generation they never load or run an
  older page; a page made `PROT_NONE`: after they saw that generation
  their loads fault; code rewritten in place (and with W^X `mprotect`
  toggles) with DC CVAU, DSB, IC IVAU, DSB and ISB before a generation is
  published: a caller that saw it and executed ISB runs that version or
  a newer one; threads mapping, writing, protecting, checking,
  discarding and unmapping memory (also 3 MiB regions over several page
  tables) at once; forks while threads write: the child's copy never
  changes and every write reads back. With several vCPUs `cpu-hotplug`
  takes CPU 1 down (one CPU fewer in `/proc/cpuinfo`, `taskset -c 1`
  refused) and up again (a task runs on it), and `suspend` writes `mem`
  to `/sys/power/state` (the secondary CPUs go down and come up again).
- `k1test` checks the user ABI against native behaviour: it passes
  unchanged on a native arm64 Linux host (only `--expect-hwcap` is
  guest-specific). It covers register preservation across a syscall and
  across a signal delivered on syscall return (x0-x30 without x18, d0-d31);
  SIGSEGV (read, write), SIGILL (UDF), SIGTRAP (BRK) and SIGBUS (SP
  alignment) with si_code, si_addr, fault_address and the ESR record or
  its absence; a misaligned exclusive load outside the user address space
  (SIGBUS `BUS_ADRALN`, or SIGSEGV `SEGV_MAPERR` on a CPU with FEAT_LSE2,
  and in both cases an ESR record of a level 0 translation fault); the last fault kept across a signal, a breakpoint, a
  resolved page fault, fork and exec; SA_ONSTACK on an alternate stack;
  SA_RESTART, EINTR, `restart_syscall` after SIGSTOP/SIGCONT; first
  arguments that equal -ERESTARTSYS, -ERESTARTNOINTR, -ERESTARTNOHAND and
  -ERESTART_RESTARTBLOCK (`exit_group`, `eventfd2`, a `getpgid` loop);
  threads with TLS, fork copy-on-write, mmap/mprotect, vfork+exec; ptrace
  regsets, and every register (x18 included) written at a breakpoint and
  read back across a traced syscall's entry and exit stops; the auxiliary
  vector; a seccomp filter's `SECCOMP_RET_TRAP` as a sandbox's SIGSYS
  handler (Chromium's) checks it: `si_code` `SYS_SECCOMP`, `si_errno`
  the filter's data, `si_call_addr` and the frame's `pc` the instruction
  after the SVC, `si_syscall` the frame's `x8`, `si_arch`
  `AUDIT_ARCH_AARCH64`, `x0` the argument and the handler's `x0` the
  syscall's result, and the filter's `instruction_pointer` that address
  too. It is the same in every mode.
- `k2test`, also native-correct (only the `--expect-*` values are
  guest-specific), checks: instruction fetches from anonymous read-write
  and read-only pages, the stack, after `mprotect` drops `PROT_EXEC`
  (`SIGSEGV`/`SEGV_ACCERR`, address, pc, `fault_address`, ESR EC 0x20) and
  from an unmapped page (`SEGV_MAPERR`); code rewritten in place 4000 times
  with cache maintenance; a `memfd` mapped writable and executable at two
  addresses; munmap and remap of code at one address; W^X toggling with
  `mprotect`; a file rewritten with `write(2)` under an executable mapping;
  code in a `MAP_SHARED` mapping of a memfd or a disk file that a partial
  `ftruncate` or `FALLOC_FL_PUNCH_HOLE` zeroes in the page cache, mapped
  again (munmap and mmap, or an `mprotect` round trip): `SIGILL`
  `ILL_ILLOPC` at the call; 64 frames that held code freed and reused for
  file pages read from disk at the same addresses; fork copy-on-write of
  code and 40 exec rounds; `mremap` of code; munmap of data; two spinning
  children both make progress while the parent sleeps on time; a loop
  without system calls is user time (`ITIMER_VIRTUAL` of 100 ms fires,
  `getrusage` utime; `--no-user-time` in the ptrace and seccomp modes);
  registers x0-x28 (x18 excluded)
  and d0-d31 through a preempted register-only loop in three processes;
  `tpidr_el0` and FPCR's rounding mode per thread across preemption;
  `PTRACE_POKETEXT` into code the tracee ran (twice: copy, then in place);
  `PTRACE_SINGLESTEP` over three instructions and over an SVC (the stop
  after the SVC is `SIGTRAP` with `SI_USER`, the others `TRAP_TRACE` at
  the next pc; `--no-singlestep` in seccomp mode); with `--expect-midr/-isar0/-pfr0` (engine mode), `MRS` of
  `MIDR_EL1`, `ID_AA64ISAR0_EL1` and `ID_AA64PFR0_EL1`.
- The android suite (`tests/k3/k3.sh`, after the common steps) mounts
  cgroup2 on `/sys/fs/cgroup` and binderfs on `/dev/binderfs`, checks the
  Android options in `/proc/config.gz` (Bluetooth, hci_vhci and
  mac80211_hwsim among them), and runs: `k3binder` (binderfs, its
  control device and `BINDER_CTL_ADD`, a context manager and a client
  exchanging a transaction on several devices, and the misc devices only
  with `binder.misc_devices=1`: `--misc`/`--no-misc`; a oneway transaction
  to a context manager frozen with `BINDER_FREEZE`: its sender reads
  `BR_TRANSACTION_PENDING_FROZEN`, with `binder.pending_frozen=0`
  `BR_TRANSACTION_COMPLETE`: `--pending-frozen`/`--no-pending-frozen`), `k3ashmem` (names,
  sizes, mmap limits, `/proc/self/maps`, sharing over `SCM_RIGHTS`,
  pin/unpin/purge, `PURGE_ALL_CACHES`, `SET_PROT_MASK`), `k3bpf` (JIT
  sysctls, maps, 8192 updates in a row of a hash map without
  preallocation, a socket filter by `PROG_TEST_RUN` and on a socket,
  callbacks of `bpf_loop` and `bpf_for_each_map_elem` with func_info, 600
  programs with a callback loaded one after another (trampolines are
  reused), a `cgroup_skb` egress program that counts and drops,
  `jited_prog_len`), `k3bpf --android --netbpfload /android/bpf` (the
  objects the API 37 netbpfload loads on this kernel, in its order:
  `offload.o`, `test.o`, `clatd.o`, then `dscpPolicy@funcs.o` and
  `netd@funcs.o`, its choice for a kernel newer than 6.6.117 and loader
  version 3700; then `dscpPolicy.o` and `netd.o`, its choice for older
  kernels; its map and program records, kernel and loader version
  selection, BTF for map types, `.text` functions linked per program,
  func_info; every chosen non-optional program must load with
  `jited_prog_len > 0`), `k3module` (`init_module`/`finit_module` give
  `EEXIST`, `delete_module` `EBUSY`, the argument and permission errors of
  a real load kept: flags, file descriptors, a directory or an empty file,
  an image shorter than an ELF header or unreadable),
  `k3tagged` (the tagged-address ABI: syscalls on tagged pointers,
  futexes across threads, the mm calls that untag and those that refuse
  tags, `si_addr` and `fault_address` of faults, inheritance and exec, the
  sysctl), `k3dm` (default-key with 512 and 4096-byte sectors and
  Adiantum against dm-crypt with the same key, bow constructor errors,
  bow states and its log, user with a test daemon), `k3misc` (userfaultfd with
  `UFFD_FEATURE_SIGBUS` and a handler thread, `MREMAP_DONTUNMAP`, memfd
  seals, PSI files and a trigger, io_uring, the cgroup v2 controllers
  (cpuset, cpu, io, memory, pids) and `cgroup.freeze`), `mmap-rnd`
  (`vm.mmap_rnd_compat_bits` beside `vm.mmap_rnd_bits`, 16 taken and read
  back, 10 and 17 refused), `quota2` (the `quota2` match of the IPv4 and
  IPv6 tables, `/proc/net/xt_quota`), `fsverity-keyring` (the `.fs-verity`
  keyring of `FS_VERITY_BUILTIN_SIGNATURES` in `/proc/keys`,
  `fs.verity.require_signatures` 0), then toybox and mksh of `/android` in a chroot on
  binderfs and ashmem; linker64's missing-configuration warning is the only
  stderr output allowed. `k3tagged` passes unchanged on a native arm64
  Linux host; `k3dm`'s oracle is dm-crypt; `k3bpf` checks
  `jited_prog_len` against `xlated_prog_len` under the facade.

- The board suite (`tests/k4/k4.sh`, after the common steps): the root
  is `vda` on `virtio2` at `a003600`, `vdd` is `virtio5` at `a003c00`, the
  console is `hvc0`, the pipe's misc device (`/dev/goldfish_pipe_dprctd`,
  or the name of `goldfish_pipe_dprctd.device_name=` on the command line,
  then without `/dev/goldfish_pipe_dprctd`; the parameter read-only and
  equal to it), `goldfish_sync`,
  `goldfish_address_space`, `rtc0` and `vsock` exist, the battery, pipe,
  sync, address space and PL031 devices have drivers and interrupts come
  from `van-intc`; the peripherals' drivers without their devices
  (`k4-peripherals`): `/dev/vhci`, `/sys/class/sound` with
  `/proc/asound/cards` reporting no card, the `virtio_snd` and
  `mac80211_hwsim` virtio drivers, no `/sys/class/ieee80211` radio;
  `k4words` reached init's environment as `two words`
  and `/proc/cmdline` has it quoted (`k4-cmdline`). `k4test` then checks: `pipe` (256 KiB through the
  `echo` service of the goldfish pipe, an unknown service refused, two
  connections at once); `sync` (64 host waits, each on a timeline of its
  own, so 64 timeline increments arrive at once, more than the driver's
  32-entry `to_do[]`; every fence signals; then a timeline the host
  creates, which the guest's work item answers); `aspace` (a 64 KiB block
  of the host-memory allocator mapped by the guest: data both ways; once
  the host takes it back, reads and writes of the mapping are `SIGBUS` in
  every mode; the next block reads as zero); `aspace-shared` (the
  shared-slots allocator as gralloc uses it: a slot claimed and mapped by
  the area offset the host answers, zero when new, data both ways, the
  host's model and device memory one host page, a second mapping the same
  memory, a second slot apart from the first, the slot freed once, the
  handle's slots gone with the file); `aspace-renderer` (host memory of
  the test extension's own, as a renderer's, shown in a range the guest
  reserved: in engine mode the guest reads and writes it in place, in the
  ptrace and seccomp modes every access is `SIGBUS`; once the host takes
  it back every access is `SIGBUS` in every mode). Both check that the
  memory is shared without a copy: a host thread waits for a word the
  guest stores and answers its complement, which the guest sees while it
  only loads; `vsock` (the pipe services
  on CID 2 port 5000; port 5001 refused); `input` (a key on `qwerty2` and
  a touch on `virtio_input_multi_touch_1`, injected by the host; then
  `qwerty2`'s force feedback as Android's EventHub drives it: FF_RUMBLE
  and 16 effects, a rumble uploaded and played with a count of 1 and 2,
  stopped, updated in place to a length of 0 (until stopped), erased while
  it plays, and a last one stopped by the file's close reach the test
  extension's model as `play <id> 250 32768 16384`, `stop`, `play <id>
  500 ...`, `play <id> -1 0 65535`, `stop`, `play <id> 1000 ...` and
  `stop`; a periodic effect is refused with EINVAL); `battery`
  (the option file's capacity, then a host update); `rtc` (PL031 within
  5 s of the system clock); `ports` (the board's option file adds the
  stock board's second console with its `modem` port: the test
  extension's echo endpoints return what the guest writes on `bluetooth`,
  `vport8p3`, and `modem`, `vport9p1`, and 256 KiB written to `hvc2`, a
  port without an endpoint, complete within 10 s); `adb-listen` (the
  guest's vsock listener for the host's adb forward); then the kernel log
  has no warning.

## Devices of the host runtime (`vanrt=`, `board.fragment`)

`CONFIG_UML_VAN_HOST` links the device runtime (`runtime/README.md`, the
C ABI `runtime/include/van/um_host.h`) through the subarchitecture's shim
(`arch/arm64/um/os-Linux/van-host.c`, the only object that includes it;
`arch/um/include/shared/um_van_host.h` is the kernel's side).

- `setup_arch()` initialises the runtime right after physmem (physical
  address 0 is `uml_physmem`, the devices' DMA memory); without `dtb=` the
  kernel boots from the board's device tree, copied into memblock memory.
  The runtime's threads start at core_initcall; an exitcall stops them and
  flushes the disks.
- Register windows: one logic_iomem region (`UML_IOMEM_EMULATION`) over
  every window of the board; `ioremap()`, `readl()` and `writel()` are calls
  into the models, each with the kernel's signals disabled. DMA is
  dma-direct (`UML_DMA_EMULATION`).
- Interrupts: the irqchip `van,uml-intc` (`arch/um/drivers/van_intc.c`,
  GIC-format specifiers `<type number flags>`); its SIGIO source is the
  runtime's kick pipe, whose handler drains it, then runs every pending
  line through the irq domain (level and edge lines, retrigger).
- AMBA devices (the PL031) nest under an enclosing region such as the
  MMIO-call bus window; an equal, partly overlapping or enclosing range
  still fails.
- Device memory (a PFN mapping outside physmem: the goldfish_address_space
  area): in engine mode the page provider maps a block's host memory with
  the permissions both the entry and the device allow, and a page no block
  backs is `SIGBUS`; a change of the runtime's device-memory generation
  drops the engine's TLB before the next run. In the ptrace and seccomp
  modes `phys_mapping()` maps the runtime's file for the page (a block's
  arena, or the fault backing, which is `SIGBUS` on every access); the
  stubs inherit those files, and when the generation changed
  `current_mm_sync()` marks every present device-memory entry of the mm for
  a new host mapping before its userspace runs. Engine mode reports each
  run's start and end (`os_van_host_devmem_enter()`, which returns the
  generation the run sees, and `os_van_host_devmem_leave()`), so the
  runtime frees host memory it took back (a renderer's) only after the
  runs that could still reach it through the TLB.
- Force feedback (`drivers/virtio/virtio_input.c`, ours): a virtio
  input device whose EV_FF bits have FF_RUMBLE (the board's keyboard,
  `qwerty2`: Android's input-device vibrator) gets a force-feedback device
  of 16 effects (`input_ff_create()`, not ff-memless: the device plays
  each effect with its own timing, so its length reaches the host when it
  starts). Only FF_RUMBLE uploads. A play sends `{EV_FF, FF_RUMBLE,
  strong << 16 | weak}` and `{EV_FF, <effect id>, <ms>}` on the status
  queue, ms the effect's length times the play's count (at most
  `S32_MAX`), or -1 for a length of 0 (until stopped); a stop (a play
  with count 0, an erase, the file's close) `{EV_FF, <effect id>, 0}`.
  The effect's delay is not sent. Other events for the device (LEDs,
  sounds) go to it as before.
- Drivers: the goldfish pipe, sync and address-space drivers of the
  Android common kernel's virtual-device modules
  (`drivers/platform/goldfish/virtual-device/`, `GOLDFISH_PIPE_DPRCTD`,
  `GOLDFISH_SYNC`, `GOLDFISH_ADDRESS_SPACE`); goldfish_address_space also
  binds the platform device `van,goldfish-address-space`, and
  goldfish_sync holds its interrupt instead of overrunning its 32-entry
  `to_do[]`.

## Contracts of the arm64 subarchitecture

- Register set (`arch/arm64/um/shared/sysdep/ptrace.h`): `gp[]` and `fp[]`
  are the engine's `struct van_cpu_state` (`engine/include/van/engine.h`;
  `engine-host.c` asserts it): `gp[0..33]` is the host's `NT_PRSTATUS`
  layout (`x0`-`x30`, `sp`, `pc`, `pstate`), `gp[34..35]` the engine's
  zero-register slots, `gp[36]` = `tpidr_el0`, `gp[37]` = `tpidrro_el0`,
  `gp[38..63]` the engine's exclusive monitor; `fp[]` at 0x200 is a
  `struct user_fpsimd_state` (528 bytes). `orig_x0`, `faultinfo` (`{FAR,
  ESR}`), the syscall number and `is_user` follow.
- Syscalls: number in `x8`, arguments `x0`-`x5`, result in `x0`; `pc` is past
  the SVC when the kernel sees it. The generic table of native arm64
  (`asm-generic/unistd.h`, 470 entries) with `CLONE_BACKWARDS`, the arm64
  `mmap` offset check and personality check. Restart: `pc -= 4`,
  `x0 = orig_x0`, `x8 = __NR_restart_syscall` for restart blocks.
  `syscall(-1)` returns `-ENOSYS`; a skip requested by a tracer or seccomp
  leaves `x0` as set.
- A task's user `pc` and `sp` (`KSTK_EIP()`, `KSTK_ESP()`) are those of
  its register set, as on native arm64: seccomp's `instruction_pointer`,
  the `si_call_addr` of its SIGSYS and audit's `ip=` are the `pc` after
  the SVC, `/proc/<pid>/stat` of a dying task shows them, and SELinux's
  `execstack` check (`vma_is_stack_for_current()`) finds the user's
  stack. The saved kernel context of a task that is not running
  (`KSTK_REG()`, `KSTK_EBP()`) is what stack traces and `wchan` read.
- Faults: `SEGV_IS_FIXABLE` = data or instruction abort with a translation,
  access-flag or permission fault status; `FAULT_WRITE` = WnR and not cache
  maintenance. The thread's last fault (`thread.arch.faultinfo`, FAR and
  ESR) is what native arm64 keeps in `thread.fault_address`/`fault_code`:
  set by a SIGSEGV or SIGBUS the kernel raises for a page fault and by a
  relayed host SIGSEGV, SIGBUS or SIGILL (`UM_HOST_FAULTINFO_SIGMASK`; the
  host computes them as native arm64 does, SIGILL with 0/0), unchanged by
  SIGTRAP, SIGFPE, resolved page faults and signal delivery, inherited by
  fork and kept by exec. Both userspace modes read it from the host signal
  frame through the stub's handler.
- Signal frames: native arm64 layout, `struct rt_sigframe {siginfo,
  ucontext}` 16-byte aligned below a frame record `{x29, x30}`;
  `fault_address` is the last fault's address, and `__reserved` holds
  `fpsimd_context`, an `esr_context` when the last fault's ESR is not 0,
  and the terminator. No SVE/SME/TPIDR2/FPMR/POE/GCS records.
  `rt_sigreturn` accepts FPSIMD and ESR records only and EL0t `pstate`.
- Signal trampoline: no vDSO. Every process maps `[sigpage]` at
  `TASK_SIZE - 4096` holding `nop; mov x8, #139; svc #0`; handlers without
  `SA_RESTORER` return to its second instruction. `AT_SYSINFO_EHDR` is not
  set; `AT_MINSIGSTKSZ` is.
- Address space: 4 KiB pages, 39-bit user space (`TASK_SIZE` =
  `1 << 39`; the freestanding kernel's ends at its host's window, at most
  there: The freestanding image), top-down mmap with randomisation, PIE
  base `2/3 TASK_SIZE`.
- CPU identity: `AT_HWCAP` = `CONFIG_UML_ARM64_ELF_HWCAP` (default
  `0x32bfff`, the project CPU profile) and `AT_HWCAP2` =
  `CONFIG_UML_ARM64_ELF_HWCAP2` (default 0), exactly in engine mode (with
  `CONFIG_UML_ENGINE` the build asserts they and `CONFIG_UML_ARM64_MIDR`
  are the engine's profile), each limited to the host's in the ptrace and
  seccomp modes; `/proc/cpuinfo` in the native format with
  `CONFIG_UML_ARM64_MIDR` (default `0x000f0010`); `uname -m` is `aarch64`.
- Execute permission (`CONFIG_UML_PAGE_NX`, selected by arm64): present
  user PTEs of mappings without `VM_EXEC` carry `_PAGE_NX` (bit 9);
  `pte_exec()` is false for them, so neither the engine nor a host mapping
  executes them. An instruction fetch needs a `VM_EXEC` mapping
  (`SEGV_ACCERR` otherwise) and faults with `FAULT_FLAG_INSTRUCTION`.
- Guest ptrace: the regsets `NT_PRSTATUS`, `NT_PRFPREG`, `NT_ARM_TLS` and
  `NT_ARM_SYSTEM_CALL`; syscall stops show their direction in `x7` (0 at
  entry, 1 at exit) and discard a tracer's write to it, as natively.
- Host side (ptrace mode): registers through `PTRACE_GETREGSET`/`SETREGSET`
  (`NT_PRSTATUS`, `NT_PRFPREG`, `NT_ARM_TLS`, `NT_ARM_SYSTEM_CALL`). An arm64
  host reports `x7` as 0 at a syscall stop, so after each one the tracee
  runs to a BRK in the stub page and `x7` is read there; the host's syscall
  number is set to -1 first, so the host's restart handling cannot move
  `pc` into the stub, and the stop must be at that BRK. A host SIGSEGV,
  SIGBUS or SIGILL is passed to the stub's handler, which reports FAR and
  ESR. The stub disables the process's pointer-authentication keys (each
  mm is its own host process with its own keys), so HINT-space PAC
  instructions are NOPs; PAC is not advertised.
- Host side (seccomp mode): SECCOMP_RET_TRAP gives the SIGSYS frame `x0` =
  the first argument, and the host's restart handling rewrites `x0` or `pc`
  when its low 32 bits are an -ERESTART* code (-512, -513, -514, -516). The
  filter then returns `x0` in its 16 data bits (the code, and the upper half
  for 0..0xffe or 0xfff for every upper half from 0xfff up), and the kernel
  restores `x0` and `pc` (`STUB_SECCOMP_TRAP`, `um_seccomp_sigsys_fixup`).
- Stub data area: 4 pages (`CONFIG_UML_STUB_DATA_PAGES`), because a host
  signal frame is about 4.7 KiB.
- The kernel is built with `-ffixed-x18`, frame pointers (`UML_ARM64`
  selects `ARCH_WANT_FRAME_POINTERS`), `-mbranch-protection=none` and
  `-mno-outline-atomics`.
- The CPU profile values appear in `common.fragment`, the Kconfig defaults,
  `cpuinfo.c` (feature names; a configured bit without a name fails the
  build) and `tests/init.sh`; `check-cpu-profile.py` compares them with
  `engine/include/van/cpu_profile.h`.

## Userspace on the engine (`umlmode=engine`)

`umlmode=ptrace|seccomp|engine` selects the mode and overrides `seccomp=`;
a kernel with `CONFIG_UML_ENGINE` runs the engine unless `seccomp=` is
given. Generic code (`arch/um/`) owns the mode switch, the mm hooks, the
TLB-sync ranges and the signal deferral; `arch/arm64/um/engine.c` (kernel
side) and `arch/arm64/um/os-Linux/engine-host.c` (host side, the only
object that includes `van/engine.h`) the backend. The interface between
them is `arch/um/include/shared/um_engine.h`.

- One engine and one vCPU per Linux-host kernel (uniprocessor); the
  freestanding kernel's host has an engine state per vCPU (SMP of the
  freestanding kernel). One engine address space per mm, made by
  `init_new_context()` (also for a forked mm, which starts with no
  translations) and destroyed by `destroy_context()`. No host child
  process exists.
- `userspace()`: with signals disabled, sync the TLB of `current->mm`, run
  `van_run()` on the task's registers in place (budget 2^20 instructions,
  `van_run_step()` when `TIF_SINGLESTEP`), enable signals (pending ones run
  then), handle the exit, `interrupt_end()`. Exits: SVC ->
  `handle_syscall()`; page fault -> `segv()` with the untagged FAR and the
  engine's ESR (outside the user address space a level 0 translation fault
  with only EC, IL, CM and WnR kept, as natively); undefined -> `SIGILL`
  `ILL_ILLOPC` at pc, last fault 0/0 (logged once when the form is valid
  but unimplemented); BRK -> `SIGTRAP` `TRAP_BRKPT`, last fault kept;
  alignment of an ordered access -> `SIGBUS` `BUS_ADRALN`, last fault
  {address, ESR} (outside the user address space the ESR as for a page
  fault there); SP and PC alignment -> `SIGBUS` `BUS_ADRALN` at SP or pc,
  last fault {0, ESR}; a completed single step -> `SIGTRAP` `TRAP_TRACE`;
  IRQ and budget -> nothing (signals and the scheduler ran).
- Page provider (`um_engine_translate`, on the vCPU's thread inside
  `van_run`, with signals disabled; no sleeping, no locks; with SMP an
  update that lost a race to another vCPU is tried again): a present,
  user, readable PTE maps to its physmem frame (host address
  `uml_to_virt(phys)`), readable, writable only when writable and dirty,
  executable unless `_PAGE_NX`. It sets the accessed bit, and the dirty bit
  for a write it allows, with a compare-and-exchange of the PTE (a PTE
  that changed meanwhile fails the walk, and the access faults and is
  tried again), as a hardware walker with access-flag and dirty-state
  management (UML's ptrace modes emulate both with host protections
  instead). A present PTE whose frame is not RAM (a PFN mapping
  of device memory) maps the runtime's device memory with
  `CONFIG_UML_VAN_HOST` (see Devices of the host runtime); without a
  block there, or without the runtime, it is refused and its fault becomes
  `SIGBUS` `BUS_ADRERR`.
- TLB: `um_tlb_sync()` of a user mm collects the ranges whose PTEs changed
  (at most 8 runs, merged beyond) and calls `van_aspace_flush_tlb()` for
  them before the next run: TLB entries go, translations stay and are
  checked against `translate(EXEC)` before reuse, so a remap to another
  frame or a lost execute permission drops them. The SMP kernel flushes
  at once instead, on every vCPU (SMP of the freestanding kernel).
- Code identity is the frame: a bitmap marks the frames code was
  translated from; `arch_free_page()` (frame freed), `flush_dcache_page()`
  and `flush_dcache_folio()` (the kernel wrote a page cache page:
  `write(2)`, the zeroed tail of a truncated or hole-punched page, ...) and
  `flush_icache_user_page()` (a debugger's write) call
  `van_engine_invalidate_code()` for marked frames.
- Host signals: while the thread is in the engine the kernel's signals are
  disabled, so `SIGIO`, `SIGCHLD`, `SIGALRM` and `SIGWINCH` are recorded in
  UML's pending bits and `os_engine_kick()` (`van_cpu_post`,
  async-signal-safe) makes the engine exit at its next block boundary; a
  signal recorded just before the run posts the bit at entry. No kernel
  code runs on top of the engine. Preemption comes from the kick; the
  budget only bounds a run. A `SIGALRM` recorded while the engine ran
  guest code is handled as a tick of user mode (`is_user`), so the time
  counts as user time and `ITIMER_VIRTUAL` runs; the ptrace and seccomp
  modes count every tick as system time (generic UML).
- The engine runs on a host stack of its own (512 KiB and a 64 KiB guard),
  not on the task's 16 KiB kernel stack. Its allocations (operator new,
  `aligned_alloc`, `free`) use the C library's allocator, never the
  kernel's `malloc` wrappers; the throw helpers and static-initialisation
  guards it needs are defined in `cxx-host.c` (aborts and an atomic
  guard), which keeps the C++ exception and locale runtime out of the link.
- FP/SIMD and TLS: the guest's V registers, FPCR, FPSR and `tpidr_el0` live
  in the task's register set; the engine installs the guest FPCR/FPSR only
  inside `van_run`, so kernel code and host TLS never see guest state.
- Not used in this mode: the stub, `PTRACE_GETREGSET`, the x7 syscall-stop
  fixup and the disabled pointer-authentication keys (HINT-space PAC
  instructions are NOPs in the engine).

## Contracts of the Android features

- Binder: `CONFIG_ANDROID_BINDERFS`; binderfs mounts get the devices of
  `binder.devices` (`binder,hwbinder,vndbinder`). The boot parameter
  `binder.misc_devices=1` (default `CONFIG_ANDROID_BINDER_MISC_DEVICES`,
  off) also registers them as the misc devices `/dev/binder`,
  `/dev/hwbinder` and `/dev/vndbinder`, for Android 9 and 10, which do not
  mount binderfs; a misc device is a context of its own, separate from the
  binderfs device of the same name. Android 9 and 10 (API 28, 29) need
  it; later releases mount binderfs and link `/dev/binder` to it, so they
  must boot without it. A oneway transaction that reaches a frozen process
  gives its sender `BR_TRANSACTION_PENDING_FROZEN` (Linux 6.7 on); the
  read-only parameter `binder.pending_frozen=0` (default 1) gives
  `BR_TRANSACTION_COMPLETE` instead, as earlier kernels did, for Android
  13 (API 33), whose libbinder does not know the newer return and fails
  the call ("BAD COMMAND"), which ends system_server once its cached app
  freezer froze an app the framework then calls oneway (the images
  library's profile of 33 passes it; 14 and later handle the return).
- ashmem: the misc device `ashmem` with the ioctl ABI of the Android common
  kernel (`drivers/staging/android/uapi/ashmem.h`); ueventd copies it to
  `/dev/ashmem<boot_id>`.
- BPF: `CONFIG_BPF_JIT_FACADE` (selected by the subarchitecture with
  `HAVE_EBPF_JIT`): `BPF_JIT` and the sysctls `net.core.bpf_jit_enable`,
  `bpf_jit_kallsyms` and `bpf_jit_harden` exist, every program runs on the
  interpreter, and `BPF_OBJ_GET_INFO_BY_FD` reports the size of the
  translated instructions as `jited_prog_len` (and as the only
  `jited_func_lens` entry) and copies no image (`jited_prog_insns` 0).
  Callbacks (`bpf_loop`, `bpf_for_each_map_elem`, timers, ...) run on the
  interpreter through one of 256 compiled-in trampolines, which the
  verifier assigns per callback subprogram and a freed program returns
  (`ENOSPC` while all are taken). Programs that need a JIT do not load:
  kfunc calls, trampolines and struct_ops (`ENOTSUPP`).
  `BPF_JIT_ALWAYS_ON` cannot be combined with the facade.
- cpusets (`CPUSETS`, `CPUSETS_V1`; the series drops their SMP
  dependency): the v1 `cpuset` filesystem and the v2 controller, every
  cpuset holding CPU 0 and memory node 0. Android 17's init mounts the v1
  hierarchy at `/dev/cpuset` from `cgroups.json` and stops the boot without
  it; UCLAMP stays absent, so the `cpu.uclamp.*` attributes of
  `task_profiles.json` do not exist and the profiles that write them fail
  without effect. A writer with `CAP_SYS_NICE` on the open file may move
  any task between cgroup v1 cgroups, as in the Android common kernel
  (system_server moves app threads between the cpuset cgroups).
- Tracepoint programs (`PERF_EVENTS`, `FTRACE`, `BPF_EVENTS`): UML has perf
  events without a PMU (software and tracepoint events) and the series lets
  `BPF_EVENTS` build on UML with tracing alone, so
  `BPF_PROG_TYPE_TRACEPOINT` programs load and attach to tracepoints: API
  37's bpfloader pins the gpuMem and gpuWork maps, which system_server
  reads (a missing gpuMem map aborts it).
- SELinux `memfd_class` (backported from Linux 6.19): `memfd_create()`
  labels the file with its task's context in class `memfd_file` when the
  policy has the capability. API 37's libcutils uses memfd only when
  `/sys/fs/selinux/policy_capabilities/memfd_class` is 1, and its policy no
  longer lets system_server and others open the ashmem device.
- irq_work: UML has no self-interrupt, so a raised irq_work runs before
  the current task returns to userspace (and at the next tick otherwise);
  the BPF memory allocator refills its caches there, which a burst of
  updates of a hash map without preallocation needs (system_server's fill
  of netd's uid permission map got `ENOMEM` from the tick-only refill).
- Module sink (`CONFIG_VAN_MODULE_SINK`, android.fragment): `init_module`
  copies the image and `finit_module` reads the file with the checks and
  security hooks of a real load (capability, flags, a readable regular
  file that is not empty, an image at least as large as an ELF header),
  then both return `EEXIST` and load nothing; `delete_module` returns `EBUSY`; `/proc/modules` is
  empty. Each request is logged (rate limited).
- Tagged addresses (`CONFIG_UML_ARM64_TAGGED_ADDR_ABI`, default y):
  `PR_SET_TAGGED_ADDR_CTRL`/`PR_GET_TAGGED_ADDR_CTRL` with
  `PR_TAGGED_ADDR_ENABLE` (MTE bits are `EINVAL`), the
  `abi.tagged_addr_disabled` sysctl, per-thread state inherited by clone
  and fork and cleared by exec; `access_ok()` untags for an enabled thread
  or a kernel thread; the uaccess page walk ignores the tag; the generic mm
  calls untag as on arm64 (brk, mmap and the mremap target do not); the
  fault address used for the mm lookup, `si_addr` and `fault_address` are
  `untagged_addr(FAR)` (bits 63:56 cleared when bit 55 is clear). In engine
  mode the engine ignores the top byte of every data and instruction
  address (TBI; branch targets take the sign extension of bit 55) and
  reports FAR with its tag, which `engine.c` untags the same way; the
  ptrace and seccomp modes get FAR untagged from the host.
- Compat mmap randomization: the subarchitecture selects
  `HAVE_ARCH_MMAP_RND_COMPAT_BITS` (range 11 to 16, arm64's for 4 KiB
  pages), so `vm.mmap_rnd_compat_bits` exists beside `vm.mmap_rnd_bits`:
  Android 9 to 13's init (`SetMmapRndBits`) writes 16 into it and reboots
  when it is missing. No compat (AArch32) task runs, so the value is only
  stored.
- The goldfish pipe's misc device: `/dev/goldfish_pipe_dprctd`, which
  Android 14 and later open; the read-only parameter
  `goldfish_pipe_dprctd.device_name=<name>` registers it as `/dev/<name>`
  instead (the images library passes `goldfish_pipe` for Android 9 to 13,
  whose `libqemupipe` opens `/dev/goldfish_pipe`: the profile's
  `transport.pipe_device`, images/README.md).
- xt_quota2 (from the Android common kernel, `NETFILTER_XT_MATCH_QUOTA2`
  with `_LOG`): the iptables `quota2` match of netd's bandwidth alerts and
  quotas, its counters in `/proc/net/xt_quota/<name>`; Android 13's netd
  sets its global alert with it, which fails without it and ends
  system_server.
- fs-verity built-in signatures (`FS_VERITY_BUILTIN_SIGNATURES`, which
  selects the system data verification: asymmetric keys, X.509, PKCS#7,
  RSA): the `.fs-verity` keyring, where Android 13's odsign adds its key
  with `fsverity_init` (without it odsign ends at once and odrefresh does
  not check the boot artifacts), and `fs.verity.require_signatures`, 0
  at boot. Every level gets it, and the Android images use it as on a
  stock kernel: 13's and 14's init loads the verified keys early
  (`fsverity_init --load-verified-keys`) and locks the keyring after
  odsign (`--lock`); 13's lock also sets `require_signatures` to 1, so
  from then on a file with fs-verity but without a built-in signature
  does not open there, while 14's leaves it 0; 15's loads the keys only
  (`require_signatures` stays 0); 16 and 17 run neither (without the
  option 13's, 14's and 15's `fsverity_init` failed). The Android boot test checks the value on
  each level whose image has `su`.
- The release: `uname -r` is the version (`6.18.64`); the early parameter
  `uts_release_suffix=<suffix>` appends `<suffix>` to the release that
  `uname()` and `/proc/sys/kernel/osrelease` report (the banner and the
  modules' version magic keep it plain). The images library's profiles of
  Android 13 and 14 pass `-mainline`: their libvintf skips the kernel
  requirements of a mainline kernel, which list no 6.18 (without it
  system_server shows its "internal problem with your device" dialog at
  every boot). The common steps' `uname` check requires the suffix of the
  command line, or none.
- Device mapper (android.fragment): `default-key` (blk-crypto with the
  crypto API fallback, `aes-xts-plain64` and Adiantum, 512 or 4096-byte
  sectors with `iv_large_sectors`), `bow` (`/sys/block/dm-N/bow/state`
  0 trim, 1 checkpoint, 2 committed; `free`), `user`
  (`/dev/dm-user/<name>`, `<uapi/linux/dm-user.h>`).

## Limitations

- ptrace and seccomp modes: userspace runs natively on the host CPU, so
  instructions the profile does not advertise (SVE, for example) still
  execute, and `MRS` of ID registers and `MIDR_EL1` returns the host's
  values, not the profile's. The engine mode has neither limitation.
- Device memory of the host runtime: host memory without a file (a
  renderer's, `add_external()`) cannot be mapped in the ptrace and seccomp
  modes (it maps the fault backing there: `SIGBUS`). A block the runtime unmaps from a thread other than the kernel's
  while userspace runs stays mapped until that userspace next enters the
  kernel. The board suite does not show that goldfish_sync's held-interrupt
  path ran (the runtime's model paces commands to the driver's array).
- The Linux-host engine mode: `engine-host.c`, `van-host.c`, `cxx-host.c`
  and the bundle (`van-bundle.o`) use the C library, `libstdc++.a`,
  ELF-only assembly directives and the kernel's `malloc` wrapping, and the
  host side calls `um_engine_translate()` and `os_signals_pending()` by
  name. The freestanding image has none of them (the engine, its stack, its
  allocator and the device runtime are its host's, behind the bridge
  table).
- The freestanding image: interrupts are polled, so kernel code that waits
  for one in a loop without `cpu_relax()`, `cond_resched()` or enabling
  interrupts waits forever (none is known after the delay-loop
  calibration and the polling at voluntary preemption points; the host's
  stall watchdog, `runtime/README.md`, reports one with the vCPU's kernel
  frames); kernel
  accesses to `vmap()`/`vm_map_ram()` mappings of scattered pages are
  emulated one by one (correct, slow; a hot user would need a contiguous
  allocation), and so are accesses to a `vmap()` of files-area pages
  (the host maps no view of a file in the virtual area); the bridge runs
  on Linux and Darwin hosts.
- The Linux-host engine mode is uniprocessor: one engine context (vCPU,
  selected address space, stack, pending-signal deferral, TLB-sync
  ranges) and a TLB sync at user entry; only the freestanding kernel is
  SMP.
- Single-stepping on from the pseudo-step at the exit of a stepped system
  call: native arm64 stops once more at the same pc (`TRAP_TRACE`, the
  hardware step of the SVC completing); this kernel runs the next
  instruction.
- Tagged-address ABI: no `NT_ARM_TAGGED_ADDR_CTRL` regset, and a handler
  with `SA_EXPOSE_TAGBITS` gets no tag bits in `si_addr` (native arm64
  gives them).
- BPF: no JIT, so programs that call kfuncs or mix tail calls with
  BPF-to-BPF calls do not load (none of the API 37 tethering objects
  does); programs that need kernel BTF (`DEBUG_INFO_BTF`: API 37's
  `timeInState.bpf`), kprobes, uprobes or ACK's `FUSE_BPF` do not load;
  perf events have no PMU. The android suite
  loads netbpfload's objects with its own loader, not netbpfload itself
  (no pinning, bpffs or SELinux).
- Not ported (ACK only): FUSE_BPF, INCREMENTAL_FS, UID_SYS_STATS and
  CPU_FREQ_TIMES.
- Device mapper coverage: dm-user has a smoke test only (no snapuserd),
  dm-bow no restore path, dm-default-key raw keys only (`wrappedkey_v0`
  cannot work with the software fallback).
- Seccomp mode: a first argument whose low half is an -ERESTART* code and
  whose upper half is between 0xfff and 0xfffffffe reaches the kernel with
  the upper half 0xffffffff. No syscall can tell the two apart (an int
  argument ignores the upper half, an address argument is invalid either
  way), but a guest tracer or seccomp filter sees the changed value.
- Not tested: core dumps. `PTRACE_SINGLESTEP` is tested in engine and
  ptrace mode and unsupported in seccomp mode.
- The Linux-host builds (UML 6.18's own SMP is absent, Linux 6.19's not
  ported) are uniprocessor.

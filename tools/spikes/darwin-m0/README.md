# Spike M0: Darwin host facts for the freestanding kernel (P1, P2)

Experiments that decide how the kernel image is packaged and run on Darwin,
how the per-process window and guest RAM are mapped, which host operations
need 16 KiB granularity, how kernel-mode faults are handled in process, and
what the platform register costs. The results feed `docs/architecture.md`
(Darwin host) and `kernel/README.md`; this directory keeps the probes so the
facts can be measured again (on a new macOS or iOS, on an iPhone).

## Layout

| Path | Contents |
|---|---|
| `kimage/` | a stand-in kernel image, built like the kernel (gcc, GNU ld, `-ffreestanding -ffixed-x18`, frame pointers): a fixed-address `ET_EXEC` and a PIE whose only dynamic relocations are `R_AARCH64_RELATIVE` in writable segments; `build.sh` builds and checks both on the aarch64 Linux build server |
| `host/` | the Darwin probes (`m0 <probe>`), the ELF loader into a window (`m0_elf.c`), the large-section probe (`m0_bigtext.c`), the engine probe (`m0_engine.c`) |
| `ios/` | the probes as iOS apps (xcodegen): `M0Spike` without entitlements (with the 16, 256 and 1024 MiB sections as embedded frameworks), `M0SpikeEVA` with extended-virtual-addressing, `M0SpikeMem` with increased-memory-limit, `M0SpikeFull` with both; each embeds the stand-in images as `M0KImage.framework`; `build.sh` builds, installs, runs and collects them |
| `host/m0_mem.c` | the `mem` probe: RAM committed in memory entries with one or two views until the system ends the process |
| `host/m0_files.c` | the `files` probe: a read-only disk file mapped as the kernel's host maps the files area (K4), every page read; footprint and limit |
| `linux-checks.sh` | the platform-register probe and the code-generation check on the build server |
| `check_x18_codegen.py` | which compiler configurations allocate the platform register |

## Run

```sh
# Linux build server: the images, and the Linux half of the register question
VAN_DGX_SRC=spike-m0-src tools/dev/dgx --sync \
  'tools/spikes/darwin-m0/kimage/build.sh --out ../spike-m0-work/kimage --link-base 0x10000000000'
VAN_DGX_SRC=spike-m0-src tools/dev/dgx --sync \
  'tools/spikes/darwin-m0/linux-checks.sh --out ../spike-m0-work/linux'
# copy kimage-fixed.elf and kimage-pie.elf to <dir> on the Mac, then:
cmake -S tools/spikes/darwin-m0 -B .build/spike-m0 -G Ninja \
  -DCMAKE_BUILD_TYPE=Release -DM0_KIMAGE_DIR=<dir> -DM0_BIG_MIB="16;256"
cmake --build .build/spike-m0 && ctest --test-dir .build/spike-m0
# iPhone (needs a team in app/Config/Signing.local.xcconfig and a connected,
# unlocked device; tools/dev/ios-device picks it)
tools/spikes/darwin-m0/ios/build.sh --kimage-dir <dir> --out .build/spike-m0-ios --run \
  [--apps 'M0Spike M0SpikeFull'] [--plan 'all mem1 mem2 files controls blocked detached'] \
  [--no-get-task-allow] [--big-mib '16 256 1024']
```

`--no-get-task-allow` signs each app again after the build with the same
certificate and its entitlements less `get-task-allow` (development signing
takes it from the profile), as a distribution build is signed: the process
cannot be debugged. `--big-mib` picks the large sections `M0Spike` embeds
(the app reports the others as skipped); the 1024 MiB one needs about 5 GB
of free disk to build.

On the iPhone each step of the plan is one launch of the app (`all`: every
probe that cannot end the process; `mem1`, `mem2`: `m0 mem` with one and
two views until jetsam; `files`: `m0 files`, a 4 GiB read-only file mapped
as the host's files area and read twice; `controls`: `image --controls`, which ends in a
kill; `blocked`: `faults --blocked`; `detached`: `faults` launched without
`--console`); the app writes `Documents/<step>.log` (the `mem` and `files` steps also
`<step>.sync.log` with `fsync` after each step) and `build.sh` copies
`Documents` to `<out>/results/<app>/`. The app is uninstalled before it is
installed, so its data container starts empty (Documents survives a
reinstall), and the copy (`tools/dev/ios-device pull-logs`) lists each
step's log as fresh, missing or stale in `logs.txt` and sets aside in
`stale/` what the run did not write; a missing or stale log makes
`build.sh` exit 1.

`m0 image --cs-enforce` turns on, for its own process, the page-level
code-signing enforcement that every iOS process has (`csops`
`CS_OPS_SET_STATUS` with `CS_ENFORCEMENT | CS_HARD | CS_KILL`); with
`--controls` it then checks that anonymous and unsigned file pages made
executable kill a child process, while the alias of the signed section runs
the image. Each probe prints `m0.<probe>.<key>=<value>`; `check.*` lines are
requirements, the rest are measurements.

## Results (macOS 26 on an M2 Max; Linux 6.17 aarch64 with gcc 13 and clang 18)

The iPhone's results follow in their own section (Results on an iPhone).

Packaging:

- The kernel ELF in a 16 KiB-aligned `__TEXT` section (of the executable or of
  a dylib) runs in place: `vm_remap(copy=FALSE)` of its executable segment to
  the window keeps `r-x`, shares the section's VM object, and its pages stay
  code-signing validated and untainted. Under iOS-style enforcement the image
  runs from the alias while new executable memory (anonymous or an unsigned
  file) kills the process. Fixed-address (`ET_EXEC`) and PIE images both work;
  with the hardened runtime, `hard` and `kill` too.
- A dylib's `__TEXT` maps with maximum protection `rwx`: the loader lowers the
  alias's maximum to `r-x`. A writable alias of the text cannot be made.
- The section may be large: 16, 256 and 1024 MiB in a dylib that holds only it,
  or in an own `r-x` segment of the executable, alias and execute at the last
  page. In the executable's `__TEXT` beside code, more than 128 MiB does not
  link (branch islands).
- Costs: reservation 1.5-6 us, alias 7 us, RAM entry 3 us, copying the data
  segments 25-210 us, relocations 0.2 us for 4 entries; the first touch of
  each 16 KiB text page costs 20-60 us (page-in and hash check), the text adds
  no footprint.
- A fixed link address below 1 TiB is not reliable on macOS 26: the
  allocator reserves ranges at `0x6_f400_0000` (12 GiB), `0x9_f540_0000`
  (12 GiB), `0xf_c000_0000` (1 GiB), `0x10_0000_0000` (384 GiB), which vary
  per run; `0x100_0000_0000` (1 TiB) and above was free. A PIE placed in a
  window anywhere needs no address.
- AAPCS64 code calling Darwin code: an 8-bit argument with dirty upper bits is
  used unextended by the Darwin callee (index `0x1ff` instead of `0xff`), and a
  variadic call returns garbage; code that allocates the platform register
  computes wrong results while Darwin interrupts it.

Window and RAM:

- macOS: the task's range ends at `0x7fff_fe00_0000`; 130623 GiB can be
  reserved in one piece; a 64 GiB RAM memory entry (`MAP_MEM_NAMED_CREATE`) is
  created and mapped in microseconds and costs nothing until touched.
- `phys_footprint` charges every mapping of a page: reading all of RAM through
  a second view of the entry adds the same amount again (also for a view made
  with `vm_remap` of anonymous memory). A `MAP_SHARED` file is not charged.
- `MADV_DONTNEED` and `MADV_FREE` on entry memory lower nothing;
  `MADV_FREE_REUSABLE` lowers the charge of every view and keeps the contents
  until the pages are reclaimed (not zeroed).
- Mapping, unmapping (back to the reservation) and remapping one 16 KiB page in
  the window cost 0.9, 0.7 and 1.0 us. No other allocation lands in the window.

16 KiB host pages:

- `mprotect`, `mmap(MAP_FIXED)` and `munmap` at a 4 KiB offset fail with
  `EINVAL`; `mprotect` of the first 4 KiB of a host page changes all 16 KiB;
  `vm_allocate(VM_FLAGS_FIXED)` at a 4 KiB offset silently maps the whole
  host page; `vm_map` of an entry at a 4 KiB offset fails; `vm_remap` of one
  4 KiB guest frame silently maps the 16 KiB page that holds it (frame 1 at
  the target instead of frame 3).
- Four guest frames that are consecutive from a 16 KiB-aligned offset of one
  entry map as one host page; any other four cannot be one mapping.
- The engine runs 4 KiB guest pages backed by frames at any 4 KiB offset and
  in any order, with a page-crossing load (`m0_engine`).

Faults:

- A load from a reserved (`PROT_NONE`) page raises `SIGBUS` (`si_code` 1),
  from an unmapped hole `SIGSEGV` (`si_code` 2); the signal frame has FAR and
  ESR (`0x92000007`). Resuming at a modified pc (exception-table fixup) costs
  2.2 us per fault, emulating the load 2.2 us, mapping the page and retrying
  4.6 us with the unmap; a Mach exception handler thread
  (`EXCEPTION_STATE | MACH_EXCEPTION_CODES`) takes 6.3 us and gets precedence
  over the signal. A thread with `SIGSEGV` blocked hangs on the fault.

Platform register:

- Darwin sets it to zero on every system call, yield and signal delivery, and
  about once per millisecond in a busy loop; Linux preserves it in all of these.
- gcc 13, clang 18 and Apple clang for an ELF target allocate it unless given
  `-ffixed-x18`; Apple clang for Darwin and iOS never does. The B1 kernel
  build has no instruction that names it.

## Results on an iPhone (iPhone 17 Pro Max, iOS 27.2; Xcode 26.1, iOS 26.1 SDK)

`M0Spike` (no entitlements), signed with a development team (Automatic
signing), passes `codesign --verify --deep --strict`, installs with
`devicectl` and runs every plan step. The steps `all`, `controls`,
`blocked` and `detached` ran four times on the same iPhone, two of them
with the 1024 MiB section (`--big-mib '16 256'` for the others), `mem1`
and `mem2` three times; one run of each was signed without
get-task-allow (`--no-get-task-allow`). Every qualitative result below
held in every run; a time is the range of the runs' values (one value
per run, image and section). Everything in this section is of
`M0Spike`, without the kernel entitlements; the entitled apps follow in
With the kernel entitlements. The process's code-signing flags are `0x22003305` (valid, get-task-allow,
`CS_HARD`, `CS_KILL`, `CS_ENFORCEMENT`; not debugged), or `0x22003301`
signed without get-task-allow, for launches with and without
`--console`; launches from the home screen and distribution-signed
exports were not made.

Packaging (iOS code signing and TXM, no debugger):

- The stand-in image in a 16 KiB-aligned `__TEXT` section of the
  executable and of an embedded framework runs from a `vm_remap(copy=FALSE)`
  alias in a window: `r-x`, the section's VM object shared, the executed
  pages `cs-validated` and not tainted, the alias cannot be made writable
  (protection failure). In the framework the section maps with maximum
  `rwx`, the loader lowers the alias to `r-x`. Only the PIE image runs: the
  fixed image's link address (1 TiB) is outside the task's address space.
- 16, 256 and 1024 MiB sections, each the only content of an embedded
  framework: aliased in 3.8-6.8 us, the last page called through the alias
  in 40-84 us (first touch) and returning the right value, every page
  touched at 23-47 us per 16 KiB page (the 16 MiB section the slowest,
  42-47 us), no footprint. The page query reports
  these pages `present external` without the `cs-validated` bit (the stand-in
  image's pages report it); they execute all the same.
- Costs of the stand-in image (the fixed and the PIE image, every run):
  reservation 1.2-3.0 us, alias 8.4-14.3 us, RAM entry 2.3-4.1 us, copying
  the data segments 0.19-0.33 ms (once 1.05 ms), the first touch of each
  text page 22-30 us.
- Negative controls (in the app, no fork): a `copy=TRUE` alias of the signed
  text runs (its pages `cs-validated`) and cannot be made writable;
  `mmap(PROT_EXEC)` of an unsigned file fails with `EPERM`; anonymous memory
  made `r-x` with `mprotect` is allowed, executing it kills the process
  (`SIGKILL`).
- AAPCS64 code calling Darwin code: as on macOS (an 8-bit index with dirty
  upper bits is used unextended, a variadic call returns garbage), and code
  that allocates the platform register computes wrong results.

Window and RAM:

- The task's range is `0x1_0000_0000..0x71_8000_0000` (449 GiB), below
  2^39: nothing can be reserved at or above 2^39 (`no space available`).
  The largest reservation anywhere is 6 GiB, from `0x70_0000_0000` to the
  end; 16 GiB at fixed bases below 1 TiB find no space, at and above 1 TiB
  the address is invalid. Occupied: the shared region (`0x1_8000_0000`,
  about 56 GiB in four submaps) and system reservations at
  `0xf_c000_0000` (1 GiB) and `0x10_0000_0000` (384 GiB), as on macOS.
- RAM entries of 1 and 2 GiB are created and mapped in 2-3 and 1-2 us (2
  GiB is the largest that fits the 3 GiB probe window); a second and a
  read-only view are coherent.
- Jetsam: at launch `os_proc_available_memory()` and `TASK_VM_INFO`
  `limit_bytes_remaining` both report 3369 MiB with a footprint of 6 MiB
  (a limit of about 3375 MiB) and fall together as RAM is committed. With
  one view the process is killed (`SIGKILL`) after 3328 MiB committed
  (footprint 3341 MiB, 34 MiB remaining); with a second view that reads
  every page, after 1664 MiB (footprint 3341 MiB), in all three runs:
  every view that touched a page is charged for it, as on macOS.
- Discard: `MADV_DONTNEED` and `MADV_FREE` lower nothing; `MADV_FREE_REUSABLE`
  on one view lowers the charge of all three views (192 MiB for 64 MiB) and
  keeps the contents. Anonymous memory shared by `vm_remap` is charged
  again for the second view; a `MAP_SHARED` file is not charged.
- 16 KiB mappings in the window: map 0.72-0.79 us, unmap 0.60-0.66 us,
  remap 0.74-0.80 us; no other allocation lands in the window.

16 KiB host pages: exactly as on macOS (the page size is 16 KiB; `mprotect`,
`mmap(MAP_FIXED)` and `munmap` at a 4 KiB offset fail with `EINVAL`;
`mprotect` of the first 4 KiB changes the whole host page;
`vm_allocate(VM_FLAGS_FIXED)` at a 4 KiB offset maps the whole host page;
`vm_map` of an entry at a 4 KiB offset fails; `vm_remap` of one 4 KiB frame
maps the 16 KiB page that holds it; the four-frame grouping rule holds).

Faults (launched by `devicectl`, with and without `--console`; not
debugged):

- A load from a reserved page raises `SIGBUS` (`si_code` 1), from a hole
  `SIGSEGV` (`si_code` 2); the frame has FAR and ESR `0x92000007`. Per
  fault, launched with `--console` and (in parentheses) without: resuming
  at a modified pc 0.81-0.86 us (1.43-1.45 us), emulating the load
  0.81-0.86 us (1.38-1.40 us), mapping the page and retrying with the
  unmap 2.9-3.2 us (3.4-3.5 us); a Mach exception handler thread gets
  precedence over the signal and takes 3.9-4.0 us (3.9-4.0 us). A thread
  with `SIGSEGV` and `SIGBUS` blocked hangs on the fault.

Platform register: Darwin sets it to zero on every system call (3,000,000
of 3,000,000 in each run), yield and signal delivery, and in a busy loop
at a rate that varies widely between runs: 1.7-6.3 times per ms on one
thread (135 changes in 79 ms, 993 in 158 ms, 534 in 107 ms, 135 in 78
ms), 0.54-2.6 times per ms while 12 other threads spin (75 in 140 ms, 372
in 191 ms, 462 in 178 ms, 81 in 110 ms).

### With the kernel entitlements

`M0SpikeEVA` (`com.apple.developer.kernel.extended-virtual-addressing`),
`M0SpikeMem` (`com.apple.developer.kernel.increased-memory-limit`) and
`M0SpikeFull` (both), built with Automatic signing for a team whose
profiles carry the two capabilities (`-allowProvisioningUpdates` makes
them for new bundle ids), each signed with exactly its entitlements and
get-task-allow, pass `codesign --verify --deep --strict` and ran the steps
`all`, `mem1` and `mem2` twice each on the same iPhone, `files` once
(`M0SpikeEVA`, `M0SpikeFull`), with `M0Spike` run again between them as
the control (its results as above). Code-signing flags `0x22003305` as
without them. Every result below held in every run; packaging, the
controls, 16 KiB pages, faults and the platform register were as without
the entitlements.

- Address space: either entitlement alone, or both, ends the task's range
  at `0x80_0000_0000` (2^39; `0x1_0000_0000..0x80_0000_0000`, 507 GiB),
  against `0x71_8000_0000` without them; nothing larger. The occupied
  ranges are the same (the shared region from `0x1_8000_0000`, the system
  reservations at `0xf_c000_0000` and `0x10_0000_0000`, which covers up to
  `0x70_0000_0000`), so the largest reservation is the top 64 GiB,
  `0x70_0000_0000..0x80_0000_0000` (6 GiB of it without the entitlements),
  reserved in under 1 us; a search from 2^39 finds no space, 16 GiB at a
  fixed base below 1 TiB no space, at and above 1 TiB the address is
  invalid. A window at or above 2^39 therefore cannot be reserved even
  with the entitlements; on an iPhone the freestanding kernel's window lies
  at `0x70_0000_0000` and its user address space ends there
  (`docs/architecture.md`, Darwin host on iOS).
- RAM entries of 1 to 64 GiB are created and mapped in the 64 GiB probe
  window in 1-4 us; a second and a third view, each read through, add
  their own charge (256 MiB each for 256 MiB); 16 KiB maps, unmaps and
  remaps in the window cost 0.72-0.80, 0.60-0.70 and 0.74-0.84 us.
- Jetsam with increased-memory-limit (`M0SpikeMem`, `M0SpikeFull`): at
  launch `os_proc_available_memory()` and `TASK_VM_INFO`
  `limit_bytes_remaining` both report 6136-6137 MiB with a footprint of
  6-7 MiB (a limit of about 6143 MiB) and fall together as RAM is
  committed. With one view the process is killed (`SIGKILL`) after 6080
  MiB committed (footprint 6094 MiB, 49 MiB remaining); with a second
  view that reads every page, after 3008 MiB (footprint 6030 MiB, 113 MiB
  remaining). Extended-virtual-addressing alone (`M0SpikeEVA`) leaves the
  limit as without entitlements: 3368-3369 MiB at launch, killed after
  3328 and 1664 MiB.
- Read-only files (`files`, K4's files area): a 4 GiB file written in the
  app's temporary directory, opened again read-only, mapped `MAP_SHARED`
  and `PROT_READ` over a reservation (`VM_INHERIT_NONE`) and read a word
  per 16 KiB page twice: the contents right, the footprint and the
  available memory moved by 13 MiB (the probe's write buffer) while
  3.2-3.35 GiB of the file were resident (`mincore`), also in
  `M0SpikeEVA`, whose limit (3369 MiB) is below the file's size; the
  process was not killed. Clean file pages of a shared mapping are not
  charged to the process. Writing the file took 2.0-3.7 s, the two passes
  of reads 10.2-10.3 s.

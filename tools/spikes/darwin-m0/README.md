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
| `ios/` | the probes as an iOS app (xcodegen): `M0Spike` without entitlements, `M0SpikeEVA` with extended-virtual-addressing and increased-memory-limit |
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
# iPhone (needs a team in app/Config/Signing.local.xcconfig and a connected device)
tools/spikes/darwin-m0/ios/build.sh --kimage-dir <dir> --out .build/spike-m0-ios \
  [--device <devicectl id>]
```

`m0 image --cs-enforce` turns on, for its own process, the page-level
code-signing enforcement that every iOS process has (`csops`
`CS_OPS_SET_STATUS` with `CS_ENFORCEMENT | CS_HARD | CS_KILL`); with
`--controls` it then checks that anonymous and unsigned file pages made
executable kill a child process, while the alias of the signed section runs
the image. Each probe prints `m0.<probe>.<key>=<value>`; `check.*` lines are
requirements, the rest are measurements.

## Results (macOS 26 on an M2 Max; Linux 6.17 aarch64 with gcc 13 and clang 18)

Not yet measured on an iPhone: no device was available for the spike. The
iOS apps build (Xcode 26.1, iOS 26.1 SDK); `M0SpikeEVA` runs every probe and
writes `Documents/m0.log`.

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

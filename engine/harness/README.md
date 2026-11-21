# engine/harness: van-user

`van-user` runs real AArch64 Linux programs on the engine before the kernel
exists: a static or dynamic ELF (through its `PT_INTERP`, e.g. Android's
`linker64`) gets a guest address space, an initial stack and a user-mode
system call layer on the host thread that calls `van_run()`. It builds and
runs only on Linux aarch64 hosts with 4 KiB pages (the build server); the
host's system call numbers and structure layouts are the guest's.

## What it owns

| Path | Content |
| --- | --- |
| `src/guest_mem.*` | the guest address space: 39-bit guest VAs backed by host pages at other host addresses, the mmap family, brk, `/proc/self/maps` text, the engine's `van_mmu_ops` |
| `src/paths.*` | guest path resolution under `--sysroot` |
| `src/loader.cc` | ELF loading (program and interpreter), the signal trampoline, the initial stack and auxv |
| `src/syscalls.cc` | the system call layer |
| `src/signals.cc` | dispositions, masks, frames, `rt_sigreturn`, forced faults |
| `src/process.*`, `src/main.cc` | the process object, the run loop, the command line |
| `tools/make_android_sysroot.py` | builds an Android root from an unpacked image (APEX payloads extracted with `debugfs`) |
| `tests/` | unit tests, guest programs, the native-vs-engine comparison script |

## Contracts

### Process image

- ET_EXEC loads at its addresses; an ET_DYN program at `2/3` of the 39-bit
  range (Linux's `ELF_ET_DYN_BASE`), aligned to its largest `p_align`; the
  interpreter where `mmap` would place it. `.bss` beyond the file is zeroed.
  `#!` scripts run their interpreter (up to four levels).
- The stack is one 8 MiB mapping (or the smaller `RLIMIT_STACK`) ending 64 KiB
  below the top of the range. It holds argc, argv, envp and auxv as Linux
  arm64 lays them out, then the strings, `AT_RANDOM`'s 16 bytes and
  "aarch64".
- auxv: `AT_MINSIGSTKSZ` (4720), `AT_HWCAP` and `AT_HWCAP2` from
  `engine/include/van/cpu_profile.h`, `AT_PAGESZ` 4096, `AT_CLKTCK`, `AT_PHDR`,
  `AT_PHENT`, `AT_PHNUM`, `AT_BASE`, `AT_FLAGS` 0, `AT_ENTRY`, the four ids,
  `AT_SECURE` 0, `AT_RANDOM`, `AT_EXECFN`, `AT_PLATFORM`. There is no vDSO and
  no `AT_SYSINFO_EHDR`: glibc and bionic then make the clock system calls
  themselves.
- Signal handlers without `SA_RESTORER` return through a two-instruction
  `rt_sigreturn` trampoline on its own page (the kernel takes it from the
  vDSO).

### Memory

- Guest VA != host VA: every present guest page names its own host page.
  Anonymous memory is host anonymous memory; a file mapping is a host mapping
  of the same file (private or shared), so shared writes reach the file.
  Whole pages past the end of a file have no backing and fault.
- mmap, munmap, mprotect, mremap (move, grow in place, shrink, `MREMAP_FIXED`),
  madvise, msync, mincore, brk and `PR_SET_VMA_ANON_NAME` follow Linux,
  allocating top-down below `stack top - 129 MiB`; `mmap_min_addr` is 64 KiB;
  `PROT_MTE`, `MREMAP_DONTUNMAP` and growing a file mapping with `mremap` are
  refused (`EINVAL`). A file truncated under a live mapping raises a host
  `SIGBUS` that ends van-user instead of a guest signal.
- Every change of a mapping invalidates the engine's TLB entries and
  translations for the range before the host pages go away (`madvise` that
  replaces contents included).
- Every file mapping is declared to the engine (`van_aspace_map_file`) with
  the file id `van::hotset::path_id` of its guest path (FNV-1a 64) and its
  file offset, and undeclared when the range is unmapped or moved, so
  profile entries name the file and offset of their code.

### Profiles

- `--profile-dir DIR` creates the engine with `VAN_ENGINE_F_PROFILE`; each
  process image writes its hot-set file (`engine/README.md`, "Hot-set
  files") as `DIR/<pid>.<n>.hotset` (the first free n) when it exits, dies
  by a signal or execs; the option passes to exec'd images, and a forked
  child starts with zero counts. A file is written as `<name>.tmp` and
  renamed when complete, so a failed write (a full disk) leaves no partial
  hot set. `engine/tools/van_hotset.py merge` merges the files of a run.

### Paths

- Without `--sysroot` the guest sees the host's file system.
- With `--sysroot DIR`, DIR is the guest's `/`. Guest paths are resolved one
  component at a time with symbolic links followed inside DIR (an absolute
  target restarts at DIR; `..` stops there), so an Android tree whose links
  point at `/apex/...` works unchanged. `/proc`, `/sys` and `/dev` are the
  host's, except `/dev/socket` and `/dev/__properties__` (made by Android's
  init), which resolve inside DIR. The working directory is tracked in guest
  terms; `getcwd`, `/proc/self/cwd`, `/proc/self/fd/N` and `/proc/self/exe`
  answer in guest paths. `AF_UNIX` socket paths go through the same
  resolution.
- `/proc/self/{exe,maps,auxv,cmdline,environ}` describe the guest program;
  the rest of `/proc` is the host's view of the van-user process.

### System calls

- File descriptors, process ids and thread ids are the host's. Calls pass
  through to the host with guest pointers translated: buffers become iovecs
  of the guest's host pages (a buffer that becomes inaccessible part way
  gives a short transfer, an inaccessible first byte `EFAULT`), structures
  are copied, paths are resolved as above.
- Served: files and directories (`openat`, `read`/`write` and the vector and
  positional forms, `lseek`, `getdents64`, `fstat`, `newfstatat`, `statx`,
  `faccessat[2]`, `readlinkat`, the `*at` family, xattr reads, `fcntl` with
  locks, `pipe2`, `dup3`, `sendfile`, `splice`, `copy_file_range`,
  `memfd_create`, `eventfd2`, `epoll`, `ppoll`, `pselect6`), the ioctls of
  terminals and any `_IOC`-encoded ioctl whose argument is a flat structure,
  sockets (`socket` through `sendmsg`/`recvmsg` with control data), memory,
  `fork`-like `clone` and `vfork`, `execve`/`execveat`, `wait4`, `waitid`,
  process and user ids, `prlimit64`, `getrusage`, scheduling queries,
  `futex` (on the host address of the guest word), `membarrier`,
  `set_tid_address`, robust lists, signals, clocks, `nanosleep`, `uname`,
  `sysinfo`, `getrandom`, and a `prctl` subset (names, VMA names, dumpable,
  no-new-privs, child subreaper, timer slack, `PR_GET_AUXV`, the tagged
  address ABI without MTE). `rseq`, `clone3` and everything unlisted return
  `ENOSYS`; `--strace` logs every call with its path argument.
- Threads are not supported: a `clone` that shares the address space without
  `CLONE_VFORK` returns `ENOSYS` (`pthread_create` fails). `fork`, `vfork`
  and `posix_spawn` create a host child that copies the van-user process;
  vfork's parent resumes when the child execs or exits, but memory is not
  shared (a `posix_spawn` exec failure is seen only as exit status 127).
- `execve` starts a new van-user (`/proc/self/exe` of the host) with the
  same root, working directory and options; the guest's environment passes
  unchanged.

### Signals

- Guest dispositions and the blocked mask are mirrored onto the host
  process, so ignored, default and blocked signals behave natively; a host
  signal with a guest handler is recorded and posts `VAN_PENDING_IRQ`, and the
  frame is built at the next exit. Engine exits become forced signals:
  page fault `SIGSEGV` (`SEGV_MAPERR`/`SEGV_ACCERR`, the faulting address),
  undefined `SIGILL`, `BRK` `SIGTRAP`, alignment, SP and PC alignment
  `SIGBUS` (`BUS_ADRALN`).
- Frames have the arm64 `rt_sigframe` layout (siginfo, ucontext, sigcontext
  with `fpsimd_context` and, for faults, `esr_context`) plus a frame record;
  `SA_ONSTACK` with `sigaltstack`, `SA_NODEFER`, `SA_RESETHAND`, `SA_RESTART`
  (an interrupted host call restarts) and `rt_sigsuspend` work. A guest
  terminated by a signal terminates van-user by the same signal (without a
  core file); a fatal fault prints the PC, mapping and instruction first.
- Standard and real-time signals are not queued beyond one per number;
  `ppoll`/`pselect6`/`epoll_pwait` sigmasks apply on the host only.

## Build and test

Linux aarch64 only; the harness is part of the engine component:

```sh
cmake --preset host -B ../build-harness -DVAN_ENABLE="engine;tests" \
      -DVAN_HARNESS_ANDROID_SYSROOT=<android-root>
cmake --build ../build-harness
ctest --test-dir ../build-harness -L unit --output-on-failure
ctest --test-dir ../build-harness -L integration --output-on-failure
```

An Android root comes from an unpacked image's file systems (the `fs/`
directory of the image installer's work tree, holding `system/`, `vendor/`,
...):

```sh
python3 engine/harness/tools/make_android_sysroot.py --fs <image>/fs --out <android-root>
van-user --sysroot <android-root> /system/bin/toybox uname -a
```

| Test | Suite | What it checks |
| --- | --- | --- |
| `harness-unit` | unit | guest memory (mmap family, brk, permissions, file mappings, maps text), path resolution under a root, ELF loading, auxv and the initial stack, faults and a signal handler in generated programs, the file identity of a loaded program in the profile and its hot-set file |
| `harness-static` | integration | the guest programs in `tests/guest/` (integer arithmetic, string and memory routines static, static-pie and dynamic, FP/NEON at -O2 and -O3 and with the profile's extensions, the extension intrinsics, CRC32, atomics as LL/SC, LSE and outline, qsort/printf, C++ exceptions and the standard library, a CPU benchmark, a system call and signal probe) natively and under van-user: stdout, stderr and exit status must be equal |
| `harness-busybox` | integration | 32 applet runs of a static busybox (`VAN_HARNESS_BUSYBOX`, default: the one on `PATH`), with `ls`/`find` of the Android root when one is configured |
| `harness-android-toybox` | integration | the image's own dynamically linked toybox through `linker64` (uname, ls, sha256sum, `seq | wc` and 23 more), bzip2, sqlite3 with ICU, unzip, e2fsck on an APEX payload, ART's dexdump, and mksh forking toybox applets; natively each runs as `linker64 <program>` with `LD_LIBRARY_PATH` into the root (`VAN_HARNESS_ANDROID_SYSROOT`) |
| `harness-bench` | integration, perf | native and van-user time of the benchmark guest; outputs must be equal |

`harness_compare.py --suite static|busybox|android|bench` runs one suite by
hand; `--case NAME` selects cases and `--van-user-arg=--max-block
--van-user-arg=1` passes options to every engine run
(`--van-user-arg=--profile-dir --van-user-arg=DIR` profiles them).

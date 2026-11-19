# kernel

The guest kernel: upstream Linux 6.18.y ported to User-Mode Linux (UML) with
an arm64 subarchitecture (`ARCH=um SUBARCH=arm64`). This directory owns the
pinned upstream base, the patch series on top of it, the configuration
fragments, and the scripts that build and test the kernel on an aarch64
Linux host. It keeps Kbuild and is not a CMake component; the kernel tree is
generated, never stored here.

Current milestone (roadmap K1): the kernel runs userspace in UML's skas
modes on an aarch64 Linux host, in host child processes driven by ptrace or
by the seccomp stub, and boots a static busybox `/init`.

## Layout

| Path | Contents |
|---|---|
| `source.env` | pinned base: tag, tarball, sha256, git tree hash of the import |
| `patches/` | the series: one `git format-patch` file per topic and `series.tsv` (generated; never edit) |
| `config/common.fragment` | UML/arm64 basics; the configuration that boots |
| `config/android.fragment` | the Android-capable option set, with `# pending:` options |
| `scripts/prepare-source.sh` | fetch, verify and import the tarball; apply the series |
| `scripts/export-series.py` | turn the topic commits of a work repository into `patches/` |
| `scripts/verify-series.py` | check `patches/` offline, or replay it and compare trees |
| `scripts/series_common.py` | the series rules both of them apply |
| `scripts/build.sh` | configure (defconfig + fragments + check) and build `linux` |
| `scripts/check-config.py` | compare a `.config` with fragments |
| `scripts/check-cpu-profile.py` | compare the kernel's copies of the CPU profile with the engine's |
| `scripts/make-test-rootfs.sh` | ext4 rootfs with static busybox, `k1test` and the test `/init` |
| `tests/rootfs.env` | the pinned busybox package (version, sha256) |
| `tests/init.sh`, `tests/k1test.c` | the boot test's `/init` and its user-ABI checks |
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
  date outside `+0000`, and new files without
  `SPDX-License-Identifier: GPL-2.0-only`. File names derive from the
  subject; patches are `--zero-commit --no-numbered --full-index`.
- `verify-series.py` checks `patches/` against `series.tsv` without a kernel
  tree, with the same rules (`series_common.py`: `From:` the neutral
  identity, `Date:` in `+0000`, SPDX of new files, names from subjects);
  `--src <repo>` replays the series in a temporary worktree of a work
  repository; `--work <dir>` replays from the tarball through
  `prepare-source.sh`.
- `prepare-source.sh` gives the work repository the neutral identity of
  `source.env`, so exported patches carry no personal data.
- Licence: kernel patches and files derived from Linux are GPL-2.0-only. A
  new file derived from a Linux file names it and keeps its copyright
  lines.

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
<date>`. `common.fragment` sets `CONFIG_WERROR` and `CONFIG_FRAME_POINTER`.
The result is `<out>/linux`, a static host executable, and
`<out>/build-stamp` (source tree, fragment digests). `--no-build` stops
after the configuration check.

`# pending: CONFIG_X=v <reason>` lines name options Android needs that this
tree cannot enable yet. `check-config.py` reports each as "absent upstream"
or "dependencies not met" and fails once one becomes enabled, so the
fragment has to be updated. Pending in `android.fragment` today:

| Absent upstream (port from ACK or not needed) | Dependencies not met |
|---|---|
| ASHMEM, DM_DEFAULT_KEY, DM_BOW, DM_USER, FUSE_BPF, INCREMENTAL_FS, NETFILTER_XT_MATCH_QTAGUID, NETFILTER_XT_MATCH_QUOTA2, SDCARD_FS | BPF_JIT (needs HAVE_EBPF_JIT), CPUSETS, CPUSETS_V1, UCLAMP_TASK, UCLAMP_TASK_GROUP (need SMP), VIRTIO_VSOCKETS (needs VIRTIO), MAC80211_HWSIM, VIRT_WIFI |

## Test

```sh
tools/dev/dgx --sync 'kernel/tests/run-boot-test.sh --work ../kernel-test --refresh --runs 3'
tools/dev/dgx --sync 'kernel/tests/run-boot-test.sh --work ../kernel-test --refresh --runs 3 --mode seccomp'
kernel/tests/run-boot-test.sh --kernel <linux> --rootfs <image> [--runs N] [--timeout S] [--mem SIZE] [--mode ptrace|seccomp] [--scratch <dir>]
python3 -I -B kernel/tests/test_kernel_scripts.py      # any host with git
python3 -I -B kernel/scripts/check-cpu-profile.py      # any host
```

- `--work` takes a directory of its own (the server's work root holds
  development trees). Every run makes the inputs there from the tracked
  files: `kernel-src` from the tarball and the series when it is missing,
  `kernel-build/common/linux` with `build.sh` (an incremental make; it
  refuses a `kernel-src` that is not the series, and `--refresh` recreates
  `kernel-src` instead), and `kernel-build/k1-rootfs.img`. `--rebuild`
  builds the kernel from scratch.
- `make-test-rootfs.sh` takes busybox from the `busybox-static` package
  that `tests/rootfs.env` pins by version and sha256 (`apt-get download`,
  `dpkg -x`, no root) unless `--busybox` names one, builds `tests/k1test.c`
  statically with the host compiler, installs `tests/init.sh` as `/init`,
  and checks the image with `e2fsck -fn`.
- Each run boots a fresh copy of the rootfs with
  `linux seccomp=off|on mem=256M ubd0=<copy> root=/dev/ubda rw init=/init
  uml_dir=<scratch> con0=null,fd:1 con=null` under `timeout` (default
  180 s), with `TMPDIR` and the umid directory in the scratch directory.
- A run passes when the kernel exits 0 after `reboot: Power down`, reports
  the requested userspace mode and the fixed banner, prints no panic and no
  `FAIL`, and prints these markers in order: `init-start mount-proc mount-sys mount-tmp
  dev-nodes uname cpuinfo ls-root fork-exec-loop pipeline-sort pipeline-md5
  signal-trap signal-kill-child pipe-throughput pipe-fifo awk-fp
  rootfs-write k1test all-passed poweroff`. The exit status is non-zero
  unless every run passes.
- `k1test` checks the user ABI against native behaviour: it passes
  unchanged on a native arm64 Linux host (only `--expect-hwcap` is
  guest-specific). It covers register preservation across a syscall and
  across a signal delivered on syscall return (x0-x30 without x18, d0-d31);
  SIGSEGV (read, write), SIGILL (UDF), SIGTRAP (BRK) and SIGBUS (SP
  alignment) with si_code, si_addr, fault_address and the ESR record or
  its absence; the last fault kept across a signal, a breakpoint, a
  resolved page fault, fork and exec; SA_ONSTACK on an alternate stack;
  SA_RESTART, EINTR, `restart_syscall` after SIGSTOP/SIGCONT; first
  arguments that equal -ERESTARTSYS, -ERESTARTNOINTR, -ERESTARTNOHAND and
  -ERESTART_RESTARTBLOCK (`exit_group`, `eventfd2`, a `getpgid` loop);
  threads with TLS, fork copy-on-write, mmap/mprotect, vfork+exec; ptrace
  regsets, and every register (x18 included) written at a breakpoint and
  read back across a traced syscall's entry and exit stops; the auxiliary
  vector.

## Contracts of the arm64 subarchitecture

- Register set (`arch/arm64/um/shared/sysdep/ptrace.h`): `gp[0..33]` is the
  host's `NT_PRSTATUS` layout (`x0`-`x30`, `sp`, `pc`, `pstate`), then
  `gp[34]` = `orig_x0`, `gp[35]` = `tpidr_el0`; `fp[]` is a
  `struct user_fpsimd_state` (528 bytes). `faultinfo` is `{FAR, ESR}`.
- Syscalls: number in `x8`, arguments `x0`-`x5`, result in `x0`; `pc` is past
  the SVC when the kernel sees it. The generic table of native arm64
  (`asm-generic/unistd.h`, 470 entries) with `CLONE_BACKWARDS`, the arm64
  `mmap` offset check and personality check. Restart: `pc -= 4`,
  `x0 = orig_x0`, `x8 = __NR_restart_syscall` for restart blocks.
  `syscall(-1)` returns `-ENOSYS`; a skip requested by a tracer or seccomp
  leaves `x0` as set.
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
  `1 << 39`), top-down mmap with randomisation, PIE base `2/3 TASK_SIZE`.
- CPU identity: `AT_HWCAP` = `CONFIG_UML_ARM64_ELF_HWCAP` (default
  `0x32bfff`, the project CPU profile) and `AT_HWCAP2` =
  `CONFIG_UML_ARM64_ELF_HWCAP2` (default 0), each limited to the host's;
  `/proc/cpuinfo` in the native format with `CONFIG_UML_ARM64_MIDR`
  (default `0x000f0010`); `uname -m` is `aarch64`.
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

## Limitations

- Userspace runs natively on the host CPU in this mode: instructions the
  profile does not advertise (SVE, for example) still execute, and `MRS` of
  ID registers and `MIDR_EL1` returns the host's values, not the profile's.
- Pages are executable whenever readable (UML has no NX bit yet).
- No tagged-address ABI: `PR_SET_TAGGED_ADDR_CTRL`/`PR_GET_TAGGED_ADDR_CTRL`
  fail and `access_ok` compares untagged against `TASK_SIZE`, so a syscall
  given a tagged pointer gets `EFAULT`. Android's tagged heap pointers need
  it (K2/K3: the prctls, untagging in `access_ok` and the uaccess helpers
  when the task enables it, untagged `si_addr`).
- Seccomp mode: a first argument whose low half is an -ERESTART* code and
  whose upper half is between 0xfff and 0xfffffffe reaches the kernel with
  the upper half 0xffffffff. No syscall can tell the two apart (an int
  argument ignores the upper half, an address argument is invalid either
  way), but a guest tracer or seccomp filter sees the changed value.
- Not tested: single-step (`PTRACE_SINGLESTEP`; unsupported in seccomp
  mode), core dumps.
- UML 6.18 is uniprocessor.

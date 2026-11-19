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
app (SwiftUI, Metal display, host bridges)
  -> runtime (kernel loader, host bridge, vCPU carriers, run lifecycle)
       -> kernel   UML/arm64 Linux 6.18.y, native code, linked into the process
       -> engine   A64 EL0 execution: gadget interpreter, software MMU, (JIT later)
       -> devices  ranchu board models behind the MMIO-call bus
       -> images   catalog, per-API profiles, installer, boot inputs
```

Dependency direction is strictly downward; `engine`, `devices` and `images`
do not depend on one another or on `runtime`.

## Kernel

- Base: upstream Linux 6.18.y LTS, pinned by tag and tarball digest
  (`kernel/source.env`). Changes are a generated patch series
  (`kernel/patches/`), never an edited tree in the repository.
- Android pieces come from the Android Common Kernel `android17-6.18`
  (dm-default-key, dm-bow, dm-user, the SELinux `memfd_class` capability) and
  the goldfish drivers from `virtual-device` `android17-6.18`. ashmem is the C
  driver from `android15-6.6` (later ACK lines are Rust-only).
- 4 KiB guest pages on every host (the Apple host page is 16 KiB), 39-bit
  user address space, no AArch32: every default arm64 image from API 21 to 37
  is 64-bit only.
- BPF: `HAVE_EBPF_JIT` with `BPF_JIT=y`, `BPF_JIT_ALWAYS_ON=n`, and a non-zero
  reported `jited_prog_len` for interpreted programs. API 34+ `bpfloader`
  writes the JIT sysctls and API 36+ rejects programs that report no JIT
  length; either failure reboots the guest forever.
- Module sink: `init_module`/`finit_module` answer `-EEXIST`, so first-stage
  init, `dlkm_loader` and `modprobe` accept the stock `.ko` lists unchanged.
- Bring-up order: (1) arm64 UML subarch in ptrace mode on a Linux aarch64
  host, (2) freestanding kernel image with a host bridge table, (3) engine
  backend replacing the ptrace stub, (4) Darwin host, (5) iOS packaging (kernel
  ELF in a signed `__TEXT` section, text aliased, data copied).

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
| virtio-mmio slots | `0xa000000 + n*0x200`, SPI 32+n | rng a003200 (virtio0), net a003400 (virtio1), disks a003600..a003e00 (virtio2..6); extra devices only after a003e00 |
| disks | vda system, vdb cache, vdc userdata, vdd metadata, vde vendor | `/dev/block/vdc` and `platform/a003c00.virtio_mmio/by-name/metadata` are in the fstab |
| goldfish_battery | `0xa040000` | upstream driver |
| goldfish_pipe | `0xa060000` | tier 2/3, and fallback; tier 1 uses vsock |
| goldfish_sync | `0xa070000` | `/dev/goldfish_sync` |
| goldfish_address_space | platform device | `/dev/goldfish_address_space`, host-memory sub-device |
| RTC | `pl031@9010000` | |
| `/firmware/android` | DT node | `hardware = "ranchu"` |

Device registers are reached through the kernel's `logic_iomem` function-call
bus: stock drivers keep `ioremap`/`readl`/`writel`, and each access is a direct
call into the host device model. The host generates the device tree from the
board model and the image profile. userdata is created by the host as an
empty, formatted ext4; vold encrypts it in place on first boot.

Pipe services (qemud, opengles, clipboard, ...) are served over vsock port
5000 on tier 1, the way the stock emulator does; every other port is refused.
Graphics is the gfxstream host renderer over that pipe, drawn with ANGLE on
Metal into IOSurfaces.

## Engine

- Threaded gadget interpreter: a translated block is a stream of
  `{gadget, operand}` words; every gadget ends with a load-and-branch to the
  next. Gadgets are hand-written assembly produced by a generator, identical on
  Darwin and Linux.
- Host registers: x20 CpuState, x21 stream cursor, x22 operand, x23/x24 read
  and write TLB; x18 is never used anywhere (Darwin clears it), x29 stays a
  valid frame pointer.
- Software MMU: per-vCPU read and write TLBs of `{tag, addend}` entries; a hit
  is pointer arithmetic, a miss or a page-crossing access leaves the stream.
  Top-byte-ignore is always on (Android tags heap pointers).
- Same ISA: guest FP/SIMD/crypto instructions execute as host instructions
  with the guest's FPCR/FPSR installed; atomics and exclusives map to host
  atomics of the same width and ordering.
- Blocks chain through data-only links (no executable memory is written);
  indirect branches go through a return ring and per-address-space target
  table.
- CPU profile (`engine/include/van/cpu_profile.h`) is fixed, not copied from the
  host: `AT_HWCAP = 0x32BFFF` (fp asimd evtstrm aes pmull sha1 sha2 crc32
  atomics fphp asimdhp cpuid asimdrdm jscvt lrcpc sha3 asimddp sha512),
  `HWCAP2 = 0`; CRC32 is mandatory because `boot.oat` uses it. `CTR_EL0` has
  IDC = DIC = 0, so guests issue `IC IVAU`, where translations are invalidated.
- No JIT in App Store builds. An optional JIT for development builds (StikDebug)
  comes after the interpreter is complete.

## Platforms and products

| Product | Use |
|---|---|
| macOS arm64 | development, unit tests, performance work on Apple cores |
| Linux aarch64 (build server) | kernel builds, differential tests against native execution |
| iOS device arm64 | the product; needs increased-memory-limit and extended-virtual-addressing |
| iOS Simulator arm64 | UI work |

Performance measurements count only on Apple cores; the build server is for
correctness.

## Licensing

GPL-2.0-or-later, except where a file's SPDX header says otherwise. Code
derived from Linux or from GPL-2.0-only originals is GPL-2.0-only. Combining
the GPL-2.0-only kernel with Apache-2.0 components (gfxstream support code,
MoltenVK) in one process needs a licensing decision before distribution.

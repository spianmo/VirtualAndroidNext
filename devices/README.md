# devices

Host-side device models of the stock Android emulator's `ranchu` board, in
plain C++20, and the device tree that describes them. The UML kernel reaches
them through its MMIO-call bus; nothing here depends on the kernel, the
engine or the runtime.

## Owns

| Path | What |
|---|---|
| `include/van/devices/mmio.h` | `MmioDevice`, `MmioBus` (the MMIO-call bus, host side) |
| `include/van/devices/irq.h` | `IrqController`, `IrqLine` (level/edge lines, pending set) |
| `include/van/devices/guest_memory.h` | `GuestMemory` (guest-physical regions, bounds-checked access) |
| `include/van/devices/clock.h`, `event_loop.h` | `Clock`, `Scheduler`, `Timer`, `Executor`, `EventLoop` |
| `include/van/devices/fdt.h` | FDT tree, writer (version 17) and strict reader (16 and 17) |
| `include/van/devices/virtio/` | virtio-mmio v2 transport, split virtqueue, virtio-blk (+ `BlockBackend`), virtio-rng, virtio-net placeholder |
| `include/van/devices/goldfish/` | goldfish_battery, goldfish_sync, goldfish_pipe v2 + pipe core, goldfish_address_space |
| `include/van/devices/android_pipe.h` | the AndroidPipe service ABI (C) |
| `include/van/devices/pl031.h` | PL031 RTC |
| `include/van/devices/ranchu_board.h` | `RanchuBoard`: the stock layout, `BoardOptions`, DTB, platform device names |
| `tools/van_devices_dtb.cpp` | `van-devices-dtb`: writes the board DTB (tool defaults per API level), or lists the platform devices' sysfs paths (`--sysfs`) |

Target: `van::devices` (static library, `-fno-exceptions`, RTTI on).

## MMIO-call bus contract

- The kernel's `lib/logic_iomem.c` regions cover the board's register windows
  (all inside `0x09000000..0x0b000000`). Its `map(phys, size)` becomes
  `MmioBus::map()`: a handle `{region, offset}` if the range lies inside one
  registered device window, else failure (`ioremap()` returns NULL). How the
  kernel splits its logic_iomem regions is its choice, with one rule: the
  PL031 at `0x9010000` is an AMBA device, and both `amba_device_add()` and
  `logic_iomem_add_region()` claim their range with
  `request_resource(&iomem_resource)`, which does not nest. A region that
  covers `0x9010000..0x9010fff` therefore makes the RTC fail with `-EBUSY`
  (platform devices use `insert_resource()` and nest). The kernel series
  must make the claims nest, for example by having `amba_device_add()` use
  `insert_resource()` as the platform bus does.
- `readb/w/l/q` and `writeb/w/l/q` become `MmioBus::read/write(handle,
  offset, size[, value])` with size 1, 2, 4 or 8; values are little-endian in
  the low bytes. A bad handle, size or range reads all ones and drops writes.
- `memcpy_fromio/toio/memset_io` are byte loops over the same calls (no device
  here needs bulk access).
- The bus is sealed before the vCPUs start; dispatch is then lock-free.
  Handlers run on the calling vCPU thread; each model serializes itself with
  its own lock. `in_mmio_dispatch()` tells a host API it is running on a vCPU
  inside a handler.
- Device DMA uses `GuestMemory`: guest-physical address = kernel physical
  address (`UML_DMA_EMULATION`, dma-direct). The runtime registers physmem
  (and any other guest-visible host memory) as regions. The register windows
  are not memory and DMA never targets them, so the board does not constrain
  where physmem lies (UML puts the kernel image at physical 0 and RAM after
  it, across the windows' addresses), except that it must stay below the
  goldfish_address_space area at `0x8_0000_0000`.

## IRQ contract

- One `IrqController` per board. Line numbers are GIC INTIDs: SPI `n` is line
  `32 + n`, PPI `n` is line `16 + n`. 256 lines by default.
- Devices drive lines from any thread: `set_level()` for level lines,
  `pulse()` (or a rising `set_level()`) for edge lines. Level lines are pending
  while asserted; edge lines latch pending until `ack()`.
- The kernel's interrupt controller: `mask()`/`unmask()` (lines start masked),
  `ack()` (clears an edge latch; level lines re-pend while asserted, so use
  `handle_level_irq`/`handle_fasteoi_irq` for them), and polls
  `pending_word(w)` / `next_pending()` for unmasked pending lines.
- `set_kick(fn, opaque)` is called when a line becomes pending while unmasked,
  on the raising thread, possibly under a device lock: it must only set the
  vCPU's exit request and wake it.
- Lock-free (atomics); `configure()` sets the trigger type per line.
- `reset_line()` / `reset()` return lines to their power-on state (masked,
  not asserted, no latch) and keep the trigger types. `RanchuBoard::reset()`
  does this for the board's lines before resetting the models; the runtime
  resets any other lines it drives.

## Device-tree contract (binds the kernel port)

The board generates its DTB (`RanchuBoard::dtb()`, FDT v17). Node names and
unit addresses are fixed because Linux names platform devices
`<unit address>.<node name>` and the vendor partition hard-codes those sysfs
paths (fstab, ueventd, SELinux genfscon):

| Node | reg | interrupts | Notes |
|---|---|---|---|
| `virtio_mmio@a000000` .. `@a003e00` | `0xa000000 + n*0x200`, 0x200 | `<0 32+n 1>` | 32 stock slots, ascending (stock DTB order); empty slots have device ID 0 |
| `virtio_mmio@a003200` | | `<0 57 1>` | virtio-rng, probes as virtio0 |
| `virtio_mmio@a003400` | | `<0 58 1>` | virtio-net, virtio1 |
| `virtio_mmio@a003600` .. `@a003e00` | | `<0 59..63 1>` | disks vda system, vdb cache, vdc userdata, vdd metadata, vde vendor = virtio2..6 |
| `virtio_mmio@a004000` .. | | `<0 64+ 1>` | extra virtio devices, virtio7+ |
| `goldfish_sync@a070000` | 0x2000 | `<0 21 4>` | `google,goldfish-sync` |
| `goldfish_pipe@a060000` | 0x2000 | `<0 20 4>` | `google,android-pipe`; when `BoardOptions::pipe` is set |
| `goldfish_battery@a040000` | 0x1000 | `<0 17 4>` | `google,goldfish-battery` |
| `goldfish_address_space@a080000` | 0x1000, then the 8 GiB area at `0x8_0000_0000` | none | `van,goldfish-address-space` (stock: PCI 607d:f153) |
| `pl031@9010000` | 0x1000 | `<0 2 4>` | `arm,pl031`, `arm,primecell`; clock `apb_pclk` |
| `intc` | none | | `van,uml-intc` (below) |
| `apb-pclk` | | | `fixed-clock`, 24 MHz, phandle 0x8000 |
| `memory@<base>` | the range | | only if `BoardOptions::memory_node` is set (off by default) |
| `chosen` | | | `bootargs`, `linux,initrd-start/end` (1 cell below 4 GiB, else 2) |
| `firmware/android` | | | `compatible = "android,firmware"`, `hardware = "ranchu"`; `fstab` (`android,fstab`) with one child per `BoardOptions::dt_fstab` entry, if any |

Root: `compatible = "linux,ranchu"`, `#address-cells = #size-cells = 2`,
`interrupt-parent = <0x8001>`. `RanchuBoard::platform_devices()` lists the
resulting device names, virtioN numbers and vdX names in probe order.

Kernel requirements that follow:

- `OF`, `OF_IRQ` and an irqchip for `van,uml-intc`; `VIRTIO_MMIO`.
- The PL031 is an AMBA device: `ARM_AMBA`, `COMMON_CLK` (fixed clock
  `apb-pclk` named `apb_pclk`), `RTC_DRV_PL031`, and nesting resource claims
  under the logic_iomem regions (MMIO-call bus contract).
- No `/memory` node by default: UML's `early_init_dt_scan()` would add it to
  memblock on top of physmem. A runtime that sets `memory_node` must make
  the kernel ignore it.
- goldfish_sync (`virtual-device` `goldfish_sync.c`) must not overrun its
  32-entry `to_do[]`. Its IRQ handler appends every command it reads until
  command 0, only the work item empties the array, and
  `goldfish_sync_cmd_queue()` merely WARNs when it is full. The kernel series
  stops reading `SYNC_REG_BATCH_COMMAND` while the array is full; the device
  keeps the unread commands queued and the line asserted, so the handler
  also disables the IRQ (`disable_irq_nosync()`) until the work item has run
  `goldfish_sync_grab_commands()` and re-enabled it. The device cannot see
  the work item, so its pacing (Models) is no substitute.

`van,uml-intc` (phandle 0x8001) is the UML kernel's interrupt controller:
`interrupt-controller`, `#interrupt-cells = <3>`, `#address-cells = <2>`, no
`reg`. Specifiers use the GIC format so stock-style DT stays valid:
`<type number flags>` with type 0 = SPI (hwirq `32 + number`) and 1 = PPI
(hwirq `16 + number`); flags bits 0-3 are the trigger (1 = edge rising,
4 = level high). The hwirq is the `IrqController` line.

`van,goldfish-address-space` binds the virtual-device driver as a platform
device: `reg[0]` is the register window (the stock BAR0), `reg[1]` the
address area (the stock BAR1); the driver writes `PHYS_START` = `reg[1]`
base. The runtime maps host blocks into that guest-physical range through
`goldfish::AddressSpaceMemory`.

## Models

- **virtio-mmio v2** (`VirtioMmioTransport`): feature negotiation with
  `VERSION_1`, `RING_INDIRECT_DESC`, `RING_EVENT_IDX` added to the device's
  bits; FEATURES_OK refused for unoffered bits or without `VERSION_1`; split
  queues only; a QueueNum of 0 or above QueueNumMax (all 32 bits compared),
  malformed rings or chains set DEVICE_NEEDS_RESET and raise the config
  interrupt; status 0 resets. Edge mode pulses the line when new
  interrupt-status bits appear (stock DT flag 1). Notifications run on the
  vCPU thread, or on an `Executor` if one is given; host events use
  `run_locked()`.
- **virtio-blk**: IN, OUT, FLUSH, GET_ID (20-byte serial), DISCARD and
  WRITE_ZEROES (with UNMAP), read-only, seg_max, blk_size, topology, MQ
  advertisement. `FileBlockBackend` (pread/pwrite, hole punching) and
  `MemoryBlockBackend`.
- **virtio-rng**, **virtio-net placeholder** (link down, TX dropped, keeps
  a003400 = virtio1).
- **goldfish_battery**: every register of the upstream driver; `update()`
  raises AC/BATTERY_STATUS_CHANGED for the fields that changed.
- **goldfish_sync**: the ACK driver's protocol; host API as the renderer's
  `sync_*` ops; blocking calls are refused on vCPU threads. With a
  `Scheduler` it paces delivery: at most 32 commands per `reraise_delay_ns`
  (1 ms) window, counted from the end of each interrupt (the guest's
  command-0 read); further commands wait with the line lowered until the
  window allows. This keeps `to_do[]` in bounds only if the guest's work item
  runs within the window; the bound itself is the kernel requirement above.
- **goldfish_pipe v2** with `PipeCore`: `android_pipe.h` keeps the previous
  project's (aemu-compatible) ABI, so its services attach unchanged. Service
  callbacks run under the re-entrant pipe lock.
- **goldfish_address_space**: blocks, handles, ping pages, the
  HostMemoryAllocator sub-device; `host_address(gpa)` for the renderer.
- **PL031**: counter on the `Clock`, match interrupt through the `Scheduler`.

## Threading rules

- Every model is thread-safe on its own lock (the pipe models on the pipe
  lock). Models never create threads; time comes from the embedder's
  `Scheduler`, background work from its `Executor`; both, the `Clock`,
  `GuestMemory`, `IrqController` and the backends must outlive the board.
- An `Executor` runs every posted task or destroys it (when it stops, or
  inside `post()` once stopped); it never runs one inside `post()`, which
  callers may invoke with a device lock held. A virtio transport's task
  releases its bookkeeping when destroyed, so stopping the executor (for
  example `EventLoop::stop()`) before destroying the board is allowed.
- `Timer::arm*`/`disarm` never wait; `Timer::cancel()` and destruction wait
  for a running callback, so never call them with a lock the callback takes.
- Waits in destructors are bounded: a timer callback or transport task still
  running after 10 s aborts the process (as `EventLoop::stop()` does) rather
  than letting it run on freed memory.
- Host APIs that wait for the guest (`GoldfishSync::create_*`) are bounded
  (5 s default) and must run on host threads, not vCPUs.

## Board options

Everything that varies by API level (support tier, pipe transport, DT fstab,
default RAM) is owned by the image profiles (`images/profiles/`). The
runtime joins the two: it sets `BoardOptions`' device switches (`pipe`,
`address_space`, ...) and `dt_fstab` entries (the profile's `[dt_fstab]`
section, variables expanded) from the profile; devices does not depend on
images. RAM is not a board option: physmem is set up by the kernel, and
`memory_node` only adds an explicit `/memory` node.

`BoardOptions::for_api_level(api)` is a default for tools and tests, not a
second profile: the MMIO pipe on 28-32 and goldfish_address_space from 29,
without minor versions, fstab entries or RAM. `van-devices-dtb` uses it and
takes `--pipe`, `--memory BASE SIZE` and `--dt-fstab NAME.PROP=VALUE` on
top.

## Build and test

```sh
cmake --preset host -B .build/devices -DVAN_ENABLE="devices;tests"
cmake --build .build/devices
ctest --test-dir .build/devices -L unit --output-on-failure
ctest --test-dir .build/devices -L tooling --output-on-failure
```

Unit tests drive each model as its Linux driver does, against fake guest
memory. `devices-dtb-dtc` (tooling) decompiles the board DTB with `dtc`,
checks the node set and that `dtc` reports no warnings; it is registered when
`dtc` is found (`-DVAN_DTC=<path>` points at one). `devices-stock-genfscon`
(integration) checks `--sysfs` against the genfscon paths of the stock
vendor policies: every labelled path at a ranchu platform address must run
through a board device there, and API 33+ policies must yield checked paths;
`-DVAN_DEVICES_STOCK_ROOT=<dir>` names a directory of unpacked
`<api>-default/` trees.

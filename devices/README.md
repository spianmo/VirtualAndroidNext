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
| `include/van/devices/virtio/` | virtio-mmio v2 transport, split virtqueue, virtio-blk (+ `BlockBackend`), virtio-rng, virtio-net (+ `NetBackend`), virtio-vsock (+ AndroidPipe on port 5000, `vsock_pipe.h`), virtio-console (multiport), virtio-input (touchscreen, keyboard), virtio mac80211_hwsim with its access point (`wifi_hwsim.h`, `VirtioWifi`); the device IDs, virtio-snd's among them |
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
| `virtio_mmio@a003600` .. `@a003e00` | | `<0 59..63 1>` | disks vda system, vdb cache, vdc userdata, vdd metadata, vde vendor = virtio2..6; a read-only disk with `DiskSpec::host_window` has `van,host-window = <base size>` (2 + 2 cells): the embedder maps the disk's contents read-only at that guest-physical range |
| `virtio_mmio@a004000` .. | | `<0 64+ 1>` | extra virtio devices, virtio7+, in this order: vsock, console, console2, touchscreens 1..N, keyboard, sound (virtio-snd, ID 25), wifi (virtio mac80211_hwsim, ID 29), then `BoardOptions::extra_virtio`; an absent device takes no slot (API 37 defaults: a004000 vsock, a004200 console, a004400 `virtio_input_multi_touch_1`, a004600 `qwerty2`; with console2, as the stock board's second virtio-serial device: a004400 console2 = virtio9, its port 1 `vport9p1`) |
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
- Built in (`=y`), because the module sink drops the stock modules:
  `VIRTIO_VSOCKETS` (with `VSOCKETS`), `VIRTIO_CONSOLE` (selects
  `HVC_DRIVER`), `VIRTIO_INPUT` and `VIRTIO_NET`. The console ports' hvcN
  numbers hold only if no other hvc backend registers before virtio_console.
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
`goldfish::AddressSpaceMemory` (`map`/`unmap` for the device's blocks,
`discard` to zero part of one, `map_external`/`unmap_external` for host
memory the device does not own); the device calls it with its lock held.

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
- **Host-side APIs** of the virtio devices run under the transport lock
  through `VirtioDevice::bind()` (the transport binds itself) and
  `VirtioHost::run_host()`, which runs even when the driver is not live; the
  lock is re-entrant, so a device callback into host code may call the
  device's API again. Callbacks into host code must not block. A device's
  `VirtioHostLink` counts the calls in flight: destroying a transport waits
  for them, and later calls do nothing until the device is destroyed.
- **virtio-rng**.
- **virtio-net**: MAC, STATUS, MRG_RXBUF (optional), MTU (optional); no
  offloads, one queue pair. The 12-byte `virtio_net_hdr_v1` with
  `num_buffers` (1 unless a frame spans merged buffers). Frames from the
  `NetBackend` (`NetReceiver::receive()`, any thread) wait for rx buffers
  (bounded) and drop while the driver is not live or the link is down;
  guest frames go to `NetBackend::send()` under the transport lock. The
  device attaches to its backend when its transport binds it and detaches
  when the transport goes or the device is destroyed; `attach(nullptr)`
  returns only after the backend's `receive()` calls in flight.
  `NullNetBackend` (link down; the board's default) and `LoopbackNetBackend`
  (echo, tests). A backend must not hold a lock across `receive()` that its
  `send()` takes.
- **virtio-vsock**: stream sockets, guest CID 77 (configurable), host CID 2.
  Guest REQUESTs to a host port with a listener become a `VsockStream`
  (RESPONSE), every other port gets RST (the guest's 5001 probe must fail);
  `connect()` opens host -> guest connections (adbd on 5555). Credit flow
  control both ways: host writes are bounded by the guest's buf_alloc minus
  the bytes in flight, with CREDIT_REQUEST when out of credit; the guest may
  have `buf_alloc` (256 KiB) unconsumed bytes per connection (beyond that:
  RST), consumed bytes advance fwd_cnt in every header and in a
  CREDIT_UPDATE once the guest's view of the free space drops below
  min(64 KiB, buf_alloc / 2) or on CREDIT_REQUEST. SHUTDOWN is reported
  after the data before it; SHUTDOWN of both directions is answered with
  RST. Replies wait for rx buffers (the tx ring is left alone past
  `max_queued_packets`). `transport_reset()` closes everything and sends
  VIRTIO_VSOCK_EVENT_TRANSPORT_RESET (the driver rereads the CID).
  `VsockStream::notify()` is the only call allowed with foreign locks held;
  it runs `on_notify()` on the device's executor (or at the next device
  activity without one).
- **AndroidPipe over vsock** (`vsock_pipe_acceptor()`, port 5000): the
  connector string `pipe:<service>[:<args>]\0` and the service stream go
  through the same `PipeCore` as goldfish_pipe; unknown or refused services
  get RST; after a short `sendBuffers()` count the rest is offered again
  (as the goldfish_pipe guest driver retries), and once the service takes
  nothing (`PIPE_ERROR_AGAIN` or 0) the bytes stay in the stream (credit
  backpressure) until `PIPE_WAKE_WRITE`; `android_pipe_host_close()`
  becomes SHUTDOWN after the service is drained, the guest's close closes
  the service. Lock order: transport lock, then pipe lock; service wakes
  only set flags and `notify()`.
- **virtio-console** with MULTIPORT (31 ports, QEMU's queue sizes): the
  DEVICE_READY / PORT_ADD / PORT_READY handshake, then CONSOLE_PORT, RESIZE
  (console ports with a size), PORT_NAME and PORT_OPEN per port in QEMU's
  order; the guest's PORT_OPEN tracks open()/close(); host data waits
  (bounded) until the guest has the port open. Guest data a handler does
  not take is offered again after `resume_read()`: a generic port keeps
  the guest's buffer until then (the guest's writes block); a console port
  returns every buffer at once, as QEMU does (Linux's hvc `put_chars()`
  spins for it with interrupts off), and buffers up to `port_buffer` bytes,
  dropping guest output beyond that. A handler may remove its own port
  from a callback (freed after the outermost call). Hotplug sends
  PORT_ADD / PORT_REMOVE. `stock_ports(api)`: 31+ hvc0 and hvc1 (console
  ports 0, 1) and "bluetooth"; 36+ also "uwb" (console port 2, hvc2) before
  it. hvcN follows CONSOLE_PORT order (port id order) as long as no other
  hvc backend registers first. A device reset drops buffered host data.
  Port ids need not start at 0: the stock board's second device has only
  "modem", id 1.
- **virtio-input**: the config selectors (ID_NAME, ID_SERIAL, ID_DEVIDS,
  PROP_BITS, EV_BITS, ABS_INFO), the event queue (bounded FIFO, whole
  frames dropped when full or when the driver is not live;
  `undelivered_events()`: queued, or in used buffers the driver has not
  made available again, which Linux's driver does after passing the event
  on) and the status queue. `VirtioTouchscreen`: `virtio_input_multi_touch_<N>` (QEMU's
  0627:0003), INPUT_PROP_DIRECT, BTN_TOUCH, ABS_MT_SLOT (10 slots),
  TRACKING_ID (0..0xffff), POSITION_X/Y (0..0x7fff), PRESSURE (0..0x400; a
  contact always reports pressure > 0, which Android otherwise reads as
  hovering); `touch()` sends type-B frames. `VirtioKeyboard`: "qwerty2"
  (0627:0001) with exactly the keys of `/vendor/usr/keylayout/qwerty2.kl`,
  LEDs on the status queue, no EV_REP (Android repeats keys itself);
  KEY_HOMEPAGE (172) is sent as KEY_HOME (102), the layout's only Home key.
- **virtio mac80211_hwsim** (`VirtioWifi`, device ID 29, no feature
  bits, queues tx 0 and rx 1): the Wi-Fi of the stock emulator's images
  from API 31 (`mac80211_create_radios` makes one radio, `wlan0`, and
  Linux's `mac80211_hwsim.c` then sends every 802.11 frame here as a
  generic netlink message, one per tx buffer: `HWSIM_CMD_FRAME` with the
  radio's address, the frame, its flags, frequency, rates and cookie;
  `ADD_MAC_ADDR`/`DEL_MAC_ADDR` are ignored), with a built-in open access
  point, ported from the earlier VirtualAndroid project's `va_wifi.c`:
  - Each frame gets its status first (`HWSIM_CMD_TX_INFO_FRAME`: the
    radio, the frame's flags with `TX_STAT_ACK` when it went to the
    access point or a group on its channel, the cookie, the signal and
    the rates as sent, a try at the lowest rate when it had none), then
    the access point's answer as `HWSIM_CMD_FRAME` to the radio (the
    receiver's address, the frame, the rate index, the signal, the
    frequency). The messages carry exactly the attributes of the driver's
    policy at their sizes (it parses them with `NL_VALIDATE_STRICT`); the
    hwsim numbers are facts of its interface, defined in `wifi_hwsim.h`.
  - The access point (`Config`): SSID "AndroidWifi" (the network the
    image's first-boot setup saves), channel 6 (2437 MHz), BSSID
    `02:15:b2:00:00:01`, open 802.11g (rates 1-54 Mb/s, short preamble and
    slot). Beacons every `beacon_interval_ns` (102.4 ms, the device's
    `Timer` on the board's `Scheduler`; none without one) while the driver
    is live and once the radio has sent a frame (the beacon's receiver is
    the radio's address); probe requests on its channel with its SSID or
    the wildcard get a probe response; open-system authentication (other
    algorithms: status 13) and association (another SSID: status 1, AID
    1) of one station, whose join and leave go to `Config::on_station`
    (under the transport lock); data or association from a station that
    is not authenticated or associated is answered with a deauthentication
    (reason 7 or 6). Power save is ignored: frames go at once, beacons
    announce no buffered traffic. A frame on another channel (the radio
    scanning) is not acknowledged and not answered.
  - Data: the station's ToDS data frames (LLC/SNAP or the bridge-tunnel
    encapsulation, with or without QoS and HT control; protected or null
    frames dropped) become Ethernet II (DA = address 3, SA = address 2)
    to the uplink `NetBackend` under the transport lock; the uplink's
    frames (`NetReceiver::receive()`, any thread) for the station or a
    group become FromDS data frames (address 1 DA, 2 BSSID, 3 SA,
    LLC/SNAP) at 54 Mb/s; others drop. The uplink attaches when the
    transport binds the device and detaches (before the host link) when
    it unbinds it, as virtio-net's backend.
  - `access_point = false` (no uplink): the radio finds no network; every
    frame's status is "not acknowledged" and nothing else arrives.
  - Messages for the guest wait for its rx buffers (at most
    `max_rx_messages`, more are dropped, as on a radio link); a buffer too
    small for the next message goes back empty and the message drops. A
    reset forgets the radio and the station (`on_station` with false) and
    stops the beacons.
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
  callbacks run under the re-entrant pipe lock; `try_lock_for()` takes it
  within a time limit (polled; false while another thread holds it that
  long), for a host that must not wait for a stuck callback.
- **goldfish_address_space**: blocks, handles, ping pages, and the
  emulator's host-memory sub-devices; `host_range(gpa, size)` for host
  accesses into the area (the renderer's DMA, the services' writes): the
  host address only when one allocation (an allocator block, renderer
  memory, one slot of a shared block) holds the whole range, never across
  allocations, whose host memory may be adjacent; `host_address(gpa)` maps
  one byte (every kind of host memory in the area).
  - HostMemoryAllocator (type 5): a block of host memory at an area offset
    inside a range the guest reserved (`ALLOCATE_BLOCK`); freed by its
    unallocate ping, by `DEALLOCATE_BLOCK` of the range or with its handle.
  - SharedSlotsHostMemoryAllocator (type 6, the emulator's protocol):
    allocate answers a slot's area offset (for the driver's `CLAIM_SHARED`
    and `mmap`) and its size in whole guest pages; unallocate takes the
    slot's guest-physical address and frees only the handle's own slots;
    command 3 answers 0. Slots are a best fit inside host-owned shared
    blocks of at least 64 MiB (`Options::shared_block_size`) that the
    device reserves in the area like a guest range (the guest can neither
    free nor allocate inside them). A slot reads as zero when allocated and
    is discarded when freed; a handle's slots go when it is destroyed; of
    the shared blocks left empty one is kept.
  - Renderer memory (`map_user_memory(gpa, host, size)`, gfxstream's VM
    operation): host memory the caller owns, inside one range the guest
    reserved and not over other host memory, until `unmap_user_memory()`
    or until the guest frees the range (a later unmap does nothing).
- **PL031**: counter on the `Clock`, match interrupt through the `Scheduler`.

## Threading rules

- Every model is thread-safe on its own lock (the pipe models on the pipe
  lock, the virtio devices on their transport's re-entrant lock). Models
  never create threads; time comes from the embedder's `Scheduler`,
  background work from its `Executor`; both, the `Clock`, `GuestMemory`,
  `IrqController` and the backends must outlive the board.
- Destroying the board destroys the transports first (each waits for the
  host calls in flight), then the models. A `NetBackend` may deliver
  frames until its device detaches it; every other host thread must stop
  calling the models' APIs before the board is destroyed.
- An `Executor` runs every posted task or destroys it (when it stops, or
  inside `post()` once stopped); it never runs one inside `post()`, which
  callers may invoke with a device lock held. A virtio transport's task
  releases its bookkeeping when destroyed, so stopping the executor (for
  example `EventLoop::stop()`) before destroying the board is allowed.
- `Timer::arm*`/`disarm` never wait; `Timer::cancel()` and destruction wait
  for a running callback, so never call them with a lock the callback takes.
- Waits in destructors are bounded: a timer callback, transport task or
  host call still running after 10 s aborts the process (as
  `EventLoop::stop()` does) rather than letting it run on freed memory.
- Host APIs that wait for the guest (`GoldfishSync::create_*`) are bounded
  (5 s default) and must run on host threads of their own: never on a vCPU,
  and never on the board's scheduler or executor threads, whose timers and
  tasks the guest's reply may need (goldfish_sync's pacing raises its line
  again from a scheduler timer). They refuse inside a device handler and on
  a thread `Scheduler::on_scheduler_thread()` reports (`EventLoop` does).

## Board options

Everything that varies by API level (support tier, pipe transport, DT fstab,
default RAM) is owned by the image profiles (`images/profiles/`). The
runtime joins the two: it sets `BoardOptions`' device switches (`pipe`,
`address_space`, `vsock`, `console` and `console_ports`, `console2` and
`console2_ports`, `touchscreens`, `keyboard`, ...) and `dt_fstab` entries
(the profile's `[dt_fstab]` section, variables expanded) from the profile;
devices does not depend on images. RAM is not a board option: physmem is set up by the kernel, and
`memory_node` only adds an explicit `/memory` node. `net_backend` (null: no
network), `vsock_guest_cid` (77), `vsock_pipe` (serve `pipe_core` on port
5000), `virtio_executor` (the transports' queue notifications; null: on the
vCPU) and `executor` (the models' background work: vsock notifications
from host threads; null: `virtio_executor`) are the embedder's. `vsock`
with `vsock_pipe` needs one of the two executors (`create()` fails
otherwise): a service's wake would wait for the guest's next kick.
`DiskSpec::host_window` (the embedder's) is only for a read-only disk with
a backend, page aligned, at least the disk's size, above the device
windows and outside the goldfish_address_space area (`create()` fails
otherwise); the board only names it in the device tree.

The peripheral slots are off by default (`for_api_level()` included), so
the default boards' layout and device tree do not change: `console2` with
`console2_ports` is a second virtio-console the board owns, right after
the first (qemu-props names a port's device by its name, so a name may
appear on one console only; `create()` fails otherwise); `sound` and
`wifi` are the embedder's virtio-snd and virtio mac80211_hwsim models,
whose device IDs `create()` checks (25 and 29).

`BoardOptions::for_api_level(api)` is a default for tools and tests, not a
second profile: the MMIO pipe on 28-32, goldfish_address_space and
virtio-input (one touchscreen and the keyboard) from 29, vsock and
virtio-serial with `VirtioConsole::stock_ports(api)` from 31, without minor
versions, fstab entries, RAM, console2, sound or wifi. `van-devices-dtb`
uses it (without pipe services: it runs nothing) and takes `--pipe`,
`--memory BASE SIZE` and `--dt-fstab NAME.PROP=VALUE` on top.

## Build and test

```sh
cmake --preset host -B .build/devices -DVAN_ENABLE="devices;tests"
cmake --build .build/devices
ctest --test-dir .build/devices -L unit --output-on-failure
ctest --test-dir .build/devices -L tooling --output-on-failure
```

Unit tests drive each model as its Linux driver does, against fake guest
memory (`tests/support/`: the virtio-mmio driver and split rings, the
console guest of `virtio_console.c`, the vsock guest of
`virtio_transport.c`, which also checks the host's credit, and the radio
of `mac80211_hwsim.c` with a station's 802.11 frames, `hwsim_guest.h`,
which parses the device's messages as the driver's policy does).
`devices-virtio_hwsim` checks the status and probe response, open
authentication and association (and their refusals), data both ways
through the uplink, beacons on a manual clock, the access point off,
messages waiting for rx buffers, malformed messages, a reset, and
transports destroyed while the uplink's and the beacon timer's threads
run. The vsock, pipe-over-vsock, net, hwsim and console tests also run
host threads against the device, and `devices-teardown` destroys
transports and the board under host threads; run them under
ThreadSanitizer on the build
server (`-DCMAKE_CXX_COMPILER=clang++-18 -DCMAKE_CXX_FLAGS=-fsanitize=thread
-DCMAKE_EXE_LINKER_FLAGS=-fsanitize=thread`) and under `host-asan`.
`devices-dtb-dtc` (tooling) decompiles the board DTB with `dtc`, checks
the node set and that `dtc` reports no warnings; it is registered when
`dtc` is found (`-DVAN_DTC=<path>` points at one). `devices-stock-genfscon`
(integration) checks `--sysfs` against the genfscon paths of the stock
vendor policies: every labelled path at a ranchu platform address must run
through a board device there, every other virtio device must lie after
a003e00 as virtio7 or later, and API 33+ policies must yield checked paths;
`-DVAN_DEVICES_STOCK_ROOT=<dir>` names a directory of unpacked
`<api>-default/` trees.

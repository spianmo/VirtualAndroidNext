// SPDX-License-Identifier: GPL-2.0-or-later
#include "van/devices/ranchu_board.h"

#include <cinttypes>
#include <cstdio>
#include <ctime>

#include "van/devices/virtio/vsock_pipe.h"

namespace van::devices::ranchu {
namespace {

std::string unit_name(const char* base, uint64_t address)
{
    char buf[96];
    std::snprintf(buf, sizeof(buf), "%s@%" PRIx64, base, address);
    return buf;
}

void set_reg(FdtNode& node, uint64_t base, uint64_t size)
{
    node.set_cells("reg", {static_cast<uint32_t>(base >> 32), static_cast<uint32_t>(base),
                           static_cast<uint32_t>(size >> 32), static_cast<uint32_t>(size)});
}

void set_spi(FdtNode& node, unsigned spi, uint32_t flags)
{
    node.set_cells("interrupts", {kDtIrqTypeSpi, spi, flags});
}

void set_address_or_cell(FdtNode& node, const char* name, uint64_t value)
{
    if (value >> 32) {
        node.set_u64(name, value);
    } else {
        node.set_u32(name, static_cast<uint32_t>(value));
    }
}

bool fail(std::string* error, std::string why)
{
    if (error) *error = std::move(why);
    return false;
}

}  // namespace

const char* disk_name(Disk disk)
{
    switch (disk) {
    case Disk::System:
        return "vda";
    case Disk::Cache:
        return "vdb";
    case Disk::Userdata:
        return "vdc";
    case Disk::Metadata:
        return "vdd";
    case Disk::Vendor:
        return "vde";
    }
    return "?";
}

BoardOptions BoardOptions::for_api_level(int api_level)
{
    BoardOptions o;
    // 28-32 reach pipe services through the MMIO pipe; 33+ through vsock.
    o.pipe = api_level >= 28 && api_level <= 32;
    // The API 28 kernel was built without goldfish_address_space.
    o.address_space = api_level >= 29;
    // 28 has goldfish_events; 29+ virtio-input (one screen is enough here,
    // the stock emulator adds 11 for its extra displays).
    o.touchscreens = api_level >= 29 ? 1 : 0;
    o.keyboard = api_level >= 29;
    // 31+: virtio-vsock (CID 77) and virtio-serial.
    o.vsock = api_level >= 31;
    o.console = api_level >= 31;
    o.console_ports = virtio::VirtioConsole::stock_ports(api_level);
    return o;
}

RanchuBoard::RanchuBoard(const GuestMemory& memory, IrqController& irqs, BoardOptions options)
    : memory_(memory), irqs_(irqs), options_(std::move(options))
{
}

RanchuBoard::~RanchuBoard() = default;

std::unique_ptr<RanchuBoard> RanchuBoard::create(const GuestMemory& memory, IrqController& irqs,
                                                 BoardOptions options, std::string* error)
{
    std::unique_ptr<RanchuBoard> board(new RanchuBoard(memory, irqs, std::move(options)));
    if (!board->build(error)) {
        return nullptr;
    }
    return board;
}

bool RanchuBoard::attach(uint64_t base, uint64_t size, MmioDevice& device, const char* name,
                         std::string* error)
{
    if (!bus_.add(base, size, device, name)) {
        return fail(error, std::string("cannot place ") + name + " (overlap or bad window)");
    }
    return true;
}

void RanchuBoard::configure_line(unsigned line, IrqTrigger trigger)
{
    irqs_.configure(line, trigger);
    lines_.push_back(line);
}

bool RanchuBoard::build(std::string* error)
{
    const BoardOptions& o = options_;
    if (o.touchscreens > kMaxTouchscreens) {
        return fail(error, "at most 11 touchscreens");
    }
    const size_t extras = (o.vsock ? 1 : 0) + (o.console ? 1 : 0) + (o.console2 ? 1 : 0) + o.touchscreens +
                          (o.keyboard ? 1 : 0) + (o.sound ? 1 : 0) + (o.wifi ? 1 : 0) + o.extra_virtio.size();
    if (extras > kMaxExtraVirtio) {
        return fail(error, "too many extra virtio devices");
    }
    if (o.sound && o.sound->device_id() != virtio::kDeviceIdSound) {
        return fail(error, "the sound device is not virtio-snd (device ID 25)");
    }
    if (o.wifi && o.wifi->device_id() != virtio::kDeviceIdMac80211Hwsim) {
        return fail(error, "the wifi device is not virtio mac80211_hwsim (device ID 29)");
    }
    if (o.console && o.console2) {
        // qemu-props names each port's device after its name
        // (vendor.qemu.vport.<name>): one name, one port
        for (const auto& p : o.console2_ports) {
            for (const auto& q : o.console_ports) {
                if (!p.name.empty() && p.name == q.name) {
                    return fail(error, "console port '" + p.name + "' is on both consoles");
                }
            }
        }
    }
    const unsigned slots = kVirtioStockSlots + static_cast<unsigned>(extras);
    const unsigned highest_line = spi_line(kVirtioSpiBase + slots - 1);
    if (highest_line >= irqs_.size()) {
        return fail(error, "the interrupt controller has too few lines for the board");
    }
    if (o.rtc && !o.clock) {
        return fail(error, "the RTC needs a clock");
    }
    if (o.scheduler && o.clock && &o.scheduler->clock() != o.clock) {
        return fail(error, "the scheduler must use the board clock");
    }
    // Pipe services wake the guest from their own threads; without an
    // executor that wake would wait for the guest's next kick.
    Executor* const background = o.executor ? o.executor : o.virtio_executor;
    if (o.vsock && o.vsock_pipe && !background) {
        return fail(error, "vsock pipe services need an executor (BoardOptions::executor)");
    }
    if (o.memory_node) {
        const MemoryRange& m = *o.memory_node;
        if (m.size == 0 || m.base + m.size < m.base) {
            return fail(error, "bad /memory range");
        }
        if (m.base < kDeviceWindowEnd && kDeviceWindowStart < m.base + m.size) {
            return fail(error, "/memory overlaps the device windows");
        }
        if (o.address_space && m.base < kAddressSpaceAreaBase + goldfish::kAddressSpaceAreaSize &&
            kAddressSpaceAreaBase < m.base + m.size) {
            return fail(error, "/memory overlaps the goldfish_address_space area");
        }
    }
    for (unsigned d = 0; d < kDiskCount; d++) {
        const DiskSpec& spec = o.disks[d];
        if (!spec.host_window) continue;
        const MemoryRange& w = *spec.host_window;
        const std::string disk = std::string("disk ") + disk_name(static_cast<Disk>(d));
        if (!spec.backend || !spec.config.read_only) return fail(error, disk + ": a host window needs a read-only disk");
        if (w.size == 0 || (w.base | w.size) % 4096 || w.base + w.size < w.base ||
            w.size < spec.backend->size_bytes()) {
            return fail(error, disk + ": bad host window");
        }
        if (w.base < kDeviceWindowEnd ||
            (o.address_space && w.base < kAddressSpaceAreaBase + goldfish::kAddressSpaceAreaSize &&
             kAddressSpaceAreaBase < w.base + w.size)) {
            return fail(error, disk + ": the host window overlaps the device windows or areas");
        }
    }
    for (size_t i = 0; i < o.dt_fstab.size(); i++) {
        const DtFstabEntry& e = o.dt_fstab[i];
        if (e.name.empty() || e.name.find_first_of("/@") != std::string::npos) {
            return fail(error, "bad DT fstab entry name '" + e.name + "'");
        }
        for (size_t j = 0; j < i; j++) {
            if (o.dt_fstab[j].name == e.name) {
                return fail(error, "duplicate DT fstab entry '" + e.name + "'");
            }
        }
        for (const auto& [name, value] : e.properties) {
            if (name.empty()) {
                return fail(error, "DT fstab entry '" + e.name + "' has an unnamed property");
            }
        }
    }

    // virtio-mmio slots, empty unless a device is placed.
    std::vector<virtio::VirtioDevice*> devices(slots, nullptr);
    if (o.rng) {
        rng_ = std::make_unique<virtio::VirtioRng>();
        devices[kSlotRng] = rng_.get();
    }
    if (o.net) {
        net_ = std::make_unique<virtio::VirtioNet>(o.net_backend, o.net_config);
        devices[kSlotNet] = net_.get();
    }
    for (unsigned d = 0; d < kDiskCount; d++) {
        const DiskSpec& spec = o.disks[d];
        virtio::BlockBackend* backend = spec.backend;
        if (!backend) {
            placeholder_disks_[d] = std::make_unique<virtio::MemoryBlockBackend>(0, true);
            backend = placeholder_disks_[d].get();
        }
        disks_[d] = std::make_unique<virtio::VirtioBlk>(*backend, spec.config);
        devices[kSlotFirstDisk + d] = disks_[d].get();
    }
    // After a003e00: the vendor genfscon pins virtio0..6 to the stock slots.
    unsigned next = kVirtioStockSlots;
    if (o.vsock) {
        virtio::VirtioVsock::Options vo;
        vo.guest_cid = o.vsock_guest_cid;
        vo.executor = background;
        vsock_ = std::make_unique<virtio::VirtioVsock>(vo);
        if (o.vsock_pipe) {
            goldfish::PipeCore& core = o.pipe_core ? *o.pipe_core : goldfish::PipeCore::global();
            vsock_->listen(virtio::vsock::kPipePort, virtio::vsock_pipe_acceptor(core));
        }
        devices[next++] = vsock_.get();
    }
    if (o.console) {
        virtio::VirtioConsole::Options co;
        co.ports = o.console_ports;
        console_ = std::make_unique<virtio::VirtioConsole>(co);
        devices[next++] = console_.get();
    }
    if (o.console2) {
        virtio::VirtioConsole::Options co;
        co.ports = o.console2_ports;
        console2_ = std::make_unique<virtio::VirtioConsole>(co);
        devices[next++] = console2_.get();
    }
    for (unsigned i = 1; i <= o.touchscreens; i++) {
        virtio::VirtioTouchscreen::Options to;
        to.index = i;
        touchscreens_.push_back(std::make_unique<virtio::VirtioTouchscreen>(to));
        devices[next++] = touchscreens_.back().get();
    }
    if (o.keyboard) {
        keyboard_ = std::make_unique<virtio::VirtioKeyboard>(o.keyboard_name);
        devices[next++] = keyboard_.get();
    }
    if (o.sound) devices[next++] = o.sound;
    if (o.wifi) devices[next++] = o.wifi;
    for (virtio::VirtioDevice* d : o.extra_virtio) {
        devices[next++] = d;
    }
    virtio::VirtioMmioTransport::Options topt;
    topt.trigger = IrqTrigger::Edge;
    topt.executor = o.virtio_executor;
    for (unsigned n = 0; n < slots; n++) {
        const unsigned line = spi_line(kVirtioSpiBase + n);
        configure_line(line, IrqTrigger::Edge);
        slots_.push_back(std::make_unique<virtio::VirtioMmioTransport>(memory_, IrqLine(&irqs_, line),
                                                                      devices[n], topt));
        if (!attach(virtio_slot_base(n), kVirtioMmioStride, *slots_.back(), "virtio_mmio", error)) {
            return false;
        }
    }

    if (o.battery) {
        configure_line(spi_line(kBatterySpi), IrqTrigger::Level);
        battery_ = std::make_unique<goldfish::GoldfishBattery>(IrqLine(&irqs_, spi_line(kBatterySpi)));
        if (!attach(kBatteryBase, goldfish::kBatteryWindowSize, *battery_, "goldfish_battery", error)) {
            return false;
        }
    }
    if (o.pipe) {
        configure_line(spi_line(kPipeSpi), IrqTrigger::Level);
        goldfish::PipeCore& core = o.pipe_core ? *o.pipe_core : goldfish::PipeCore::global();
        pipe_ = std::make_unique<goldfish::GoldfishPipe>(memory_, IrqLine(&irqs_, spi_line(kPipeSpi)), core);
        if (!attach(kPipeBase, goldfish::kPipeWindowSize, *pipe_, "goldfish_pipe", error)) {
            return false;
        }
    }
    if (o.sync) {
        configure_line(spi_line(kSyncSpi), IrqTrigger::Level);
        goldfish::GoldfishSync::Options sopt;
        sopt.scheduler = o.scheduler;
        sync_ = std::make_unique<goldfish::GoldfishSync>(memory_, IrqLine(&irqs_, spi_line(kSyncSpi)), sopt);
        if (!attach(kSyncBase, goldfish::kSyncWindowSize, *sync_, "goldfish_sync", error)) {
            return false;
        }
    }
    if (o.address_space) {
        goldfish::AddressSpaceMemory* host = o.address_space_memory;
        if (!host) {
            anonymous_memory_ = std::make_unique<goldfish::AnonymousAddressSpaceMemory>();
            host = anonymous_memory_.get();
        }
        goldfish::GoldfishAddressSpace::Options aopt;
        aopt.area_base = kAddressSpaceAreaBase;
        address_space_ = std::make_unique<goldfish::GoldfishAddressSpace>(memory_, *host, aopt);
        if (!attach(kAddressSpaceBase, goldfish::kAddressSpaceWindowSize, *address_space_,
                    "goldfish_address_space", error)) {
            return false;
        }
    }
    if (o.rtc) {
        configure_line(spi_line(kRtcSpi), IrqTrigger::Level);
        Pl031::Options ropt;
        ropt.scheduler = o.scheduler;
        if (o.rtc_utc_seconds_at_zero) {
            ropt.utc_seconds_at_zero = *o.rtc_utc_seconds_at_zero;
        } else {
            ropt.utc_seconds_at_zero =
                static_cast<int64_t>(std::time(nullptr)) - static_cast<int64_t>(o.clock->now_ns() / kNsPerSec);
        }
        rtc_ = std::make_unique<Pl031>(*o.clock, IrqLine(&irqs_, spi_line(kRtcSpi)), ropt);
        if (!attach(kRtcBase, kPl031WindowSize, *rtc_, "pl031", error)) {
            return false;
        }
    }
    bus_.seal();
    return true;
}

virtio::VirtioMmioTransport* RanchuBoard::virtio_slot(unsigned slot) const
{
    return slot < slots_.size() ? slots_[slot].get() : nullptr;
}

virtio::VirtioTouchscreen* RanchuBoard::touchscreen(unsigned index) const
{
    return index >= 1 && index <= touchscreens_.size() ? touchscreens_[index - 1].get() : nullptr;
}

virtio::VirtioBlk* RanchuBoard::disk(Disk disk) const
{
    return disks_[static_cast<unsigned>(disk)].get();
}

void RanchuBoard::reset()
{
    // Lines first: a model that asserts a line during its own reset keeps it.
    for (unsigned line : lines_) {
        irqs_.reset_line(line);
    }
    for (auto& slot : slots_) {
        slot->mmio_write(virtio::mmio_reg::kStatus, 4, 0);
    }
    if (battery_) battery_->reset();
    if (pipe_) pipe_->reset();
    if (sync_) sync_->reset();
    if (address_space_) address_space_->reset();
    if (rtc_) rtc_->reset();
}

std::string PlatformDevice::sysfs_path() const
{
    std::string path = "/devices/platform/" + name;
    if (virtio_index >= 0) {
        path += "/virtio" + std::to_string(virtio_index);
        if (!block_name.empty()) {
            path += "/block/" + block_name;
        } else if (virtio_device_id == virtio::kDeviceIdNet) {
            path += "/net";
        }
    }
    return path;
}

std::vector<PlatformDevice> RanchuBoard::platform_devices() const
{
    std::vector<PlatformDevice> out;
    const Fdt fdt = device_tree();
    int next_virtio = 0;
    char next_disk = 'a';
    for (const auto& node : fdt.root().children()) {
        const FdtProperty* reg = node->prop("reg");
        const FdtProperty* compat = node->prop("compatible");
        if (!reg || !compat) continue;
        const auto cells = reg->cells();
        const auto compats = compat->strings();
        if (!cells || cells->size() < 2 || !compats || compats->empty()) continue;
        PlatformDevice d;
        d.address = (uint64_t{(*cells)[0]} << 32) | (*cells)[1];
        d.name = unit_name("", d.address).substr(1) + "." + std::string(node->base_name());
        d.compatible = compats->front();
        if (d.compatible == "virtio,mmio") {
            const MmioRegion* region = bus_.find(d.address);
            const uint32_t id = region ? static_cast<uint32_t>(
                                             region->device->mmio_read(virtio::mmio_reg::kDeviceId, 4))
                                       : 0;
            if (id == virtio::kDeviceIdNone) continue;  // virtio_mmio_probe() gives up
            d.virtio_index = next_virtio++;
            d.virtio_device_id = id;
            if (id == virtio::kDeviceIdBlock) d.block_name = std::string("vd") + next_disk++;
        }
        out.push_back(std::move(d));
    }
    return out;
}

Fdt RanchuBoard::device_tree() const
{
    const BoardOptions& o = options_;
    Fdt fdt;
    FdtNode& root = fdt.root();
    root.set_u32("interrupt-parent", kIntcPhandle);
    root.set_u32("#size-cells", 2);
    root.set_u32("#address-cells", 2);
    root.set_string("compatible", "linux,ranchu");

    // virtio-mmio slots in ascending address order, as in the stock DTB:
    // Linux probes them in this order and numbers only the slots that hold
    // a device, so rng = virtio0, net = virtio1, vda..vde = virtio2..6.
    for (unsigned n = 0; n < slots_.size(); n++) {
        FdtNode& node = root.add_child(unit_name("virtio_mmio", virtio_slot_base(n)));
        node.set_empty("dma-coherent");
        set_spi(node, kVirtioSpiBase + n, kDtIrqEdgeRising);
        set_reg(node, virtio_slot_base(n), kVirtioMmioStride);
        node.set_string("compatible", "virtio,mmio");
        if (n >= kSlotFirstDisk && n < kSlotFirstDisk + kDiskCount) {
            if (const auto& w = o.disks[n - kSlotFirstDisk].host_window) {
                node.set_cells("van,host-window",
                               {static_cast<uint32_t>(w->base >> 32), static_cast<uint32_t>(w->base),
                                static_cast<uint32_t>(w->size >> 32), static_cast<uint32_t>(w->size)});
            }
        }
    }

    // goldfish devices in the stock order (descending addresses).
    if (sync_) {
        FdtNode& node = root.add_child(unit_name("goldfish_sync", kSyncBase));
        set_spi(node, kSyncSpi, kDtIrqLevelHigh);
        set_reg(node, kSyncBase, goldfish::kSyncWindowSize);
        node.set_strings("compatible", {"google,goldfish-sync", "generic,goldfish-sync"});
    }
    if (pipe_) {
        FdtNode& node = root.add_child(unit_name("goldfish_pipe", kPipeBase));
        set_spi(node, kPipeSpi, kDtIrqLevelHigh);
        set_reg(node, kPipeBase, goldfish::kPipeWindowSize);
        node.set_strings("compatible", {"google,android-pipe", "generic,android-pipe"});
    }
    if (battery_) {
        FdtNode& node = root.add_child(unit_name("goldfish_battery", kBatteryBase));
        set_spi(node, kBatterySpi, kDtIrqLevelHigh);
        set_reg(node, kBatteryBase, goldfish::kBatteryWindowSize);
        node.set_strings("compatible", {"google,goldfish-battery", "generic,goldfish-battery"});
    }
    if (address_space_) {
        // Not in the stock DT (stock binds it over PCI 607d:f153): reg[0] is
        // the register window, reg[1] the address area; no interrupt.
        FdtNode& node = root.add_child(unit_name("goldfish_address_space", kAddressSpaceBase));
        node.set_cells("reg", {0, static_cast<uint32_t>(kAddressSpaceBase), 0, goldfish::kAddressSpaceWindowSize,
                               static_cast<uint32_t>(kAddressSpaceAreaBase >> 32),
                               static_cast<uint32_t>(kAddressSpaceAreaBase),
                               static_cast<uint32_t>(goldfish::kAddressSpaceAreaSize >> 32),
                               static_cast<uint32_t>(goldfish::kAddressSpaceAreaSize)});
        node.set_string("compatible", "van,goldfish-address-space");
    }
    if (rtc_) {
        FdtNode& node = root.add_child(unit_name("pl031", kRtcBase));
        node.set_string("clock-names", "apb_pclk");
        node.set_u32("clocks", kApbClockPhandle);
        set_spi(node, kRtcSpi, kDtIrqLevelHigh);
        set_reg(node, kRtcBase, kPl031WindowSize);
        node.set_strings("compatible", {"arm,pl031", "arm,primecell"});
    }

    // The UML kernel's interrupt controller (devices/README.md): GIC-style
    // three-cell specifiers, hwirq = 32 + SPI (16 + PPI).
    {
        FdtNode& node = root.add_child("intc");
        node.set_u32("phandle", kIntcPhandle);
        node.set_string("compatible", "van,uml-intc");
        node.set_u32("#address-cells", 2);
        node.set_empty("interrupt-controller");
        node.set_u32("#interrupt-cells", 3);
    }
    {
        FdtNode& node = root.add_child("apb-pclk");
        node.set_u32("phandle", kApbClockPhandle);
        node.set_string("clock-output-names", "clk24mhz");
        node.set_u32("clock-frequency", kApbClockHz);
        node.set_u32("#clock-cells", 0);
        node.set_string("compatible", "fixed-clock");
    }
    if (o.memory_node) {
        FdtNode& node = root.add_child(unit_name("memory", o.memory_node->base));
        set_reg(node, o.memory_node->base, o.memory_node->size);
        node.set_string("device_type", "memory");
    }
    {
        FdtNode& node = root.add_child("chosen");
        if (o.initrd_start && o.initrd_end) {
            set_address_or_cell(node, "linux,initrd-end", *o.initrd_end);
            set_address_or_cell(node, "linux,initrd-start", *o.initrd_start);
        }
        node.set_string("bootargs", o.bootargs);
    }
    {
        FdtNode& android = root.add_child("firmware").add_child("android");
        android.set_string("hardware", "ranchu");
        android.set_string("compatible", "android,firmware");
        if (!o.dt_fstab.empty()) {
            FdtNode& fstab = android.add_child("fstab");
            fstab.set_string("compatible", "android,fstab");
            for (const DtFstabEntry& e : o.dt_fstab) {
                FdtNode& entry = fstab.add_child(e.name);
                for (const auto& [name, value] : e.properties) {
                    entry.set_string(name, value);
                }
            }
        }
    }
    return fdt;
}

}  // namespace van::devices::ranchu

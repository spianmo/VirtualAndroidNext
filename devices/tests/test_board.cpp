// SPDX-License-Identifier: GPL-2.0-or-later
#include <algorithm>
#include <cinttypes>
#include <set>
#include <string>
#include <vector>

#include "check.h"
#include "fake_guest.h"
#include "van/devices/event_loop.h"
#include "van/devices/ranchu_board.h"
#include "virtio_driver.h"
#include "vsock_guest.h"

using namespace van::devices;
using namespace van::devices::ranchu;
using van_test::FakeGuest;

namespace {

std::string hex_name(uint64_t addr, const std::string& base)
{
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%" PRIx64 ".%s", addr, base.c_str());
    return buf;
}

uint64_t reg_address(const FdtNode& n)
{
    auto cells = n.prop("reg")->cells();
    return (uint64_t{(*cells)[0]} << 32) | (*cells)[1];
}

struct Rig {
    FakeGuest guest;
    HostClock clock;
    EventLoop loop{clock};  // outlives the board
    IrqController irqs;
    std::unique_ptr<RanchuBoard> board;
    explicit Rig(BoardOptions o = BoardOptions::for_api_level(37))
    {
        o.clock = &clock;
        if (!o.executor) o.executor = &loop;
        o.rtc_utc_seconds_at_zero = 0;
        std::string error;
        board = RanchuBoard::create(guest.memory, irqs, o, &error);
        if (!board) std::fprintf(stderr, "create: %s\n", error.c_str());
    }
};

// A device of one ID without queues: stands in for the embedder's sound
// and Wi-Fi models.
class StubDevice final : public virtio::VirtioDevice {
public:
    explicit StubDevice(uint32_t id) : id_(id) {}
    uint32_t device_id() const override { return id_; }
    uint64_t device_features() const override { return 0; }
    unsigned num_queues() const override { return 0; }
    void queue_notify(virtio::VirtioTransport& transport, unsigned index) override
    {
        (void)transport;
        (void)index;
    }

private:
    uint32_t id_;
};

// What Linux does with the DT: of_platform_populate() names each top-level
// node "<unit address>.<node name>" and probes in DT order; virtio_mmio
// skips device ID 0 and register_virtio_device() hands out virtioN in probe
// order. Returns the sysfs paths the vendor genfscon relies on.
std::vector<std::string> simulate_linux(const RanchuBoard& board, const Fdt& fdt)
{
    std::vector<std::string> paths;
    unsigned next_virtio = 0;
    unsigned next_vd = 0;
    for (const auto& node : fdt.root().children()) {
        if (!node->prop("reg") || !node->prop("compatible")) continue;
        const uint64_t addr = reg_address(*node);
        const std::string dev = hex_name(addr, std::string(node->base_name()));
        const std::string compat = node->prop("compatible")->strings()->front();
        if (compat == "virtio,mmio") {
            const uint64_t id = *board.bus().read_phys(addr + virtio::mmio_reg::kDeviceId, 4);
            if (id == 0) continue;
            const std::string v = "/devices/platform/" + dev + "/virtio" + std::to_string(next_virtio++);
            if (id == virtio::kDeviceIdBlock) {
                paths.push_back(v + "/block/vd" + std::string(1, static_cast<char>('a' + next_vd++)));
            } else if (id == virtio::kDeviceIdNet) {
                paths.push_back(v + "/net");
            } else {
                paths.push_back(v);
            }
        } else if (compat == "google,goldfish-battery") {
            paths.push_back("/devices/platform/" + dev + "/power_supply/battery");
        } else if (compat == "arm,pl031") {
            paths.push_back("/devices/platform/" + dev + "/rtc/rtc0");
        } else {
            paths.push_back("/devices/platform/" + dev);
        }
    }
    return paths;
}

}  // namespace

TEST(stock_layout_on_the_bus)
{
    Rig rig;
    REQUIRE(rig.board != nullptr);
    const MmioBus& bus = rig.board->bus();
    CHECK(bus.sealed());
    // 32 stock slots, then vsock, console, touchscreen 1, keyboard.
    CHECK_EQ(rig.board->virtio_slot_count(), 36u);
    for (unsigned n = 0; n < 32; n++) {
        const MmioRegion* r = bus.find(0xa000000 + 0x200 * uint64_t{n});
        REQUIRE(r != nullptr);
        CHECK_EQ(r->size, 0x200u);
        CHECK_EQ(*bus.read_phys(r->base, 4), virtio::kMmioMagic);
        const uint64_t id = *bus.read_phys(r->base + virtio::mmio_reg::kDeviceId, 4);
        const uint64_t want = n == kSlotRng ? virtio::kDeviceIdEntropy
                              : n == kSlotNet ? virtio::kDeviceIdNet
                              : n >= kSlotFirstDisk ? virtio::kDeviceIdBlock
                                                    : 0;
        CHECK_EQ(id, want);
    }
    const uint32_t extra_ids[] = {virtio::kDeviceIdVsock, virtio::kDeviceIdConsole, virtio::kDeviceIdInput,
                                  virtio::kDeviceIdInput};
    for (unsigned n = 32; n < 36; n++) {
        CHECK_EQ(*bus.read_phys(virtio_slot_base(n) + virtio::mmio_reg::kDeviceId, 4), extra_ids[n - 32]);
    }
    CHECK_EQ(virtio_slot_base(32), 0xa004000u);
    CHECK_EQ(virtio_slot_base(kSlotRng), 0xa003200u);
    CHECK_EQ(virtio_slot_base(kSlotNet), 0xa003400u);
    CHECK_EQ(virtio_slot_base(kSlotFirstDisk), 0xa003600u);
    CHECK_EQ(virtio_slot_base(kSlotFirstDisk + 4), 0xa003e00u);
    CHECK_EQ(bus.find(0xa040000)->size, 0x1000u);
    CHECK_STR(bus.find(0xa040000)->name, "goldfish_battery");
    CHECK_EQ(bus.find(0xa070000)->size, 0x2000u);
    CHECK_STR(bus.find(0xa070000)->name, "goldfish_sync");
    CHECK(bus.find(0xa060000) == nullptr);  // tier 1: no MMIO pipe
    CHECK_STR(bus.find(0x9010000)->name, "pl031");
    CHECK_STR(bus.find(kAddressSpaceBase)->name, "goldfish_address_space");
    CHECK(rig.board->pipe() == nullptr);
    CHECK(rig.board->sync() != nullptr);
    CHECK(rig.board->address_space() != nullptr);
    CHECK_EQ(rig.board->address_space()->area_base(), 0x800000000ull);
}

TEST(interrupt_lines)
{
    Rig rig;
    REQUIRE(rig.board != nullptr);
    // SPI n is line 32 + n; virtio slot n is SPI 32 + n, edge.
    CHECK_EQ(spi_line(kVirtioSpiBase + kSlotFirstDisk), 32u + 59);
    for (unsigned n = 0; n < 32; n++) CHECK(rig.irqs.trigger(64 + n) == IrqTrigger::Edge);
    CHECK(rig.irqs.trigger(32 + 17) == IrqTrigger::Level);
    CHECK(rig.irqs.trigger(32 + 21) == IrqTrigger::Level);
    CHECK(rig.irqs.trigger(32 + 2) == IrqTrigger::Level);
    // The battery drives SPI 17.
    rig.irqs.unmask(32 + 17);
    rig.board->battery()->mmio_write(goldfish::battery_reg::kIntEnable, 4, 3);
    goldfish::BatteryState s = rig.board->battery()->state();
    s.capacity_percent = 1;
    rig.board->battery()->update(s);
    CHECK(rig.irqs.pending(32 + 17));
    // A virtio interrupt on a disk pulses SPI 59 + 32.
    virtio::VirtioMmioTransport* vda = rig.board->virtio_slot(kSlotFirstDisk);
    rig.irqs.unmask(32 + 59);
    vda->run_locked([](virtio::VirtioTransport& t) { t.notify_config(); });  // not live: no-op
    CHECK(!rig.irqs.pending(32 + 59));
}

TEST(device_tree_matches_the_stock_contract)
{
    Rig rig;
    REQUIRE(rig.board != nullptr);
    const std::vector<uint8_t> blob = rig.board->dtb();
    std::string error;
    auto fdt = Fdt::parse(blob, &error);
    REQUIRE(fdt.has_value());
    const FdtNode& root = fdt->root();
    CHECK_STR(*root.prop("compatible")->string(), "linux,ranchu");
    CHECK_EQ(*root.prop("#address-cells")->u32(), 2u);
    CHECK_EQ(*root.prop("#size-cells")->u32(), 2u);
    CHECK_EQ(*root.prop("interrupt-parent")->u32(), kIntcPhandle);

    // virtio_mmio nodes ascending, as in the stock DTB.
    uint64_t last = 0;
    unsigned virtio_nodes = 0;
    for (const auto& n : root.children()) {
        if (n->base_name() != "virtio_mmio") continue;
        const uint64_t a = reg_address(*n);
        CHECK(a > last || virtio_nodes == 0);
        last = a;
        auto irq = n->prop("interrupts")->cells();
        REQUIRE(irq.has_value() && irq->size() == 3);
        CHECK_EQ((*irq)[0], 0u);
        CHECK_EQ((*irq)[1], 32u + virtio_nodes);
        CHECK_EQ((*irq)[2], 1u);
        CHECK(n->prop("dma-coherent") != nullptr);
        virtio_nodes++;
    }
    CHECK_EQ(virtio_nodes, 36u);

    const FdtNode* batt = fdt->find("/goldfish_battery@a040000");
    REQUIRE(batt != nullptr);
    CHECK_STR((*batt->prop("compatible")->strings())[0], "google,goldfish-battery");
    CHECK((*batt->prop("interrupts")->cells()) == std::vector<uint32_t>({0, 17, 4}));
    const FdtNode* sync = fdt->find("/goldfish_sync@a070000");
    REQUIRE(sync != nullptr);
    CHECK((*sync->prop("interrupts")->cells()) == std::vector<uint32_t>({0, 21, 4}));
    CHECK((*sync->prop("reg")->cells()) == std::vector<uint32_t>({0, 0xa070000, 0, 0x2000}));
    CHECK(fdt->find("/goldfish_pipe@a060000") == nullptr);
    const FdtNode* rtc = fdt->find("/pl031@9010000");
    REQUIRE(rtc != nullptr);
    CHECK((*rtc->prop("interrupts")->cells()) == std::vector<uint32_t>({0, 2, 4}));
    CHECK_STR(*rtc->prop("clock-names")->string(), "apb_pclk");
    CHECK_EQ(*rtc->prop("clocks")->u32(), kApbClockPhandle);
    CHECK_EQ(*fdt->find("/apb-pclk")->prop("phandle")->u32(), kApbClockPhandle);
    const FdtNode* as = fdt->find("/goldfish_address_space@a080000");
    REQUIRE(as != nullptr);
    CHECK_STR(*as->prop("compatible")->string(), "van,goldfish-address-space");
    CHECK(as->prop("interrupts") == nullptr);

    const FdtNode* intc = fdt->find("/intc");
    REQUIRE(intc != nullptr);
    CHECK_STR(*intc->prop("compatible")->string(), "van,uml-intc");
    CHECK(intc->prop("interrupt-controller") != nullptr);
    CHECK_EQ(*intc->prop("#interrupt-cells")->u32(), 3u);
    CHECK_EQ(*intc->prop("phandle")->u32(), kIntcPhandle);

    const FdtNode* android = fdt->find("/firmware/android");
    REQUIRE(android != nullptr);
    CHECK_STR(*android->prop("compatible")->string(), "android,firmware");
    CHECK_STR(*android->prop("hardware")->string(), "ranchu");
    CHECK(fdt->find("/firmware/android/fstab") == nullptr);

    // No /memory node unless asked for: UML sets up physmem itself.
    for (const auto& n : root.children()) CHECK(n->base_name() != "memory");
    CHECK(fdt->find("/chosen") != nullptr);
}

TEST(optional_memory_node)
{
    BoardOptions o = BoardOptions::for_api_level(37);
    o.memory_node = MemoryRange{0x100000000ull, 0x100000000ull};  // 4 GiB at 4 GiB
    Rig rig(o);
    REQUIRE(rig.board != nullptr);
    const auto fdt = rig.board->device_tree();
    const FdtNode* mem = fdt.find("/memory@100000000");
    REQUIRE(mem != nullptr);
    CHECK((*mem->prop("reg")->cells()) == std::vector<uint32_t>({1, 0, 1, 0}));
    CHECK_STR(*mem->prop("device_type")->string(), "memory");
}

TEST(disk_host_windows)
{
    // a read-only system disk and a read-write userdata disk
    virtio::MemoryBlockBackend system(64 * 4096, true), userdata(16 * 4096, false);
    {
        BoardOptions o = BoardOptions::for_api_level(37);
        o.disks[0].backend = &system;
        o.disks[0].config.read_only = true;
        o.disks[0].host_window = MemoryRange{0x100000000ull, 64 * 4096};
        o.disks[2].backend = &userdata;
        Rig rig(o);
        REQUIRE(rig.board != nullptr);
        const auto fdt = rig.board->device_tree();
        const FdtNode* vda = fdt.find("/virtio_mmio@a003600");
        REQUIRE(vda != nullptr);
        REQUIRE(vda->prop("van,host-window") != nullptr);
        CHECK((*vda->prop("van,host-window")->cells()) == std::vector<uint32_t>({1, 0, 0, 64 * 4096}));
        CHECK(fdt.find("/virtio_mmio@a003a00")->prop("van,host-window") == nullptr);
    }
    // refused: a writable disk, a window smaller than the disk, unaligned,
    // over the device windows or the goldfish_address_space area
    const struct {
        unsigned slot;
        MemoryRange window;
    } bad[] = {
        {2, {0x100000000ull, 16 * 4096}},
        {0, {0x100000000ull, 63 * 4096}},
        {0, {0x100000800ull, 64 * 4096}},
        {0, {0x0a000000ull, 64 * 4096}},
        {0, {0x800000000ull, 64 * 4096}},
    };
    for (const auto& b : bad) {
        BoardOptions o = BoardOptions::for_api_level(37);
        o.disks[0].backend = &system;
        o.disks[0].config.read_only = true;
        o.disks[2].backend = &userdata;
        o.disks[b.slot].host_window = b.window;
        Rig rig(o);
        CHECK(rig.board == nullptr);
    }
}

TEST(linux_probe_order_gives_the_genfscon_paths)
{
    Rig rig;
    REQUIRE(rig.board != nullptr);
    const auto fdt = rig.board->device_tree();
    const std::vector<std::string> paths = simulate_linux(*rig.board, fdt);
    const std::set<std::string> got(paths.begin(), paths.end());
    // From the stock vendor sepolicy (genfs_contexts), arm64 entries.
    for (const char* want : {
             "/devices/platform/a003600.virtio_mmio/virtio2/block/vda",
             "/devices/platform/a003800.virtio_mmio/virtio3/block/vdb",
             "/devices/platform/a003a00.virtio_mmio/virtio4/block/vdc",
             "/devices/platform/a003c00.virtio_mmio/virtio5/block/vdd",
             "/devices/platform/a003e00.virtio_mmio/virtio6/block/vde",
             "/devices/platform/a003400.virtio_mmio/virtio1/net",
             "/devices/platform/a003200.virtio_mmio/virtio0",
             "/devices/platform/a040000.goldfish_battery/power_supply/battery",
             "/devices/platform/9010000.pl031/rtc/rtc0",
             "/devices/platform/a070000.goldfish_sync",
         }) {
        if (!got.count(want)) van_test::fail(__FILE__, __LINE__, std::string("missing ") + want);
    }
    // androidboot.boot_devices and the metadata by-name link.
    CHECK(fdt.find("/virtio_mmio@a003600") != nullptr);
    CHECK(fdt.find("/virtio_mmio@a003c00") != nullptr);
}

TEST(platform_devices_as_linux_names_them)
{
    Rig rig;
    REQUIRE(rig.board != nullptr);
    const auto devices = rig.board->platform_devices();
    // The board's own listing agrees with the independent simulation.
    std::vector<std::string> paths;
    for (const PlatformDevice& d : devices) paths.push_back(d.sysfs_path());
    std::vector<std::string> simulated = simulate_linux(*rig.board, rig.board->device_tree());
    for (std::string& p : simulated) {
        // simulate_linux() names the battery and RTC children; drop them.
        for (const char* child : {"/power_supply/battery", "/rtc/rtc0"}) {
            const size_t at = p.find(child);
            if (at != std::string::npos) p.erase(at);
        }
    }
    CHECK(paths == simulated);
    // 7 stock virtio + 4 after a003e00 + sync, battery, address space, RTC.
    REQUIRE(devices.size() == 11 + 4);
    CHECK_STR(devices[0].name, "a003200.virtio_mmio");
    CHECK_EQ(devices[0].virtio_index, 0);
    CHECK_EQ(devices[0].virtio_device_id, virtio::kDeviceIdEntropy);
    CHECK_STR(devices[1].sysfs_path(), "/devices/platform/a003400.virtio_mmio/virtio1/net");
    CHECK_STR(devices[2].sysfs_path(), "/devices/platform/a003600.virtio_mmio/virtio2/block/vda");
    CHECK_STR(devices[6].block_name, "vde");
    // The extra devices follow, as virtio7.., leaving virtio0..6 in place.
    CHECK_STR(devices[7].sysfs_path(), "/devices/platform/a004000.virtio_mmio/virtio7");
    CHECK_EQ(devices[7].virtio_device_id, virtio::kDeviceIdVsock);
    CHECK_STR(devices[8].sysfs_path(), "/devices/platform/a004200.virtio_mmio/virtio8");
    CHECK_EQ(devices[8].virtio_device_id, virtio::kDeviceIdConsole);
    CHECK_STR(devices[9].sysfs_path(), "/devices/platform/a004400.virtio_mmio/virtio9");
    CHECK_STR(devices[10].sysfs_path(), "/devices/platform/a004600.virtio_mmio/virtio10");
    CHECK_STR(devices[11].name, "a070000.goldfish_sync");
    CHECK_EQ(devices[11].virtio_index, -1);
    CHECK_STR(devices[14].sysfs_path(), "/devices/platform/9010000.pl031");
}

TEST(bootargs_initrd_and_extra_virtio)
{
    BoardOptions o = BoardOptions::for_api_level(37);
    o.bootargs = "console=hvc0 androidboot.hardware=ranchu";
    o.initrd_start = 0x48000000;
    o.initrd_end = 0x481c1ec0;
    virtio::VirtioRng extra_rng;
    o.extra_virtio.push_back(&extra_rng);
    Rig rig(o);
    REQUIRE(rig.board != nullptr);
    const auto fdt = rig.board->device_tree();
    const FdtNode* chosen = fdt.find("/chosen");
    REQUIRE(chosen != nullptr);
    CHECK_STR(*chosen->prop("bootargs")->string(), "console=hvc0 androidboot.hardware=ranchu");
    CHECK_EQ(*chosen->prop("linux,initrd-start")->u32(), 0x48000000u);
    CHECK_EQ(*chosen->prop("linux,initrd-end")->u32(), 0x481c1ec0u);
    CHECK(fdt.find("/memory@40000000") == nullptr);
    // The embedder's device comes after the board's own extras (vsock,
    // console, touchscreen, keyboard): slot 36 = a004800, virtio11.
    CHECK_EQ(rig.board->virtio_slot_count(), 37u);
    const FdtNode* extra = fdt.find("/virtio_mmio@a004800");
    REQUIRE(extra != nullptr);
    CHECK((*extra->prop("interrupts")->cells()) == std::vector<uint32_t>({0, 68, 1}));
    CHECK_EQ(*rig.board->bus().read_phys(0xa004800 + virtio::mmio_reg::kDeviceId, 4), virtio::kDeviceIdEntropy);
    const auto paths = simulate_linux(*rig.board, fdt);
    CHECK(std::find(paths.begin(), paths.end(), "/devices/platform/a004800.virtio_mmio/virtio11") != paths.end());
    // Without the board's extras it is the first after a003e00.
    BoardOptions bare = BoardOptions::for_api_level(37);
    bare.vsock = bare.console = bare.keyboard = false;
    bare.touchscreens = 0;
    bare.extra_virtio.push_back(&extra_rng);
    Rig rig_bare(bare);
    REQUIRE(rig_bare.board != nullptr);
    CHECK_EQ(rig_bare.board->virtio_slot_count(), 33u);
    CHECK_EQ(*rig_bare.board->bus().read_phys(0xa004000 + virtio::mmio_reg::kDeviceId, 4), virtio::kDeviceIdEntropy);

    BoardOptions big = BoardOptions::for_api_level(37);
    big.initrd_start = 0x100000000ull;
    big.initrd_end = 0x100100000ull;
    Rig rig2(big);
    REQUIRE(rig2.board != nullptr);
    CHECK_EQ(*rig2.board->device_tree().find("/chosen")->prop("linux,initrd-start")->u64(), 0x100000000ull);
}

TEST(second_console_sound_and_wifi_slots)
{
    StubDevice sound(virtio::kDeviceIdSound);
    StubDevice wifi(virtio::kDeviceIdMac80211Hwsim);
    virtio::VirtioRng extra_rng;
    BoardOptions o = BoardOptions::for_api_level(37);
    o.console2 = true;
    o.console2_ports.push_back(virtio::ConsolePortConfig{1, "modem", false, true, 0, 0});
    o.sound = &sound;
    o.wifi = &wifi;
    o.extra_virtio.push_back(&extra_rng);
    Rig rig(o);
    REQUIRE(rig.board != nullptr);
    // vsock, console, console2, touchscreen 1, keyboard, sound, wifi, then
    // the embedder's extra device.
    CHECK_EQ(rig.board->virtio_slot_count(), 40u);
    const uint32_t ids[] = {virtio::kDeviceIdVsock, virtio::kDeviceIdConsole, virtio::kDeviceIdConsole,
                            virtio::kDeviceIdInput, virtio::kDeviceIdInput,   virtio::kDeviceIdSound,
                            virtio::kDeviceIdMac80211Hwsim, virtio::kDeviceIdEntropy};
    const auto fdt = rig.board->device_tree();
    for (unsigned n = 32; n < 40; n++) {
        CHECK_EQ(*rig.board->bus().read_phys(virtio_slot_base(n) + virtio::mmio_reg::kDeviceId, 4), ids[n - 32]);
        char path[64];
        std::snprintf(path, sizeof(path), "/virtio_mmio@%" PRIx64, virtio_slot_base(n));
        const FdtNode* node = fdt.find(path);
        REQUIRE(node != nullptr);
        CHECK((*node->prop("interrupts")->cells()) == std::vector<uint32_t>({0, 32 + n, 1}));
    }
    // Linux numbers the second console virtio9, so its port 1 is vport9p1
    // as on the stock board; the port is on that device only.
    REQUIRE(rig.board->console2() != nullptr);
    CHECK(rig.board->console2() != rig.board->console());
    CHECK(rig.board->console2()->find_port("modem") == rig.board->console2()->port(1));
    CHECK(rig.board->console()->find_port("modem") == nullptr);
    CHECK(rig.board->console2()->find_port("bluetooth") == nullptr);
    const auto devices = rig.board->platform_devices();
    std::vector<std::pair<std::string, uint32_t>> after;
    for (const PlatformDevice& d : devices) {
        if (d.virtio_index >= 7) after.emplace_back(d.sysfs_path(), d.virtio_device_id);
    }
    const std::vector<std::pair<std::string, uint32_t>> want = {
        {"/devices/platform/a004000.virtio_mmio/virtio7", virtio::kDeviceIdVsock},
        {"/devices/platform/a004200.virtio_mmio/virtio8", virtio::kDeviceIdConsole},
        {"/devices/platform/a004400.virtio_mmio/virtio9", virtio::kDeviceIdConsole},
        {"/devices/platform/a004600.virtio_mmio/virtio10", virtio::kDeviceIdInput},
        {"/devices/platform/a004800.virtio_mmio/virtio11", virtio::kDeviceIdInput},
        {"/devices/platform/a004a00.virtio_mmio/virtio12", virtio::kDeviceIdSound},
        {"/devices/platform/a004c00.virtio_mmio/virtio13", virtio::kDeviceIdMac80211Hwsim},
        {"/devices/platform/a004e00.virtio_mmio/virtio14", virtio::kDeviceIdEntropy},
    };
    CHECK(after == want);
    // The stock slots keep their paths.
    Rig plain;
    REQUIRE(plain.board != nullptr);
    std::vector<std::string> stock, here;
    for (const std::string& p : simulate_linux(*plain.board, plain.board->device_tree())) {
        if (p < "/devices/platform/a004000" || p.find("virtio_mmio") == std::string::npos) stock.push_back(p);
    }
    for (const std::string& p : simulate_linux(*rig.board, fdt)) {
        if (p < "/devices/platform/a004000" || p.find("virtio_mmio") == std::string::npos) here.push_back(p);
    }
    CHECK(here == stock);
    // Without them the board is the default one: no console2 and the
    // default slots (stock_layout_on_the_bus).
    CHECK(plain.board->console2() == nullptr);
    CHECK_EQ(plain.board->virtio_slot_count(), 36u);
    // A second console alone (no vsock or first console) takes the first
    // slot after a003e00.
    BoardOptions alone = BoardOptions::for_api_level(37);
    alone.vsock = alone.console = alone.keyboard = false;
    alone.touchscreens = 0;
    alone.console2 = true;
    alone.console2_ports = o.console2_ports;
    Rig rig_alone(alone);
    REQUIRE(rig_alone.board != nullptr);
    CHECK_EQ(rig_alone.board->virtio_slot_count(), 33u);
    CHECK_EQ(*rig_alone.board->bus().read_phys(0xa004000 + virtio::mmio_reg::kDeviceId, 4), virtio::kDeviceIdConsole);
}

TEST(tool_defaults_per_api_level)
{
    // for_api_level() is a default for tools and tests, not the profile.
    const BoardOptions t1 = BoardOptions::for_api_level(37);
    CHECK(!t1.pipe);
    CHECK(t1.sync && t1.battery && t1.address_space && t1.rtc && t1.rng && t1.net);
    CHECK(!t1.memory_node.has_value());
    CHECK(t1.dt_fstab.empty());
    CHECK(BoardOptions::for_api_level(30).pipe);
    CHECK(BoardOptions::for_api_level(32).pipe);
    CHECK(!BoardOptions::for_api_level(33).pipe);
    CHECK(!BoardOptions::for_api_level(28).address_space);
    CHECK(BoardOptions::for_api_level(29).address_space);
    CHECK(BoardOptions::for_api_level(28).dt_fstab.empty());
    // virtio-input from 29 (28 has goldfish_events); vsock and
    // virtio-serial with the stock ports from 31.
    for (int api : {28, 29, 30, 31, 33, 35, 36, 37}) {
        const BoardOptions o = BoardOptions::for_api_level(api);
        CHECK_EQ(o.touchscreens, api >= 29 ? 1u : 0u);
        CHECK_EQ(o.keyboard, api >= 29);
        CHECK_EQ(o.vsock, api >= 31);
        CHECK_EQ(o.console, api >= 31);
        CHECK_EQ(o.console_ports.size(), api >= 36 ? 4u : api >= 31 ? 3u : 0u);
        CHECK_EQ(o.vsock_guest_cid, 77u);
        CHECK(!o.console2 && o.console2_ports.empty());
        CHECK(o.sound == nullptr && o.wifi == nullptr);
    }

    Rig r28(BoardOptions::for_api_level(28));
    REQUIRE(r28.board != nullptr);
    CHECK(r28.board->pipe() != nullptr);
    CHECK(r28.board->address_space() == nullptr);
    const auto fdt = r28.board->device_tree();
    const FdtNode* pipe = fdt.find("/goldfish_pipe@a060000");
    REQUIRE(pipe != nullptr);
    CHECK_STR((*pipe->prop("compatible")->strings())[0], "google,android-pipe");
    CHECK((*pipe->prop("interrupts")->cells()) == std::vector<uint32_t>({0, 20, 4}));
    CHECK(fdt.find("/firmware/android/fstab") == nullptr);
}

TEST(dt_fstab_entries_from_the_profile)
{
    // What the runtime passes from an API 28 profile's [dt_fstab] section.
    BoardOptions o = BoardOptions::for_api_level(28);
    o.dt_fstab.push_back(DtFstabEntry{"vendor",
                                      {{"compatible", "android,vendor"},
                                       {"dev", "/dev/block/platform/a003e00.virtio_mmio/by-name/vendor"},
                                       {"type", "ext4"},
                                       {"mnt_flags", "ro"},
                                       {"fsmgr_flags", "wait"}}});
    o.dt_fstab.push_back(DtFstabEntry{"odm", {{"type", "ext4"}}});
    Rig rig(o);
    REQUIRE(rig.board != nullptr);
    const auto fdt = rig.board->device_tree();
    const FdtNode* fstab = fdt.find("/firmware/android/fstab");
    REQUIRE(fstab != nullptr);
    CHECK_STR(*fstab->prop("compatible")->string(), "android,fstab");
    REQUIRE(fstab->children().size() == 2);
    CHECK_STR(fstab->children()[0]->name(), "vendor");
    CHECK_STR(fstab->children()[1]->name(), "odm");
    const FdtNode* vendor = fdt.find("/firmware/android/fstab/vendor");
    REQUIRE(vendor != nullptr);
    REQUIRE(vendor->props().size() == 5);
    CHECK_STR(vendor->props()[0].name, "compatible");
    CHECK_STR(*vendor->prop("dev")->string(), "/dev/block/platform/a003e00.virtio_mmio/by-name/vendor");
    CHECK_STR(*vendor->prop("fsmgr_flags")->string(), "wait");
    CHECK_STR(*fdt.find("/firmware/android/fstab/odm")->prop("type")->string(), "ext4");
}

TEST(disks_and_reset)
{
    virtio::MemoryBlockBackend system(1 << 20, true), userdata(4 << 20);
    BoardOptions o = BoardOptions::for_api_level(37);
    o.disks[static_cast<unsigned>(Disk::System)].backend = &system;
    o.disks[static_cast<unsigned>(Disk::Userdata)].backend = &userdata;
    o.disks[static_cast<unsigned>(Disk::Userdata)].config.serial = "userdata";
    Rig rig(o);
    REQUIRE(rig.board != nullptr);
    CHECK(rig.board->disk(Disk::System)->read_only());
    CHECK_EQ(rig.board->disk(Disk::System)->capacity_sectors(), 2048u);
    CHECK_EQ(rig.board->disk(Disk::Userdata)->capacity_sectors(), 8192u);
    CHECK_EQ(rig.board->disk(Disk::Cache)->capacity_sectors(), 0u);  // placeholder
    CHECK_STR(disk_name(Disk::Metadata), "vdd");

    // Probe vdc like Linux, then reset the board.
    van_test::VirtioDriver d(*rig.board->virtio_slot(kSlotFirstDisk + 2), rig.guest);
    REQUIRE(d.probe(0, {128}));
    CHECK(rig.board->virtio_slot(kSlotFirstDisk + 2)->status() & virtio::kStatusDriverOk);
    // The kernel unmasked lines; one has a latched edge, one a level.
    const unsigned vdc_line = spi_line(kVirtioSpiBase + kSlotFirstDisk + 2);
    const unsigned battery_line = spi_line(kBatterySpi);
    rig.irqs.unmask(vdc_line);
    rig.irqs.unmask(battery_line);
    rig.irqs.pulse(vdc_line);
    rig.irqs.set_level(battery_line, true);
    CHECK(rig.irqs.pending(vdc_line) && rig.irqs.pending(battery_line));
    rig.board->reset();
    CHECK_EQ(rig.board->virtio_slot(kSlotFirstDisk + 2)->status(), 0u);
    // The rebooted kernel finds its lines masked and quiet, wiring intact.
    for (unsigned line : {vdc_line, battery_line}) {
        CHECK(rig.irqs.masked(line));
        CHECK(!rig.irqs.latched(line));
        CHECK(!rig.irqs.asserted(line));
    }
    CHECK(rig.irqs.trigger(vdc_line) == IrqTrigger::Edge);
    CHECK(rig.irqs.trigger(battery_line) == IrqTrigger::Level);
    rig.irqs.unmask(vdc_line);
    CHECK(!rig.irqs.pending(vdc_line));
}

TEST(bad_options_are_refused)
{
    FakeGuest g;
    std::string error;
    {
        IrqController irqs;
        BoardOptions o = BoardOptions::for_api_level(37);  // RTC without a clock
        CHECK(RanchuBoard::create(g.memory, irqs, o, &error) == nullptr);
        CHECK(!error.empty());
    }
    HostClock clock;
    EventLoop loop(clock);
    {
        IrqController small(64);
        BoardOptions o = BoardOptions::for_api_level(37);
        o.clock = &clock;
        o.executor = &loop;
        CHECK(RanchuBoard::create(g.memory, small, o, &error) == nullptr);
    }
    auto refused = [&](BoardOptions o) {
        IrqController irqs;
        o.clock = &clock;
        o.executor = &loop;
        error.clear();
        const bool ok = RanchuBoard::create(g.memory, irqs, o, &error) == nullptr;
        if (ok) CHECK(!error.empty());
        return ok;
    };
    {
        BoardOptions o = BoardOptions::for_api_level(37);
        o.memory_node = MemoryRange{0, 4ull << 30};  // covers the device windows
        CHECK(refused(o));
    }
    {
        BoardOptions o = BoardOptions::for_api_level(37);
        o.memory_node = MemoryRange{0x100000000ull, 64ull << 30};  // into the address-space area
        CHECK(refused(o));
    }
    {
        BoardOptions o = BoardOptions::for_api_level(37);
        o.memory_node = MemoryRange{0x100000000ull, 0};
        CHECK(refused(o));
    }
    {
        // The sound and Wi-Fi slots take their device kinds only; a port
        // name is on one console only.
        StubDevice rng_id(virtio::kDeviceIdEntropy);
        StubDevice sound(virtio::kDeviceIdSound);
        BoardOptions o = BoardOptions::for_api_level(37);
        o.sound = &rng_id;
        CHECK(refused(o));
        CHECK(error.find("virtio-snd") != std::string::npos);
        o.sound = nullptr;
        o.wifi = &sound;
        CHECK(refused(o));
        CHECK(error.find("mac80211_hwsim") != std::string::npos);
        o.wifi = nullptr;
        o.console2 = true;
        o.console2_ports.push_back(virtio::ConsolePortConfig{1, "bluetooth", false, true, 0, 0});
        CHECK(refused(o));
        CHECK(error.find("both consoles") != std::string::npos);
        o.console2_ports[0].name = "modem";
        CHECK(!refused(o));
    }
    {
        BoardOptions o = BoardOptions::for_api_level(37);
        o.dt_fstab.push_back(DtFstabEntry{"", {{"type", "ext4"}}});
        CHECK(refused(o));
        o.dt_fstab = {DtFstabEntry{"vendor", {}}, DtFstabEntry{"vendor", {}}};
        CHECK(refused(o));
        o.dt_fstab = {DtFstabEntry{"vendor", {{"", "x"}}}};
        CHECK(refused(o));
    }
    {
        // Without a /memory node the board does not constrain RAM: UML's
        // physmem may start at guest-physical 0 and span the device windows.
        IrqController irqs;
        BoardOptions o = BoardOptions::for_api_level(37);
        o.clock = &clock;
        o.executor = &loop;
        CHECK(RanchuBoard::create(g.memory, irqs, o, &error) != nullptr);
    }
    {
        // Pipe services over vsock wake the guest from host threads: they
        // need an executor (virtio_executor serves when executor is unset).
        IrqController irqs;
        BoardOptions o = BoardOptions::for_api_level(37);
        o.clock = &clock;
        error.clear();
        CHECK(RanchuBoard::create(g.memory, irqs, o, &error) == nullptr);
        CHECK(error.find("executor") != std::string::npos);
        o.virtio_executor = &loop;
        CHECK(RanchuBoard::create(g.memory, irqs, o, &error) != nullptr);
        o.virtio_executor = nullptr;
        o.vsock_pipe = false;
        CHECK(RanchuBoard::create(g.memory, irqs, o, &error) != nullptr);
    }
    loop.stop();
}

TEST(extra_devices_never_move_labelled_paths)
{
    // For every API level's default set, the paths of the stock slots are
    // the ones of the bare stock board: extras only add virtio7 and up.
    BoardOptions bare = BoardOptions::for_api_level(37);
    bare.vsock = bare.console = bare.keyboard = false;
    bare.touchscreens = 0;
    Rig base(bare);
    REQUIRE(base.board != nullptr);
    const std::vector<std::string> stock = simulate_linux(*base.board, base.board->device_tree());
    for (int api = 28; api <= 37; api++) {
        BoardOptions o = BoardOptions::for_api_level(api);
        o.touchscreens = api >= 29 ? kMaxTouchscreens : 0;
        o.pipe = false;
        o.address_space = true;
        Rig rig(o);
        REQUIRE(rig.board != nullptr);
        const std::vector<std::string> paths = simulate_linux(*rig.board, rig.board->device_tree());
        std::vector<std::string> kept;
        for (const std::string& p : paths) {
            if (p.find("virtio_mmio") == std::string::npos || p < "/devices/platform/a004000") {
                kept.push_back(p);
            } else {
                // a004000 and up: virtio7 or later.
                const size_t at = p.find("/virtio", p.find(".virtio_mmio") + 12);
                REQUIRE(at != std::string::npos);
                CHECK(std::stoi(p.substr(at + 7)) >= 7);
            }
        }
        CHECK(kept == stock);
    }
    std::string error;
    BoardOptions many = BoardOptions::for_api_level(37);
    many.touchscreens = kMaxTouchscreens + 1;
    HostClock clock;
    many.clock = &clock;
    many.vsock_pipe = false;
    IrqController irqs;
    FakeGuest g;
    CHECK(RanchuBoard::create(g.memory, irqs, many, &error) == nullptr);
}

TEST(tier1_devices_on_the_board)
{
    goldfish::PipeCore core;
    virtio::LoopbackNetBackend loop;
    BoardOptions o = BoardOptions::for_api_level(37);
    o.pipe_core = &core;
    o.net_backend = &loop;
    Rig rig(o);
    REQUIRE(rig.board != nullptr);
    // Network: the backend's link state, the emulator's MAC.
    REQUIRE(rig.board->net() != nullptr);
    CHECK(rig.board->net()->link_up());
    CHECK_EQ(rig.board->virtio_slot(kSlotNet)->mmio_read(virtio::mmio_reg::kConfig, 1), 0x52u);
    // Input: the idc names.
    REQUIRE(rig.board->touchscreen(1) != nullptr);
    CHECK_STR(rig.board->touchscreen(1)->config().name, "virtio_input_multi_touch_1");
    CHECK(rig.board->touchscreen(2) == nullptr);
    REQUIRE(rig.board->keyboard() != nullptr);
    CHECK_STR(rig.board->keyboard()->config().name, "qwerty2");
    // Console: the stock ports.
    REQUIRE(rig.board->console() != nullptr);
    CHECK(rig.board->console()->find_port("uwb") != nullptr);
    CHECK(rig.board->console()->find_port("bluetooth") != nullptr);
    // vsock: CID 77, pipe services on 5000, 5001 refused.
    REQUIRE(rig.board->vsock() != nullptr);
    CHECK_EQ(rig.board->vsock()->guest_cid(), 77u);
    van_test::GuestVsock gv(*rig.board->virtio_slot(32), rig.guest);
    REQUIRE(gv.probe(16));
    namespace vs = virtio::vsock;
    gv.send(gv.to_host(4000, vs::kPingPort, vs::kOpRequest));
    van_test::VsockPacket p;
    CHECK(gv.take(vs::kOpRst, p));
    gv.send(gv.to_host(4001, vs::kPipePort, vs::kOpRequest));
    REQUIRE(gv.take(vs::kOpResponse, p));
    gv.send_rw(4001, vs::kPipePort, std::string("pipe:pingpong\0ok", 16));
    CHECK_STR(gv.take_data(vs::kPipePort, 4001), "ok");
    // A board reset closes the connection.
    rig.board->reset();
    CHECK_EQ(rig.board->vsock()->connection_count(), 0u);
}

// SPDX-License-Identifier: GPL-2.0-or-later
//
// The stock emulator's "ranchu" board as the UML kernel sees it: the device
// models at their stock addresses on an MmioBus, their interrupt lines on an
// IrqController, and the device tree that describes both (devices/README.md,
// device-tree contract). The vendor partition hard-codes sysfs paths derived
// from these node names and addresses (fstab, ueventd, SELinux genfscon), so
// the layout is data that tests pin down.
#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "van/devices/clock.h"
#include "van/devices/event_loop.h"
#include "van/devices/fdt.h"
#include "van/devices/goldfish/address_space.h"
#include "van/devices/goldfish/battery.h"
#include "van/devices/goldfish/pipe.h"
#include "van/devices/goldfish/sync.h"
#include "van/devices/guest_memory.h"
#include "van/devices/irq.h"
#include "van/devices/mmio.h"
#include "van/devices/pl031.h"
#include "van/devices/virtio/blk.h"
#include "van/devices/virtio/console.h"
#include "van/devices/virtio/input.h"
#include "van/devices/virtio/mmio_transport.h"
#include "van/devices/virtio/net.h"
#include "van/devices/virtio/rng.h"
#include "van/devices/virtio/vsock.h"

namespace van::devices::ranchu {

// virtio-mmio slot n is at kVirtioMmioBase + n * kVirtioMmioStride, SPI 32 + n.
// The stock board has 32 slots; Linux probes them in DT order (ascending
// addresses), and empty slots (device ID 0) take no virtio index, so the
// stock layout yields virtio0 = rng, virtio1 = net, virtio2..6 = vda..vde.
inline constexpr uint64_t kVirtioMmioBase = 0x0a000000;
inline constexpr uint64_t kVirtioMmioStride = 0x200;
inline constexpr unsigned kVirtioStockSlots = 32;
inline constexpr unsigned kVirtioSpiBase = 32;
inline constexpr unsigned kSlotRng = 25;        // a003200
inline constexpr unsigned kSlotNet = 26;        // a003400
inline constexpr unsigned kSlotFirstDisk = 27;  // a003600 .. a003e00
inline constexpr unsigned kDiskCount = 5;
inline constexpr unsigned kMaxExtraVirtio = 64;  // slots 32.., after a003e00
inline constexpr unsigned kMaxTouchscreens = 11;  // virtio_input_multi_touch_1..11

inline constexpr uint64_t kRtcBase = 0x09010000;
inline constexpr unsigned kRtcSpi = 2;
inline constexpr uint64_t kBatteryBase = 0x0a040000;
inline constexpr unsigned kBatterySpi = 17;
inline constexpr uint64_t kPipeBase = 0x0a060000;
inline constexpr unsigned kPipeSpi = 20;
inline constexpr uint64_t kSyncBase = 0x0a070000;
inline constexpr unsigned kSyncSpi = 21;
// goldfish_address_space is a PCI device on the stock board (00:0b.0); the
// UML kernel binds it as a platform device: registers here, the 8 GiB area at
// the base of the stock 64-bit PCI window.
inline constexpr uint64_t kAddressSpaceBase = 0x0a080000;
inline constexpr uint64_t kAddressSpaceAreaBase = uint64_t{0x8} << 32;
// Every register window of the board lies in [start, end).
inline constexpr uint64_t kDeviceWindowStart = 0x09000000;
inline constexpr uint64_t kDeviceWindowEnd = 0x0b000000;

inline constexpr uint32_t kApbClockPhandle = 0x8000;  // as the stock DT
inline constexpr uint32_t kIntcPhandle = 0x8001;
inline constexpr uint32_t kApbClockHz = 24'000'000;

// GIC-style interrupt specifier flags.
inline constexpr uint32_t kDtIrqTypeSpi = 0;
inline constexpr uint32_t kDtIrqEdgeRising = 1;
inline constexpr uint32_t kDtIrqLevelHigh = 4;

constexpr uint64_t virtio_slot_base(unsigned slot) { return kVirtioMmioBase + slot * kVirtioMmioStride; }
constexpr unsigned spi_line(unsigned spi) { return IrqController::kSpiBase + spi; }

// Disk order on the stock board: vda .. vde.
enum class Disk : unsigned { System = 0, Cache = 1, Userdata = 2, Metadata = 3, Vendor = 4 };
const char* disk_name(Disk disk);

// A guest-physical range.
struct MemoryRange {
    uint64_t base = 0;
    uint64_t size = 0;
};

struct DiskSpec {
    // Null: a zero-sized read-only placeholder keeps the slot (and with it
    // the virtio numbering of the later disks).
    virtio::BlockBackend* backend = nullptr;
    virtio::VirtioBlkConfig config;
    // A read-only disk's host window: the embedder maps the disk's
    // contents read-only at this guest-physical range outside RAM (page
    // aligned, at least the disk's size); the device tree says so on the
    // disk's virtio_mmio node ("van,host-window" = <base size>), and the
    // kernel maps file data from there (kernel/README.md).
    std::optional<MemoryRange> host_window;
};

// A top-level DT node with registers, as Linux sees it: of_platform_populate()
// names the device "<unit address>.<node name>" and probes in DT order;
// virtio_mmio skips device ID 0 and register_virtio_device() numbers the
// rest virtio0, virtio1, ... in that order; virtio-blk disks become vda, vdb,
// ... in the same order.
struct PlatformDevice {
    std::string name;        // "a003600.virtio_mmio"
    uint64_t address = 0;
    std::string compatible;  // first compatible string
    int virtio_index = -1;   // N of virtioN, or -1
    uint32_t virtio_device_id = 0;
    std::string block_name;  // "vda" for a disk
    // "/devices/platform/<name>[/virtioN[/block/vdX | /net]]"
    std::string sysfs_path() const;
};

// One /firmware/android/fstab/<name> node: string properties in order, as
// the image profile's [dt_fstab] section gives them (variables expanded).
struct DtFstabEntry {
    std::string name;  // "vendor"
    std::vector<std::pair<std::string, std::string>> properties;
};

struct BoardOptions {
    // Which devices exist. The runtime sets these from the image profile
    // (images/profiles owns everything that varies by API level); the
    // defaults are the stock board without the MMIO pipe.
    bool rng = true;
    bool net = true;  // virtio-net at a003400
    // Null: no network (link down, frames dropped). Must outlive the board.
    virtio::NetBackend* net_backend = nullptr;
    virtio::VirtioNet::Config net_config;
    std::array<DiskSpec, kDiskCount> disks{};
    bool battery = true;
    bool sync = true;
    bool pipe = false;  // goldfish_pipe at a060000
    bool address_space = true;
    bool rtc = true;
    // /firmware/android/fstab entries (first-stage mounts from the DT);
    // empty: no fstab node.
    std::vector<DtFstabEntry> dt_fstab;
    // Virtio devices after a003e00 (virtio7 and up), in this order: vsock,
    // console, console2, touchscreens 1..N, keyboard, sound, wifi, then
    // extra_virtio. Each one that is absent takes no slot.
    bool vsock = false;
    uint64_t vsock_guest_cid = virtio::vsock::kDefaultGuestCid;
    // AndroidPipe services (pipe_core) on vsock port 5000 (needs an
    // executor); every other port is refused until the embedder listens on it.
    bool vsock_pipe = true;
    bool console = false;
    std::vector<virtio::ConsolePortConfig> console_ports;
    // A second virtio-serial device right after the first, as the stock
    // board's (its "modem" port, id 1, is vport9p1 there and here when
    // vsock and console are present). A port name appears on one device only.
    bool console2 = false;
    std::vector<virtio::ConsolePortConfig> console2_ports;
    unsigned touchscreens = 0;  // virtio_input_multi_touch_1..N, N <= kMaxTouchscreens
    bool keyboard = false;
    std::string keyboard_name = "qwerty2";
    // The embedder's virtio-snd (device ID 25) and virtio mac80211_hwsim
    // (29) models; null: absent. Must outlive the board.
    virtio::VirtioDevice* sound = nullptr;
    virtio::VirtioDevice* wifi = nullptr;
    // Further virtio devices, owned by the embedder, after the ones above.
    std::vector<virtio::VirtioDevice*> extra_virtio;

    // Boot.
    // A /memory node. Off by default: the UML kernel sets up physmem itself,
    // and early_init_dt_scan() would add the node's range to memblock on top
    // of it (README, device-tree contract). When set it must not overlap the
    // device windows or the goldfish_address_space area.
    std::optional<MemoryRange> memory_node;
    std::string bootargs;
    std::optional<uint64_t> initrd_start;
    std::optional<uint64_t> initrd_end;

    // Services the embedder provides. clock is required when rtc is set.
    const Clock* clock = nullptr;
    Scheduler* scheduler = nullptr;
    // Runs the virtio transports' queue notifications (null: on the vCPU).
    Executor* virtio_executor = nullptr;
    // Background work of the models: vsock notifications from host threads
    // (pipe services' wakes); null: virtio_executor. vsock with vsock_pipe
    // needs one of the two, or a wake would wait for the guest's next kick.
    Executor* executor = nullptr;
    goldfish::AddressSpaceMemory* address_space_memory = nullptr;  // null: anonymous blocks
    goldfish::PipeCore* pipe_core = nullptr;                       // null: PipeCore::global()
    std::optional<int64_t> rtc_utc_seconds_at_zero;                // null: host time now

    // Defaults for tools and tests, not authoritative: the stock device set
    // of an API level (MMIO pipe on 28-32, goldfish_address_space and
    // virtio-input from 29, vsock and virtio-serial with the stock ports
    // from 31), without console2, sound and wifi. Minor versions are not
    // told apart, and no DT fstab entries are set. The runtime fills
    // BoardOptions from the image profile instead.
    static BoardOptions for_api_level(int api_level);
};

class RanchuBoard {
public:
    // Builds and seals the bus. The memory, controller and every object the
    // options point to must outlive the board. Fails with a reason on bad
    // options (overlaps, too many lines, missing clock).
    static std::unique_ptr<RanchuBoard> create(const GuestMemory& memory, IrqController& irqs,
                                               BoardOptions options, std::string* error = nullptr);
    ~RanchuBoard();
    RanchuBoard(const RanchuBoard&) = delete;
    RanchuBoard& operator=(const RanchuBoard&) = delete;

    MmioBus& bus() { return bus_; }
    const MmioBus& bus() const { return bus_; }
    const BoardOptions& options() const { return options_; }

    Fdt device_tree() const;
    std::vector<uint8_t> dtb() const { return device_tree().serialize(); }
    // The platform devices of device_tree(), in probe order.
    std::vector<PlatformDevice> platform_devices() const;

    unsigned virtio_slot_count() const { return static_cast<unsigned>(slots_.size()); }
    virtio::VirtioMmioTransport* virtio_slot(unsigned slot) const;
    virtio::VirtioBlk* disk(Disk disk) const;
    virtio::VirtioRng* rng() const { return rng_.get(); }
    virtio::VirtioNet* net() const { return net_.get(); }
    virtio::VirtioVsock* vsock() const { return vsock_.get(); }
    virtio::VirtioConsole* console() const { return console_.get(); }
    virtio::VirtioConsole* console2() const { return console2_.get(); }
    // virtio_input_multi_touch_<index>, index 1..touchscreens.
    virtio::VirtioTouchscreen* touchscreen(unsigned index = 1) const;
    virtio::VirtioKeyboard* keyboard() const { return keyboard_.get(); }
    goldfish::GoldfishBattery* battery() const { return battery_.get(); }
    goldfish::GoldfishSync* sync() const { return sync_.get(); }
    goldfish::GoldfishPipe* pipe() const { return pipe_.get(); }
    goldfish::GoldfishAddressSpace* address_space() const { return address_space_.get(); }
    Pl031* rtc() const { return rtc_.get(); }

    // Board reset (a guest reboot): the board's interrupt lines return to
    // their power-on state (IrqController::reset_line), then every model to
    // its reset state.
    void reset();

private:
    RanchuBoard(const GuestMemory& memory, IrqController& irqs, BoardOptions options);
    bool build(std::string* error);
    bool attach(uint64_t base, uint64_t size, MmioDevice& device, const char* name, std::string* error);
    void configure_line(unsigned line, IrqTrigger trigger);

    const GuestMemory& memory_;
    IrqController& irqs_;
    BoardOptions options_;
    MmioBus bus_;
    std::vector<unsigned> lines_;  // every interrupt line the board drives

    // Devices before slots_: the transports are destroyed first.
    std::unique_ptr<virtio::VirtioRng> rng_;
    std::unique_ptr<virtio::VirtioNet> net_;
    std::unique_ptr<virtio::VirtioVsock> vsock_;
    std::unique_ptr<virtio::VirtioConsole> console_;
    std::unique_ptr<virtio::VirtioConsole> console2_;
    std::vector<std::unique_ptr<virtio::VirtioTouchscreen>> touchscreens_;
    std::unique_ptr<virtio::VirtioKeyboard> keyboard_;
    std::array<std::unique_ptr<virtio::MemoryBlockBackend>, kDiskCount> placeholder_disks_;
    std::array<std::unique_ptr<virtio::VirtioBlk>, kDiskCount> disks_;
    std::vector<std::unique_ptr<virtio::VirtioMmioTransport>> slots_;
    std::unique_ptr<goldfish::GoldfishBattery> battery_;
    std::unique_ptr<goldfish::GoldfishSync> sync_;
    std::unique_ptr<goldfish::GoldfishPipe> pipe_;
    std::unique_ptr<goldfish::AnonymousAddressSpaceMemory> anonymous_memory_;
    std::unique_ptr<goldfish::GoldfishAddressSpace> address_space_;
    std::unique_ptr<Pl031> rtc_;
};

}  // namespace van::devices::ranchu

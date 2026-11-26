// SPDX-License-Identifier: GPL-2.0-or-later
//
// virtio-mmio transport, version 2 (virtio 1.x, section 4.2.2), the register
// interface Linux's drivers/virtio/virtio_mmio.c drives. A transport without
// a device is an empty slot: it answers the magic and version and device
// ID 0, which Linux probes and skips without allocating a virtio index.
#pragma once

#include <array>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <vector>

#include "van/devices/event_loop.h"
#include "van/devices/irq.h"
#include "van/devices/mmio.h"
#include "van/devices/virtio/split_queue.h"
#include "van/devices/virtio/virtio.h"

namespace van::devices::virtio {

namespace mmio_reg {
inline constexpr uint32_t kMagicValue = 0x000;
inline constexpr uint32_t kVersion = 0x004;
inline constexpr uint32_t kDeviceId = 0x008;
inline constexpr uint32_t kVendorId = 0x00c;
inline constexpr uint32_t kDeviceFeatures = 0x010;
inline constexpr uint32_t kDeviceFeaturesSel = 0x014;
inline constexpr uint32_t kDriverFeatures = 0x020;
inline constexpr uint32_t kDriverFeaturesSel = 0x024;
inline constexpr uint32_t kQueueSel = 0x030;
inline constexpr uint32_t kQueueNumMax = 0x034;
inline constexpr uint32_t kQueueNum = 0x038;
inline constexpr uint32_t kQueueReady = 0x044;
inline constexpr uint32_t kQueueNotify = 0x050;
inline constexpr uint32_t kInterruptStatus = 0x060;
inline constexpr uint32_t kInterruptAck = 0x064;
inline constexpr uint32_t kStatus = 0x070;
inline constexpr uint32_t kQueueDescLow = 0x080;
inline constexpr uint32_t kQueueDescHigh = 0x084;
inline constexpr uint32_t kQueueDriverLow = 0x090;
inline constexpr uint32_t kQueueDriverHigh = 0x094;
inline constexpr uint32_t kQueueDeviceLow = 0x0a0;
inline constexpr uint32_t kQueueDeviceHigh = 0x0a4;
inline constexpr uint32_t kShmSel = 0x0ac;
inline constexpr uint32_t kShmLenLow = 0x0b0;
inline constexpr uint32_t kShmLenHigh = 0x0b4;
inline constexpr uint32_t kShmBaseLow = 0x0b8;
inline constexpr uint32_t kShmBaseHigh = 0x0bc;
inline constexpr uint32_t kConfigGeneration = 0x0fc;
inline constexpr uint32_t kConfig = 0x100;
}  // namespace mmio_reg

inline constexpr uint32_t kMmioMagic = 0x74726976;  // "virt"
inline constexpr uint32_t kMmioVersion = 2;
inline constexpr uint32_t kQemuVendorId = 0x554d4551;  // "QEMU", as the stock emulator
inline constexpr uint32_t kMmioWindowSize = 0x200;
inline constexpr uint32_t kInterruptVring = 1;
inline constexpr uint32_t kInterruptConfig = 2;

class VirtioMmioTransport final : public MmioDevice, private VirtioTransport, private VirtioHost {
public:
    struct Options {
        // How the interrupt line is driven: Edge pulses the line when new
        // interrupt status bits appear (stock DT flag 1); Level keeps it
        // asserted while the interrupt status is non-zero.
        IrqTrigger trigger = IrqTrigger::Edge;
        // If set, queue notifications are handled on this executor instead of
        // the notifying vCPU thread (after the device's queue_notify_inline()
        // on that thread). A task the executor destroys without running (it
        // stopped) releases its bookkeeping, and the next QueueNotify posts a
        // new one.
        Executor* executor = nullptr;
        uint32_t vendor_id = kQemuVendorId;
    };

    // `device` may be null (empty slot); it must outlive the transport.
    VirtioMmioTransport(const GuestMemory& memory, IrqLine irq, VirtioDevice* device,
                        Options options);
    VirtioMmioTransport(const GuestMemory& memory, IrqLine irq, VirtioDevice* device)
        : VirtioMmioTransport(memory, irq, device, Options{}) {}
    // Waits (10 s at most, then aborts) until every executor task of this
    // transport has run or been destroyed, then unbinds the device.
    ~VirtioMmioTransport() override;

    uint64_t mmio_read(uint64_t offset, unsigned size) override;
    void mmio_write(uint64_t offset, unsigned size, uint64_t value) override;

    // Runs `fn` with the transport lock held, for host-side events (data
    // arriving for the device, a configuration change). If the device is not
    // live (DRIVER_OK unset, or broken) `fn` is not called; returns whether
    // it ran.
    bool run_locked(const std::function<void(VirtioTransport&)>& fn);
    // Runs `fn` with the transport lock held even when the device is not
    // live (VirtioHost; devices' host APIs use it through bind()).
    void run_host(const std::function<void(VirtioTransport&)>& fn) override;

    VirtioDevice* device() const { return device_; }
    uint32_t device_id() const;
    uint32_t status() const;
    uint32_t interrupt_status() const;
    uint64_t driver_features() const;
    uint32_t config_generation() const;
    // Waits until no executor task of this transport is pending (tests).
    bool wait_idle(uint64_t timeout_ns) const;

private:
    // Owned by each posted notification task: counts it in tasks_in_flight_
    // until the task is destroyed, whether it ran or the executor dropped it.
    class TaskToken;

    struct QueueState {
        uint32_t num = 0;  // as written; checked when the queue is enabled
        bool ready = false;
        uint64_t desc = 0;
        uint64_t driver = 0;
        uint64_t device = 0;
        std::unique_ptr<SplitVirtqueue> ring;
        // The posted notification task, until it starts or is destroyed.
        std::weak_ptr<TaskToken> kick_pending;
    };

    // VirtioTransport (lock held).
    SplitVirtqueue* queue(unsigned index) override;
    const GuestMemory& memory() const override { return memory_; }
    uint64_t negotiated_features() const override { return driver_features_; }
    bool driver_ok() const override { return live(); }
    void notify_used(unsigned index) override;
    void notify_config() override;
    void device_error(const char* reason) override;
    bool broken() const override { return (status_ & kStatusNeedsReset) != 0; }

    uint64_t offered_features() const;
    uint32_t read_register(uint32_t offset);
    void write_register(uint32_t offset, uint32_t value);
    void write_status(uint32_t value);
    void enable_queue(unsigned index);
    void kick(unsigned index);
    void reset_locked();
    void raise_interrupt(uint32_t bits);
    QueueState* selected_queue();
    bool live() const;

    const GuestMemory& memory_;
    IrqLine irq_;
    VirtioDevice* device_;
    Options options_;
    std::vector<QueueState> queues_;

    // Re-entrant: device callbacks into host code may call the device's host
    // API (run_host) on the same thread.
    mutable std::recursive_mutex mutex_;
    uint32_t status_ = 0;
    uint32_t device_features_sel_ = 0;
    uint32_t driver_features_sel_ = 0;
    uint64_t driver_features_ = 0;
    uint32_t queue_sel_ = 0;
    uint32_t interrupt_status_ = 0;
    uint32_t config_generation_ = 0;
    uint64_t reset_epoch_ = 0;

    // Executor bookkeeping, under its own leaf lock: a dropped task releases
    // its count wherever the executor destroys it, possibly inside post()
    // while mutex_ is held.
    mutable std::mutex idle_mutex_;
    mutable std::condition_variable idle_cv_;
    unsigned tasks_in_flight_ = 0;
};

}  // namespace van::devices::virtio

// SPDX-License-Identifier: GPL-2.0-or-later
//
// Virtio 1.x device model interfaces, from the OASIS Virtual I/O Device
// specification. A VirtioDevice is the device type (block, entropy, ...); a
// transport (VirtioMmioTransport) owns the feature negotiation, the queues
// and the interrupt, and hands the device a VirtioTransport to work with.
#pragma once

#include <atomic>
#include <cstdint>
#include <functional>

#include "van/devices/guest_memory.h"

namespace van::devices::virtio {

// Device status bits.
inline constexpr uint32_t kStatusAcknowledge = 1;
inline constexpr uint32_t kStatusDriver = 2;
inline constexpr uint32_t kStatusDriverOk = 4;
inline constexpr uint32_t kStatusFeaturesOk = 8;
inline constexpr uint32_t kStatusNeedsReset = 0x40;
inline constexpr uint32_t kStatusFailed = 0x80;

// Transport and ring feature bits.
inline constexpr unsigned kFeatureRingIndirectDesc = 28;
inline constexpr unsigned kFeatureRingEventIdx = 29;
inline constexpr unsigned kFeatureVersion1 = 32;

constexpr uint64_t feature_bit(unsigned bit) { return uint64_t{1} << bit; }

// Device IDs.
inline constexpr uint32_t kDeviceIdNone = 0;  // placeholder slot
inline constexpr uint32_t kDeviceIdNet = 1;
inline constexpr uint32_t kDeviceIdBlock = 2;
inline constexpr uint32_t kDeviceIdConsole = 3;
inline constexpr uint32_t kDeviceIdEntropy = 4;
inline constexpr uint32_t kDeviceIdInput = 18;
inline constexpr uint32_t kDeviceIdVsock = 19;
inline constexpr uint32_t kDeviceIdSound = 25;
inline constexpr uint32_t kDeviceIdMac80211Hwsim = 29;

class SplitVirtqueue;

// What a device may do while it handles a queue notification or a host event.
// Only valid inside VirtioDevice callbacks and VirtioMmioTransport::run_locked
// (the transport lock is held there).
class VirtioTransport {
public:
    // The queue, or nullptr if the driver has not made it ready.
    virtual SplitVirtqueue* queue(unsigned index) = 0;
    virtual const GuestMemory& memory() const = 0;
    virtual uint64_t negotiated_features() const = 0;
    // DRIVER_OK is set and the device does not need a reset: only then may
    // the device use its queues (run_host() also runs while it is false).
    virtual bool driver_ok() const = 0;
    // Used buffers were added to `index`: interrupts the driver unless the
    // ring suppresses it.
    virtual void notify_used(unsigned index) = 0;
    // The configuration space changed: new generation, config interrupt.
    virtual void notify_config() = 0;
    // The driver broke the protocol: sets DEVICE_NEEDS_RESET and interrupts;
    // queue processing stops until the driver resets the device.
    virtual void device_error(const char* reason) = 0;
    virtual bool broken() const = 0;

protected:
    ~VirtioTransport() = default;
};

// The transport as a device's host-side APIs reach it (VirtioDevice::bind).
class VirtioHost {
public:
    // Runs `fn` with the transport lock held, whether or not the driver is
    // live (fn checks VirtioTransport::driver_ok() before using queues).
    // The lock is re-entrant: a device callback into host code may call
    // back into the device's host API on the same thread. The caller must
    // not hold a lock that the device's callbacks take.
    virtual void run_host(const std::function<void(VirtioTransport&)>& fn) = 0;

protected:
    ~VirtioHost() = default;
};

class VirtioDevice {
public:
    virtual ~VirtioDevice() = default;

    virtual uint32_t device_id() const = 0;
    // Device-specific feature bits. The transport adds VERSION_1,
    // RING_INDIRECT_DESC and RING_EVENT_IDX.
    virtual uint64_t device_features() const = 0;
    virtual unsigned num_queues() const = 0;
    virtual uint16_t queue_max_size(unsigned index) const
    {
        (void)index;
        return 256;
    }

    // Configuration space, little-endian. The transport bounds-checks.
    virtual uint32_t config_size() const { return 0; }
    virtual void read_config(uint32_t offset, uint8_t* dst, uint32_t len) const
    {
        (void)offset;
        (void)dst;
        (void)len;
    }
    virtual void write_config(uint32_t offset, const uint8_t* src, uint32_t len)
    {
        (void)offset;
        (void)src;
        (void)len;
    }

    // FEATURES_OK: false rejects the negotiated set.
    virtual bool accept_features(uint64_t features)
    {
        (void)features;
        return true;
    }
    // DRIVER_OK.
    virtual void activate(VirtioTransport& transport) { (void)transport; }
    // The driver notified queue `index` (it is ready).
    virtual void queue_notify(VirtioTransport& transport, unsigned index) = 0;
    // With an executor (the transport runs queue_notify there): called
    // first on the notifying thread, under the transport lock, for work the
    // driver waits for spinning, such as returning buffers; queue_notify
    // follows on the executor as without it. It must not block.
    virtual void queue_notify_inline(VirtioTransport& transport, unsigned index)
    {
        (void)transport;
        (void)index;
    }
    // Device reset (status written 0); queues are already gone.
    virtual void reset() {}
    // The transport attaches itself at construction and detaches (nullptr)
    // in its destructor, after its own executor tasks are gone; the
    // transport is destroyed when bind(nullptr) returns. Devices with
    // host-side APIs keep it in a VirtioHostLink, which runs host events
    // under the transport lock and lets detaching wait for them.
    virtual void bind(VirtioHost* host) { (void)host; }
};

// What a device with host-side APIs keeps of bind(). Host threads call
// run() at any time, also while the transport is being destroyed: detaching
// waits until no run() that may have seen the transport is still inside it.
class VirtioHostLink {
public:
    // Attaches `host`, or detaches (nullptr). Detaching waits (10 s at most,
    // then aborts) for run() calls in flight; it must not be called from
    // inside run().
    void bind(VirtioHost* host);
    bool bound() const { return host_.load(std::memory_order_acquire) != nullptr; }
    // Runs `fn` under the transport lock; false (fn not run) if unbound.
    bool run(const std::function<void(VirtioTransport&)>& fn) const
    {
        if (!host_.load(std::memory_order_acquire)) return false;  // unbound: no count
        // Counted before the host is loaded (both sequentially consistent,
        // as the detaching side's store and count check): either detaching
        // sees this call or this call sees nullptr.
        users_.fetch_add(1, std::memory_order_seq_cst);
        VirtioHost* host = host_.load(std::memory_order_seq_cst);
        if (host) host->run_host(fn);
        users_.fetch_sub(1, std::memory_order_seq_cst);
        return host != nullptr;
    }

private:
    std::atomic<VirtioHost*> host_{nullptr};
    mutable std::atomic<unsigned> users_{0};  // run() calls past the first check
};

}  // namespace van::devices::virtio

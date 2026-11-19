// SPDX-License-Identifier: GPL-2.0-or-later
//
// Virtio 1.x device model interfaces, from the OASIS Virtual I/O Device
// specification. A VirtioDevice is the device type (block, entropy, ...); a
// transport (VirtioMmioTransport) owns the feature negotiation, the queues
// and the interrupt, and hands the device a VirtioTransport to work with.
#pragma once

#include <cstdint>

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
inline constexpr uint32_t kDeviceIdEntropy = 4;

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
    // Device reset (status written 0); queues are already gone.
    virtual void reset() {}
};

}  // namespace van::devices::virtio

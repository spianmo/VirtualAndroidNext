// SPDX-License-Identifier: GPL-2.0-or-later
//
// virtio-net (virtio 1.x, section 5.1) over a NetBackend, at the stock slot
// a003400 = virtio1 (the vendor genfscon labels a003400.virtio_mmio/virtio1/
// net). The guest is Linux's drivers/net/virtio_net.c. Offered: MAC, STATUS
// and, by default, MRG_RXBUF (no checksum or segmentation offload, one queue
// pair, no control queue). Every buffer starts with the 12-byte
// virtio_net_hdr_v1 (VERSION_1 is always negotiated); num_buffers is 1
// unless a frame spans several merged buffers.
//
//  - Guest -> network: each tx chain's frame (after the header) goes to
//    NetBackend::send(), under the transport lock.
//  - Network -> guest: the backend calls NetReceiver::receive() from any
//    thread; frames wait (at most Config::max_rx_frames) for rx buffers,
//    and are dropped while the driver is not live or the link is down.
//    receive() takes the transport lock (re-entrant, so a backend may call
//    it from inside send()); a backend must not hold a lock across
//    receive() that its send() takes.
#pragma once

#include <array>
#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <mutex>
#include <optional>
#include <span>
#include <vector>

#include "van/devices/virtio/split_queue.h"
#include "van/devices/virtio/virtio.h"

namespace van::devices::virtio {

namespace net {
inline constexpr unsigned kFeatureMtu = 3;
inline constexpr unsigned kFeatureMac = 5;
inline constexpr unsigned kFeatureMrgRxbuf = 15;
inline constexpr unsigned kFeatureStatus = 16;
inline constexpr uint16_t kStatusLinkUp = 1;
inline constexpr uint32_t kConfigSize = 10;       // mac[6], status, max_virtqueue_pairs
inline constexpr uint32_t kConfigSizeMtu = 12;    // ... mtu
inline constexpr uint32_t kHeaderSize = 12;       // struct virtio_net_hdr_mrg_rxbuf
inline constexpr uint8_t kHdrNeedsCsum = 1;
inline constexpr uint8_t kGsoNone = 0;
inline constexpr unsigned kQueueRx = 0;
inline constexpr unsigned kQueueTx = 1;
inline constexpr size_t kMaxFrame = 65535 + 14;
}  // namespace net

// Where a backend delivers frames for the guest.
class NetReceiver {
public:
    // A whole Ethernet frame (no virtio header). False if it was dropped.
    virtual bool receive(std::span<const uint8_t> frame) = 0;

protected:
    ~NetReceiver() = default;
};

class NetBackend {
public:
    virtual ~NetBackend() = default;
    // The device attaches itself when its transport binds it and detaches
    // (nullptr) when the transport unbinds it or the device is destroyed.
    // Frames may be delivered while attached; attach(nullptr) must not
    // return while a receive() call is still running.
    virtual void attach(NetReceiver* receiver) = 0;
    // A frame from the guest, under the transport lock: must not block.
    virtual void send(std::span<const uint8_t> frame) = 0;
    // The initial link state the device reports.
    virtual bool link_up() const { return true; }
};

// No network: frames from the guest are dropped, nothing arrives, the link
// is reported down.
class NullNetBackend final : public NetBackend {
public:
    void attach(NetReceiver* receiver) override { (void)receiver; }
    void send(std::span<const uint8_t> frame) override
    {
        (void)frame;
        dropped_.fetch_add(1);
    }
    bool link_up() const override { return false; }
    uint64_t dropped() const { return dropped_.load(); }

private:
    std::atomic<uint64_t> dropped_{0};
};

// Every frame the guest sends comes straight back (tests, bring-up). Also
// records the frames and lets tests inject their own.
class LoopbackNetBackend final : public NetBackend {
public:
    void attach(NetReceiver* receiver) override;
    void send(std::span<const uint8_t> frame) override;
    // Delivers a frame to the guest as the network would.
    bool inject(std::span<const uint8_t> frame);
    std::vector<std::vector<uint8_t>> sent() const;
    bool echo = true;

private:
    mutable std::mutex mutex_;
    std::condition_variable idle_;
    NetReceiver* receiver_ = nullptr;
    unsigned delivering_ = 0;  // inject() calls inside receive()
    std::vector<std::vector<uint8_t>> sent_;
};

class VirtioNet final : public VirtioDevice, private NetReceiver {
public:
    struct Config {
        std::array<uint8_t, 6> mac{0x52, 0x54, 0x00, 0x12, 0x34, 0x56};  // the emulator's default
        bool mergeable_rx = true;  // offer VIRTIO_NET_F_MRG_RXBUF
        uint16_t mtu = 0;          // offer VIRTIO_NET_F_MTU when non-zero
        uint16_t queue_size = 256;
        size_t max_rx_frames = 256;
        std::optional<bool> link_up;  // default: the backend's link_up()
    };

    struct Stats {
        uint64_t tx_frames = 0;
        uint64_t tx_dropped = 0;  // malformed guest frames
        uint64_t rx_frames = 0;
        uint64_t rx_dropped = 0;  // no driver, link down, full queue, too big for the buffers
    };

    // `backend` must outlive the device; null uses an internal NullNetBackend.
    explicit VirtioNet(NetBackend* backend = nullptr) : VirtioNet(backend, Config{}) {}
    VirtioNet(NetBackend* backend, Config config);
    ~VirtioNet() override;

    uint32_t device_id() const override { return kDeviceIdNet; }
    uint64_t device_features() const override;
    unsigned num_queues() const override { return 2; }  // receiveq1, transmitq1
    uint16_t queue_max_size(unsigned index) const override;
    uint32_t config_size() const override { return config_.mtu ? net::kConfigSizeMtu : net::kConfigSize; }
    void read_config(uint32_t offset, uint8_t* dst, uint32_t len) const override;
    bool accept_features(uint64_t features) override;
    void activate(VirtioTransport& transport) override;
    void queue_notify(VirtioTransport& transport, unsigned index) override;
    void reset() override;
    // Binding attaches the backend, unbinding detaches it first.
    void bind(VirtioHost* host) override;

    NetReceiver& receiver() { return *this; }
    // Link state change: config interrupt (virtnet_config_changed_work).
    void set_link(bool up);
    bool link_up() const;
    Stats stats() const;

private:
    bool receive(std::span<const uint8_t> frame) override;
    void flush_rx(VirtioTransport& t);
    void handle_tx(VirtioTransport& t);

    NullNetBackend null_backend_;
    NetBackend* backend_;
    Config config_;
    VirtioHostLink link_;
    // Under the transport lock.
    bool link_up_;
    bool mergeable_ = false;
    std::deque<std::vector<uint8_t>> rx_frames_;
    std::vector<DescriptorChain> held_;  // popped rx buffers not used yet
    Stats stats_;
};

}  // namespace van::devices::virtio

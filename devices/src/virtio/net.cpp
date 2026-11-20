// SPDX-License-Identifier: GPL-2.0-or-later
#include "van/devices/virtio/net.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>

#include "van/devices/log.h"

namespace van::devices::virtio {
namespace {

constexpr const char* kLog = "virtio-net";

}  // namespace

// ---------------------------------------------------------------------------
// LoopbackNetBackend

void LoopbackNetBackend::attach(NetReceiver* receiver)
{
    std::unique_lock lock(mutex_);
    receiver_ = receiver;
    if (receiver) return;
    // Detached: wait for the injections still inside receive(). Echoes from
    // send() run on the device's own thread, under its lock, and need no wait.
    if (!idle_.wait_for(lock, std::chrono::seconds(10), [this] { return delivering_ == 0; })) {
        log(LogLevel::Error, kLog, "loopback: receive() still running 10 s into detaching");
        std::abort();
    }
}

void LoopbackNetBackend::send(std::span<const uint8_t> frame)
{
    NetReceiver* r = nullptr;
    {
        std::lock_guard lock(mutex_);
        sent_.emplace_back(frame.begin(), frame.end());
        if (echo) r = receiver_;
    }
    // Outside our lock: receive() takes the transport lock (held here
    // already, re-entrantly).
    if (r) r->receive(frame);
}

bool LoopbackNetBackend::inject(std::span<const uint8_t> frame)
{
    NetReceiver* r = nullptr;
    {
        std::lock_guard lock(mutex_);
        r = receiver_;
        if (!r) return false;
        delivering_++;
    }
    // Outside our lock (receive() takes the transport lock, under which
    // send() takes ours); attach(nullptr) waits for the count instead.
    const bool ok = r->receive(frame);
    std::lock_guard lock(mutex_);
    if (--delivering_ == 0) idle_.notify_all();
    return ok;
}

std::vector<std::vector<uint8_t>> LoopbackNetBackend::sent() const
{
    std::lock_guard lock(mutex_);
    return sent_;
}

// ---------------------------------------------------------------------------
// VirtioNet

VirtioNet::VirtioNet(NetBackend* backend, Config config)
    : backend_(backend ? backend : &null_backend_), config_(config),
      link_up_(config.link_up.value_or(backend_->link_up()))
{
    if (config_.queue_size == 0) config_.queue_size = 256;
}

VirtioNet::~VirtioNet() { backend_->attach(nullptr); }

void VirtioNet::bind(VirtioHost* host)
{
    if (host) {
        link_.bind(host);
        backend_->attach(this);
        return;
    }
    // No new frames, then wait for the host calls still in the transport.
    backend_->attach(nullptr);
    link_.bind(nullptr);
}

uint64_t VirtioNet::device_features() const
{
    uint64_t f = feature_bit(net::kFeatureMac) | feature_bit(net::kFeatureStatus);
    if (config_.mergeable_rx) f |= feature_bit(net::kFeatureMrgRxbuf);
    if (config_.mtu) f |= feature_bit(net::kFeatureMtu);
    return f;
}

uint16_t VirtioNet::queue_max_size(unsigned index) const
{
    (void)index;
    return config_.queue_size;
}

void VirtioNet::read_config(uint32_t offset, uint8_t* dst, uint32_t len) const
{
    uint8_t space[net::kConfigSizeMtu] = {};
    std::memcpy(space, config_.mac.data(), 6);
    const uint16_t status = link_up_ ? net::kStatusLinkUp : 0;
    std::memcpy(space + 6, &status, 2);
    const uint16_t pairs = 1;
    std::memcpy(space + 8, &pairs, 2);
    std::memcpy(space + 10, &config_.mtu, 2);
    std::memcpy(dst, space + offset, len);
}

bool VirtioNet::accept_features(uint64_t features)
{
    mergeable_ = (features & feature_bit(net::kFeatureMrgRxbuf)) != 0;
    return true;
}

void VirtioNet::set_link(bool up)
{
    if (!link_.run([&](VirtioTransport& t) {
            if (link_up_ == up) return;
            link_up_ = up;
            if (!up) {
                stats_.rx_dropped += rx_frames_.size();
                rx_frames_.clear();
            }
            t.notify_config();
        })) {
        link_up_ = up;
    }
}

bool VirtioNet::link_up() const
{
    bool v = false;
    if (!link_.run([&](VirtioTransport&) { v = link_up_; })) v = link_up_;
    return v;
}

VirtioNet::Stats VirtioNet::stats() const
{
    Stats s;
    if (!link_.run([&](VirtioTransport&) { s = stats_; })) s = stats_;
    return s;
}

bool VirtioNet::receive(std::span<const uint8_t> frame)
{
    bool queued = false;
    link_.run([&](VirtioTransport& t) {
        if (!t.driver_ok() || !link_up_ || frame.empty() || frame.size() > net::kMaxFrame ||
            rx_frames_.size() >= config_.max_rx_frames) {
            stats_.rx_dropped++;
            return;
        }
        rx_frames_.emplace_back(frame.begin(), frame.end());
        queued = true;
        flush_rx(t);
    });
    return queued;
}

void VirtioNet::flush_rx(VirtioTransport& t)
{
    if (!t.driver_ok()) return;
    SplitVirtqueue* q = t.queue(net::kQueueRx);
    if (!q) return;
    const GuestMemory& memory = t.memory();
    bool pushed = false;
    while (!rx_frames_.empty()) {
        const std::vector<uint8_t>& frame = rx_frames_.front();
        const uint64_t need = net::kHeaderSize + frame.size();
        // Gather buffers: one without MRG_RXBUF, as many as needed with it.
        uint64_t have = 0;
        for (const DescriptorChain& c : held_) have += c.writable_bytes;
        bool error = false;
        while ((held_.empty() || (mergeable_ && have < need)) && !error) {
            DescriptorChain chain;
            const SplitVirtqueue::Pop r = q->pop(chain);
            if (r == SplitVirtqueue::Pop::Empty) break;
            if (r == SplitVirtqueue::Pop::Error) {
                error = true;
                break;
            }
            have += chain.writable_bytes;
            held_.push_back(std::move(chain));
        }
        if (error) {
            t.device_error(q->error().c_str());
            return;
        }
        if (held_.empty() || (mergeable_ && have < need)) break;  // wait for more buffers
        if (!mergeable_ && held_.front().writable_bytes < need) {
            // A small buffer can never hold this frame: the guest gets it
            // back empty (virtio_net counts a length error) and the frame drops.
            log(LogLevel::GuestError, kLog, "rx buffer of %u bytes for a %zu-byte frame",
                static_cast<unsigned>(held_.front().writable_bytes), frame.size());
            q->push(held_.front().head, 0);
            held_.erase(held_.begin());
            pushed = true;
            stats_.rx_dropped++;
            rx_frames_.pop_front();
            continue;
        }
        // Header, then the frame, across the buffers in order.
        uint8_t hdr[net::kHeaderSize] = {};
        size_t used_buffers = 0;
        {
            uint64_t left = need;
            for (const DescriptorChain& c : held_) {
                used_buffers++;
                if (c.writable_bytes >= left) break;
                left -= c.writable_bytes;
            }
        }
        const uint16_t num_buffers = static_cast<uint16_t>(used_buffers);
        std::memcpy(hdr + 10, &num_buffers, 2);
        size_t src = 0;  // bytes of header + frame written
        bool ok = true;
        std::vector<uint32_t> lens(used_buffers, 0);
        for (size_t i = 0; i < used_buffers && ok; i++) {
            const DescriptorChain& c = held_[i];
            uint64_t off = 0;
            while (off < c.writable_bytes && src < need) {
                const uint8_t* from = src < net::kHeaderSize ? hdr + src : frame.data() + (src - net::kHeaderSize);
                const size_t avail = src < net::kHeaderSize ? net::kHeaderSize - src : need - src;
                const size_t n = std::min<uint64_t>(avail, c.writable_bytes - off);
                if (c.write(memory, off, from, n) != n) {
                    ok = false;
                    break;
                }
                off += n;
                src += n;
            }
            lens[i] = static_cast<uint32_t>(off);
        }
        for (size_t i = 0; i < used_buffers; i++) q->push(held_[i].head, ok ? lens[i] : 0);
        held_.erase(held_.begin(), held_.begin() + static_cast<std::ptrdiff_t>(used_buffers));
        pushed = true;
        if (ok) {
            stats_.rx_frames++;
        } else {
            log(LogLevel::GuestError, kLog, "rx buffer is not mapped");
            stats_.rx_dropped++;
        }
        rx_frames_.pop_front();
    }
    if (pushed) t.notify_used(net::kQueueRx);
}

void VirtioNet::handle_tx(VirtioTransport& t)
{
    const GuestMemory& memory = t.memory();
    DescriptorChain chain;
    std::vector<uint8_t> buf;
    for (;;) {
        SplitVirtqueue* q = t.queue(net::kQueueTx);
        if (!q) return;
        const SplitVirtqueue::Pop r = q->pop(chain);
        if (r == SplitVirtqueue::Pop::Empty) break;
        if (r == SplitVirtqueue::Pop::Error) {
            t.device_error(q->error().c_str());
            return;
        }
        bool ok = chain.readable_bytes > net::kHeaderSize && chain.readable_bytes <= net::kHeaderSize + net::kMaxFrame;
        if (ok) {
            buf.resize(chain.readable_bytes);
            ok = chain.read(memory, 0, buf.data(), buf.size()) == buf.size();
        }
        // No checksum or segmentation offload was offered.
        if (ok && buf[1] != net::kGsoNone) ok = false;
        q->push(chain.head, 0);
        t.notify_used(net::kQueueTx);
        if (!ok) {
            log(LogLevel::GuestError, kLog, "malformed tx frame of %u bytes", static_cast<unsigned>(chain.readable_bytes));
            stats_.tx_dropped++;
            continue;
        }
        stats_.tx_frames++;
        backend_->send(std::span<const uint8_t>(buf.data() + net::kHeaderSize, buf.size() - net::kHeaderSize));
    }
}

void VirtioNet::activate(VirtioTransport& t) { flush_rx(t); }

void VirtioNet::queue_notify(VirtioTransport& t, unsigned index)
{
    if (index == net::kQueueRx) {
        flush_rx(t);
    } else if (index == net::kQueueTx) {
        handle_tx(t);
    }
}

void VirtioNet::reset()
{
    rx_frames_.clear();
    held_.clear();
    mergeable_ = false;
}

}  // namespace van::devices::virtio

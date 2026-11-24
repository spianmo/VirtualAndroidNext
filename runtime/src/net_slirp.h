// SPDX-License-Identifier: GPL-2.0-or-later
//
// The slirp network (net.backend = slirp): a HostNetBackend for virtio-net
// on libslirp (third_party/libslirp), a user-mode TCP/IP stack. The guest's
// frames end here and its connections become ordinary host sockets, so it
// needs no tun device and no privilege (iOS).
//
// The guest's network (the stock emulator's): 10.0.2.0/24; 10.0.2.2 the
// host (connections to it reach the host's loopback, but its
// refused_host_ports), 10.0.2.3 the DNS server, DHCP leases from
// dhcp_start (10.0.2.15 for virtio-net, 10.0.2.16 for the Wi-Fi, as the
// stock emulator gives them; the router 10.0.2.2, DNS 10.0.2.3). Each
// device that has the network has a backend of its own.
//  - Outbound TCP and UDP to any address, and ICMP echo: 10.0.2.2 and
//    10.0.2.3 answer themselves, other addresses through an unprivileged
//    ICMP socket where the host allows one (else libslirp's UDP echo,
//    port 7). No inbound connections (the adb forward is vsock's), no IPv6.
//  - DNS: an A query (class IN, one question) to 10.0.2.3 or 10.0.2.2, port
//    53, is answered from the host's resolver (getaddrinfo(): on iOS and
//    macOS the system's resolver, its hosts file, mDNS and VPN DNS),
//    loopback answers as 10.0.2.2, TTL 60 s; an AAAA query gets an empty
//    answer (no IPv6 here). Every other query goes to libslirp, which
//    forwards it to the host's first nameserver (Apple: res_ninit(); else
//    /etc/resolv.conf).
//
// Threads and locks:
//  - One thread (start_host_thread(): every signal blocked)
//    makes the backend's libslirp calls: it polls libslirp's sockets with
//    a wake pipe, at most 1 s at a time.
//  - libslirp keeps process-wide state (its clock, the host's nameserver
//    cache, debug flags): every libslirp call in the process holds one
//    lock, so two backends serialize. Its sockets never raise SIGPIPE
//    (SO_NOSIGPIPE where the system has it; else the thread blocks it).
//  - send() (the virtio thread, under the transport lock) copies the frame
//    to a bounded queue (max_queued_frames; more are dropped and counted)
//    and wakes the thread; it takes no other lock.
//  - Frames reach the guest (NetReceiver::receive()) from the slirp thread
//    and from DNS lookups, never under a lock send() takes. stop() and
//    attach(nullptr) wait (at most 10 s) for those in progress.
//  - A DNS lookup runs on a thread of its own (at most 16 at once, more go
//    to libslirp): getaddrinfo() has the system's deadline, not ours. stop()
//    waits up to 2 s for them; a lookup still running then finishes on its
//    own, after stop() and even after the backend is gone, and delivers
//    nothing (it holds only its own shared state).
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "van/runtime/runtime.h"

namespace van::runtime {

struct SlirpOptions {
    // IPv4 addresses in host byte order
    uint32_t network = 0x0a000200;     // 10.0.2.0
    uint32_t netmask = 0xffffff00;     // /24
    uint32_t host = 0x0a000202;        // 10.0.2.2
    uint32_t dns = 0x0a000203;         // 10.0.2.3
    uint32_t dhcp_start = 0x0a00020f;  // 10.0.2.15
    size_t max_queued_frames = 1024;   // guest frames waiting for the thread
    // The device it serves, the log lines' tag ("<name>: slirp ...")
    std::string name = "net";
    // TCP ports of the host's loopback the guest may not connect to through
    // the host's address (its SYNs are dropped and counted), asked at
    // start(): the runtime's own listeners (make_slirp_backend(): the adb
    // forward). Null: none.
    std::function<std::vector<uint16_t>()> refused_host_ports;
    // Log lines (one per call, no newline); debug lines only with debug
    // set. Null: stderr.
    std::function<void(bool debug, const std::string& line)> log;
};

class SlirpNetBackend final : public HostNetBackend {
public:
    struct Stats {
        uint64_t to_network = 0;      // guest frames given to libslirp
        uint64_t to_guest = 0;        // frames delivered to the guest
        uint64_t queue_dropped = 0;   // guest frames dropped: the queue was full or the backend stopped
        uint64_t guest_dropped = 0;   // frames the guest's device dropped
        uint64_t dns_answered = 0;    // DNS queries answered here
        uint64_t dns_forwarded = 0;   // A queries given to libslirp because too many lookups ran
        uint64_t refused = 0;         // guest SYNs to a refused port of the host
        uint64_t bytes_to_network = 0;  // the Ethernet bytes of to_network
        uint64_t bytes_to_guest = 0;    // ... of to_guest
        uint64_t polls = 0;             // the slirp thread's polls
        uint64_t poll_timeouts = 0;     // ... that ended at their timeout
        uint64_t late_frames = 0;       // guest frames that waited more than kLateUs for the slirp thread
        uint64_t max_frame_wait_us = 0; // the longest wait of a guest frame
        uint64_t late_deliveries = 0;   // receive() calls (the device) that took more than kLateUs
        uint64_t max_delivery_us = 0;   // the longest receive() call
        uint64_t host_summaries = 0;    // host connections logged at their close (Apple)
    };
    static constexpr uint64_t kLateUs = 10000;

    explicit SlirpNetBackend(SlirpOptions options);
    ~SlirpNetBackend() override;
    SlirpNetBackend(const SlirpNetBackend&) = delete;
    SlirpNetBackend& operator=(const SlirpNetBackend&) = delete;

    void attach(devices::virtio::NetReceiver* receiver) override;
    void send(std::span<const uint8_t> frame) override;
    bool link_up() const override { return true; }
    bool start(std::string* error) override;
    void stop() override;

    Stats stats() const;

    struct Impl;  // net_slirp.cpp

private:
    std::unique_ptr<Impl> impl_;
};

// The "slirp" provider (van_runtime_net_backends() of van_runtime_net_slirp):
// a backend with the default options but the device's name and DHCP start,
// that logs to the runtime's log.
std::unique_ptr<HostNetBackend> make_slirp_backend(Runtime& runtime, const HostNetOptions& options,
                                                   std::string* error);

}  // namespace van::runtime

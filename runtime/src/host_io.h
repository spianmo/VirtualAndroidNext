// SPDX-License-Identifier: GPL-2.0-or-later
//
// The runtime's host-side I/O: console port sinks, stdin into hvc0, and the
// adb forward (a host TCP port to the guest's vsock adb port).
#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "van/devices/virtio/console.h"
#include "van/devices/virtio/vsock.h"
#include "van/runtime/config.h"
#include "van/runtime/port_endpoint.h"

namespace van::runtime {

class Runtime;

// The host ends of the board's console ports: every port of both consoles
// gets the option file's sink for it (console.<hvcN> or console.<name>);
// without one, hvc0 writes to stdout, a named port gets the endpoint added
// for its name, and every other port is read and discarded (the guest's
// writes complete). Owns the file descriptors it opened.
class ConsoleSinks {
public:
    using DebugLog = std::function<void(const std::string&)>;
    ConsoleSinks(const Config& config, DebugLog debug) : config_(config), debug_(std::move(debug)) {}
    ~ConsoleSinks();
    // Attaches a sink to every configured port of the board's consoles
    // (either may be null).
    bool attach(devices::virtio::VirtioConsole* console, devices::virtio::VirtioConsole* console2,
                std::string* error);
    // The endpoint for the named port, in place of its default sink (before
    // the guest runs). False with the reason when no port has the name, the
    // option file gives the port a sink, or the port has an endpoint.
    bool add_endpoint(const std::string& name, std::shared_ptr<PortEndpoint> endpoint, std::string* error);
    // PortEndpoint::stop() of every endpoint, in the order they were added.
    void stop_endpoints();
    void close_all();

private:
    class Handler;
    struct Port {
        devices::virtio::ConsolePort* port = nullptr;
        bool configured = false;  // the option file names its sink
        std::shared_ptr<PortEndpoint> endpoint;
    };
    int open_sink(const Sink& sink, std::string* error);
    bool attach_one(devices::virtio::VirtioConsole& console, const std::vector<ConsolePortSpec>& specs,
                    unsigned& hvc, std::string* error);

    const Config& config_;
    DebugLog debug_;
    std::vector<int> owned_fds_;
    std::vector<std::shared_ptr<Handler>> handlers_;
    std::vector<Port> ports_;
    std::vector<std::shared_ptr<PortEndpoint>> endpoints_;
};

// Copies the runtime's stdin to a console port (hvc0).
class StdinPump {
public:
    StdinPump(Runtime& runtime, devices::virtio::ConsolePort& port) : runtime_(runtime), port_(port) {}
    ~StdinPump() { stop(); }
    void start();
    void stop();

private:
    void run();

    Runtime& runtime_;
    devices::virtio::ConsolePort& port_;
    std::atomic<bool> stop_{false};
    std::thread thread_;
};

// Accepts TCP connections on a host address and connects each to the
// guest's vsock port (adbd's 5555).
class AdbForward {
public:
    AdbForward(Runtime& runtime, devices::virtio::VirtioVsock& vsock, uint32_t guest_port)
        : runtime_(runtime), vsock_(vsock), guest_port_(guest_port)
    {
    }
    ~AdbForward();
    // Binds and listens ("host:port"; port 0 picks a free one); the thread
    // starts in start().
    bool listen(const std::string& address, std::string* error);
    bool start(std::string* error);
    void stop();
    // The address it listens on, with the port it got ("127.0.0.1:47311").
    const std::string& bound() const { return bound_; }
    uint16_t port() const { return port_; }

private:
    struct Connection;
    class StreamHandler;
    void run();
    void wake();
    void pump(Connection& c);

    Runtime& runtime_;
    devices::virtio::VirtioVsock& vsock_;
    const uint32_t guest_port_;
    int listen_fd_ = -1;
    int wake_[2] = {-1, -1};
    uint16_t port_ = 0;
    std::string bound_;
    std::atomic<bool> stop_{false};
    std::thread thread_;
    std::mutex mutex_;
    std::vector<std::shared_ptr<Connection>> connections_;
};

}  // namespace van::runtime

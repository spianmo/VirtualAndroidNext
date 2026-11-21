// SPDX-License-Identifier: GPL-2.0-or-later
//
// The runtime's host-side I/O: console port sinks, stdin into hvc0, and the
// adb forward (a host TCP port to the guest's vsock adb port).
#pragma once

#include <atomic>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "van/devices/virtio/console.h"
#include "van/devices/virtio/vsock.h"
#include "van/runtime/config.h"

namespace van::runtime {

class Runtime;

// Writes a console port's guest output to a sink. Owns the file
// descriptors it opened.
class ConsoleSinks {
public:
    explicit ConsoleSinks(Runtime& runtime) : runtime_(runtime) {}
    ~ConsoleSinks();
    // Attaches a handler to every console port of the board's console.
    bool attach(devices::virtio::VirtioConsole& console, std::string* error);
    void close_all();

private:
    class Handler;
    int open_sink(const Sink& sink, std::string* error);

    Runtime& runtime_;
    std::vector<int> owned_fds_;
    std::vector<std::shared_ptr<Handler>> handlers_;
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

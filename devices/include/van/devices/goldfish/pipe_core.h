// SPDX-License-Identifier: GPL-2.0-or-later
//
// AndroidPipe core, ported from the previous VirtualAndroid project's
// hw/android/android_pipe.c: the service registry behind android_pipe.h, the
// "pipe:<service>[:<args>]" connector handshake, snapshot streams, and the
// built-in "zero" and "pingpong" services. Transport-neutral: goldfish_pipe
// and the vsock pipe port (virtio/vsock_pipe.h) drive it.
//
// Connector semantics (android-emu AndroidPipe / ConnectorPipe): a new guest
// pipe's first write(s) carry a NUL-terminated name, normally
// "pipe:<service>[:<args>]" ("pipe:" is optional). Bytes are consumed up to
// and including the NUL; the rest of that write goes to the service. The
// service name ends at the first ':' ("pipe:qemud:sensors" opens "qemud" with
// args "sensors"); empty args are passed as NULL. An unknown service, or an
// init() that returns NULL, fails the write with PIPE_ERROR_INVAL.
#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "van/devices/android_pipe.h"

namespace van::devices::goldfish {

class PipeCore;

// Values of the guest driver's enum PipeCloseReason.
enum class PipeCloseReason : int { Graceful = 0, Reboot = 1, LoadSnapshot = 2, Error = 3 };

// The transport side of one guest pipe: the `hwpipe` a service sees.
// Both callbacks run with the pipe lock held.
class PipeHw {
public:
    explicit PipeHw(PipeCore& core) : core_(core) {}
    virtual void signal_wake(unsigned flags) = 0;
    virtual void close_from_host() = 0;
    PipeCore& core() const { return core_; }
    void* as_hwpipe() { return static_cast<void*>(this); }
    static PipeHw* from_hwpipe(void* hwpipe) { return static_cast<PipeHw*>(hwpipe); }

protected:
    ~PipeHw() = default;

private:
    PipeCore& core_;
};

// Core state of one guest pipe: the connector, then a service instance.
class PipeConnection {
public:
    PipeConnection(PipeCore& core, PipeHw& hw) : core_(core), hw_(hw) {}
    ~PipeConnection();
    PipeConnection(const PipeConnection&) = delete;
    PipeConnection& operator=(const PipeConnection&) = delete;

    // Closes the service instance, if any (idempotent).
    void close(PipeCloseReason reason);
    int send(const AndroidPipeBuffer* buffers, int count);
    int recv(AndroidPipeBuffer* buffers, int count);
    unsigned poll();
    void wake_on(int flags);
    // Service name, or empty while connecting.
    const std::string& service() const { return service_name_; }
    const std::string& args() const { return args_; }

private:
    int connector_send(const AndroidPipeBuffer* buffers, int count);

    PipeCore& core_;
    PipeHw& hw_;
    const AndroidPipeFuncs* funcs_ = nullptr;
    void* service_pipe_ = nullptr;
    std::string service_name_;
    std::string args_;
    std::vector<char> name_buffer_;
    bool closed_ = false;
};

class PipeCore {
public:
    static constexpr size_t kMaxServices = 64;
    static constexpr size_t kMaxConnectorName = 128;

    // Registers the built-in "zero" and "pingpong" services.
    PipeCore();
    PipeCore(const PipeCore&) = delete;
    PipeCore& operator=(const PipeCore&) = delete;

    // The process-wide core used by the C ABI (android_pipe_add_type()).
    static PipeCore& global();

    // Registers (or replaces) a service. Any thread. False if invalid or full.
    bool add_type(const char* name, void* opaque, const AndroidPipeFuncs* funcs);
    bool has_service(std::string_view name) const;

    // The pipe lock (the previous project's BQL): every service callback runs
    // with it held. Re-entrant for the owning thread. A transport holds it
    // across each guest command; host threads take it to signal or close.
    void lock();
    // lock() within timeout (polled; at once for the owning thread): false,
    // without the lock, when another thread held it all that time
    bool try_lock_for(std::chrono::nanoseconds timeout);
    void unlock();
    bool held_by_current_thread() const;

private:
    friend class PipeConnection;
    struct Service {
        std::string name;
        void* opaque = nullptr;
        AndroidPipeFuncs funcs{};
    };
    // Stable pointer to the service's funcs, or nullptr.
    const Service* find(std::string_view name) const;

    mutable std::mutex registry_mutex_;
    std::vector<std::unique_ptr<Service>> services_;

    std::mutex lock_;
    std::atomic<std::thread::id> owner_{};
    unsigned depth_ = 0;
};

// RAII holder of the pipe lock.
class PipeLockGuard {
public:
    explicit PipeLockGuard(PipeCore& core) : core_(core) { core_.lock(); }
    ~PipeLockGuard() { core_.unlock(); }
    PipeLockGuard(const PipeLockGuard&) = delete;
    PipeLockGuard& operator=(const PipeLockGuard&) = delete;

private:
    PipeCore& core_;
};

}  // namespace van::devices::goldfish

// The opaque stream of android_pipe.h: a byte buffer with a read position.
struct AndroidPipeStream {
    std::vector<uint8_t> data;
    size_t pos = 0;
    bool error = false;
};

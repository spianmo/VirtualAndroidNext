// SPDX-License-Identifier: GPL-2.0-or-later
#include "host_io.h"

#include <arpa/inet.h>
#include <cerrno>
#include <cstdlib>
#include <chrono>
#include <cstring>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include "van/runtime/runtime.h"

namespace van::runtime {

using devices::virtio::ConsolePort;
using devices::virtio::VsockStream;

// ---- console sinks ----

class ConsoleSinks::Handler final : public devices::virtio::ConsolePortHandler {
public:
    explicit Handler(int fd) : fd_(fd) {}

    size_t on_data(ConsolePort& port, const uint8_t* data, size_t len) override
    {
        (void)port;
        size_t off = 0;
        while (fd_ >= 0 && off < len) {
            const ssize_t n = ::write(fd_, data + off, len - off);
            if (n < 0) {
                if (errno == EINTR) continue;
                break;  // a broken sink drops the output, never the guest
            }
            off += static_cast<size_t>(n);
        }
        return len;
    }

private:
    int fd_;
};

ConsoleSinks::~ConsoleSinks() { close_all(); }

void ConsoleSinks::close_all()
{
    for (int fd : owned_fds_) ::close(fd);
    owned_fds_.clear();
}

int ConsoleSinks::open_sink(const Sink& sink, std::string* error)
{
    switch (sink.kind) {
    case Sink::Kind::Null:
        return -1;
    case Sink::Kind::Stdout:
        return 1;
    case Sink::Kind::Stderr:
        return 2;
    case Sink::Kind::File:
    case Sink::Kind::Append: {
        const int mode = sink.kind == Sink::Kind::File ? O_TRUNC : O_APPEND;
        const int fd = ::open(sink.path.c_str(), O_WRONLY | O_CREAT | mode | O_CLOEXEC, 0644);
        if (fd < 0) {
            if (error) *error = "cannot open console sink " + sink.path + ": " + std::strerror(errno);
            return -2;
        }
        owned_fds_.push_back(fd);
        return fd;
    }
    }
    return -1;
}

bool ConsoleSinks::attach_one(devices::virtio::VirtioConsole& console, const std::vector<ConsolePortSpec>& specs,
                              unsigned& hvc, std::string* error)
{
    for (const auto& spec : specs) {
        ConsolePort* port = console.port(spec.id);
        if (!port) continue;
        std::string key = spec.console ? "hvc" + std::to_string(hvc++) : spec.name;
        Sink sink;
        auto it = config_.console_sinks.find(key);
        if (it == config_.console_sinks.end() && !spec.name.empty()) it = config_.console_sinks.find(spec.name);
        const bool configured = it != config_.console_sinks.end();
        if (configured) {
            sink = it->second;
        } else if (key == "hvc0") {
            sink = Sink{Sink::Kind::Stdout, {}};
        }
        const int fd = open_sink(sink, error);
        if (fd == -2) return false;
        auto handler = std::make_shared<Handler>(fd);
        port->set_handler(handler);
        handlers_.push_back(std::move(handler));
        ports_.push_back(Port{port, configured, nullptr});
        if (debug_) {
            const std::string to = sink.kind == Sink::Kind::File || sink.kind == Sink::Kind::Append ? sink.path
                                   : sink.kind == Sink::Kind::Stdout                                ? "stdout"
                                   : sink.kind == Sink::Kind::Stderr                                ? "stderr"
                                                                                                    : "null";
            debug_("console port " + std::to_string(spec.id) + " (" + key + ") -> " + to);
        }
    }
    return true;
}

bool ConsoleSinks::attach(devices::virtio::VirtioConsole* console, devices::virtio::VirtioConsole* console2,
                          std::string* error)
{
    // hvcN counts the first console's console ports; the second holds
    // generic ports only (Config)
    unsigned hvc = 0;
    if (console && !attach_one(*console, config_.console_ports, hvc, error)) return false;
    if (console2 && !attach_one(*console2, config_.console2_ports, hvc, error)) return false;
    return true;
}

bool ConsoleSinks::add_endpoint(const std::string& name, std::shared_ptr<PortEndpoint> endpoint,
                                std::string* error)
{
    for (Port& p : ports_) {
        if (name.empty() || p.port->name() != name) continue;
        if (p.configured) {
            if (error) *error = "console port " + name + ": the option file gives it a sink";
            return false;
        }
        if (p.endpoint) {
            if (error) *error = "console port " + name + " has an endpoint";
            return false;
        }
        p.endpoint = endpoint;
        endpoints_.push_back(endpoint);
        p.port->set_handler(endpoint);
        endpoint->attached(*p.port);
        if (debug_) debug_("console port " + std::to_string(p.port->id()) + " (" + name + ") -> endpoint");
        return true;
    }
    if (error) *error = "no console port is named " + name;
    return false;
}

void ConsoleSinks::stop_endpoints()
{
    for (auto& e : endpoints_) e->stop();
}

// ---- stdin -> hvc0 ----

void StdinPump::start()
{
    if (thread_.joinable()) return;
    stop_ = false;
    thread_ = start_host_thread([this] { run(); });
}

void StdinPump::stop()
{
    stop_ = true;
    if (thread_.joinable()) thread_.join();
}

void StdinPump::run()
{
    uint8_t buf[4096];
    while (!stop_) {
        pollfd p{0, POLLIN, 0};
        const int r = ::poll(&p, 1, 100);
        if (r <= 0) continue;
        if (p.revents & (POLLHUP | POLLERR | POLLNVAL)) {
            if (!(p.revents & POLLIN)) return;
        }
        const ssize_t n = ::read(0, buf, sizeof(buf));
        if (n <= 0) {
            if (n < 0 && (errno == EINTR || errno == EAGAIN)) continue;
            return;  // end of input
        }
        size_t off = 0;
        while (!stop_ && off < static_cast<size_t>(n)) {
            off += port_.write(buf + off, static_cast<size_t>(n) - off);
            if (off < static_cast<size_t>(n)) std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
    }
}

// ---- adb forward ----

struct AdbForward::Connection {
    int fd = -1;
    std::shared_ptr<VsockStream> stream;
    std::mutex mutex;
    std::vector<uint8_t> to_guest;  // read from TCP, not yet taken by the stream
    bool guest_blocked = false;      // the stream holds guest bytes the socket refused
    bool closed = false;
    bool tcp_eof = false;
};

class AdbForward::StreamHandler final : public devices::virtio::VsockStreamHandler {
public:
    StreamHandler(AdbForward& owner, std::weak_ptr<Connection> c) : owner_(owner), c_(std::move(c)) {}

    size_t on_data(VsockStream& stream, const uint8_t* data, size_t len) override
    {
        (void)stream;
        auto c = c_.lock();
        if (!c) return len;
        std::lock_guard lock(c->mutex);
        if (c->closed || c->fd < 0) return len;
        size_t off = 0;
        while (off < len) {
            const ssize_t n = ::send(c->fd, data + off, len - off, MSG_DONTWAIT | kNoSignal);
            if (n < 0) {
                if (errno == EINTR) continue;
                if (errno == EAGAIN || errno == EWOULDBLOCK) {
                    c->guest_blocked = true;
                    owner_.wake();
                    return off;
                }
                c->closed = true;
                owner_.wake();
                return len;
            }
            off += static_cast<size_t>(n);
        }
        return len;
    }

    void on_writable(VsockStream& stream) override
    {
        (void)stream;
        owner_.wake();
    }

    void on_shutdown(VsockStream& stream, uint32_t peer_flags) override
    {
        (void)stream;
        (void)peer_flags;
        if (auto c = c_.lock()) {
            std::lock_guard lock(c->mutex);
            c->closed = true;
        }
        owner_.wake();
    }

    void on_closed(VsockStream& stream, devices::virtio::VsockCloseReason reason) override
    {
        (void)stream;
        (void)reason;
        if (auto c = c_.lock()) {
            std::lock_guard lock(c->mutex);
            c->closed = true;
        }
        owner_.wake();
    }

private:
#ifdef MSG_NOSIGNAL
    static constexpr int kNoSignal = MSG_NOSIGNAL;
#else
    static constexpr int kNoSignal = 0;
#endif
    AdbForward& owner_;
    std::weak_ptr<Connection> c_;
};

AdbForward::~AdbForward()
{
    stop();
    if (listen_fd_ >= 0) ::close(listen_fd_);
    for (int fd : wake_) {
        if (fd >= 0) ::close(fd);
    }
}

bool AdbForward::listen(const std::string& address, std::string* error)
{
    const size_t colon = address.rfind(':');
    const std::string host = address.substr(0, colon);
    const std::string port = address.substr(colon + 1);
    sockaddr_in sa{};
    sa.sin_family = AF_INET;
    sa.sin_port = htons(static_cast<uint16_t>(std::strtoul(port.c_str(), nullptr, 10)));
    if (::inet_pton(AF_INET, host == "localhost" ? "127.0.0.1" : host.c_str(), &sa.sin_addr) != 1) {
        if (error) *error = "adb.forward: " + host + " is not an IPv4 address";
        return false;
    }
    listen_fd_ = ::socket(AF_INET, SOCK_STREAM, 0);
    if (listen_fd_ < 0) {
        if (error) *error = std::string("adb.forward: socket: ") + std::strerror(errno);
        return false;
    }
    ::fcntl(listen_fd_, F_SETFD, FD_CLOEXEC);
    const int one = 1;
    ::setsockopt(listen_fd_, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    if (::bind(listen_fd_, reinterpret_cast<sockaddr*>(&sa), sizeof(sa)) != 0 || ::listen(listen_fd_, 8) != 0) {
        if (error) *error = "adb.forward: cannot listen on " + address + ": " + std::strerror(errno);
        return false;
    }
    socklen_t len = sizeof(sa);
    if (::getsockname(listen_fd_, reinterpret_cast<sockaddr*>(&sa), &len) != 0) {
        if (error) *error = std::string("adb.forward: getsockname: ") + std::strerror(errno);
        return false;
    }
    port_ = ntohs(sa.sin_port);
    char ip[INET_ADDRSTRLEN] = {};
    ::inet_ntop(AF_INET, &sa.sin_addr, ip, sizeof(ip));
    bound_ = std::string(ip) + ":" + std::to_string(port_);
    if (::pipe(wake_) != 0) {
        if (error) *error = std::string("adb.forward: pipe: ") + std::strerror(errno);
        return false;
    }
    for (int fd : wake_) {
        ::fcntl(fd, F_SETFL, O_NONBLOCK);
        ::fcntl(fd, F_SETFD, FD_CLOEXEC);
    }
    return true;
}

bool AdbForward::start(std::string* error)
{
    if (listen_fd_ < 0) {
        if (error) *error = "adb.forward: not listening";
        return false;
    }
    stop_ = false;
    thread_ = start_host_thread([this] { run(); });
    return true;
}

void AdbForward::stop()
{
    if (!thread_.joinable()) return;
    stop_ = true;
    wake();
    thread_.join();
    std::vector<std::shared_ptr<Connection>> conns;
    {
        std::lock_guard lock(mutex_);
        conns.swap(connections_);
    }
    for (auto& c : conns) {
        if (c->stream) c->stream->close();
        std::lock_guard lock(c->mutex);
        if (c->fd >= 0) ::close(c->fd);
        c->fd = -1;
        c->closed = true;
    }
}

void AdbForward::wake()
{
    if (wake_[1] < 0) return;
    const char b = 1;
    [[maybe_unused]] const ssize_t n = ::write(wake_[1], &b, 1);
}

// TCP -> guest, and resuming guest -> TCP once the socket drains.
void AdbForward::pump(Connection& c)
{
    uint8_t buf[16384];
    while (true) {
        std::unique_lock lock(c.mutex);
        if (c.closed || !c.stream) return;
        if (!c.to_guest.empty()) {
            std::vector<uint8_t> data;
            data.swap(c.to_guest);
            lock.unlock();
            const size_t taken = c.stream->write(data.data(), data.size());
            lock.lock();
            if (taken < data.size()) {
                c.to_guest.insert(c.to_guest.begin(), data.begin() + static_cast<long>(taken), data.end());
                return;  // on_writable() wakes us
            }
            continue;
        }
        if (c.tcp_eof) return;
        const ssize_t n = ::recv(c.fd, buf, sizeof(buf), MSG_DONTWAIT);
        if (n == 0) {
            c.tcp_eof = true;
            lock.unlock();
            c.stream->shutdown(2);  // VIRTIO_VSOCK_SHUTDOWN_SEND
            return;
        }
        if (n < 0) {
            if (errno == EINTR) continue;
            if (errno != EAGAIN && errno != EWOULDBLOCK) c.closed = true;
            return;
        }
        c.to_guest.assign(buf, buf + n);
    }
}

void AdbForward::run()
{
    while (!stop_) {
        std::vector<std::shared_ptr<Connection>> conns;
        {
            std::lock_guard lock(mutex_);
            conns = connections_;
        }
        std::vector<pollfd> fds;
        fds.push_back(pollfd{wake_[0], POLLIN, 0});
        fds.push_back(pollfd{listen_fd_, POLLIN, 0});
        for (auto& c : conns) {
            std::lock_guard lock(c->mutex);
            short events = 0;
            if (!c->tcp_eof && c->to_guest.empty()) events |= POLLIN;
            if (c->guest_blocked) events |= POLLOUT;
            fds.push_back(pollfd{c->fd, events, 0});
        }
        ::poll(fds.data(), fds.size(), 200);
        if (fds[0].revents & POLLIN) {
            char drain[64];
            while (::read(wake_[0], drain, sizeof(drain)) > 0) {
            }
        }
        if (fds[1].revents & POLLIN) {
            const int fd = ::accept(listen_fd_, nullptr, nullptr);
            if (fd >= 0) {
                ::fcntl(fd, F_SETFD, FD_CLOEXEC);
                const int one = 1;
                ::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
                auto c = std::make_shared<Connection>();
                c->fd = fd;
                auto handler = std::make_shared<StreamHandler>(*this, c);
                c->stream = vsock_.connect(guest_port_, handler);
                if (!c->stream) {
                    ::close(fd);
                } else {
                    runtime_.debug("adb: connection to guest port %u", guest_port_);
                    std::lock_guard lock(mutex_);
                    connections_.push_back(std::move(c));
                }
            }
        }
        for (size_t i = 0; i < conns.size(); i++) {
            Connection& c = *conns[i];
            bool resume = false;
            {
                std::lock_guard lock(c.mutex);
                if (c.guest_blocked && (fds[i + 2].revents & (POLLOUT | POLLERR | POLLHUP))) {
                    c.guest_blocked = false;
                    resume = true;
                }
            }
            if (resume) c.stream->resume_read();
            pump(c);
        }
        // Reap closed connections.
        std::vector<std::shared_ptr<Connection>> dead;
        {
            std::lock_guard lock(mutex_);
            for (auto it = connections_.begin(); it != connections_.end();) {
                // The stream's state takes the transport lock, which the
                // handler holds before the connection's: never nest them
                // the other way.
                bool closed = (*it)->stream && (*it)->stream->state() == VsockStream::State::Closed;
                {
                    std::lock_guard cl((*it)->mutex);
                    closed = closed || (*it)->closed;
                }
                if (closed) {
                    dead.push_back(*it);
                    it = connections_.erase(it);
                } else {
                    ++it;
                }
            }
        }
        for (auto& c : dead) {
            if (c->stream) c->stream->close();
            std::lock_guard lock(c->mutex);
            if (c->fd >= 0) ::close(c->fd);
            c->fd = -1;
        }
    }
}

}  // namespace van::runtime

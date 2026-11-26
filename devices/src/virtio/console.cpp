// SPDX-License-Identifier: GPL-2.0-or-later
#include "van/devices/virtio/console.h"

#include <algorithm>
#include <cinttypes>
#include <cstring>

#include "van/devices/log.h"

namespace van::devices::virtio {
namespace {

constexpr const char* kLog = "virtio-console";

template <typename T>
void put_le(uint8_t* p, T v)
{
    std::memcpy(p, &v, sizeof(T));
}

template <typename T>
T get_le(const uint8_t* p)
{
    T v;
    std::memcpy(&v, p, sizeof(T));
    return v;
}

}  // namespace

class VirtioConsole::Scope {
public:
    explicit Scope(VirtioConsole& c) : c_(c) { c_.depth_++; }
    ~Scope()
    {
        if (--c_.depth_ == 0) c_.free_removed();
    }
    Scope(const Scope&) = delete;
    Scope& operator=(const Scope&) = delete;

private:
    VirtioConsole& c_;
};

// ---------------------------------------------------------------------------
// ConsolePort

void ConsolePort::set_handler(std::shared_ptr<ConsolePortHandler> handler)
{
    if (!device_.locked([&](VirtioTransport& t) {
            handler_ = std::move(handler);
            if (held_) device_.deliver_held(t, *this);
        })) {
        handler_ = std::move(handler);
    }
}

bool ConsolePort::ready() const
{
    bool v = false;
    device_.locked([&](VirtioTransport&) { v = ready_; });
    return v;
}

bool ConsolePort::guest_open() const
{
    bool v = false;
    device_.locked([&](VirtioTransport&) { v = guest_open_; });
    return v;
}

bool ConsolePort::host_open() const
{
    bool v = false;
    if (!device_.locked([&](VirtioTransport&) { v = config_.host_open; })) v = config_.host_open;
    return v;
}

size_t ConsolePort::write(const void* data, size_t len)
{
    size_t n = 0;
    device_.locked([&](VirtioTransport& t) {
        const size_t pending = out_.size() - out_off_;
        const size_t room = device_.options_.port_buffer > pending ? device_.options_.port_buffer - pending : 0;
        n = std::min(len, room);
        if (out_off_ == out_.size()) {
            out_.clear();
            out_off_ = 0;
        }
        const auto* p = static_cast<const uint8_t*>(data);
        out_.insert(out_.end(), p, p + n);
        if (n < len) want_writable_ = true;
        device_.flush_in(t, *this);
    });
    return n;
}

size_t ConsolePort::buffered_out() const
{
    size_t n = 0;
    device_.locked([&](VirtioTransport&) { n = out_.size() - out_off_; });
    return n;
}

uint64_t ConsolePort::dropped_guest_bytes() const
{
    uint64_t n = 0;
    if (!device_.locked([&](VirtioTransport&) { n = dropped_; })) n = dropped_;
    return n;
}

void ConsolePort::set_host_open(bool open)
{
    device_.locked([&](VirtioTransport& t) {
        if (removed_ || config_.host_open == open) return;
        config_.host_open = open;
        if (ready_) {
            device_.send_control(id(), console::kPortOpen, open ? 1 : 0);
            device_.flush_control(t);
        }
        if (open) device_.drain_out(t, *this);
    });
}

void ConsolePort::resize(uint16_t cols, uint16_t rows)
{
    device_.locked([&](VirtioTransport& t) {
        if (removed_) return;
        config_.cols = cols;
        config_.rows = rows;
        if (ready_ && config_.console && device_.multiport()) {
            uint8_t size[4];
            put_le<uint16_t>(size, cols);
            put_le<uint16_t>(size + 2, rows);
            device_.send_control(id(), console::kResize, 0, size, sizeof(size));
            device_.flush_control(t);
        }
        if (id() == 0) t.notify_config();  // the legacy config-space size
    });
}

void ConsolePort::resume_read()
{
    device_.locked([&](VirtioTransport& t) {
        paused_ = false;
        device_.drain_out(t, *this);  // what is held first, then the queue
    });
}

bool ConsolePort::run_locked(const std::function<void()>& fn)
{
    return device_.locked([&](VirtioTransport&) { fn(); });
}

// ---------------------------------------------------------------------------
// VirtioConsole

std::vector<ConsolePortConfig> VirtioConsole::stock_ports(int api_level)
{
    std::vector<ConsolePortConfig> ports;
    if (api_level < 31) return ports;  // no virtio-serial before Android 12
    ports.push_back(ConsolePortConfig{0, "", true, true, 0, 0});  // hvc0: kernel console
    ports.push_back(ConsolePortConfig{1, "", true, true, 0, 0});  // hvc1: logcat -f /dev/hvc1
    uint32_t next = 2;
    if (api_level >= 36) {
        ports.push_back(ConsolePortConfig{next++, "uwb", true, true, 0, 0});  // hvc2: UWB HAL
    }
    ports.push_back(ConsolePortConfig{next, "bluetooth", false, true, 0, 0});  // bt_vhci_forwarder
    return ports;
}

VirtioConsole::VirtioConsole(Options options) : options_(std::move(options))
{
    if (options_.max_ports == 0) options_.max_ports = 1;
    if (options_.max_ports > 31) options_.max_ports = 31;  // VIRTCONS_MAX_PORTS 0x8000, QEMU 31
    for (const ConsolePortConfig& c : options_.ports) {
        if (c.id >= options_.max_ports || ports_.count(c.id)) {
            log(LogLevel::Error, kLog, "port %u ignored (taken or beyond max_ports)", c.id);
            continue;
        }
        ports_[c.id] = std::unique_ptr<ConsolePort>(new ConsolePort(*this, c));
    }
}

VirtioConsole::~VirtioConsole() = default;

bool VirtioConsole::locked(const std::function<void(VirtioTransport&)>& fn) const
{
    auto* self = const_cast<VirtioConsole*>(this);
    return link_.run([&](VirtioTransport& t) {
        Scope scope(*self);
        fn(t);
    });
}

void VirtioConsole::free_removed()
{
    // A handler destroyed here may call the device again (its own Scope).
    while (!removed_ports_.empty()) {
        std::vector<std::unique_ptr<ConsolePort>> gone;
        gone.swap(removed_ports_);
    }
}

uint64_t VirtioConsole::device_features() const
{
    uint64_t f = feature_bit(console::kFeatureMultiport);
    if (options_.size_feature) f |= feature_bit(console::kFeatureSize);
    return f;
}

uint16_t VirtioConsole::queue_max_size(unsigned index) const
{
    return index == console::kControlIn || index == console::kControlOut ? options_.control_queue_size
                                                                          : options_.queue_size;
}

void VirtioConsole::read_config(uint32_t offset, uint8_t* dst, uint32_t len) const
{
    uint8_t space[console::kConfigSize] = {};
    auto it = ports_.find(0);
    if (it != ports_.end()) {
        put_le<uint16_t>(space, it->second->config_.cols);
        put_le<uint16_t>(space + 2, it->second->config_.rows);
    }
    put_le<uint32_t>(space + 4, options_.max_ports);
    std::memcpy(dst, space + offset, len);
}

bool VirtioConsole::accept_features(uint64_t features)
{
    multiport_ = (features & feature_bit(console::kFeatureMultiport)) != 0;
    return true;
}

ConsolePort* VirtioConsole::port(uint32_t id) const
{
    ConsolePort* p = nullptr;
    auto find = [&] {
        auto it = ports_.find(id);
        p = it == ports_.end() ? nullptr : it->second.get();
    };
    if (!locked([&](VirtioTransport&) { find(); })) find();
    return p;
}

ConsolePort* VirtioConsole::find_port(std::string_view name) const
{
    ConsolePort* p = nullptr;
    auto find = [&] {
        for (const auto& [id, port] : ports_) {
            if (port->config_.name == name) p = port.get();
        }
    };
    if (!locked([&](VirtioTransport&) { find(); })) find();
    return p;
}

ConsolePort* VirtioConsole::add_port(ConsolePortConfig config)
{
    ConsolePort* out = nullptr;
    auto add = [&](VirtioTransport* t) {
        if (config.id >= options_.max_ports || ports_.count(config.id)) return;
        auto port = std::unique_ptr<ConsolePort>(new ConsolePort(*this, std::move(config)));
        out = port.get();
        const uint32_t id = out->id();
        ports_[id] = std::move(port);
        if (t && driver_ready_ && multiport_) {
            out->added_ = true;
            send_control(id, console::kPortAdd, 1);
            flush_control(*t);
        }
    };
    if (!locked([&](VirtioTransport& t) { add(&t); })) add(nullptr);
    return out;
}

bool VirtioConsole::remove_port(uint32_t id)
{
    bool removed = false;
    auto remove = [&](VirtioTransport* t) {
        auto it = ports_.find(id);
        if (it == ports_.end()) return;
        std::unique_ptr<ConsolePort> port = std::move(it->second);
        ports_.erase(it);
        removed = true;
        ConsolePort& p = *port;
        p.removed_ = true;
        if (t) {
            if (p.chain_held_ && t->driver_ok()) {
                // Give the guest its buffer back.
                if (SplitVirtqueue* q = t->queue(console::out_queue(id))) {
                    q->push(p.held_chain_.head, 0);
                    t->notify_used(console::out_queue(id));
                }
            }
            if (p.added_ && driver_ready_) {
                send_control(id, console::kPortRemove, 1);
                flush_control(*t);
            }
        }
        p.chain_held_ = false;
        p.held_ = false;
        if (!p.delivering_) {
            p.held_data_.clear();
            p.held_off_ = 0;
        }
        const bool was_open = p.guest_open_;
        p.guest_open_ = false;
        // Callers up the stack may still use the port: free it after the
        // outermost call.
        if (depth_ > 0) removed_ports_.push_back(std::move(port));
        if (t && was_open) {
            std::shared_ptr<ConsolePortHandler> h = p.handler_;
            if (h) h->on_guest_open(p, false);
        }
    };
    if (!locked([&](VirtioTransport& t) { remove(&t); })) remove(nullptr);
    return removed;
}

bool VirtioConsole::driver_ready() const
{
    bool v = false;
    locked([&](VirtioTransport&) { v = driver_ready_; });
    return v;
}

// ---- control queue ----

void VirtioConsole::send_control(uint32_t id, uint16_t event, uint16_t value, const void* extra, size_t extra_len)
{
    std::vector<uint8_t> msg(console::kControlSize + extra_len);
    put_le<uint32_t>(msg.data(), id);
    put_le<uint16_t>(msg.data() + 4, event);
    put_le<uint16_t>(msg.data() + 6, value);
    if (extra_len) std::memcpy(msg.data() + console::kControlSize, extra, extra_len);
    control_out_.push_back(std::move(msg));
}

void VirtioConsole::flush_control(VirtioTransport& t)
{
    if (!t.driver_ok() || control_out_.empty()) return;
    SplitVirtqueue* q = t.queue(console::kControlIn);
    if (!q) return;
    DescriptorChain chain;
    size_t sent = 0;
    bool pushed = false;
    while (sent < control_out_.size()) {
        const SplitVirtqueue::Pop r = q->pop(chain);
        if (r == SplitVirtqueue::Pop::Empty) break;
        if (r == SplitVirtqueue::Pop::Error) {
            t.device_error(q->error().c_str());
            return;
        }
        const std::vector<uint8_t>& msg = control_out_[sent];
        if (chain.writable_bytes < msg.size() || chain.write(t.memory(), 0, msg.data(), msg.size()) != msg.size()) {
            log(LogLevel::GuestError, kLog, "control buffer of %" PRIu64 " bytes for a %zu-byte message",
                chain.writable_bytes, msg.size());
            q->push(chain.head, 0);
        } else {
            q->push(chain.head, static_cast<uint32_t>(msg.size()));
            sent++;
        }
        pushed = true;
    }
    control_out_.erase(control_out_.begin(), control_out_.begin() + static_cast<std::ptrdiff_t>(sent));
    if (pushed) t.notify_used(console::kControlIn);
}

void VirtioConsole::handle_control(VirtioTransport& t)
{
    DescriptorChain chain;
    for (;;) {
        SplitVirtqueue* q = t.queue(console::kControlOut);
        if (!q) return;
        const SplitVirtqueue::Pop r = q->pop(chain);
        if (r == SplitVirtqueue::Pop::Empty) break;
        if (r == SplitVirtqueue::Pop::Error) {
            t.device_error(q->error().c_str());
            return;
        }
        uint8_t msg[console::kControlSize];
        const bool ok = chain.readable_bytes >= sizeof(msg) &&
                        chain.read(t.memory(), 0, msg, sizeof(msg)) == sizeof(msg);
        q->push(chain.head, 0);
        t.notify_used(console::kControlOut);
        if (!ok) {
            log(LogLevel::GuestError, kLog, "short control message");
            continue;
        }
        control_message(t, get_le<uint32_t>(msg), get_le<uint16_t>(msg + 4), get_le<uint16_t>(msg + 6));
    }
    flush_control(t);
}

void VirtioConsole::port_ready(VirtioTransport& t, ConsolePort& p)
{
    // QEMU's order: CONSOLE_PORT, PORT_NAME, PORT_OPEN.
    p.ready_ = true;
    if (p.config_.console) {
        send_control(p.id(), console::kConsolePort, 1);
        if (p.config_.cols && p.config_.rows) {
            uint8_t size[4];
            put_le<uint16_t>(size, p.config_.cols);
            put_le<uint16_t>(size + 2, p.config_.rows);
            send_control(p.id(), console::kResize, 0, size, sizeof(size));
        }
    }
    if (!p.config_.name.empty()) {
        send_control(p.id(), console::kPortName, 1, p.config_.name.data(), p.config_.name.size());
    }
    if (p.config_.host_open) send_control(p.id(), console::kPortOpen, 1);
    flush_control(t);
}

void VirtioConsole::control_message(VirtioTransport& t, uint32_t id, uint16_t event, uint16_t value)
{
    if (event == console::kDeviceReady) {
        if (!value) {
            log(LogLevel::GuestError, kLog, "the driver failed to set up the device");
            return;
        }
        driver_ready_ = true;
        for (auto& [pid, p] : ports_) {
            p->added_ = true;
            send_control(pid, console::kPortAdd, 1);
        }
        flush_control(t);
        return;
    }
    auto it = ports_.find(id);
    if (it == ports_.end()) {
        log(LogLevel::GuestError, kLog, "control event %u for unknown port %u", event, id);
        return;
    }
    ConsolePort& p = *it->second;
    switch (event) {
    case console::kPortReady:
        if (!value) {
            log(LogLevel::GuestError, kLog, "the driver failed to add port %u", id);
            p.ready_ = false;
            return;
        }
        port_ready(t, p);
        break;
    case console::kPortOpen: {
        const bool open = value != 0;
        if (p.guest_open_ == open) break;
        p.guest_open_ = open;
        std::shared_ptr<ConsolePortHandler> h = p.handler_;
        if (h) h->on_guest_open(p, open);
        if (open) flush_in(t, p);  // nothing if the handler removed the port
        break;
    }
    default:
        // RESIZE, PORT_NAME, ... only travel device -> driver.
        break;
    }
}

// ---- data ----

void VirtioConsole::flush_in(VirtioTransport& t, ConsolePort& p)
{
    const bool open = multiport_ ? p.ready_ && p.guest_open_ : p.id() == 0;
    if (p.removed_ || !t.driver_ok() || !open || p.out_off_ == p.out_.size()) return;
    SplitVirtqueue* q = t.queue(console::in_queue(p.id()));
    if (!q) return;
    DescriptorChain chain;
    bool pushed = false;
    while (p.out_off_ < p.out_.size()) {
        const SplitVirtqueue::Pop r = q->pop(chain);
        if (r == SplitVirtqueue::Pop::Empty) break;
        if (r == SplitVirtqueue::Pop::Error) {
            t.device_error(q->error().c_str());
            return;
        }
        const size_t n = std::min<uint64_t>(p.out_.size() - p.out_off_, chain.writable_bytes);
        const size_t written = chain.write(t.memory(), 0, p.out_.data() + p.out_off_, n);
        q->push(chain.head, static_cast<uint32_t>(written));
        pushed = true;
        p.out_off_ += written;
        if (written < n) break;  // unmapped buffer: retry with the next one later
    }
    if (pushed) t.notify_used(console::in_queue(p.id()));
    if (p.out_off_ == p.out_.size()) {
        p.out_.clear();
        p.out_off_ = 0;
    }
    if (p.want_writable_ && p.out_.size() - p.out_off_ < options_.port_buffer) {
        p.want_writable_ = false;
        std::shared_ptr<ConsolePortHandler> h = p.handler_;
        if (h) h->on_writable(p);
    }
}

void VirtioConsole::deliver_held(VirtioTransport& t, ConsolePort& p)
{
    if (!p.held_ || p.paused_ || p.delivering_ || p.removed_) return;
    p.delivering_ = true;
    while (p.held_ && !p.paused_) {
        std::shared_ptr<ConsolePortHandler> h = p.handler_;
        const size_t available = p.held_data_.size() - p.held_off_;
        size_t n = available;
        if (h && available) n = std::min(available, h->on_data(p, p.held_data_.data() + p.held_off_, available));
        if (!p.held_ || p.removed_) break;  // reset or removed meanwhile
        p.held_off_ += n;
        if (p.held_off_ < p.held_data_.size()) {
            p.paused_ = true;
            break;
        }
        p.held_ = false;
        p.held_data_.clear();
        p.held_off_ = 0;
        if (p.chain_held_) {
            p.chain_held_ = false;
            if (SplitVirtqueue* q = t.queue(console::out_queue(p.id()))) {
                q->push(p.held_chain_.head, 0);
                t.notify_used(console::out_queue(p.id()));
            }
        }
    }
    p.delivering_ = false;
}

void VirtioConsole::buffer_console(ConsolePort& p, std::vector<uint8_t> data)
{
    const size_t pending = p.held_data_.size() - p.held_off_;
    const size_t room = options_.port_buffer > pending ? options_.port_buffer - pending : 0;
    const size_t n = std::min(room, data.size());
    if (n < data.size()) {
        p.dropped_ += data.size() - n;
        log(LogLevel::Debug, kLog, "port %u: %zu guest bytes dropped (host buffer full)", p.id(), data.size() - n);
    }
    if (!n) return;
    if (pending == 0) {
        data.resize(n);
        p.held_data_ = std::move(data);
    } else {
        p.held_data_.erase(p.held_data_.begin(), p.held_data_.begin() + static_cast<std::ptrdiff_t>(p.held_off_));
        p.held_data_.insert(p.held_data_.end(), data.begin(), data.begin() + static_cast<std::ptrdiff_t>(n));
    }
    p.held_off_ = 0;
    p.held_ = true;
}

void VirtioConsole::drain_out(VirtioTransport& t, ConsolePort& p)
{
    if (p.delivering_ || p.removed_) return;
    deliver_held(t, p);
    // Console ports return every guest buffer at once: the hvc driver waits
    // for it spinning with interrupts off. Generic ports hold one.
    const bool console_port = p.config_.console;
    DescriptorChain chain;
    while (!p.removed_ && (console_port || !p.held_)) {
        SplitVirtqueue* q = t.queue(console::out_queue(p.id()));
        if (!q) return;
        const SplitVirtqueue::Pop r = q->pop(chain);
        if (r == SplitVirtqueue::Pop::Empty) return;
        if (r == SplitVirtqueue::Pop::Error) {
            t.device_error(q->error().c_str());
            return;
        }
        std::vector<uint8_t> data(chain.readable_bytes);
        const size_t got = chain.read(t.memory(), 0, data.data(), data.size());
        data.resize(got);
        const bool wanted = p.handler_ && p.config_.host_open && !data.empty();
        if (!wanted || console_port) {
            q->push(chain.head, 0);
            t.notify_used(console::out_queue(p.id()));
            // Nobody on the host side: the data is dropped, as QEMU does.
            if (!wanted) continue;
            buffer_console(p, std::move(data));
        } else {
            p.held_ = true;
            p.chain_held_ = true;
            p.held_chain_ = chain;
            p.held_data_ = std::move(data);
            p.held_off_ = 0;
        }
        deliver_held(t, p);
    }
}

// A console port's output on the notifying vCPU: its buffers are returned
// and their bytes kept for the handler, which the executor's drain_out()
// gives them to, while the host buffer has half of its room or more (below
// that the executor returns them after delivering, as without it).
void VirtioConsole::take_console_out(VirtioTransport& t, ConsolePort& p)
{
    DescriptorChain chain;
    bool pushed = false;
    while (!p.removed_ && p.held_data_.size() - p.held_off_ <= options_.port_buffer / 2) {
        SplitVirtqueue* q = t.queue(console::out_queue(p.id()));
        if (!q) break;
        const SplitVirtqueue::Pop r = q->pop(chain);
        if (r == SplitVirtqueue::Pop::Empty) break;
        if (r == SplitVirtqueue::Pop::Error) {
            t.device_error(q->error().c_str());
            return;
        }
        std::vector<uint8_t> data(chain.readable_bytes);
        const size_t got = chain.read(t.memory(), 0, data.data(), data.size());
        data.resize(got);
        q->push(chain.head, 0);
        pushed = true;
        // Nobody on the host side: the data is dropped, as QEMU does.
        if (p.handler_ && p.config_.host_open && !data.empty()) buffer_console(p, std::move(data));
    }
    if (pushed) t.notify_used(console::out_queue(p.id()));
}

void VirtioConsole::queue_notify_inline(VirtioTransport& t, unsigned index)
{
    Scope scope(*this);
    if (index == console::kControlIn || index == console::kControlOut || index % 2 == 0) return;
    auto it = ports_.find(index < 2 ? 0 : index / 2 - 1);
    if (it == ports_.end()) return;
    ConsolePort& p = *it->second;
    if (p.config_.console && !p.delivering_) take_console_out(t, p);
}

void VirtioConsole::activate(VirtioTransport& t)
{
    Scope scope(*this);
    if (!multiport_) {
        // A single console port without a control queue.
        if (ConsolePort* p0 = ports_.count(0) ? ports_[0].get() : nullptr) {
            p0->ready_ = true;
            p0->guest_open_ = true;
            flush_in(t, *p0);
        }
    }
    flush_control(t);
}

void VirtioConsole::queue_notify(VirtioTransport& t, unsigned index)
{
    Scope scope(*this);
    if (index == console::kControlIn) {
        flush_control(t);
        return;
    }
    if (index == console::kControlOut) {
        if (multiport_) handle_control(t);
        return;
    }
    const uint32_t id = index < 2 ? 0 : index / 2 - 1;
    auto it = ports_.find(id);
    if (it == ports_.end()) {
        // No such port: return guest output buffers unread.
        if (index % 2 == 1) {
            if (SplitVirtqueue* q = t.queue(index)) {
                DescriptorChain chain;
                for (;;) {
                    const SplitVirtqueue::Pop r = q->pop(chain);
                    if (r == SplitVirtqueue::Pop::Empty) break;
                    if (r == SplitVirtqueue::Pop::Error) {
                        t.device_error(q->error().c_str());
                        return;
                    }
                    q->push(chain.head, 0);
                }
                t.notify_used(index);
            }
        }
        return;
    }
    ConsolePort& p = *it->second;
    if (index % 2 == 0) {
        flush_in(t, p);
    } else {
        drain_out(t, p);
    }
}

void VirtioConsole::reset()
{
    Scope scope(*this);
    driver_ready_ = false;
    multiport_ = false;
    control_out_.clear();
    std::vector<ConsolePort*> closed;
    for (auto& [id, p] : ports_) {
        if (p->guest_open_) closed.push_back(p.get());
        p->added_ = false;
        p->ready_ = false;
        p->guest_open_ = false;
        p->held_ = false;
        p->chain_held_ = false;  // the queues are gone
        if (!p->delivering_) {
            p->held_data_.clear();
            p->held_off_ = 0;
        }
        p->paused_ = false;
        p->out_.clear();
        p->out_off_ = 0;
    }
    for (ConsolePort* p : closed) {
        std::shared_ptr<ConsolePortHandler> h = p->handler_;
        if (h) h->on_guest_open(*p, false);
    }
}

}  // namespace van::devices::virtio

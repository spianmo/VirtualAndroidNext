// SPDX-License-Identifier: GPL-2.0-or-later
//
// virtio-console (virtio 1.x, section 5.3) with VIRTIO_CONSOLE_F_MULTIPORT,
// the stock emulator's virtio-serial: console ports become /dev/hvcN, the
// other ports /dev/vport<dev>p<id> with /sys/class/virtio-ports/*/name.
// The guest is Linux's drivers/char/virtio_console.c:
//
//  - queues: port 0 in/out (0, 1), control in/out (2, 3), port n >= 1
//    in/out (2n + 2, 2n + 3); "in" carries host -> guest data.
//  - The driver sends DEVICE_READY; the device answers PORT_ADD for each
//    port; the driver fills the port's in queue and sends PORT_READY; the
//    device then sends CONSOLE_PORT (console ports), RESIZE (a console port
//    with a size), PORT_NAME (named ports) and PORT_OPEN (host side open),
//    in that order, as QEMU's virtio-serial-bus does.
//  - The guest's PORT_OPEN(1/0) is its open()/close(); host -> guest data is
//    held until the guest has the port open (Linux discards data for a
//    closed generic port), up to Options::port_buffer bytes per port.
//  - Guest -> host data a handler does not take is offered again after
//    resume_read(). A generic port keeps the guest's buffer until then, so
//    the guest's writes block. A console port returns every buffer at once,
//    as QEMU does (Linux's hvc put_chars() busy-waits for it with interrupts
//    off), and keeps the rest in a host buffer of Options::port_buffer
//    bytes; guest output beyond that is dropped. With an executor, a
//    console port's buffers are returned on the notifying vCPU while the
//    host buffer has at least half of its room (queue_notify_inline());
//    the handler gets their bytes on the executor.
//  - Hotplug: add_port() / remove_port() after DEVICE_READY send PORT_ADD /
//    PORT_REMOVE.
//
// hvcN numbering follows CONSOLE_PORT order, which is port id order: the
// stock port set (stock_ports()) gives hvc0 = port 0 (kernel console),
// hvc1 = port 1 (logcat), hvc2 = port 2 "uwb" (API 36+), and the generic
// port "bluetooth" after them.
//
// Threading: the transport lock (re-entrant) protects everything; handler
// callbacks run under it and may call the port and device API again (also
// remove_port() of their own port: it is freed once the outermost call
// returns); they must not block.
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "van/devices/virtio/split_queue.h"
#include "van/devices/virtio/virtio.h"

namespace van::devices::virtio {

namespace console {
inline constexpr unsigned kFeatureSize = 0;
inline constexpr unsigned kFeatureMultiport = 1;
inline constexpr unsigned kFeatureEmergWrite = 2;

inline constexpr uint32_t kBadId = 0xffffffff;
inline constexpr uint16_t kDeviceReady = 0;
inline constexpr uint16_t kPortAdd = 1;
inline constexpr uint16_t kPortRemove = 2;
inline constexpr uint16_t kPortReady = 3;
inline constexpr uint16_t kConsolePort = 4;
inline constexpr uint16_t kResize = 5;
inline constexpr uint16_t kPortOpen = 6;
inline constexpr uint16_t kPortName = 7;

inline constexpr uint32_t kConfigSize = 12;  // cols, rows, max_nr_ports, emerg_wr
inline constexpr uint32_t kControlSize = 8;  // struct virtio_console_control
inline constexpr unsigned kControlIn = 2;    // device -> driver
inline constexpr unsigned kControlOut = 3;   // driver -> device

constexpr unsigned in_queue(uint32_t port) { return port == 0 ? 0 : 2 * port + 2; }
constexpr unsigned out_queue(uint32_t port) { return in_queue(port) + 1; }
}  // namespace console

struct ConsolePortConfig {
    uint32_t id = 0;
    std::string name;        // PORT_NAME; empty: none
    bool console = false;    // CONSOLE_PORT: an hvc console
    bool host_open = true;   // PORT_OPEN(1) once the driver is ready
    uint16_t cols = 0;       // RESIZE for console ports, when both are set
    uint16_t rows = 0;
};

class ConsolePort;

class ConsolePortHandler {
public:
    virtual ~ConsolePortHandler() = default;
    // Guest bytes; returns how many were taken. The rest is offered again
    // after resume_read() (a generic port holds the guest's buffer until
    // then; a console port buffers up to Options::port_buffer bytes).
    virtual size_t on_data(ConsolePort& port, const uint8_t* data, size_t len) = 0;
    // The guest opened (true) or closed the port.
    virtual void on_guest_open(ConsolePort& port, bool open)
    {
        (void)port;
        (void)open;
    }
    // Buffer space returned after a write() that was short.
    virtual void on_writable(ConsolePort& port) { (void)port; }
};

class VirtioConsole;

// The host side of one port. Valid until remove_port() (inside a handler
// callback: until that callback returns) or the device's destruction.
class ConsolePort {
public:
    ConsolePort(const ConsolePort&) = delete;
    ConsolePort& operator=(const ConsolePort&) = delete;

    uint32_t id() const { return config_.id; }
    const std::string& name() const { return config_.name; }
    bool is_console() const { return config_.console; }

    void set_handler(std::shared_ptr<ConsolePortHandler> handler);
    // The driver added the port (PORT_READY(1)).
    bool ready() const;
    bool guest_open() const;
    bool host_open() const;
    // Host -> guest bytes, buffered up to Options::port_buffer until the
    // guest has the port open and buffers; returns how many were taken.
    // A device reset (the driver's probe, a reboot) drops what is buffered.
    size_t write(const void* data, size_t len);
    size_t write(std::string_view s) { return write(s.data(), s.size()); }
    size_t buffered_out() const;
    // Guest bytes a console port dropped because its host buffer was full.
    uint64_t dropped_guest_bytes() const;
    // PORT_OPEN to the guest (a generic port's reads see EOF while closed).
    void set_host_open(bool open);
    // RESIZE (console ports).
    void resize(uint16_t cols, uint16_t rows);
    void resume_read();
    // fn under the transport lock, as a handler callback runs: for a host
    // thread that changes its handler's state and writes to the port in
    // the callbacks' lock order (the transport's, then the handler's own).
    // False (fn not run) while the device is not bound to a transport.
    bool run_locked(const std::function<void()>& fn);

private:
    friend class VirtioConsole;
    ConsolePort(VirtioConsole& device, ConsolePortConfig config) : device_(device), config_(std::move(config)) {}

    VirtioConsole& device_;
    ConsolePortConfig config_;
    // Under the transport lock.
    std::shared_ptr<ConsolePortHandler> handler_;
    bool added_ = false;  // PORT_ADD sent
    bool ready_ = false;
    bool guest_open_ = false;
    bool removed_ = false;  // remove_port(): no more I/O, freed after the outermost call
    std::vector<uint8_t> out_;  // host -> guest from out_off_
    size_t out_off_ = 0;
    bool want_writable_ = false;
    bool held_ = false;        // guest bytes not taken yet: held_data_ from held_off_
    bool chain_held_ = false;  // generic ports: the guest buffer they came in
    DescriptorChain held_chain_;
    std::vector<uint8_t> held_data_;
    size_t held_off_ = 0;
    bool paused_ = false;
    bool delivering_ = false;
    uint64_t dropped_ = 0;  // console ports: guest bytes beyond port_buffer
};

class VirtioConsole final : public VirtioDevice {
public:
    struct Options {
        uint32_t max_ports = 31;  // as QEMU's virtio-serial
        uint16_t queue_size = 128;
        uint16_t control_queue_size = 32;
        bool size_feature = false;  // VIRTIO_CONSOLE_F_SIZE (QEMU does not offer it)
        size_t port_buffer = 64 * 1024;  // per port and direction
        std::vector<ConsolePortConfig> ports;
    };

    // The stock emulator's ports for an API level (its -device list):
    // 31+: hvc0, hvc1 (console ports 0, 1), "bluetooth" (generic);
    // 36+: also "uwb" (console port 2) before "bluetooth". Below 31: none.
    static std::vector<ConsolePortConfig> stock_ports(int api_level);

    VirtioConsole() : VirtioConsole(Options{}) {}
    explicit VirtioConsole(Options options);
    ~VirtioConsole() override;

    uint32_t device_id() const override { return kDeviceIdConsole; }
    uint64_t device_features() const override;
    unsigned num_queues() const override { return (options_.max_ports + 1) * 2; }
    uint16_t queue_max_size(unsigned index) const override;
    uint32_t config_size() const override { return console::kConfigSize; }
    void read_config(uint32_t offset, uint8_t* dst, uint32_t len) const override;
    bool accept_features(uint64_t features) override;
    void activate(VirtioTransport& transport) override;
    void queue_notify(VirtioTransport& transport, unsigned index) override;
    void queue_notify_inline(VirtioTransport& transport, unsigned index) override;
    void reset() override;
    void bind(VirtioHost* host) override { link_.bind(host); }

    ConsolePort* port(uint32_t id) const;
    ConsolePort* find_port(std::string_view name) const;
    // Hotplug. nullptr if the id is taken or not below max_ports.
    ConsolePort* add_port(ConsolePortConfig config);
    bool remove_port(uint32_t id);
    // DEVICE_READY(1) received.
    bool driver_ready() const;

private:
    friend class ConsolePort;
    // Marks a call that may run handler callbacks; ports removed inside the
    // outermost one are freed when it returns.
    class Scope;

    // Runs fn under the transport lock inside a Scope; false if unbound.
    bool locked(const std::function<void(VirtioTransport&)>& fn) const;
    void free_removed();
    void send_control(uint32_t id, uint16_t event, uint16_t value, const void* extra = nullptr,
                      size_t extra_len = 0);
    void handle_control(VirtioTransport& t);
    void control_message(VirtioTransport& t, uint32_t id, uint16_t event, uint16_t value);
    void port_ready(VirtioTransport& t, ConsolePort& p);
    void flush_control(VirtioTransport& t);
    void flush_in(VirtioTransport& t, ConsolePort& p);
    void drain_out(VirtioTransport& t, ConsolePort& p);
    void take_console_out(VirtioTransport& t, ConsolePort& p);
    void deliver_held(VirtioTransport& t, ConsolePort& p);
    void buffer_console(ConsolePort& p, std::vector<uint8_t> data);
    bool multiport() const { return multiport_; }

    Options options_;
    VirtioHostLink link_;
    // Under the transport lock (bound) or single-threaded setup (unbound).
    std::map<uint32_t, std::unique_ptr<ConsolePort>> ports_;
    std::vector<std::vector<uint8_t>> control_out_;
    bool multiport_ = false;
    bool driver_ready_ = false;
    unsigned depth_ = 0;  // Scope nesting
    std::vector<std::unique_ptr<ConsolePort>> removed_ports_;
};

}  // namespace van::devices::virtio

// SPDX-License-Identifier: GPL-2.0-or-later
#include "van/runtime/runtime.h"

#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <pthread.h>
#include <sys/file.h>
#include <unistd.h>

#include "host_audio.h"
#include "host_io.h"
#include "working_set.h"
#include "van/devices/goldfish/battery.h"
#include "van/devices/log.h"
#include "van/devices/virtio/blk.h"

// No extensions unless the build links a list (a strong definition).
extern "C" __attribute__((weak)) const van::runtime::Extension* const* van_runtime_extensions(void)
{
    return nullptr;
}

// No network backends unless the build links a list.
extern "C" __attribute__((weak)) const van::runtime::NetBackendProvider* const* van_runtime_net_backends(void)
{
    return nullptr;
}

namespace van::runtime {

namespace dev = van::devices;
namespace ranchu = van::devices::ranchu;

namespace {

Runtime* g_log_runtime = nullptr;

void device_log_sink(dev::LogLevel level, const char* device, const char* message)
{
    Runtime* rt = g_log_runtime;
    const char* what = level == dev::LogLevel::Error        ? "error"
                       : level == dev::LogLevel::Warning    ? "warning"
                       : level == dev::LogLevel::GuestError ? "guest error"
                       : level == dev::LogLevel::Info       ? "info"
                                                            : "debug";
    if (!rt) {
        std::fprintf(stderr, "van-rt: %s: %s: %s\n", device, what, message);
        return;
    }
    if (level == dev::LogLevel::Debug || level == dev::LogLevel::Info) {
        rt->debug("%s: %s: %s", device, what, message);
    } else {
        rt->log("%s: %s: %s", device, what, message);
    }
}

bool fail(std::string* error, std::string what)
{
    if (error) *error = std::move(what);
    return false;
}

// An exclusive flock() on a read-write disk without waiting: another run
// (or a grow of the disk, images/README.md) holds it otherwise. The lock
// goes with the disk's descriptor.
bool lock_disk(int fd, std::string* why)
{
    int rc;
    do {
        rc = ::flock(fd, LOCK_EX | LOCK_NB);
    } while (rc != 0 && errno == EINTR);
    if (rc == 0) return true;
    *why = errno == EWOULDBLOCK ? std::string("in use: another run or a grow of the disk holds its lock")
                                : std::string("cannot lock: ") + std::strerror(errno);
    return false;
}

KernelServices* g_kernel_services = nullptr;

uint64_t ms_since(std::chrono::steady_clock::time_point t0)
{
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count());
}

double mib(uint64_t bytes) { return static_cast<double>(bytes) / (1 << 20); }

// A read-only disk whose reads join the working set while it is recorded
class TrackingBackend final : public dev::virtio::BlockBackend {
public:
    TrackingBackend(std::unique_ptr<dev::virtio::BlockBackend> inner, GranuleTrace& trace,
                    const std::atomic<bool>& recording)
        : inner_(std::move(inner)), trace_(trace), recording_(recording)
    {
    }
    uint64_t size_bytes() const override { return inner_->size_bytes(); }
    bool read_only() const override { return inner_->read_only(); }
    bool read(uint64_t offset, std::span<const dev::HostRange> buffers) override
    {
        if (recording_.load(std::memory_order_relaxed)) {
            uint64_t len = 0;
            for (const auto& b : buffers) len += b.size;
            trace_.mark(offset, len);
        }
        return inner_->read(offset, buffers);
    }
    bool write(uint64_t offset, std::span<const dev::HostRange> buffers) override
    {
        return inner_->write(offset, buffers);
    }
    bool flush() override { return inner_->flush(); }
    bool discard(uint64_t offset, uint64_t len) override { return inner_->discard(offset, len); }
    bool write_zeroes(uint64_t offset, uint64_t len, bool may_unmap) override
    {
        return inner_->write_zeroes(offset, len, may_unmap);
    }

private:
    std::unique_ptr<dev::virtio::BlockBackend> inner_;
    GranuleTrace& trace_;
    const std::atomic<bool>& recording_;
};

}  // namespace

void set_kernel_services(KernelServices* services) { g_kernel_services = services; }
KernelServices* kernel_services() { return g_kernel_services; }

// The boot's working set (working_set.h): the read-only disks' reads and
// host-window pages while it is recorded, RAM's resident pages when the
// guest's boot completed; read ahead from the last run's file at start.
class WorkingSet {
public:
    WorkingSet(Runtime& rt, std::string path) : rt_(rt), path_(std::move(path)) {}
    ~WorkingSet() { stop(); }

    // A read-only disk of this run; its trace
    GranuleTrace& add_disk(unsigned slot, const std::string& path, int fd, uint64_t size)
    {
        disks_.push_back(Disk{slot, path, fd, size, file_mtime_ns(fd), std::make_unique<GranuleTrace>(size)});
        return *disks_.back().trace;
    }
    // Its host window: the pages of the file the host's cache holds there
    // when the working set is recorded join its trace
    void set_window(unsigned slot, const uint8_t* host, uint64_t size)
    {
        for (auto& d : disks_)
            if (d.slot == slot) {
                d.window = host;
                d.window_size = size;
            }
    }
    GranuleTrace* trace(unsigned slot) const
    {
        for (const auto& d : disks_)
            if (d.slot == slot) return d.trace.get();
        return nullptr;
    }
    const std::atomic<bool>& recording() const { return recording_; }

    // Reads ahead what the last run's file names, on a thread of its own
    void start(RamInfo ram)
    {
        std::string text, why;
        FILE* f = std::fopen(path_.c_str(), "rb");
        if (!f) {
            rt_.log("working set: none yet at %s", path_.c_str());
            return;
        }
        char buf[1 << 16];
        size_t n;
        while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0) text.append(buf, n);
        std::fclose(f);
        WorkingSetData data;
        if (!parse_working_set(text, data, &why)) {
            rt_.log("working set: %s: %s; not read ahead", path_.c_str(), why.c_str());
            return;
        }
        thread_ = start_host_thread([this, ram, data = std::move(data)] { prefetch(ram, data); });
    }

    // Once: RAM's resident pages and the disks' traces to the file
    void record(RamInfo ram)
    {
        if (recorded_.exchange(true)) return;
        recording_.store(false, std::memory_order_relaxed);
        const auto t0 = std::chrono::steady_clock::now();
        WorkingSetData data;
        data.ram_size = ram.size;
        data.ram_page = static_cast<uint64_t>(sysconf(_SC_PAGESIZE));
        data.ram = resident_ranges(ram.host, ram.size, data.ram_page);
        for (const auto& d : disks_) {
            if (d.window)
                for (const auto& r : resident_ranges(d.window, d.window_size, data.ram_page))
                    d.trace->mark(r.offset, r.length);
            data.disks.push_back(WorkingSetDisk{d.slot, d.size, d.mtime, d.path, d.trace->ranges()});
        }
        const std::string text = format_working_set(data);
        const std::string tmp = path_ + ".tmp";
        FILE* f = std::fopen(tmp.c_str(), "wb");
        bool ok = f && std::fwrite(text.data(), 1, text.size(), f) == text.size();
        if (f && std::fclose(f) != 0) ok = false;
        if (!ok || std::rename(tmp.c_str(), path_.c_str()) != 0) {
            rt_.log("working set: cannot write %s", path_.c_str());
            return;
        }
        rt_.log("working set: recorded %.1f MiB of disks and %.1f MiB of RAM to %s in %llu ms",
                mib(data.disk_bytes()), mib(data.ram_bytes()), path_.c_str(),
                static_cast<unsigned long long>(ms_since(t0)));
    }

    void stop()
    {
        stop_.store(true, std::memory_order_relaxed);
        if (thread_.joinable()) thread_.join();
    }

private:
    struct Disk {
        unsigned slot;
        std::string path;
        int fd;
        uint64_t size;
        uint64_t mtime;
        std::unique_ptr<GranuleTrace> trace;
        const uint8_t* window = nullptr;
        uint64_t window_size = 0;
    };

    void prefetch(RamInfo ram, const WorkingSetData& data)
    {
        const auto t0 = std::chrono::steady_clock::now();
        uint64_t disk_bytes = 0, ram_bytes = 0;
        for (const auto& want : data.disks) {
            const Disk* d = nullptr;
            for (const auto& have : disks_)
                if (have.slot == want.slot && have.path == want.path && have.size == want.size &&
                    have.mtime == want.mtime_ns)
                    d = &have;
            if (!d) continue;
            for (const auto& r : want.ranges) {
                if (stop_.load(std::memory_order_relaxed)) return;
                read_ahead(d->fd, r.offset, r.length);
                disk_bytes += r.length;
            }
        }
        KernelServices* ks = kernel_services();
        if (ks && data.ram_size == ram.size && data.ram_page == static_cast<uint64_t>(sysconf(_SC_PAGESIZE))) {
            constexpr uint64_t kChunk = 64ull << 20;
            for (const auto& r : data.ram) {
                for (uint64_t off = 0; off < r.length; off += kChunk) {
                    if (stop_.load(std::memory_order_relaxed)) return;
                    ks->prefault_ram(r.offset + off, std::min(kChunk, r.length - off));
                }
                ram_bytes += r.length;
            }
        }
        rt_.log("working set: read ahead %.1f MiB of disks and faulted in %.1f MiB of RAM from %s in %llu ms",
                mib(disk_bytes), mib(ram_bytes), path_.c_str(), static_cast<unsigned long long>(ms_since(t0)));
    }

    Runtime& rt_;
    std::string path_;
    std::vector<Disk> disks_;
    std::atomic<bool> recording_{true};
    std::atomic<bool> recorded_{false};
    std::atomic<bool> stop_{false};
    std::thread thread_;
};

namespace {
std::atomic<bool> g_host_thread_faults{false};
}  // namespace

void set_host_thread_faults(bool reported) { g_host_thread_faults.store(reported, std::memory_order_release); }

void host_thread_signal_mask(sigset_t* set)
{
    sigfillset(set);
    if (g_host_thread_faults.load(std::memory_order_acquire))
        for (int s : {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGTRAP}) sigdelset(set, s);
}

std::thread start_host_thread(std::function<void()> fn)
{
    sigset_t mask, old;
    host_thread_signal_mask(&mask);
    pthread_sigmask(SIG_SETMASK, &mask, &old);
    std::thread t(std::move(fn));
    pthread_sigmask(SIG_SETMASK, &old, nullptr);
    return t;
}

Runtime::Runtime(Config config, RamInfo ram, UserMode mode)
    : config_(std::move(config)),
      ram_(ram),
      mode_(mode),
      irqs_(dev::IrqController::kDefaultLines),
      device_memory_(ranchu::kAddressSpaceAreaBase, dev::goldfish::kAddressSpaceAreaSize)
{
}

Runtime::~Runtime()
{
    stop();
    if (g_log_runtime == this) {
        dev::set_log_sink(nullptr);
        g_log_runtime = nullptr;
    }
    if (kick_read_ >= 0) ::close(kick_read_);
    if (kick_write_ >= 0) ::close(kick_write_);
    if (log_owned_) ::close(log_fd_);
}

void Runtime::vlog(bool is_debug, const char* format, va_list args)
{
    if (is_debug && !config_.log_debug) return;
    if (log_fd_ < 0) return;
    char line[1024];
    int n = std::snprintf(line, sizeof(line), "van-rt: ");
    const int m = std::vsnprintf(line + n, sizeof(line) - static_cast<size_t>(n) - 1, format, args);
    if (m < 0) return;
    n += m;
    if (n > static_cast<int>(sizeof(line)) - 2) n = static_cast<int>(sizeof(line)) - 2;
    line[n++] = '\n';
    size_t off = 0;
    while (off < static_cast<size_t>(n)) {
        const ssize_t w = ::write(log_fd_, line + off, static_cast<size_t>(n) - off);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) return;
        off += static_cast<size_t>(w);
    }
}

void Runtime::log(const char* format, ...)
{
    va_list args;
    va_start(args, format);
    vlog(false, format, args);
    va_end(args);
}

void Runtime::debug(const char* format, ...)
{
    va_list args;
    va_start(args, format);
    vlog(true, format, args);
    va_end(args);
}

void Runtime::kick(void* opaque, unsigned line)
{
    (void)line;
    static_cast<Runtime*>(opaque)->kick_now();
}

void Runtime::kick_now()
{
    // One byte per batch. The kernel empties the pipe, then clears the flag
    // (irq_drain()), then scans the lines: a kick that finds the flag set
    // came before the clear, so the scan sees its line; one that finds it
    // clear writes a byte that no drain of this batch can take.
    if (kicked_.exchange(true, std::memory_order_acq_rel)) return;
    if (kick_handler_) {
        kick_handler_(kick_opaque_);
        return;
    }
    const char b = 1;
    while (::write(kick_write_, &b, 1) < 0 && errno == EINTR) {
    }
}

uint16_t Runtime::adb_port() const { return adb_ ? adb_->port() : 0; }

void Runtime::pause()
{
    if (!started_ || stopped_ || paused_.exchange(true, std::memory_order_acq_rel)) return;
    // (stop() resumes them first: its work runs as from a running guest)
    std::string held;
    unsigned n = 0;
    for (auto* loop : {virtio_loop_.get(), device_loop_.get(), sound_loop_.get()}) {
        if (!loop) continue;
        loop->pause();
        if (!loop->paused()) continue;
        held += std::string(held.empty() ? "" : ", ") +
                (loop == virtio_loop_.get() ? "virtio" : loop == device_loop_.get() ? "devices" : "sound");
        n++;
    }
    log("runtime: paused: %u device loops hold (%s)", n, held.c_str());
    for (auto& h : pause_handlers_) h(true);
}

void Runtime::add_pause_handler(std::function<void(bool paused)> handler)
{
    if (handler) pause_handlers_.push_back(std::move(handler));
}

uint64_t Runtime::loop_runs() const
{
    uint64_t n = 0;
    for (auto* loop : {virtio_loop_.get(), device_loop_.get(), sound_loop_.get()})
        if (loop) n += loop->runs();
    return n;
}

void Runtime::resume()
{
    if (!paused_.exchange(false, std::memory_order_acq_rel)) return;
    for (auto& h : pause_handlers_) h(false);
    for (auto* loop : {virtio_loop_.get(), device_loop_.get(), sound_loop_.get()})
        if (loop) loop->resume();
    log("runtime: resumed: the device loops run");
}

void Runtime::irq_drain()
{
    // Drain first, clear second: clearing first would let a kick between
    // the two write a byte the drain swallows, leaving the flag set with an
    // empty pipe, and every later kick would be lost.
    char buf[64];
    for (;;) {
        const ssize_t n = ::read(kick_read_, buf, sizeof(buf));
        if (n > 0) continue;
        if (n < 0 && errno == EINTR) continue;
        break;
    }
    kicked_.store(false, std::memory_order_seq_cst);
}

void Runtime::set_kick_handler(void (*fn)(void* opaque), void* opaque)
{
    kick_opaque_ = opaque;
    kick_handler_ = fn;
    // a kick that came before the handler: the kernel's next drain and scan
    // sees its line, and its handler call is made now
    if (fn && kicked_.load(std::memory_order_acquire)) fn(opaque);
}

void Runtime::irq_unmask(unsigned line)
{
    irqs_.unmask(line);
    if (irqs_.pending(line)) kick_now();
}

bool Runtime::open_disks(std::string* error)
{
    if (!config_.working_set.empty()) working_set_ = std::make_unique<WorkingSet>(*this, config_.working_set);
    KernelServices* ks = config_.host_windows ? kernel_services() : nullptr;
    for (unsigned i = 0; i < kDiskSlots; i++) {
        const DiskConfig& d = config_.disks[i];
        if (d.path.empty()) {
            backends_.push_back(nullptr);
            continue;
        }
        std::string why;
        auto backend = dev::virtio::FileBlockBackend::open(d.path, d.read_only, &why);
        if (!backend) {
            return fail(error, std::string("disk vd") + static_cast<char>('a' + i) + ": " + d.path + ": " + why);
        }
        const int fd = backend->fd();
        const uint64_t size = backend->size_bytes();
        // a read-write disk is this run's alone while it holds it open: the
        // lock the images library's grow of the disk takes as well
        if (!d.read_only && !lock_disk(fd, &why)) {
            return fail(error, std::string("disk vd") + static_cast<char>('a' + i) + ": " + d.path + ": " + why);
        }
        debug("disk vd%c: %s (%s, %llu bytes)", 'a' + i, d.path.c_str(), d.read_only ? "read-only" : "read-write",
              static_cast<unsigned long long>(size));
        if (d.read_only && ks && size) {
            HostWindow w;
            void* host = nullptr;
            if (!ks->map_file(fd, size, &w.gpa, &host, &why)) {
                return fail(error, std::string("disk vd") + static_cast<char>('a' + i) + ": host window: " + why);
            }
            w.slot = i;
            w.size = (size + 4095) & ~uint64_t{4095};
            w.host = static_cast<uint8_t*>(host);
            w.fd = fd;
            // the devices read it as guest memory (a write is refused)
            const std::string name = std::string("disk vd") + static_cast<char>('a' + i);
            if (!memory_.add_region(w.gpa, w.size, w.host, dev::GuestMemory::Access::ReadOnly, name.c_str())) {
                return fail(error, name + ": the host window overlaps guest memory");
            }
            windows_.push_back(w);
            if (working_set_) working_set_->set_window(i, w.host, w.size);
            log("disk vd%c: host window at 0x%llx, %llu bytes", 'a' + i, static_cast<unsigned long long>(w.gpa),
                static_cast<unsigned long long>(w.size));
        }
        if (d.read_only && working_set_) {
            GranuleTrace& trace = working_set_->add_disk(i, d.path, fd, size);
            backends_.push_back(std::make_unique<TrackingBackend>(std::move(backend), trace, working_set_->recording()));
        } else {
            backends_.push_back(std::move(backend));
        }
    }
    return true;
}

bool Runtime::add_port_endpoint(const std::string& name, std::shared_ptr<PortEndpoint> endpoint, std::string* error)
{
    if (!endpoint) return fail(error, "console port " + name + ": no endpoint");
    if (started_) return fail(error, "console port " + name + ": the runtime has started");
    return consoles_->add_endpoint(name, std::move(endpoint), error);
}

void Runtime::guest_boot_completed()
{
    if (KernelServices* ks = kernel_services()) ks->report("boot completed");
    if (working_set_) working_set_->record(ram_);
}

ranchu::BoardOptions Runtime::board_options()
{
    ranchu::BoardOptions o;
    o.rng = config_.rng;
    o.net = config_.net;
    o.battery = config_.battery;
    o.sync = config_.sync;
    o.pipe = config_.pipe;
    o.address_space = config_.address_space;
    o.rtc = config_.rtc;
    o.vsock = config_.vsock;
    o.vsock_guest_cid = config_.vsock_guest_cid;
    o.vsock_pipe = true;
    o.console = config_.console;
    o.console2 = config_.console2;
    for (auto [specs, ports] : {std::pair{&config_.console_ports, &o.console_ports},
                                std::pair{&config_.console2_ports, &o.console2_ports}}) {
        for (const auto& p : *specs) {
            dev::virtio::ConsolePortConfig c;
            c.id = p.id;
            c.name = p.name;
            c.console = p.console;
            ports->push_back(std::move(c));
        }
    }
    o.touchscreens = config_.touchscreens;
    o.keyboard = config_.keyboard;
    o.sound = sound_.get();
    for (unsigned i = 0; i < kDiskSlots; i++) {
        o.disks[i].backend = backends_[i].get();
        o.disks[i].config.read_only = config_.disks[i].read_only;
    }
    for (const auto& w : windows_) o.disks[w.slot].host_window = ranchu::MemoryRange{w.gpa, w.size};
    o.net_backend = net_.get();
    o.wifi = wifi_.get();
    // /firmware/android/fstab/<partition> nodes, properties in order.
    for (const auto& [key, value] : config_.dt_fstab) {
        const size_t dot = key.find('.');
        const std::string part = key.substr(0, dot);
        const std::string prop = dot == std::string::npos ? std::string() : key.substr(dot + 1);
        ranchu::DtFstabEntry* entry = nullptr;
        for (auto& e : o.dt_fstab) {
            if (e.name == part) entry = &e;
        }
        if (!entry) {
            o.dt_fstab.push_back(ranchu::DtFstabEntry{part, {}});
            entry = &o.dt_fstab.back();
        }
        entry->properties.emplace_back(prop, value);
    }
    o.clock = &clock_;
    o.scheduler = device_loop_.get();
    o.executor = device_loop_.get();
    o.virtio_executor = virtio_loop_.get();
    o.address_space_memory = &device_memory_;
    return o;
}

std::unique_ptr<HostNetBackend> Runtime::make_net_backend(const std::string& name, const HostNetOptions& options,
                                                          std::string* error)
{
    const NetBackendProvider* const* providers = van_runtime_net_backends();
    for (size_t i = 0; providers && providers[i]; i++) {
        if (name == providers[i]->name) return providers[i]->create(*this, options, error);
    }
    fail(error, options.device + ".backend " + name + " is not in this build");
    return nullptr;
}

bool Runtime::build(std::string* error)
{
    // Logging first, so everything after can report.
    if (config_.log.kind == Sink::Kind::Null) {
        log_fd_ = -1;
    } else if (config_.log.kind == Sink::Kind::Stdout) {
        log_fd_ = 1;
    } else if (config_.log.kind == Sink::Kind::File || config_.log.kind == Sink::Kind::Append) {
        log_fd_ = ::open(config_.log.path.c_str(), O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
        if (log_fd_ < 0) return fail(error, "cannot open the log " + config_.log.path);
        log_owned_ = true;
    }
    g_log_runtime = this;
    dev::set_log_sink(device_log_sink);

    if (!ram_.host || ram_.size == 0) return fail(error, "no RAM");
    if (ram_.size > ranchu::kAddressSpaceAreaBase) return fail(error, "RAM reaches the device-memory area");
    if (!memory_.add_region(0, ram_.size, ram_.host, dev::GuestMemory::Access::ReadWrite, "ram")) {
        return fail(error, "cannot register RAM with the device models");
    }

    int p[2];
    if (::pipe(p) != 0) return fail(error, std::string("pipe: ") + std::strerror(errno));
    kick_read_ = p[0];
    kick_write_ = p[1];
    for (int fd : p) {
        ::fcntl(fd, F_SETFL, ::fcntl(fd, F_GETFL) | O_NONBLOCK);
        ::fcntl(fd, F_SETFD, FD_CLOEXEC);
    }
    irqs_.set_kick(&Runtime::kick, this);

    if (config_.address_space && !device_memory_.init(error)) return false;
    if (!open_disks(error)) return false;

    if (!config_.net_backend.empty()) {
        if (!config_.net) return fail(error, "net.backend " + config_.net_backend + " needs the net device");
        net_ = make_net_backend(config_.net_backend, HostNetOptions{"net", 0x0a00020f}, error);
        if (!net_) return false;
    }
    // The Wi-Fi's uplink (its DHCP from 10.0.2.16, as the stock emulator's)
    if (config_.wifi && !config_.wifi_backend.empty()) {
        wifi_net_ = make_net_backend(config_.wifi_backend, HostNetOptions{"wifi", 0x0a000210}, error);
        if (!wifi_net_) return false;
    } else if (!config_.wifi_backend.empty()) {
        log("wifi: the board has no Wi-Fi: wifi.backend %s unused", config_.wifi_backend.c_str());
    }

    virtio_loop_ = std::make_unique<dev::EventLoop>(clock_, "van-virtio", dev::EventLoop::Start::Later);
    device_loop_ = std::make_unique<dev::EventLoop>(clock_, "van-devices", dev::EventLoop::Start::Later);

    // The sound card: virtio-snd on the process's audio rings, paced on
    // its own loop (devices/README.md, Board options).
    if (config_.sound) {
        sound_loop_ = std::make_unique<dev::EventLoop>(clock_, "van-sound", dev::EventLoop::Start::Later);
        sound_backend_ = std::make_unique<audio::HostAudioBackend>(audio::host_audio());
        dev::virtio::VirtioSound::Options so;
        so.clock = &clock_;
        so.scheduler = sound_loop_.get();
        so.backend = sound_backend_.get();
        sound_ = std::make_unique<dev::virtio::VirtioSound>(so);
    }
    if (config_.wifi) {
        // The access point is on with an uplink; without one the radio
        // finds no network
        dev::virtio::VirtioWifi::Config w;
        w.access_point = wifi_net_ != nullptr;
        w.on_station = [this](bool joined, const dev::virtio::MacAddress& s) {
            log("wifi: station %02x:%02x:%02x:%02x:%02x:%02x %s", s[0], s[1], s[2], s[3], s[4], s[5],
                joined ? "joined the access point" : "left the access point");
        };
        wifi_ = std::make_unique<dev::virtio::VirtioWifi>(wifi_net_.get(), device_loop_.get(), std::move(w));
        const dev::virtio::MacAddress& b = wifi_->config().bssid;
        if (wifi_net_) {
            log("wifi: access point \"%s\" on channel %u (BSSID %02x:%02x:%02x:%02x:%02x:%02x), uplink %s",
                wifi_->config().ssid.c_str(), static_cast<unsigned>(wifi_->config().channel), b[0], b[1], b[2], b[3],
                b[4], b[5], config_.wifi_backend.c_str());
        } else {
            log("wifi: the radio finds no network (no wifi.backend: the access point is off)");
        }
    }
    std::string why;
    board_ = ranchu::RanchuBoard::create(memory_, irqs_, board_options(), &why);
    if (!board_) return fail(error, "board: " + why);
    dtb_ = board_->dtb();

    consoles_ = std::make_unique<ConsoleSinks>(config_, [this](const std::string& line) {
        debug("%s", line.c_str());
    });
    if (!consoles_->attach(board_->console(), board_->console2(), error)) return false;
    if (board_->console()) {
        if (config_.console_input) {
            for (const auto& spec : config_.console_ports) {
                if (!spec.console) continue;
                if (auto* port = board_->console()->port(spec.id)) {
                    stdin_pump_ = std::make_unique<StdinPump>(*this, *port);
                }
                break;
            }
        }
    }
    if (!config_.adb_forward.empty()) {
        if (!board_->vsock()) return fail(error, "adb.forward needs vsock");
        adb_ = std::make_unique<AdbForward>(*this, *board_->vsock(), config_.adb_port);
        if (!adb_->listen(config_.adb_forward, error)) return false;
        // One line in this form (the board boot test reads the port).
        log("adb: listening on %s -> guest vsock port %u", adb_->bound().c_str(), config_.adb_port);
    }

    // Extensions the option file enables, from the build's list.
    const Extension* const* list = van_runtime_extensions();
    for (const auto& name : config_.extensions) {
        const Extension* found = nullptr;
        for (size_t i = 0; list && list[i]; i++) {
            if (name == list[i]->name) found = list[i];
        }
        if (!found) return fail(error, "extension " + name + " is not in this build");
        if (found->init && !found->init(*this, error)) return false;
        extensions_.push_back(found);
        log("extension %s", name.c_str());
    }
    log("board: API %d%s%s, %zu-byte device tree, %u MMIO windows%s", config_.api_level,
        config_.profile.empty() ? "" : ", profile ", config_.profile.c_str(), dtb_.size(),
        static_cast<unsigned>(board_->bus().regions().size()), sound_ ? ", virtio-snd" : "");
    return true;
}

std::unique_ptr<Runtime> Runtime::create(Config config, RamInfo ram, UserMode mode, std::string* error)
{
    std::unique_ptr<Runtime> rt(new Runtime(std::move(config), ram, mode));
    if (!rt->build(error)) return nullptr;
    return rt;
}

bool Runtime::start(std::string* error)
{
    if (started_) return true;
    if (stopped_) return fail(error, "the runtime has stopped");
    {
        // The loops' threads inherit the host threads' mask.
        sigset_t all, old;
        host_thread_signal_mask(&all);
        pthread_sigmask(SIG_SETMASK, &all, &old);
        virtio_loop_->start();
        device_loop_->start();
        if (sound_loop_) sound_loop_->start();
        pthread_sigmask(SIG_SETMASK, &old, nullptr);
    }
    if (auto* battery = board_->battery()) {
        dev::goldfish::BatteryState s = battery->state();
        s.capacity_percent = static_cast<uint32_t>(config_.battery_capacity);
        s.ac_online = config_.battery_ac;
        battery->update(s);
    }
    if (adb_ && !adb_->start(error)) return false;
    if (net_ && !net_->start(error)) return false;
    if (wifi_net_ && !wifi_net_->start(error)) return false;
    if (stdin_pump_) stdin_pump_->start();
    if (working_set_) working_set_->start(ram_);
    for (const Extension* ext : extensions_) {
        if (ext->start && !ext->start(*this, error)) return false;
    }
    started_ = true;
    debug("started");
    return true;
}

void Runtime::stop()
{
    if (stopped_) return;
    stopped_ = true;
    // held loops run again: the stop's work (the extensions' offs among
    // it) runs as for a guest that runs
    if (paused_.exchange(false, std::memory_order_acq_rel)) {
        for (auto& h : pause_handlers_) h(false);
        for (auto* loop : {virtio_loop_.get(), device_loop_.get(), sound_loop_.get()})
            if (loop) loop->resume();
    }
    for (auto it = extensions_.rbegin(); it != extensions_.rend(); ++it) {
        if ((*it)->stop) (*it)->stop(*this);
    }
    if (stdin_pump_) stdin_pump_->stop();
    if (adb_) adb_->stop();
    if (net_) net_->stop();
    if (wifi_net_) wifi_net_->stop();
    if (working_set_) working_set_->stop();
    // Host threads have stopped calling the models; now the workers, then
    // the port endpoints (no handler callback follows their stop: the
    // console's queue work runs on the workers), then the board (its
    // transports wait for host calls in flight), then the backends.
    if (virtio_loop_) virtio_loop_->stop();
    if (device_loop_) device_loop_->stop();
    if (sound_loop_) sound_loop_->stop();
    if (consoles_) consoles_->stop_endpoints();
    if (sound_ && started_) {
        // what the sound card moved this run (the loops have stopped)
        for (uint32_t id : {dev::virtio::snd::kStreamOutput, dev::virtio::snd::kStreamInput}) {
            const dev::virtio::VirtioSound::Counts n = sound_->counts(id);
            if (!n.starts) continue;
            log("sound: %s: %llu starts, %llu frames (%llu %s the host, %llu %s), %llu gaps, %llu holds, %llu late "
                "(at most %llu ms)",
                id == dev::virtio::snd::kStreamOutput ? "output" : "input", static_cast<unsigned long long>(n.starts),
                static_cast<unsigned long long>(n.frames), static_cast<unsigned long long>(n.host_frames),
                id == dev::virtio::snd::kStreamOutput ? "to" : "from",
                static_cast<unsigned long long>(id == dev::virtio::snd::kStreamOutput ? n.dropped_frames
                                                                                      : n.silent_frames),
                id == dev::virtio::snd::kStreamOutput ? "dropped" : "silent", static_cast<unsigned long long>(n.gaps),
                static_cast<unsigned long long>(n.holds), static_cast<unsigned long long>(n.late),
                static_cast<unsigned long long>(n.max_late_ns / dev::kNsPerMs));
        }
    }
    adb_.reset();
    board_.reset();
    sound_.reset();  // after its transport, with the board
    sound_backend_.reset();
    if (wifi_ && started_) {
        const dev::virtio::VirtioWifi::Stats s = wifi_->stats();
        log("wifi: %llu frames from the radio (%llu acknowledged), %llu messages to it (%llu dropped), %llu beacons, "
            "%llu frames to the uplink, %llu from it (%llu dropped)",
            static_cast<unsigned long long>(s.tx_frames), static_cast<unsigned long long>(s.tx_acked),
            static_cast<unsigned long long>(s.rx_messages), static_cast<unsigned long long>(s.rx_dropped),
            static_cast<unsigned long long>(s.beacons), static_cast<unsigned long long>(s.to_uplink),
            static_cast<unsigned long long>(s.from_uplink), static_cast<unsigned long long>(s.uplink_dropped));
    }
    wifi_.reset();  // after the board's transport, which unbinds it
    net_.reset();  // after the board, which detaches from it
    wifi_net_.reset();
    for (auto& b : backends_) {
        if (b) b->flush();
    }
    backends_.clear();
    if (consoles_) consoles_->close_all();
    if (started_) log("stopped");
}

}  // namespace van::runtime

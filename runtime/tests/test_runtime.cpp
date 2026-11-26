// SPDX-License-Identifier: GPL-2.0-or-later
//
// The runtime without a kernel: device memory, a board on fake RAM, its
// device tree and MMIO bus, the interrupt kick, and the C ABI the kernel
// calls (driven here the way arch/um's van drivers do).
#include <algorithm>
#include <arpa/inet.h>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>
#include <optional>
#include <netinet/in.h>
#include <poll.h>
#include <sstream>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>

#include "../src/host_io.h"
#include "check.h"
#include "console_guest.h"
#include "fake_guest.h"
#include "van/devices/fdt.h"
#include "van/devices/goldfish/address_space.h"
#include "van/devices/virtio/mmio_transport.h"
#include "van/runtime/runtime.h"
#include "van/um_host.h"

using namespace van::runtime;
namespace dev = van::devices;
namespace ranchu = van::devices::ranchu;

namespace {

constexpr uint64_t kRamSize = 64ull << 20;

struct FakeRam {
    FakeRam()
    {
        p = static_cast<uint8_t*>(::mmap(nullptr, kRamSize, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0));
    }
    ~FakeRam() { ::munmap(p, kRamSize); }
    uint8_t* p;
};

std::string scratch()
{
    const char* s = std::getenv("VAN_TEST_SCRATCH");
    return s ? s : "/tmp";
}

std::string write_file(const std::string& name, const std::string& text)
{
    const std::string path = scratch() + "/" + name;
    const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd >= 0) {
        [[maybe_unused]] ssize_t n = ::write(fd, text.data(), text.size());
        ::close(fd);
    }
    return path;
}

std::string make_disk(const std::string& name, size_t size)
{
    const std::string path = scratch() + "/" + name;
    const int fd = ::open(path.c_str(), O_RDWR | O_CREAT | O_TRUNC, 0644);
    if (fd >= 0) {
        [[maybe_unused]] int r = ::ftruncate(fd, static_cast<off_t>(size));
        ::close(fd);
    }
    return path;
}

bool readable(int fd, int timeout_ms)
{
    pollfd p{fd, POLLIN, 0};
    return ::poll(&p, 1, timeout_ms) == 1 && (p.revents & POLLIN);
}

Config test_config()
{
    Config c;
    c.api_level = 37;
    c.console_ports = stock_console_ports(37);
    c.console_sinks["hvc0"] = Sink{Sink::Kind::Null, {}};
    c.log = Sink{Sink::Kind::Null, {}};
    return c;
}

}  // namespace

TEST(device_memory_blocks)
{
    DeviceMemory m(ranchu::kAddressSpaceAreaBase, dev::goldfish::kAddressSpaceAreaSize);
    std::string err;
    REQUIRE(m.init(&err));
    const uint64_t a = m.alignment();
    CHECK(a >= 4096);
    const uint64_t gen0 = m.generation();
    auto* host = static_cast<uint8_t*>(m.map(4 * a, 2 * a));
    REQUIRE(host);
    CHECK(host == m.arena() + 4 * a);
    CHECK(m.generation() > gen0);  // mapped: a cached fault mapping is stale
    CHECK(!m.map(5 * a, a));            // overlaps
    CHECK(!m.map(1, a));                // unaligned
    CHECK(!m.map(m.area_size(), a));    // outside
    DeviceMemory::Info info;
    REQUIRE(m.lookup(ranchu::kAddressSpaceAreaBase + 5 * a + 12, info));
    CHECK(info.host == host + a);
    CHECK_EQ(info.size, a);
    CHECK(info.prot == (DeviceMemory::kProtRead | DeviceMemory::kProtWrite));
#if defined(__linux__)
    CHECK(info.fd >= 0);
    CHECK_EQ(info.fd_offset, 5 * a);
#endif
    REQUIRE(m.lookup(ranchu::kAddressSpaceAreaBase + 6 * a, info));  // no block: prot 0
    CHECK_EQ(info.prot, 0u);
    CHECK(!m.lookup(ranchu::kAddressSpaceAreaBase - 1, info));
    CHECK(!m.lookup(ranchu::kAddressSpaceAreaBase + m.area_size(), info));
    host[0] = 0x5a;
    const uint64_t gen = m.generation();
    m.unmap(4 * a, 2 * a, host);
    CHECK(m.generation() > gen);
    REQUIRE(m.lookup(ranchu::kAddressSpaceAreaBase + 4 * a, info));
    CHECK_EQ(info.prot, 0u);
    CHECK(info.host == nullptr);
#if defined(__linux__)
    CHECK(info.fd == m.fault_fd());
    CHECK(info.fd >= 0 && info.fd != m.arena_fd());
    CHECK_EQ(info.fd_offset, 4 * a);
#else
    CHECK_EQ(info.fd, -1);
#endif
    auto* again = static_cast<uint8_t*>(m.map(4 * a, a));
    REQUIRE(again == host);
    CHECK_EQ(again[0], uint8_t{0});  // a fresh block reads zero

    // External host memory (a renderer's).
    void* ext = ::mmap(nullptr, a, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    CHECK(!m.add_external(ranchu::kAddressSpaceAreaBase + 4 * a, ext, a, DeviceMemory::kProtRead));
    const uint64_t gen1 = m.generation();
    REQUIRE(m.add_external(ranchu::kAddressSpaceAreaBase + 100 * a, ext, a, DeviceMemory::kProtRead));
    CHECK(m.generation() > gen1);
    REQUIRE(m.lookup(ranchu::kAddressSpaceAreaBase + 100 * a, info));
    CHECK(info.host == ext);
    CHECK_EQ(info.fd, m.fault_fd());  // no file: host processes get SIGBUS
    CHECK(info.prot == DeviceMemory::kProtRead);
    const uint64_t gen2 = m.generation();
    CHECK(m.remove_external(ranchu::kAddressSpaceAreaBase + 100 * a));
    CHECK(m.generation() > gen2);
    ::munmap(ext, a);

    // discard(): part of a block reads as zero again, through every view.
    auto* blk = static_cast<uint8_t*>(m.map(200 * a, 4 * a));
    REQUIRE(blk);
    std::memset(blk, 0x33, 4 * a);
    m.discard(200 * a + 4096, 4096 + 100, blk + 4096);
    CHECK_EQ(blk[4095], uint8_t{0x33});
    CHECK_EQ(blk[4096], uint8_t{0});
    CHECK_EQ(blk[2 * 4096 + 99], uint8_t{0});
    CHECK_EQ(blk[2 * 4096 + 100], uint8_t{0x33});
#if defined(__linux__)
    auto* view = static_cast<uint8_t*>(::mmap(nullptr, 4 * a, PROT_READ, MAP_SHARED, m.arena_fd(),
                                              static_cast<off_t>(200 * a)));
    REQUIRE(view != MAP_FAILED);
    CHECK_EQ(view[4096], uint8_t{0});
    CHECK_EQ(view[4095], uint8_t{0x33});
    ::munmap(view, 4 * a);
#endif
    m.unmap(200 * a, 4 * a, blk);
}

#if defined(__linux__)
// A host process (a ptrace-mode stub) maps a block from the arena file; the
// host takes the block back while that mapping exists and the process
// writes through it. The next block at that offset still reads as zero,
// and the page without a block maps the fault backing, which faults.
TEST(device_memory_host_process_mappings)
{
    DeviceMemory m(ranchu::kAddressSpaceAreaBase, dev::goldfish::kAddressSpaceAreaSize);
    std::string err;
    REQUIRE(m.init(&err));
    const uint64_t a = m.alignment(), off = 16 * a;
    auto* block = static_cast<uint8_t*>(m.map(off, a));
    REQUIRE(block);
    DeviceMemory::Info info;
    REQUIRE(m.lookup(ranchu::kAddressSpaceAreaBase + off, info));
    REQUIRE(info.fd == m.arena_fd());
    auto* stub = static_cast<uint8_t*>(
        ::mmap(nullptr, a, PROT_READ | PROT_WRITE, MAP_SHARED, info.fd, static_cast<off_t>(info.fd_offset)));
    REQUIRE(stub != MAP_FAILED);
    block[0] = 0x11;
    CHECK_EQ(stub[0], uint8_t{0x11});
    m.unmap(off, a, block);
    CHECK_EQ(stub[0], uint8_t{0});  // taken back: zero
    stub[0] = 0xee;                 // a store through the stale mapping
    stub[a - 1] = 0xee;
    auto* again = static_cast<uint8_t*>(m.map(off, a));
    REQUIRE(again == block);
    CHECK_EQ(again[0], uint8_t{0});
    CHECK_EQ(again[a - 1], uint8_t{0});
    ::munmap(stub, a);

    // The fault backing: mapping it works, any access is SIGBUS (in a
    // child, which an alarm bounds; its handler exits with 42, which works
    // under the sanitizers too).
    REQUIRE(m.lookup(ranchu::kAddressSpaceAreaBase + 40 * a, info));
    CHECK_EQ(info.prot, 0u);
    REQUIRE(info.fd == m.fault_fd());
    auto* trap = static_cast<volatile uint8_t*>(
        ::mmap(nullptr, a, PROT_READ | PROT_WRITE, MAP_SHARED, info.fd, static_cast<off_t>(info.fd_offset)));
    REQUIRE(trap != MAP_FAILED);
    for (int write : {0, 1}) {
        const pid_t pid = ::fork();
        REQUIRE(pid >= 0);
        if (pid == 0) {
            ::alarm(10);
            struct sigaction sa {};
            sa.sa_handler = [](int) { ::_exit(42); };
            sigemptyset(&sa.sa_mask);
            ::sigaction(SIGBUS, &sa, nullptr);
            if (write) {
                trap[0] = 1;
            } else {
                [[maybe_unused]] volatile uint8_t v = trap[a / 2];
            }
            ::_exit(0);
        }
        int status = 0;
        REQUIRE(::waitpid(pid, &status, 0) == pid);
        CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 42);
    }
    ::munmap(const_cast<uint8_t*>(trap), a);
    // The file never grows.
    CHECK(::ftruncate(m.fault_fd(), static_cast<off_t>(a)) != 0);
}
#endif

// The kernel's side of the kick (van_intc_kick: drain, then scan and ack
// every pending line) against device threads that raise edge lines all the
// time: a pending unmasked line must always leave the pipe readable. A kick
// lost to the drain shows as a pending line with an empty pipe.
TEST(kick_is_never_lost_to_a_racing_drain)
{
    FakeRam ram;
    std::string err;
    auto rt = Runtime::create(test_config(), RamInfo{ram.p, kRamSize}, UserMode::Engine, &err);
    REQUIRE(rt);
    auto& irqs = rt->irqs();
    constexpr unsigned kFirst = 200, kLines = 6;
    for (unsigned i = 0; i < kLines; i++) {
        irqs.configure(kFirst + i, dev::IrqTrigger::Edge);
        rt->irq_unmask(kFirst + i);
    }
    std::atomic<bool> stop{false};
    std::vector<std::thread> devices;
    for (unsigned i = 0; i < kLines; i++) {
        devices.emplace_back([&, line = kFirst + i] {
            while (!stop.load(std::memory_order_relaxed)) {
                if (!irqs.latched(line)) irqs.pulse(line);
            }
        });
    }
    const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(1500);
    long rounds = 0, handled = 0;
    bool lost = false;
    while (std::chrono::steady_clock::now() < end) {
        if (!readable(rt->irq_fd(), 2000)) {
            lost = true;
            std::fprintf(stderr, "lost kick after %ld rounds: line %d pending, the pipe empty for 2 s\n", rounds,
                         irqs.next_pending(0));
            break;
        }
        rt->irq_drain();
        for (int l = irqs.next_pending(0); l >= 0; l = irqs.next_pending(l + 1)) {
            irqs.ack(static_cast<unsigned>(l));
            handled++;
        }
        rounds++;
    }
    stop = true;
    for (auto& t : devices) t.join();
    CHECK(!lost);
    CHECK(rounds > 100);
    CHECK(handled >= rounds);
}

// adb.forward with port 0: the runtime listens on a free port and names it
// in one log line, which the board boot test reads.
TEST(adb_forward_on_a_free_port_logs_it)
{
    FakeRam ram;
    std::string err;
    const std::string log_path = scratch() + "/van-rt-adb.log";
    ::unlink(log_path.c_str());
    Config c = test_config();
    c.log = Sink{Sink::Kind::File, log_path};
    c.adb_forward = "127.0.0.1:0";
    auto rt = Runtime::create(c, RamInfo{ram.p, kRamSize}, UserMode::Engine, &err);
    if (!rt) std::fprintf(stderr, "%s\n", err.c_str());
    REQUIRE(rt);
    std::ifstream in(log_path);
    std::string line, adb;
    int lines = 0;
    while (std::getline(in, line)) {
        if (line.rfind("van-rt: adb: ", 0) == 0) {
            adb = line;
            lines++;
        }
    }
    CHECK_EQ(lines, 1);
    unsigned port = 0, guest = 0;
    char tail = 0;
    REQUIRE(std::sscanf(adb.c_str(), "van-rt: adb: listening on 127.0.0.1:%u -> guest vsock port %u%c", &port,
                        &guest, &tail) == 2);
    CHECK(port > 0 && port < 65536);
    CHECK_EQ(guest, 5555u);
    // Something listens there.
    const int s = ::socket(AF_INET, SOCK_STREAM, 0);
    REQUIRE(s >= 0);
    sockaddr_in sa{};
    sa.sin_family = AF_INET;
    sa.sin_port = htons(static_cast<uint16_t>(port));
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    CHECK(::connect(s, reinterpret_cast<sockaddr*>(&sa), sizeof(sa)) == 0);
    ::close(s);
    rt->stop();
}

TEST(pause_holds_the_device_loops)
{
    // the guest paused: the virtio queues' loop, the models' and the sound
    // card's run nothing until the resume (no task, no due timer, their
    // runs still), keep what was posted and armed, and a held runtime
    // still stops; the log names the loops held
    FakeRam ram;
    std::string err;
    const std::string log_path = scratch() + "/van-rt-pause.log";
    ::unlink(log_path.c_str());
    Config c = test_config();
    c.sound = true;
    c.log = Sink{Sink::Kind::File, log_path};
    auto rt = Runtime::create(c, RamInfo{ram.p, kRamSize}, UserMode::Engine, &err);
    if (!rt) std::fprintf(stderr, "%s\n", err.c_str());
    REQUIRE(rt);
    REQUIRE(rt->sound_loop());
    std::vector<bool> heard;  // the pause handlers (an extension's): true at a pause, false at its end
    rt->add_pause_handler([&](bool paused) { heard.push_back(paused); });
    rt->pause();  // before start(): nothing to hold
    CHECK(!rt->paused());
    CHECK(heard.empty());
    REQUIRE(rt->start(&err));
    dev::EventLoop* loops[] = {&rt->virtio_loop(), &rt->loop(), rt->sound_loop()};
    std::atomic<int> ran{0}, fired{0};
    for (auto* l : loops) l->post([&] { ran++; });
    for (int i = 0; i < 500 && ran.load() < 3; i++) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    CHECK_EQ(ran.load(), 3);
    rt->pause();
    CHECK(rt->paused());
    const uint64_t runs0 = rt->loop_runs();
    // a task and a timer due in 20 ms on each loop
    for (auto* l : loops) {
        l->post([&] { ran++; });
        l->schedule_at(l->clock().now_ns() + 20'000'000ull, [&] { fired++; });
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    CHECK_EQ(ran.load(), 3);
    CHECK_EQ(fired.load(), 0);
    CHECK_EQ(rt->loop_runs(), runs0);
    CHECK(heard == std::vector<bool>{true});
    rt->resume();
    CHECK(!rt->paused());
    CHECK((heard == std::vector<bool>{true, false}));
    for (int i = 0; i < 500 && (ran.load() < 6 || fired.load() < 3); i++)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    CHECK_EQ(ran.load(), 6);
    CHECK_EQ(fired.load(), 3);
    CHECK(rt->loop_runs() >= runs0 + 6);
    {
        std::ifstream in(log_path);
        std::string line;
        bool named = false;
        while (std::getline(in, line))
            named = named || line.find("runtime: paused: 3 device loops hold (virtio, devices, sound)") !=
                                 std::string::npos;
        CHECK(named);
    }
    // a held runtime stops (its loops run again first)
    rt->pause();
    rt->stop();
    CHECK(!rt->paused());
    CHECK((heard == std::vector<bool>{true, false, true, false}));
    rt->resume();
    CHECK_EQ(heard.size(), 4u);
}

TEST(board_on_fake_ram)
{
    FakeRam ram;
    std::string err;
    Config c = test_config();
    c.disks[0].path = make_disk("vda.img", 1 << 20);
    auto rt = Runtime::create(c, RamInfo{ram.p, kRamSize}, UserMode::Engine, &err);
    if (!rt) std::fprintf(stderr, "%s\n", err.c_str());
    REQUIRE(rt);

    auto fdt = dev::Fdt::parse(rt->dtb(), &err);
    REQUIRE(fdt);
    CHECK(fdt->find("/intc"));
    CHECK(fdt->find("/virtio_mmio@a003600"));
    CHECK(fdt->find("/goldfish_pipe@a060000"));
    CHECK(fdt->find("/goldfish_address_space@a080000"));
    CHECK(fdt->find("/pl031@9010000"));
    CHECK(!fdt->find("/memory"));
    const auto* hw = fdt->find("/firmware/android");
    REQUIRE(hw);
    CHECK(hw->prop("hardware")->string() == std::string("ranchu"));

    // The MMIO bus: virtio magic, version and IDs (rng in a003200, a disk in
    // a003600, an empty stock slot in a000000).
    auto& bus = rt->board().bus();
    auto rng = bus.map(0xa003200, 0x200);
    REQUIRE(rng);
    CHECK_EQ(bus.read(*rng, 0, 4), uint64_t{0x74726976});
    CHECK_EQ(bus.read(*rng, 4, 4), uint64_t{2});
    CHECK_EQ(bus.read(*rng, 8, 4), uint64_t{4});
    auto vda = bus.map(0xa003600, 0x200);
    REQUIRE(vda);
    CHECK_EQ(bus.read(*vda, 8, 4), uint64_t{2});
    auto empty = bus.map(0xa000000, 0x200);
    REQUIRE(empty);
    CHECK_EQ(bus.read(*empty, 8, 4), uint64_t{0});
    CHECK(!bus.map(0xa080000 + 0xff0, 0x20));  // crosses the window end

    // The kick: an unmasked line that becomes pending makes the fd readable,
    // once per batch.
    const unsigned line = ranchu::spi_line(ranchu::kBatterySpi);
    rt->irq_drain();
    CHECK(!readable(rt->irq_fd(), 0));
    rt->irq_unmask(line);
    rt->irqs().set_level(line, true);
    CHECK(readable(rt->irq_fd(), 1000));
    CHECK_EQ(rt->irqs().next_pending(0), static_cast<int>(line));
    rt->irq_drain();
    CHECK(!readable(rt->irq_fd(), 0));
    rt->irqs().mask(line);
    CHECK_EQ(rt->irqs().next_pending(0), -1);
    rt->irq_unmask(line);  // still asserted: kicks again
    CHECK(readable(rt->irq_fd(), 1000));
    rt->irqs().set_level(line, false);
    rt->irq_drain();

    REQUIRE(rt->start(&err));
    rt->stop();
    rt->stop();  // idempotent
}

namespace {

// A port endpoint that records what it is given
class RecordingEndpoint final : public PortEndpoint {
public:
    size_t on_data(dev::virtio::ConsolePort& port, const uint8_t* data, size_t len) override
    {
        (void)port;
        data_.append(reinterpret_cast<const char*>(data), len);
        return len;
    }
    void on_guest_open(dev::virtio::ConsolePort& port, bool open) override
    {
        (void)port;
        opens.push_back(open);
    }
    void attached(dev::virtio::ConsolePort& port) override { this->port = &port; }
    void stop() override
    {
        stops++;
        if (!loop) return;
        // a task posted to the runtime's workers now must not run: they
        // stopped before the endpoints (no callback after stop())
        struct Probe {
            std::mutex mu;
            std::condition_variable cv;
            bool ran = false;
        };
        auto probe = std::make_shared<Probe>();
        loop->post([probe] {
            std::lock_guard lock(probe->mu);
            probe->ran = true;
            probe->cv.notify_all();
        });
        std::unique_lock lock(probe->mu);
        probe->cv.wait_for(lock, std::chrono::milliseconds(500), [&] { return probe->ran; });
        worker_ran_after_stop = probe->ran;
    }
    dev::virtio::ConsolePort* port = nullptr;
    std::string data_;
    std::vector<bool> opens;
    int stops = 0;
    dev::EventLoop* loop = nullptr;  // the runtime's, to check at stop()
    bool worker_ran_after_stop = false;
};

}  // namespace

// The second console and the named ports' host ends on the runtime's
// board: the stock layout with the second console at virtio9, its ports
// attached, the endpoints by name; virtio-snd after the keyboard
TEST(board_second_console_and_port_endpoints)
{
    FakeRam ram;
    std::string err;
    Config c = test_config();
    c.disks[0].path = make_disk("vda.img", 1 << 20);
    c.console2 = true;
    REQUIRE(parse_console_ports("- port:modem", c.console2_ports, &err));
    c.console_sinks["uwb"] = Sink{Sink::Kind::File, scratch() + "/uwb.txt"};
    auto rt = Runtime::create(c, RamInfo{ram.p, kRamSize}, UserMode::Engine, &err);
    if (!rt) std::fprintf(stderr, "%s\n", err.c_str());
    REQUIRE(rt);
    // vsock a004000, console a004200, console2 a004400, touchscreen a004600,
    // keyboard a004800
    auto& bus = rt->board().bus();
    const uint32_t ids[] = {19, 3, 3, 18, 18};
    for (unsigned i = 0; i < 5; i++) {
        const std::optional<uint64_t> id = bus.read_phys(0xa004000 + 0x200 * uint64_t{i} + 8, 4);
        CHECK(id && *id == ids[i]);
    }
    CHECK_EQ(rt->board().virtio_slot_count(), 37u);
    auto fdt = dev::Fdt::parse(rt->dtb(), &err);
    REQUIRE(fdt);
    CHECK(fdt->find("/virtio_mmio@a004800"));
    REQUIRE(rt->board().console2());
    dev::virtio::ConsolePort* modem = rt->board().console2()->find_port("modem");
    REQUIRE(modem && modem->id() == 1);

    auto ep = std::make_shared<RecordingEndpoint>();
    REQUIRE(rt->add_port_endpoint("modem", ep, &err));
    CHECK(ep->port == modem);
    CHECK(!rt->add_port_endpoint("modem", std::make_shared<RecordingEndpoint>(), &err));
    CHECK(err.find("endpoint") != std::string::npos);
    // the option file's sink wins; a name no port has
    CHECK(!rt->add_port_endpoint("uwb", std::make_shared<RecordingEndpoint>(), &err));
    CHECK(err.find("option file") != std::string::npos);
    CHECK(!rt->add_port_endpoint("gnss", std::make_shared<RecordingEndpoint>(), &err));
    CHECK(!rt->add_port_endpoint("", std::make_shared<RecordingEndpoint>(), &err));
    auto bt = std::make_shared<RecordingEndpoint>();
    REQUIRE(rt->add_port_endpoint("bluetooth", bt, &err));
    CHECK(bt->port == rt->board().console()->find_port("bluetooth"));
    bt->loop = &rt->loop();
    REQUIRE(rt->start(&err));
    CHECK(!rt->add_port_endpoint("bluetooth", std::make_shared<RecordingEndpoint>(), &err));
    rt->stop();
    CHECK_EQ(ep->stops, 1);
    CHECK_EQ(bt->stops, 1);
    CHECK(!bt->worker_ran_after_stop);
    rt->stop();
    CHECK_EQ(ep->stops, 1);
    rt.reset();

    // Defaults: no second console, nothing after the keyboard.
    Config d = test_config();
    d.disks[0].path = c.disks[0].path;
    rt = Runtime::create(d, RamInfo{ram.p, kRamSize}, UserMode::Engine, &err);
    REQUIRE(rt);
    CHECK(rt->board().console2() == nullptr);
    CHECK_EQ(rt->board().virtio_slot_count(), 36u);
    rt.reset();
    // the sound card: vsock a004000, console a004200, touchscreen a004400,
    // keyboard a004600, virtio-snd a004800 (virtio11)
    Config s = d;
    s.sound = true;
    rt = Runtime::create(s, RamInfo{ram.p, kRamSize}, UserMode::Engine, &err);
    if (!rt) std::fprintf(stderr, "%s\n", err.c_str());
    REQUIRE(rt);
    CHECK_EQ(rt->board().virtio_slot_count(), 37u);
    const std::optional<uint64_t> sid = rt->board().bus().read_phys(0xa004800 + 8, 4);
    CHECK(sid && *sid == 25);
    fdt = dev::Fdt::parse(rt->dtb(), &err);
    REQUIRE(fdt);
    CHECK(fdt->find("/virtio_mmio@a004800"));
    REQUIRE(rt->start(&err));
    rt->stop();
    rt.reset();
}

// The Wi-Fi radio (the wifi device) after the keyboard: its access point
// off without wifi.backend, a backend the build lacks refused, the option
// unused on a board without the device
TEST(board_wifi_radio)
{
    FakeRam ram;
    std::string err;
    Config c = test_config();
    c.disks[0].path = make_disk("vda.img", 1 << 20);
    c.wifi = true;
    auto rt = Runtime::create(c, RamInfo{ram.p, kRamSize}, UserMode::Engine, &err);
    if (!rt) std::fprintf(stderr, "%s\n", err.c_str());
    REQUIRE(rt);
    // vsock a004000, console a004200, touchscreen a004400, keyboard a004600,
    // wifi a004800
    const std::optional<uint64_t> id = rt->board().bus().read_phys(0xa004800 + 8, 4);
    CHECK(id && *id == 29);
    CHECK_EQ(rt->board().virtio_slot_count(), 37u);
    REQUIRE(rt->wifi());
    CHECK(!rt->wifi()->config().access_point);
    CHECK(rt->wifi()->config().ssid == "AndroidWifi");
    REQUIRE(rt->start(&err));
    rt->stop();
    rt.reset();
    // this test's build links no network backend
    c.wifi_backend = "slirp";
    CHECK(!Runtime::create(c, RamInfo{ram.p, kRamSize}, UserMode::Engine, &err));
    CHECK(err.find("wifi.backend slirp is not in this build") != std::string::npos);
    // no wifi device: no radio, the option unused
    c.wifi = false;
    rt = Runtime::create(c, RamInfo{ram.p, kRamSize}, UserMode::Engine, &err);
    REQUIRE(rt);
    CHECK(rt->wifi() == nullptr);
    CHECK_EQ(rt->board().virtio_slot_count(), 36u);
    rt.reset();
    // with the sound card: virtio-snd a004800, wifi a004a00
    c.wifi = true;
    c.wifi_backend.clear();
    c.sound = true;
    rt = Runtime::create(c, RamInfo{ram.p, kRamSize}, UserMode::Engine, &err);
    if (!rt) std::fprintf(stderr, "%s\n", err.c_str());
    REQUIRE(rt);
    const std::optional<uint64_t> snd = rt->board().bus().read_phys(0xa004800 + 8, 4);
    CHECK(snd && *snd == 25);
    const std::optional<uint64_t> wid = rt->board().bus().read_phys(0xa004a00 + 8, 4);
    CHECK(wid && *wid == 29);
    CHECK_EQ(rt->board().virtio_slot_count(), 38u);
}

// The console ports' host ends driven by a guest (the console on fake
// guest memory, notifications on the caller's thread): the option file's
// sinks, the endpoint for a named port on either console, every other
// port read and discarded
TEST(console_sinks_and_endpoints_with_a_guest)
{
    van_test::FakeGuest guest(8 << 20);
    dev::IrqController irqs;
    dev::virtio::VirtioConsole::Options co1, co2;
    co1.max_ports = 8;
    co2.max_ports = 4;
    Config c;
    REQUIRE(parse_console_ports("hvc hvc hvc:uwb port:bluetooth port:quiet", c.console_ports, nullptr));
    REQUIRE(parse_console_ports("- port:modem", c.console2_ports, nullptr));
    for (const auto& [specs, opts] : {std::pair{&c.console_ports, &co1}, std::pair{&c.console2_ports, &co2}}) {
        for (const auto& p : *specs) {
            opts->ports.push_back(dev::virtio::ConsolePortConfig{p.id, p.name, p.console, true, 0, 0});
        }
    }
    dev::virtio::VirtioConsole con1(co1), con2(co2);
    dev::virtio::VirtioMmioTransport t1(guest.memory, dev::IrqLine(&irqs, 97), &con1);
    dev::virtio::VirtioMmioTransport t2(guest.memory, dev::IrqLine(&irqs, 98), &con2);
    const std::string hvc1 = scratch() + "/sinks-hvc1.txt";
    c.console_sinks["hvc0"] = Sink{Sink::Kind::Null, {}};
    c.console_sinks["hvc1"] = Sink{Sink::Kind::File, hvc1};
    std::vector<std::string> lines;
    ConsoleSinks sinks(c, [&](const std::string& l) { lines.push_back(l); });
    std::string err;
    REQUIRE(sinks.attach(&con1, &con2, &err));
    auto modem = std::make_shared<RecordingEndpoint>();
    auto bt = std::make_shared<RecordingEndpoint>();
    REQUIRE(sinks.add_endpoint("modem", modem, &err));
    REQUIRE(sinks.add_endpoint("bluetooth", bt, &err));
    CHECK(!sinks.add_endpoint("hvc1", std::make_shared<RecordingEndpoint>(), &err));  // not a port name
    CHECK(std::find(lines.begin(), lines.end(), "console port 1 (modem) -> endpoint") != lines.end());
    CHECK(std::find(lines.begin(), lines.end(), "console port 2 (hvc2) -> null") != lines.end());

    van_test::GuestConsole g1(t1, guest, 8), g2(t2, guest, 4);
    REQUIRE(g1.probe() && g2.probe());
    g1.run_control();
    g2.run_control();
    CHECK(g1.hvc == std::vector<uint32_t>({0, 1, 2}));
    CHECK(g2.hvc.empty());
    CHECK(g2.names[1] == "modem");
    g2.open_port(1, true);
    g1.open_port(3, true);
    g1.open_port(4, true);
    CHECK(modem->opens == std::vector<bool>({true}));
    g2.write_port(1, "AT\r");
    g1.write_port(3, std::string("\x01\x03\x0c\x00", 4));
    g1.write_port(1, "logcat line\n");
    // the null sinks take every byte: hvc2 ("uwb", a console port) and a
    // generic port
    g1.write_port(2, std::string(3000, 'u'));
    g1.write_port(4, std::string(3000, 'q'));
    CHECK(modem->data_ == "AT\r");
    CHECK_EQ(bt->data_, std::string("\x01\x03\x0c\x00", 4));
    CHECK_EQ(g2.reclaim(1), 1u);
    CHECK_EQ(g1.reclaim(2), 1u);
    CHECK_EQ(g1.reclaim(4), 1u);
    CHECK_EQ(con1.port(2)->dropped_guest_bytes(), uint64_t{0});
    // the endpoint writes to its port
    CHECK_EQ(modem->port->write("OK\r\n"), 4u);
    CHECK(g2.read_port(1) == "OK\r\n");
    std::ifstream in(hvc1);
    std::string got((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    CHECK(got == "logcat line\n");
    sinks.stop_endpoints();
    CHECK(modem->stops == 1 && bt->stops == 1);
}

TEST(board_rejects_missing_disk)
{
    FakeRam ram;
    std::string err;
    Config c = test_config();
    c.disks[1].path = scratch() + "/does-not-exist.img";
    CHECK(!Runtime::create(c, RamInfo{ram.p, kRamSize}, UserMode::Engine, &err));
    CHECK(err.find("vdb") != std::string::npos);
    Config d = test_config();
    d.extensions = {"no-such-extension"};
    CHECK(!Runtime::create(d, RamInfo{ram.p, kRamSize}, UserMode::Engine, &err));
}

// A read-write disk is the run's alone: an exclusive flock() while the run
// holds it (the lock the images library's grow of a userdata disk takes),
// given back with the run; a read-only disk is not locked
TEST(board_locks_read_write_disks)
{
    FakeRam ram;
    std::string err;
    Config c = test_config();
    c.disks[0].path = make_disk("vda-ro.img", 1 << 20);
    c.disks[0].read_only = true;
    c.disks[2].path = make_disk("vdc-rw.img", 1 << 20);
    const auto try_lock = [](const std::string& path) {
        const int fd = ::open(path.c_str(), O_RDWR | O_CLOEXEC);
        REQUIRE(fd >= 0);
        const bool ok = ::flock(fd, LOCK_EX | LOCK_NB) == 0;
        ::close(fd);
        return ok;
    };
    auto rt = Runtime::create(c, RamInfo{ram.p, kRamSize}, UserMode::Engine, &err);
    if (!rt) std::fprintf(stderr, "%s\n", err.c_str());
    REQUIRE(rt);
    CHECK(!try_lock(c.disks[2].path));
    CHECK(try_lock(c.disks[0].path));
    // a disk another holder locked: the run fails with the disk's slot
    rt.reset();
    CHECK(try_lock(c.disks[2].path));
    const int holder = ::open(c.disks[2].path.c_str(), O_RDWR | O_CLOEXEC);
    REQUIRE(holder >= 0);
    REQUIRE(::flock(holder, LOCK_EX | LOCK_NB) == 0);
    CHECK(!Runtime::create(c, RamInfo{ram.p, kRamSize}, UserMode::Engine, &err));
    CHECK(err.find("vdc") != std::string::npos && err.find("in use") != std::string::npos);
    ::close(holder);
    rt = Runtime::create(c, RamInfo{ram.p, kRamSize}, UserMode::Engine, &err);
    REQUIRE(rt);
    rt.reset();
}

TEST(address_space_block_through_the_bus)
{
    // The guest driver's sequence (GEN_HANDLE, ping to select the host
    // memory allocator, ALLOCATE_BLOCK, allocate ping) puts a block of the
    // device-memory arena at the area offset the driver asked for.
    namespace gf = van::devices::goldfish;
    FakeRam ram;
    std::string err;
    auto rt = Runtime::create(test_config(), RamInfo{ram.p, kRamSize}, UserMode::Engine, &err);
    REQUIRE(rt);
    auto& bus = rt->board().bus();
    auto h = bus.map(ranchu::kAddressSpaceBase, gf::kAddressSpaceWindowSize);
    REQUIRE(h);
    const uint64_t ping_page = 0x100000;  // a guest-physical page of the fake RAM
    bus.write(*h, gf::as_reg::kGuestPageSize, 4, 4096);
    bus.write(*h, gf::as_reg::kPhysStartLow, 4, ranchu::kAddressSpaceAreaBase & 0xffffffff);
    bus.write(*h, gf::as_reg::kPhysStartHigh, 4, ranchu::kAddressSpaceAreaBase >> 32);
    bus.write(*h, gf::as_reg::kCommand, 4, gf::as_cmd::kGenHandle);
    CHECK_EQ(bus.read(*h, gf::as_reg::kStatus, 4), uint64_t{0});
    const uint64_t handle = bus.read(*h, gf::as_reg::kHandle, 4);
    bus.write(*h, gf::as_reg::kPingInfoAddrLow, 4, ping_page);
    bus.write(*h, gf::as_reg::kPingInfoAddrHigh, 4, 0);
    bus.write(*h, gf::as_reg::kCommand, 4, gf::as_cmd::kTellPingInfoAddr);
    CHECK_EQ(bus.read(*h, gf::as_reg::kStatus, 4), uint64_t{0});
    // ping info: offset, size, metadata
    auto put = [&](uint64_t off, uint64_t v) { std::memcpy(ram.p + ping_page + off, &v, 8); };
    auto get = [&](uint64_t off) {
        uint64_t v;
        std::memcpy(&v, ram.p + ping_page + off, 8);
        return v;
    };
    put(16, static_cast<uint64_t>(gf::as_type::kHostMemoryAllocator));
    bus.write(*h, gf::as_reg::kPing, 4, handle);
    CHECK_EQ(get(16), uint64_t{0});
    bus.write(*h, gf::as_reg::kBlockSizeLow, 4, 0x10000);
    bus.write(*h, gf::as_reg::kBlockSizeHigh, 4, 0);
    bus.write(*h, gf::as_reg::kCommand, 4, gf::as_cmd::kAllocateBlock);
    REQUIRE(bus.read(*h, gf::as_reg::kStatus, 4) == 0);
    const uint64_t offset = bus.read(*h, gf::as_reg::kBlockOffsetLow, 4) |
                            bus.read(*h, gf::as_reg::kBlockOffsetHigh, 4) << 32;
    put(0, ranchu::kAddressSpaceAreaBase + offset);
    put(8, 0x10000);
    put(16, gf::hma_cmd::kAllocate);
    bus.write(*h, gf::as_reg::kPing, 4, handle);
    CHECK_EQ(get(16), uint64_t{0});

    struct van_um_host_devmem out {};
    (void)out;
    DeviceMemory::Info info;
    REQUIRE(rt->device_memory().lookup(ranchu::kAddressSpaceAreaBase + offset + 0x1000, info));
    CHECK(info.host == rt->device_memory().arena() + offset + 0x1000);
    CHECK(rt->board().address_space()->host_address(ranchu::kAddressSpaceAreaBase + offset + 0x1234) ==
          static_cast<uint8_t*>(info.host) + 0x234);
    // unallocate
    put(0, ranchu::kAddressSpaceAreaBase + offset);
    put(16, gf::hma_cmd::kUnallocate);
    bus.write(*h, gf::as_reg::kPing, 4, handle);
    CHECK_EQ(get(16), uint64_t{0});
    REQUIRE(rt->device_memory().lookup(ranchu::kAddressSpaceAreaBase + offset, info));
    CHECK_EQ(info.prot, 0u);
}

// The shared-slots sub-device and renderer memory on the runtime's device
// memory: one host page behind the guest's view (lookup, the engine's and
// the stubs' source), the renderer's (host_address) and a host process's
// mapping of the arena file.
TEST(shared_slots_and_renderer_memory_through_the_bus)
{
    namespace gf = van::devices::goldfish;
    FakeRam ram;
    std::string err;
    auto rt = Runtime::create(test_config(), RamInfo{ram.p, kRamSize}, UserMode::Engine, &err);
    REQUIRE(rt);
    auto& bus = rt->board().bus();
    auto* as = rt->board().address_space();
    REQUIRE(as);
    auto h = bus.map(ranchu::kAddressSpaceBase, gf::kAddressSpaceWindowSize);
    REQUIRE(h);
    const uint64_t base = ranchu::kAddressSpaceAreaBase;
    bus.write(*h, gf::as_reg::kGuestPageSize, 4, 4096);
    bus.write(*h, gf::as_reg::kPhysStartLow, 4, base & 0xffffffff);
    bus.write(*h, gf::as_reg::kPhysStartHigh, 4, base >> 32);
    const uint64_t ping_page = 0x100000;
    auto put = [&](uint64_t off, uint64_t v) { std::memcpy(ram.p + ping_page + off, &v, 8); };
    auto get = [&](uint64_t off) {
        uint64_t v;
        std::memcpy(&v, ram.p + ping_page + off, 8);
        return v;
    };
    bus.write(*h, gf::as_reg::kCommand, 4, gf::as_cmd::kGenHandle);
    const uint64_t handle = bus.read(*h, gf::as_reg::kHandle, 4);
    bus.write(*h, gf::as_reg::kPingInfoAddrLow, 4, ping_page);
    bus.write(*h, gf::as_reg::kPingInfoAddrHigh, 4, 0);
    bus.write(*h, gf::as_reg::kCommand, 4, gf::as_cmd::kTellPingInfoAddr);
    auto ping = [&](uint64_t offset, uint64_t size, uint64_t metadata) {
        put(0, base + offset);  // the driver adds the area base
        put(8, size);
        put(16, metadata);
        bus.write(*h, gf::as_reg::kPing, 4, handle);
        return get(16);
    };
    REQUIRE(ping(0, 0, static_cast<uint64_t>(gf::as_type::kSharedSlotsHostMemoryAllocator)) == 0);
    REQUIRE(ping(0, 3 * 4096 + 1, gf::hma_cmd::kAllocate) == 0);
    const uint64_t slot = get(0), slot_size = get(8);
    CHECK_EQ(slot_size, uint64_t{4 * 4096});
    CHECK_EQ(as->shared_block_count(), size_t{1});
    DeviceMemory::Info info;
    REQUIRE(rt->device_memory().lookup(base + slot + 4096, info));
    CHECK(info.host == rt->device_memory().arena() + slot + 4096);
    CHECK(info.prot == (DeviceMemory::kProtRead | DeviceMemory::kProtWrite));
    CHECK(as->host_address(base + slot + 4096 + 12) == static_cast<uint8_t*>(info.host) + 12);
    CHECK(info.size >= gf::kSharedBlockSize - slot - 4096);  // the whole shared block
#if defined(__linux__)
    REQUIRE(info.fd == rt->device_memory().arena_fd());
    auto* stub = static_cast<volatile uint8_t*>(::mmap(nullptr, 4096, PROT_READ | PROT_WRITE, MAP_SHARED,
                                                        info.fd, static_cast<off_t>(info.fd_offset)));
    REQUIRE(stub != MAP_FAILED);
    stub[7] = 0xa5;  // a host process (ptrace-mode stub) writes the slot
    CHECK_EQ(static_cast<uint8_t*>(as->host_address(base + slot + 4096))[7], uint8_t{0xa5});
    static_cast<uint8_t*>(as->host_address(base + slot + 4096))[8] = 0x5a;  // the renderer writes
    CHECK_EQ(stub[8], uint8_t{0x5a});
    // Freed: the slot reads zero in every view.
    REQUIRE(ping(slot, 0, gf::hma_cmd::kUnallocate) == 0);
    CHECK_EQ(stub[7], uint8_t{0});
    ::munmap(const_cast<uint8_t*>(stub), 4096);
#else
    REQUIRE(ping(slot, 0, gf::hma_cmd::kUnallocate) == 0);
#endif
    CHECK_EQ(as->slot_count(), size_t{0});
    CHECK_EQ(as->shared_block_count(), size_t{1});  // one empty block is kept

    // Renderer memory in a range the guest reserved.
    bus.write(*h, gf::as_reg::kBlockSizeLow, 4, 0x10000);
    bus.write(*h, gf::as_reg::kBlockSizeHigh, 4, 0);
    bus.write(*h, gf::as_reg::kCommand, 4, gf::as_cmd::kAllocateBlock);
    REQUIRE(bus.read(*h, gf::as_reg::kStatus, 4) == 0);
    const uint64_t range = bus.read(*h, gf::as_reg::kBlockOffsetLow, 4) |
                           bus.read(*h, gf::as_reg::kBlockOffsetHigh, 4) << 32;
    const uint64_t a = rt->device_memory().alignment();
    void* mem = ::mmap(nullptr, a, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    REQUIRE(mem != MAP_FAILED);
    const uint64_t gen = rt->device_memory().generation();
    REQUIRE(as->map_user_memory(base + range, mem, a));
    CHECK(rt->device_memory().generation() > gen);
    REQUIRE(rt->device_memory().lookup(base + range, info));
    CHECK(info.host == mem);
    CHECK(info.prot == (DeviceMemory::kProtRead | DeviceMemory::kProtWrite));
    CHECK_EQ(info.fd, rt->device_memory().fault_fd());
    CHECK(as->host_address(base + range + 5) == static_cast<uint8_t*>(mem) + 5);
    // The guest frees the range: the renderer's memory is no longer shown.
    bus.write(*h, gf::as_reg::kBlockOffsetLow, 4, range & 0xffffffff);
    bus.write(*h, gf::as_reg::kBlockOffsetHigh, 4, range >> 32);
    bus.write(*h, gf::as_reg::kCommand, 4, gf::as_cmd::kDeallocateBlock);
    REQUIRE(bus.read(*h, gf::as_reg::kStatus, 4) == 0);
    REQUIRE(rt->device_memory().lookup(base + range, info));
    CHECK_EQ(info.prot, 0u);
    CHECK(!as->unmap_user_memory(base + range));
    ::munmap(mem, a);
}

// External memory may be freed once remove_external() returns: it waits for
// an engine run in progress (which may hold the memory in its TLB) to end,
// and the next run sees the new generation.
TEST(external_removal_waits_for_a_run)
{
    DeviceMemory m(ranchu::kAddressSpaceAreaBase, dev::goldfish::kAddressSpaceAreaSize);
    std::string err;
    REQUIRE(m.init(&err));
    const uint64_t a = m.alignment(), gpa = ranchu::kAddressSpaceAreaBase + 8 * a;
    void* ext = ::mmap(nullptr, a, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    REQUIRE(ext != MAP_FAILED);
    REQUIRE(m.add_external(gpa, ext, a, DeviceMemory::kProtRead | DeviceMemory::kProtWrite));
    const uint64_t seen = m.enter_run();
    CHECK_EQ(seen, m.generation());
    std::atomic<bool> removed{false};
    std::thread remover([&] {
        CHECK(m.remove_external(gpa));
        removed.store(true);
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    CHECK(!removed.load());  // the run may still use it
    m.leave_run();
    remover.join();
    CHECK(removed.load());
    CHECK(m.enter_run() > seen);  // the next run drops its TLB
    m.leave_run();
    // Without a run in progress the removal does not wait.
    REQUIRE(m.add_external(gpa, ext, a, DeviceMemory::kProtRead));
    const auto t0 = std::chrono::steady_clock::now();
    CHECK(m.remove_external(gpa));
    CHECK(std::chrono::steady_clock::now() - t0 < DeviceMemory::kRunWait / 2);
    ::munmap(ext, a);
}

// Last: the C ABI owns one runtime per process.
TEST(z_c_abi_as_the_kernel_calls_it)
{
    FakeRam ram;
    char err[256] = {};
    const std::string disk = make_disk("abi-vda.img", 1 << 20);
    const std::string opts = write_file("vanrt.conf", "format = 1\n"
                                                      "api_level = 37\n"
                                                      "disk.vda = " + disk + "\n"
                                                      "console.hvc0 = null\n"
                                                      "log = null\n");
    CHECK_EQ(van_um_host_abi_version(), VAN_UM_HOST_ABI_VERSION);
    struct van_um_host_init_args args {};
    args.abi_version = VAN_UM_HOST_ABI_VERSION + 1;
    args.size = sizeof(args);
    args.options = opts.c_str();
    args.ram_host = ram.p;
    args.ram_size = kRamSize;
    args.page_size = 4096;
    args.mode = VAN_UM_MODE_ENGINE;
    CHECK(van_um_host_init(&args, err, sizeof(err)) != 0);
    CHECK(std::strstr(err, "ABI") != nullptr);
    args.abi_version = VAN_UM_HOST_ABI_VERSION;
    const std::string bad = write_file("bad.conf", "format = 1\nwhat = 1\n");
    args.options = bad.c_str();
    CHECK(van_um_host_init(&args, err, sizeof(err)) != 0);
    args.options = opts.c_str();
    REQUIRE(van_um_host_init(&args, err, sizeof(err)) == 0);
    CHECK(van_um_host_init(&args, err, sizeof(err)) != 0);  // once

    size_t size = 0;
    const void* dtb = van_um_host_dtb(&size);
    REQUIRE(dtb && size > 64);
    CHECK(dev::Fdt::parse(std::span(static_cast<const uint8_t*>(dtb), size)));

    // Regions ascend; every window lies in the device range.
    const uint32_t n = van_um_host_mmio_region_count();
    CHECK(n > 32);
    uint64_t last = 0;
    for (uint32_t i = 0; i < n; i++) {
        struct van_um_host_region r {};
        REQUIRE(van_um_host_mmio_region(i, &r) == 0);
        CHECK(r.base >= last);
        CHECK(r.base >= ranchu::kDeviceWindowStart && r.base + r.size <= ranchu::kDeviceWindowEnd);
        CHECK(r.name && *r.name);
        last = r.base + r.size;
    }
    struct van_um_host_region none {};
    CHECK(van_um_host_mmio_region(n, &none) != 0);

    uint64_t h = 0;
    REQUIRE(van_um_host_mmio_map(0xa003600, 0x200, &h) == 0);
    CHECK_EQ(van_um_host_mmio_read(h, 0, 4), uint64_t{0x74726976});
    CHECK_EQ(van_um_host_mmio_read(h, 0, 3), ~uint64_t{0});  // bad size: all ones
    CHECK(van_um_host_mmio_map(0x9000000, 0x1000, &h) != 0);       // no device there

    // Interrupts: trigger types, mask, kick.
    CHECK_EQ(van_um_host_irq_count(), 256u);
    const uint32_t line = ranchu::spi_line(ranchu::kSyncSpi);
    CHECK(van_um_host_irq_set_trigger(line, VAN_UM_IRQ_LEVEL) == 0);
    CHECK(van_um_host_irq_set_trigger(line, 7) != 0);
    CHECK(van_um_host_irq_set_trigger(4096, VAN_UM_IRQ_EDGE) != 0);
    const int fd = van_um_host_irq_fd();
    REQUIRE(fd >= 0);
    van_um_host_irq_drain();
    CHECK_EQ(van_um_host_irq_next(0), -1);

    // No device memory yet: the area reads as zero, outside it nothing.
    struct van_um_host_devmem dm {};
    REQUIRE(van_um_host_devmem_lookup(ranchu::kAddressSpaceAreaBase, &dm) == 0);
    CHECK_EQ(dm.prot, 0u);
    CHECK(van_um_host_devmem_lookup(ranchu::kAddressSpaceAreaBase - 4096, &dm) != 0);
    CHECK(van_um_host_irq_retrigger(4096) != 0);
    CHECK_EQ(van_um_host_devmem_generation(), uint64_t{0});
    CHECK_EQ(van_um_host_devmem_enter(), uint64_t{0});  // an engine run sees generation 0
    van_um_host_devmem_leave();
#if defined(__linux__)
    int32_t fds[4] = {-1, -1, -1, -1};
    CHECK_EQ(van_um_host_devmem_fds(fds, 4), 2u);  // the arena and the fault backing
    CHECK(fds[0] >= 0 && fds[1] >= 0 && fds[0] != fds[1]);
    CHECK_EQ(van_um_host_devmem_fds(fds, 1), 2u);  // the count, whatever max is
    CHECK_EQ(dm.fd, fds[1]);
    CHECK(dm.host == nullptr);
#endif

    REQUIRE(van_um_host_start(err, sizeof(err)) == 0);
    van_um_host_stop();
    van_um_host_stop();
}

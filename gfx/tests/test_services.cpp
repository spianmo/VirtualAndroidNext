// SPDX-License-Identifier: GPL-2.0-or-later
//
// Unit tests of the renderer-independent services (src/services.h): the
// GLProcessPipe and refcount protocols, the waker's delivery rules (at once
// inside a callback, else on its thread with the pipe lock held, never to a
// closed pipe, bounded stop), and the PNG writer. A fake pipe transport
// records every wake and host close and flags calls made without the pipe
// lock or to a closed pipe.
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <random>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "check.h"
#include "services.h"

using namespace std::chrono_literals;
using van::gfx::CallbackScope;
using van::gfx::PipeHost;
using van::gfx::ServiceContext;
using van::gfx::Waker;

namespace {

// ---- fake transport --------------------------------------------------------------

thread_local int t_lock_depth = 0;

struct FakeHost {
    std::recursive_mutex pipe_lock;
    std::mutex mu;  // guards everything below
    std::condition_variable cv;
    std::map<void*, unsigned> wakes;
    std::map<void*, int> closes;
    std::set<void*> alive;
    std::map<std::string, const AndroidPipeFuncs*> services;
    int violations = 0;
    int deliveries = 0;

    VanGfxPipeHost vtable();
    bool wait_for(void* hw, unsigned flags, std::chrono::milliseconds timeout)
    {
        std::unique_lock lock(mu);
        return cv.wait_for(lock, timeout, [&] { return (wakes[hw] & flags) == flags; });
    }
    unsigned wakes_of(void* hw)
    {
        std::lock_guard lock(mu);
        return wakes[hw];
    }
    int closes_of(void* hw)
    {
        std::lock_guard lock(mu);
        return closes[hw];
    }
    void set_alive(void* hw, bool yes)
    {
        std::lock_guard lock(mu);
        if (yes) {
            alive.insert(hw);
        } else {
            alive.erase(hw);
        }
    }
    int violation_count()
    {
        std::lock_guard lock(mu);
        return violations;
    }
};

FakeHost* g_host = nullptr;

void host_add_type(void* opaque, const char* name, void*, const AndroidPipeFuncs* funcs)
{
    auto* h = static_cast<FakeHost*>(opaque);
    std::lock_guard lock(h->mu);
    h->services[name] = funcs;
}

void host_lock(void* opaque)
{
    static_cast<FakeHost*>(opaque)->pipe_lock.lock();
    t_lock_depth++;
}

void host_unlock(void* opaque)
{
    t_lock_depth--;
    static_cast<FakeHost*>(opaque)->pipe_lock.unlock();
}

void host_record(void* hwpipe, unsigned flags, bool close)
{
    FakeHost* h = g_host;
    {
        std::lock_guard lock(h->mu);
        if (t_lock_depth == 0 || !h->alive.count(hwpipe)) h->violations++;
        h->deliveries++;
        if (close) {
            h->closes[hwpipe]++;
        } else {
            h->wakes[hwpipe] |= flags;
        }
    }
    h->cv.notify_all();
}

void host_wake(void* hwpipe, unsigned flags) { host_record(hwpipe, flags, false); }
void host_close(void* hwpipe) { host_record(hwpipe, 0, true); }

VanGfxPipeHost FakeHost::vtable()
{
    return VanGfxPipeHost{this, host_add_type, host_close, host_wake, host_lock, host_unlock};
}

// The guest side of a transport: every service call runs under the pipe lock.
struct LockGuard {
    explicit LockGuard(FakeHost& h) : h_(h) { host_lock(&h_); }
    ~LockGuard() { host_unlock(&h_); }
    FakeHost& h_;
};

struct FakeHooks final : van::gfx::RendererHooks {
    std::mutex mu;
    std::vector<uint64_t> created, destroyed;
    std::vector<uint32_t> unreferenced;
    void process_created(uint64_t puid) override
    {
        std::lock_guard lock(mu);
        created.push_back(puid);
    }
    void process_destroyed(uint64_t puid) override
    {
        std::lock_guard lock(mu);
        destroyed.push_back(puid);
    }
    void color_buffer_unreferenced(uint32_t handle) override
    {
        std::lock_guard lock(mu);
        unreferenced.push_back(handle);
    }
};

struct Fixture {
    FakeHost host;
    FakeHooks hooks;
    ServiceContext ctx;
    std::unique_ptr<Waker> waker;

    Fixture()
    {
        g_host = &host;
        ctx.host = PipeHost(host.vtable());
        waker = std::make_unique<Waker>(ctx.host);
        waker->start();
        ctx.waker = waker.get();
        ctx.hooks = &hooks;
    }
    ~Fixture() { CHECK(waker->stop(2s)); }
};

void* hw(uintptr_t n) { return reinterpret_cast<void*>(0x1000 + n * 0x10); }

int send_bytes(const AndroidPipeFuncs& f, void* pipe, const void* data, size_t len)
{
    AndroidPipeBuffer b{const_cast<uint8_t*>(static_cast<const uint8_t*>(data)), len};
    return f.sendBuffers(pipe, &b, 1);
}

}  // namespace

// ---- GLProcessPipe ------------------------------------------------------------------

TEST(process_pipe_handshake)
{
    Fixture fx;
    const AndroidPipeFuncs& f = van::gfx::process_pipe_funcs();
    fx.host.set_alive(hw(1), true);
    fx.host.set_alive(hw(2), true);
    LockGuard lock(fx.host);
    void* p = f.init(hw(1), &fx.ctx, nullptr);
    REQUIRE(p);
    CHECK(fx.hooks.created == std::vector<uint64_t>{1});
    CHECK(fx.ctx.process_pipes.load() == 1);

    uint8_t out[16] = {};
    AndroidPipeBuffer rb{out, sizeof(out)};
    CHECK(f.recvBuffers(p, &rb, 1) == PIPE_ERROR_AGAIN);
    CHECK(f.poll(p) == PIPE_POLL_OUT);
    f.wakeOn(p, PIPE_WAKE_READ);
    CHECK(fx.host.wakes_of(hw(1)) == 0);

    const int32_t confirm = 100;
    CHECK(send_bytes(f, p, &confirm, 4) == 4);
    // The pending wakeOn(READ) is answered at once, on this thread.
    CHECK(fx.host.wakes_of(hw(1)) == PIPE_WAKE_READ);
    CHECK(f.poll(p) == (PIPE_POLL_OUT | PIPE_POLL_IN));

    uint8_t a[3], b[8];
    AndroidPipeBuffer bufs[2] = {{a, sizeof(a)}, {b, sizeof(b)}};
    CHECK(f.recvBuffers(p, bufs, 2) == 8);
    uint8_t got[8];
    std::memcpy(got, a, 3);
    std::memcpy(got + 3, b, 5);
    uint64_t puid;
    std::memcpy(&puid, got, 8);
    CHECK(puid == 1);
    CHECK(f.recvBuffers(p, &rb, 1) == PIPE_ERROR_AGAIN);

    void* q = f.init(hw(2), &fx.ctx, nullptr);
    REQUIRE(q);
    CHECK(fx.hooks.created == (std::vector<uint64_t>{1, 2}));
    f.close(p);
    f.close(q);
    CHECK(fx.hooks.destroyed == (std::vector<uint64_t>{1, 2}));
    CHECK(fx.ctx.process_pipes.load() == 0);
    CHECK(fx.host.violation_count() == 0);
}

TEST(process_pipe_split_confirm)
{
    Fixture fx;
    const AndroidPipeFuncs& f = van::gfx::process_pipe_funcs();
    fx.host.set_alive(hw(1), true);
    LockGuard lock(fx.host);
    void* p = f.init(hw(1), &fx.ctx, nullptr);
    REQUIRE(p);
    const uint8_t confirm[4] = {100, 0, 0, 0};
    CHECK(send_bytes(f, p, confirm, 2) == 2);
    CHECK(!(f.poll(p) & PIPE_POLL_IN));
    CHECK(send_bytes(f, p, confirm + 2, 2) == 2);
    CHECK(f.poll(p) & PIPE_POLL_IN);
    f.wakeOn(p, PIPE_WAKE_READ | PIPE_WAKE_WRITE);
    CHECK(fx.host.wakes_of(hw(1)) == (PIPE_WAKE_READ | PIPE_WAKE_WRITE));
    uint64_t puid = 0;
    AndroidPipeBuffer rb{reinterpret_cast<uint8_t*>(&puid), 8};
    CHECK(f.recvBuffers(p, &rb, 1) == 8);
    CHECK(puid == 1);
    f.close(p);
}

// ---- refcount ----------------------------------------------------------------------

TEST(refcount_pipe)
{
    Fixture fx;
    const AndroidPipeFuncs& f = van::gfx::refcount_pipe_funcs();
    for (uintptr_t i = 1; i <= 3; i++) fx.host.set_alive(hw(i), true);
    LockGuard lock(fx.host);
    void* p = f.init(hw(1), &fx.ctx, nullptr);
    void* none = f.init(hw(2), &fx.ctx, nullptr);
    void* zero = f.init(hw(3), &fx.ctx, nullptr);
    REQUIRE(p && none && zero);
    CHECK(fx.ctx.refcount_pipes.load() == 3);
    const uint32_t handle = 0x1234;
    const auto* hb = reinterpret_cast<const uint8_t*>(&handle);
    CHECK(send_bytes(f, p, hb, 1) == 1);
    CHECK(send_bytes(f, p, hb + 1, 3) == 3);
    const uint32_t null_handle = 0;
    CHECK(send_bytes(f, zero, &null_handle, 4) == 4);
    uint8_t out[4];
    AndroidPipeBuffer rb{out, 4};
    CHECK(f.recvBuffers(p, &rb, 1) == PIPE_ERROR_IO);
    CHECK(f.poll(p) == PIPE_POLL_OUT);
    f.wakeOn(p, PIPE_WAKE_WRITE);
    CHECK(fx.host.wakes_of(hw(1)) == PIPE_WAKE_WRITE);
    f.close(p);
    f.close(none);
    f.close(zero);
    CHECK(fx.hooks.unreferenced == std::vector<uint32_t>{0x1234});
    CHECK(fx.ctx.refcount_pipes.load() == 0);
    CHECK(fx.host.violation_count() == 0);
}

TEST(refuses_after_teardown)
{
    Fixture fx;
    fx.ctx.accepting.store(false);
    LockGuard lock(fx.host);
    CHECK(van::gfx::process_pipe_funcs().init(hw(1), &fx.ctx, nullptr) == nullptr);
    CHECK(van::gfx::refcount_pipe_funcs().init(hw(1), &fx.ctx, nullptr) == nullptr);
    CHECK(fx.hooks.created.empty());
}

// ---- waker ---------------------------------------------------------------------------

TEST(waker_deferred_delivery)
{
    Fixture fx;
    fx.host.set_alive(hw(1), true);
    // Not in a callback: queued, delivered by the waker with the lock held.
    fx.waker->wake(hw(1), PIPE_WAKE_READ);
    CHECK(fx.host.wait_for(hw(1), PIPE_WAKE_READ, 2s));
    fx.waker->close_from_host(hw(1));
    for (int i = 0; i < 200 && fx.host.closes_of(hw(1)) == 0; i++) std::this_thread::sleep_for(10ms);
    CHECK(fx.host.closes_of(hw(1)) == 1);
    CHECK(fx.host.violation_count() == 0);
}

TEST(waker_direct_in_callback)
{
    Fixture fx;
    fx.host.set_alive(hw(1), true);
    LockGuard lock(fx.host);
    CallbackScope scope;
    fx.waker->wake(hw(1), PIPE_WAKE_WRITE | PIPE_WAKE_CLOSED);  // CLOSED is not a wake flag
    CHECK(fx.host.wakes_of(hw(1)) == PIPE_WAKE_WRITE);
    fx.waker->close_from_host(hw(1));
    CHECK(fx.host.closes_of(hw(1)) == 1);
    CHECK(fx.waker->pending() == 0);
}

TEST(waker_coalesces_and_forgets)
{
    Fixture fx;
    fx.host.set_alive(hw(1), true);
    fx.host.set_alive(hw(2), true);
    {
        // Holding the pipe lock keeps the waker from delivering.
        LockGuard lock(fx.host);
        fx.waker->wake(hw(1), PIPE_WAKE_READ);
        fx.waker->wake(hw(2), PIPE_WAKE_READ);
        fx.waker->wake(hw(2), PIPE_WAKE_WRITE);
        fx.waker->close_from_host(hw(2));
        CHECK(fx.waker->pending() == 2);
        // hw(1) closes: its close callback forgets it under the lock.
        fx.waker->forget(hw(1));
        fx.host.set_alive(hw(1), false);
        CHECK(fx.waker->pending() == 1);
    }
    CHECK(fx.host.wait_for(hw(2), PIPE_WAKE_READ | PIPE_WAKE_WRITE, 2s));
    for (int i = 0; i < 200 && fx.host.closes_of(hw(2)) == 0; i++) std::this_thread::sleep_for(10ms);
    CHECK(fx.host.closes_of(hw(2)) == 1);
    CHECK(fx.host.wakes_of(hw(1)) == 0);
    CHECK(fx.host.violation_count() == 0);
}

TEST(waker_stop_is_bounded)
{
    // Both kept forever (reachable, for LeakSanitizer): after a failed
    // stop() the detached thread still uses them.
    static FakeHost* const kept_host = new FakeHost;
    FakeHost& host = *kept_host;
    g_host = &host;
    host.set_alive(hw(1), true);
    static Waker* const kept_waker = new Waker(PipeHost(host.vtable()));
    Waker* waker = kept_waker;
    waker->start();
    host_lock(&host);
    std::thread producer([&] { waker->wake(hw(1), PIPE_WAKE_READ); });
    producer.join();
    for (int i = 0; i < 100 && waker->pending() != 0; i++) std::this_thread::sleep_for(1ms);
    // The waker thread now waits for the pipe lock this thread holds.
    const auto t0 = std::chrono::steady_clock::now();
    CHECK(!waker->stop(100ms));
    CHECK(std::chrono::steady_clock::now() - t0 < 2s);
    host_unlock(&host);
    // It gets the lock, sees the stop and delivers nothing.
    std::this_thread::sleep_for(50ms);
    CHECK(host.wakes_of(hw(1)) == 0);
    CHECK(host.violation_count() == 0);
}

TEST(waker_stress_close_races)
{
    // Producers stand in for render threads: they post only while their
    // pipe's channel is open, under that channel's lock; the closer stops
    // the channel (same lock), forgets the pipe and marks it closed, all
    // under the pipe lock, as opengles_close() does.
    Fixture fx;
    constexpr int kPipes = 16;
    struct Channel {
        std::mutex mu;
        bool open = true;
    };
    std::vector<Channel> channels(kPipes);
    for (int i = 0; i < kPipes; i++) fx.host.set_alive(hw(static_cast<uintptr_t>(i)), true);
    std::atomic<bool> done{false};
    std::vector<std::thread> producers;
    for (int t = 0; t < 4; t++) {
        producers.emplace_back([&, t] {
            std::mt19937 rng(static_cast<unsigned>(t));
            while (!done.load()) {
                const int i = static_cast<int>(rng() % kPipes);
                std::lock_guard lock(channels[static_cast<size_t>(i)].mu);
                if (!channels[static_cast<size_t>(i)].open) continue;
                if (rng() % 8 == 0) {
                    fx.waker->close_from_host(hw(static_cast<uintptr_t>(i)));
                } else {
                    fx.waker->wake(hw(static_cast<uintptr_t>(i)), PIPE_WAKE_READ);
                }
            }
        });
    }
    std::mt19937 rng(99);
    const auto end = std::chrono::steady_clock::now() + 500ms;
    int cycles = 0;
    while (std::chrono::steady_clock::now() < end) {
        const int i = static_cast<int>(rng() % kPipes);
        void* p = hw(static_cast<uintptr_t>(i));
        {
            LockGuard lock(fx.host);
            {
                std::lock_guard c(channels[static_cast<size_t>(i)].mu);
                channels[static_cast<size_t>(i)].open = false;
            }
            fx.waker->forget(p);
            fx.host.set_alive(p, false);
        }
        std::this_thread::sleep_for(100us);
        {
            LockGuard lock(fx.host);
            fx.host.set_alive(p, true);
            std::lock_guard c(channels[static_cast<size_t>(i)].mu);
            channels[static_cast<size_t>(i)].open = true;
        }
        cycles++;
    }
    done.store(true);
    for (auto& t : producers) t.join();
    int deliveries;
    {
        std::lock_guard lock(fx.host.mu);
        deliveries = fx.host.deliveries;
    }
    std::printf("waker stress: %d close/open cycles, %d deliveries\n", cycles, deliveries);
    CHECK(cycles > 100);
    CHECK(deliveries > 0);
    CHECK(fx.host.violation_count() == 0);
}

// ---- PNG ----------------------------------------------------------------------------

namespace {

uint32_t be32(const uint8_t* p)
{
    return (uint32_t{p[0]} << 24) | (uint32_t{p[1]} << 16) | (uint32_t{p[2]} << 8) | p[3];
}

uint32_t crc_bitwise(const uint8_t* p, size_t n)
{
    uint32_t c = 0xffffffffu;
    for (size_t i = 0; i < n; i++) {
        c ^= p[i];
        for (int k = 0; k < 8; k++) c = (c >> 1) ^ (0xedb88320u & (0u - (c & 1)));
    }
    return ~c;
}

}  // namespace

TEST(png_writer)
{
    constexpr uint32_t w = 3, h = 2, stride = 16;
    std::vector<uint8_t> img(stride * h, 0xee);  // padding bytes must not appear
    for (uint32_t y = 0; y < h; y++)
        for (uint32_t x = 0; x < w * 4; x++) img[y * stride + x] = static_cast<uint8_t>(y * 40 + x);
    const char* dir = std::getenv("VAN_TEST_SCRATCH");
    const std::string path = std::string(dir ? dir : ".") + "/gfx-test.png";
    REQUIRE(van_gfx_write_png(path.c_str(), img.data(), w, h, stride) == 0);
    CHECK(van_gfx_write_png(path.c_str(), img.data(), w, h, 8) == -1);

    std::ifstream in(path, std::ios::binary);
    std::vector<uint8_t> f((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    REQUIRE(f.size() > 8);
    const uint8_t sig[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n'};
    CHECK(std::memcmp(f.data(), sig, 8) == 0);
    std::map<std::string, std::vector<uint8_t>> chunks;
    for (size_t pos = 8; pos + 12 <= f.size();) {
        const uint32_t len = be32(&f[pos]);
        REQUIRE(pos + 12 + len <= f.size());
        CHECK(crc_bitwise(&f[pos + 4], len + 4) == be32(&f[pos + 8 + len]));
        chunks[std::string(reinterpret_cast<const char*>(&f[pos + 4]), 4)] =
            std::vector<uint8_t>(f.begin() + static_cast<long>(pos + 8),
                                 f.begin() + static_cast<long>(pos + 8 + len));
        pos += 12 + len;
    }
    REQUIRE(chunks.count("IHDR") && chunks.count("IDAT") && chunks.count("IEND"));
    const auto& ihdr = chunks["IHDR"];
    REQUIRE(ihdr.size() == 13);
    CHECK(be32(&ihdr[0]) == w && be32(&ihdr[4]) == h && ihdr[8] == 8 && ihdr[9] == 6);

    // zlib with stored blocks: inflate by hand and check Adler-32.
    const auto& z = chunks["IDAT"];
    REQUIRE(z.size() >= 2 + 5 + 4 && z[0] == 0x78);
    std::vector<uint8_t> raw;
    size_t pos = 2;
    for (bool final = false; !final;) {
        REQUIRE(pos + 5 <= z.size());
        final = z[pos] & 1;
        CHECK((z[pos] >> 1) == 0);
        const uint16_t len = static_cast<uint16_t>(z[pos + 1] | (z[pos + 2] << 8));
        const uint16_t nlen = static_cast<uint16_t>(z[pos + 3] | (z[pos + 4] << 8));
        CHECK(static_cast<uint16_t>(~len) == nlen);
        REQUIRE(pos + 5 + len <= z.size());
        raw.insert(raw.end(), z.begin() + static_cast<long>(pos + 5),
                   z.begin() + static_cast<long>(pos + 5 + len));
        pos += 5 + len;
    }
    uint32_t a = 1, b = 0;
    for (uint8_t byte : raw) {
        a = (a + byte) % 65521;
        b = (b + a) % 65521;
    }
    REQUIRE(pos + 4 == z.size());
    CHECK(be32(&z[pos]) == ((b << 16) | a));
    std::vector<uint8_t> want;
    for (uint32_t y = 0; y < h; y++) {
        want.push_back(0);
        want.insert(want.end(), img.begin() + y * stride, img.begin() + y * stride + w * 4);
    }
    CHECK(raw == want);
}

int main(int argc, char** argv) { return gfx_test::run_all(argc, argv); }

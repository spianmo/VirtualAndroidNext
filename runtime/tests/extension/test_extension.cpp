// SPDX-License-Identifier: GPL-2.0-or-later
//
// The runtime's test extension ("test"): host services the kernel's board
// boot test (kernel/tests/k4/) drives from the guest. Linked whole into a
// test build of the kernel only (kernel/scripts/build.sh
// --test-extension), never into the production runtime.
//
// Console ports "bluetooth" and "modem" (when the board has them): echo
// endpoints, which return every byte the guest writes.
//
// Pipe services (goldfish pipe and vsock port 5000 alike):
//   echo   returns every byte it receives
//   k4ctl  one command line in, one reply line out:
//          input key <code>          press and release a key on the keyboard
//          input touch <x> <y>       touch down and up on touchscreen 1
//          input rumbles             the keyboard's rumbles since the last
//                                    such command ("none", or "play <effect>
//                                    <ms> <strong> <weak>" and "stop
//                                    <effect>" joined by ";")
//          aspace <gpa> <len> <seed> check the guest's pattern in device
//                                    memory, then write the host's
//          aspace-watch <gpa> <token> on a thread: wait (10 s) for the
//                                    64-bit token in the first word of
//                                    device memory at gpa, then store its
//                                    complement in the second (poll with
//                                    "aspace-watch result")
//          aspace-watch result       none, pending, ok, timeout
//          aspace-stats              "slots <n> shared <n>" of the model
//          aspace-renderer map <gpa> <len> <seed>
//                                    host memory of the extension's own
//                                    (as a renderer's), filled, shown at gpa
//          aspace-renderer check <gpa> <len> <seed>
//                                    check the guest's pattern in it
//          aspace-renderer unmap <gpa>  take it back, then free it
//          sync stats                TRIGGER_HOST_WAIT calls seen
//          sync timeline             host-created timeline (async, on the
//                                    extension's own thread; poll with
//                                    "sync result")
//          sync result
//          battery <capacity>        update the battery
// goldfish_sync: a guest TRIGGER_HOST_WAIT is signalled 20 ms later from
// the device loop, as a renderer would once its GL fence completes.
#include <atomic>
#include <chrono>
#include <cinttypes>
#include <map>
#include <memory>
#include <sys/mman.h>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>

#include "van/devices/android_pipe.h"
#include "van/devices/virtio/input.h"
#include "van/runtime/runtime.h"

namespace {

using van::runtime::Runtime;

Runtime* g_rt = nullptr;

struct SyncStats {
    std::mutex mu;
    std::condition_variable cv;
    uint64_t triggers = 0;
    uint64_t glsync = 0;
    uint64_t thread = 0;
    std::string timeline_result = "none";  // none, pending, ok, fail
    bool timeline_wanted = false;
    bool stopping = false;
    // create_timeline() waits for the guest's reply: never on a vCPU nor
    // on the device loop (the model's pacing timer runs there), so here.
    std::thread worker;
};
SyncStats* g_sync = nullptr;

// ---- device memory seen from the host ----

struct Watch {
    std::mutex mu;
    std::string state = "none";  // none, pending, ok, timeout
    std::thread thread;
};
Watch* g_watch = nullptr;

void watch_word(uint64_t* word, uint64_t token)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    const char* result = "timeout";
    while (std::chrono::steady_clock::now() < deadline) {
        if (__atomic_load_n(&word[0], __ATOMIC_ACQUIRE) == token) {
            __atomic_store_n(&word[1], ~token, __ATOMIC_RELEASE);
            result = "ok";
            break;
        }
        std::this_thread::sleep_for(std::chrono::microseconds(200));
    }
    std::lock_guard lock(g_watch->mu);
    g_watch->state = result;
}

// The keyboard's rumbles (its force feedback), for "input rumbles"
struct Rumbles {
    std::mutex mu;
    std::string seen;
};
Rumbles* g_rumbles = nullptr;

// The extension's stand-in for renderer memory: gpa -> its host buffer.
std::map<uint64_t, std::pair<uint8_t*, uint64_t>>* g_renderer = nullptr;

void sync_worker()
{
    std::unique_lock lock(g_sync->mu);
    while (!g_sync->stopping) {
        if (!g_sync->timeline_wanted) {
            g_sync->cv.wait_for(lock, std::chrono::milliseconds(200));
            continue;
        }
        g_sync->timeline_wanted = false;
        lock.unlock();
        auto* sync = g_rt->board().sync();
        const uint64_t tl = sync ? sync->create_timeline() : 0;
        if (tl) sync->destroy_timeline(tl);
        lock.lock();
        g_sync->timeline_result = tl ? "ok" : "fail";
    }
}

// ---- a pipe with an output buffer ----

struct Pipe {
    void* hwpipe = nullptr;
    bool ctl = false;
    std::string in;   // k4ctl: partial command line
    std::string out;  // host -> guest
    int wake = 0;
};

constexpr size_t kMaxBuffered = 256 * 1024;

void wake_read(Pipe* p)
{
    if ((p->wake & PIPE_WAKE_READ) && !p->out.empty()) {
        p->wake &= ~PIPE_WAKE_READ;
        android_pipe_host_signal_wake(p->hwpipe, PIPE_WAKE_READ);
    }
}

bool fill_pattern_check(uint8_t* host, uint64_t len, unsigned seed, uint64_t& bad)
{
    for (uint64_t i = 0; i < len; i++) {
        if (host[i] != static_cast<uint8_t>(seed + i)) {
            bad = i;
            return false;
        }
    }
    for (uint64_t i = 0; i < len; i++) host[i] = static_cast<uint8_t>((seed ^ 0x5a) + i * 3);
    return true;
}

std::string run_command(const std::string& line)
{
    char word[32] = {}, arg[32] = {};
    unsigned long long a = 0, b = 0, c = 0;
    Runtime& rt = *g_rt;
    auto& board = rt.board();
    if (std::sscanf(line.c_str(), "input key %llu", &a) == 1) {
        auto* kbd = board.keyboard();
        if (!kbd) return "no keyboard";
        const uint16_t code = static_cast<uint16_t>(a);
        rt.loop().post([kbd, code] {
            kbd->key(code, true);
            kbd->key(code, false);
        });
        return "ok";
    }
    if (line == "input rumbles") {
        std::lock_guard lock(g_rumbles->mu);
        std::string out = g_rumbles->seen.empty() ? "none" : g_rumbles->seen;
        g_rumbles->seen.clear();
        return out;
    }
    if (std::sscanf(line.c_str(), "input touch %llu %llu", &a, &b) == 2) {
        auto* ts = board.touchscreen(1);
        if (!ts) return "no touchscreen";
        const int32_t x = static_cast<int32_t>(a), y = static_cast<int32_t>(b);
        rt.loop().post([ts, x, y] {
            van::devices::virtio::TouchPoint p;
            p.slot = 0;
            p.down = true;
            p.x = x;
            p.y = y;
            ts->touch(p);
            p.down = false;
            ts->touch(p);
        });
        return "ok";
    }
    if (std::sscanf(line.c_str(), "aspace %llx %llu %llu", &a, &b, &c) == 3) {
        van::runtime::DeviceMemory::Info info;
        if (!rt.device_memory().lookup(a, info) || !info.prot) return "unmapped";
        if (info.size < b) return "short";
        uint64_t bad = 0;
        if (!fill_pattern_check(static_cast<uint8_t*>(info.host), b, static_cast<unsigned>(c), bad)) {
            return "bad " + std::to_string(bad);
        }
        // The model's own view of the block must be the same memory.
        if (auto* as = board.address_space()) {
            if (as->host_address(a) != info.host) return "model mismatch";
        }
        return "ok";
    }
    if (std::sscanf(line.c_str(), "aspace-watch %llx %llx", &a, &b) == 2) {
        // The one host page behind every view: the model's (the renderer's
        // DMA), the device memory the engine and the stubs map.
        van::runtime::DeviceMemory::Info info;
        if (!rt.device_memory().lookup(a, info) || !info.prot || info.size < 16 || a % 8) return "unmapped";
        auto* as = board.address_space();
        if (!as || as->host_address(a) != info.host) return "model mismatch";
        std::lock_guard lock(g_watch->mu);
        if (g_watch->state == "pending") return "busy";
        if (g_watch->thread.joinable()) g_watch->thread.join();
        g_watch->state = "pending";
        auto* word = static_cast<uint64_t*>(info.host);
        const uint64_t token = b;
        g_watch->thread = van::runtime::start_host_thread([word, token] { watch_word(word, token); });
        return "ok";
    }
    if (line == "aspace-watch result") {
        std::lock_guard lock(g_watch->mu);
        return g_watch->state;
    }
    if (line == "aspace-stats") {
        auto* as = board.address_space();
        if (!as) return "no device";
        return "slots " + std::to_string(as->slot_count()) + " shared " + std::to_string(as->shared_block_count());
    }
    if (std::sscanf(line.c_str(), "aspace-renderer map %llx %llu %llu", &a, &b, &c) == 3) {
        auto* as = board.address_space();
        const uint64_t align = rt.device_memory().alignment();
        const uint64_t size = (b + align - 1) / align * align;
        if (!as || !b || g_renderer->count(a)) return "bad";
        void* p = ::mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
        if (p == MAP_FAILED) return "no memory";
        auto* host = static_cast<uint8_t*>(p);
        for (uint64_t i = 0; i < size; i++) host[i] = static_cast<uint8_t>(c + i);
        if (!as->map_user_memory(a, host, size)) {
            ::munmap(p, size);
            return "refused";
        }
        (*g_renderer)[a] = {host, size};
        return "ok";
    }
    if (std::sscanf(line.c_str(), "aspace-renderer check %llx %llu %llu", &a, &b, &c) == 3) {
        auto it = g_renderer->find(a);
        if (it == g_renderer->end() || b > it->second.second) return "unknown";
        van::runtime::DeviceMemory::Info info;
        if (!rt.device_memory().lookup(a, info) || info.host != it->second.first) return "not the buffer";
        for (uint64_t i = 0; i < b; i++) {
            if (it->second.first[i] != static_cast<uint8_t>(c + i * 5)) return "bad " + std::to_string(i);
        }
        return "ok";
    }
    if (std::sscanf(line.c_str(), "aspace-renderer unmap %llx", &a) == 1) {
        auto it = g_renderer->find(a);
        auto* as = board.address_space();
        if (it == g_renderer->end() || !as || !as->unmap_user_memory(a)) return "unknown";
        // The removal waited for any engine run that could still reach it.
        ::munmap(it->second.first, it->second.second);
        g_renderer->erase(it);
        return "ok";
    }
    if (line == "sync stats") {
        std::lock_guard lock(g_sync->mu);
        char reply[96];
        std::snprintf(reply, sizeof(reply), "trigger %" PRIu64 " %" PRIx64 " %" PRIx64, g_sync->triggers,
                      g_sync->glsync, g_sync->thread);
        return reply;
    }
    if (line == "sync timeline") {
        if (!board.sync()) return "no sync";
        std::lock_guard lock(g_sync->mu);
        if (g_sync->timeline_result == "pending") return "busy";
        g_sync->timeline_result = "pending";
        g_sync->timeline_wanted = true;
        g_sync->cv.notify_all();
        return "ok";
    }
    if (line == "sync result") {
        std::lock_guard lock(g_sync->mu);
        return g_sync->timeline_result;
    }
    if (std::sscanf(line.c_str(), "battery %llu", &a) == 1) {
        auto* battery = board.battery();
        if (!battery || a > 100) return "bad";
        auto s = battery->state();
        s.capacity_percent = static_cast<uint32_t>(a);
        battery->update(s);
        return "ok";
    }
    (void)word;
    (void)arg;
    return "unknown";
}

void* pipe_init(void* hwpipe, void* opaque, const char* args)
{
    (void)args;
    auto* p = new Pipe;
    p->hwpipe = hwpipe;
    p->ctl = opaque != nullptr;
    return p;
}

void pipe_close(void* pipe) { delete static_cast<Pipe*>(pipe); }

int pipe_send(void* pipe, const AndroidPipeBuffer* bufs, int count)
{
    auto* p = static_cast<Pipe*>(pipe);
    if (p->out.size() >= kMaxBuffered) return PIPE_ERROR_AGAIN;
    int total = 0;
    for (int i = 0; i < count; i++) {
        const char* d = reinterpret_cast<const char*>(bufs[i].data);
        if (p->ctl) {
            p->in.append(d, bufs[i].size);
        } else {
            p->out.append(d, bufs[i].size);
        }
        total += static_cast<int>(bufs[i].size);
    }
    if (p->ctl) {
        size_t nl;
        while ((nl = p->in.find('\n')) != std::string::npos) {
            const std::string line = p->in.substr(0, nl);
            p->in.erase(0, nl + 1);
            p->out += run_command(line);
            p->out += '\n';
        }
        if (p->in.size() > 4096) return PIPE_ERROR_IO;
    }
    wake_read(p);
    return total;
}

int pipe_recv(void* pipe, AndroidPipeBuffer* bufs, int count)
{
    auto* p = static_cast<Pipe*>(pipe);
    int total = 0;
    for (int i = 0; i < count && !p->out.empty(); i++) {
        const size_t n = std::min(bufs[i].size, p->out.size());
        std::memcpy(bufs[i].data, p->out.data(), n);
        p->out.erase(0, n);
        total += static_cast<int>(n);
    }
    if (total && (p->wake & PIPE_WAKE_WRITE)) {
        p->wake &= ~PIPE_WAKE_WRITE;
        android_pipe_host_signal_wake(p->hwpipe, PIPE_WAKE_WRITE);
    }
    return total ? total : PIPE_ERROR_AGAIN;
}

unsigned pipe_poll(void* pipe)
{
    auto* p = static_cast<Pipe*>(pipe);
    unsigned flags = 0;
    if (!p->out.empty()) flags |= PIPE_POLL_IN;
    if (p->out.size() < kMaxBuffered) flags |= PIPE_POLL_OUT;
    return flags;
}

void pipe_wake_on(void* pipe, int flags)
{
    auto* p = static_cast<Pipe*>(pipe);
    p->wake |= flags;
    wake_read(p);
    if ((flags & PIPE_WAKE_WRITE) && p->out.size() < kMaxBuffered) {
        p->wake &= ~PIPE_WAKE_WRITE;
        android_pipe_host_signal_wake(p->hwpipe, PIPE_WAKE_WRITE);
    }
}

const AndroidPipeFuncs kPipeFuncs = {pipe_init, pipe_close, pipe_send, pipe_recv, pipe_poll, pipe_wake_on,
                                     nullptr, nullptr};

int g_ctl_tag;

// A console port's host end that returns what the guest writes
class EchoEndpoint final : public van::runtime::PortEndpoint {
public:
    size_t on_data(van::devices::virtio::ConsolePort& port, const uint8_t* data, size_t len) override
    {
        return port.write(data, len);  // the rest once the guest has taken it
    }
    void on_writable(van::devices::virtio::ConsolePort& port) override { port.resume_read(); }
};

bool test_init(Runtime& rt, std::string* error)
{
    (void)error;
    g_rt = &rt;
    g_sync = new SyncStats;
    g_watch = new Watch;
    g_renderer = new std::map<uint64_t, std::pair<uint8_t*, uint64_t>>;
    g_rumbles = new Rumbles;
    if (auto* kbd = rt.board().keyboard()) {
        kbd->set_rumble_handler([](const van::devices::virtio::InputRumble& r) {
            char item[96];
            if (r.play)
                std::snprintf(item, sizeof(item), "play %u %d %u %u", r.effect, r.duration_ms, r.strong, r.weak);
            else
                std::snprintf(item, sizeof(item), "stop %u", r.effect);
            std::lock_guard lock(g_rumbles->mu);
            if (!g_rumbles->seen.empty()) g_rumbles->seen += ";";
            g_rumbles->seen += item;
        });
    }
    android_pipe_add_type("echo", nullptr, &kPipeFuncs);
    android_pipe_add_type("k4ctl", &g_ctl_tag, &kPipeFuncs);
    if (auto* sync = rt.board().sync()) {
        sync->register_trigger_wait([sync](uint64_t glsync, uint64_t thread, uint64_t timeline) {
            {
                std::lock_guard lock(g_sync->mu);
                g_sync->triggers++;
                g_sync->glsync = glsync;
                g_sync->thread = thread;
            }
            Runtime* r = g_rt;
            r->loop().schedule_at(r->clock().now_ns() + 20 * van::devices::kNsPerMs,
                                  [sync, timeline] { sync->timeline_inc(timeline, 1); });
        });
    }
    // Echo endpoints on the ports the board suite names (k4test ports);
    // a board without them has none
    std::string ports;
    for (const char* name : {"bluetooth", "modem"}) {
        std::string why;
        if (rt.add_port_endpoint(name, std::make_shared<EchoEndpoint>(), &why)) {
            ports += std::string(" ") + name;
        } else {
            rt.log("test extension: %s", why.c_str());
        }
    }
    rt.log("test extension: pipe services echo, k4ctl; echo ports%s", ports.empty() ? " none" : ports.c_str());
    return true;
}

bool test_start(Runtime& rt, std::string* error)
{
    (void)rt;
    (void)error;
    g_sync->worker = van::runtime::start_host_thread(sync_worker);
    return true;
}

void test_stop(Runtime& rt)
{
    (void)rt;
    if (auto* sync = g_rt ? g_rt->board().sync() : nullptr) sync->register_trigger_wait(nullptr);
    if (g_sync && g_sync->worker.joinable()) {
        {
            std::lock_guard lock(g_sync->mu);
            g_sync->stopping = true;
            g_sync->cv.notify_all();
        }
        // A create_timeline() in flight ends within its reply timeout.
        g_sync->worker.join();
    }
    if (g_watch) {
        std::thread t;
        {
            std::lock_guard lock(g_watch->mu);
            t = std::move(g_watch->thread);
        }
        if (t.joinable()) t.join();  // within its 10 s
    }
}

const van::runtime::Extension kTest = {"test", test_init, test_start, test_stop};
const van::runtime::Extension* const kList[] = {&kTest, nullptr};

}  // namespace

extern "C" const van::runtime::Extension* const* van_runtime_extensions(void) { return kList; }

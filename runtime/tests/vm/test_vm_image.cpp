// SPDX-License-Identifier: GPL-2.0-or-later
//
// runtime-vm-darwin-image-mask, runtime-vm-darwin-image-stuck: the
// in-process guest (van/vm.h) on the stand-in image of runtime-kernel-host
// (tests/kernel_host/), packaged, in a process of its own:
//
//   mask   a run of the image's checks: the state callbacks on the
//          process's first boot thread, BOOTING before the run and STOPPED
//          after it, run with the synchronous fault signals (SIGSEGV,
//          SIGBUS, SIGILL, SIGFPE, SIGTRAP) unblocked
//   stuck  a run of the image's stuck mode on 2 vCPUs, asked to stop: the
//          stop ends 30-34 s after it (FAILED, "did not leave the
//          kernel"); the vCPU that still runs logs every 5 s, and its lines
//          still reach kernel.log after the stop returned and after
//          van_vm_destroy(), and none reaches a file opened after the stop.
//          The carriers still spin: the process ends without its exit
//          handlers.
//   fatal  a run of the image's fatal mode on 2 vCPUs (vCPU 1 panics):
//          FAILED within 10 s with "the kernel panicked: <the message>"
//          as van_vm_info's error, the process alive; then, with the
//          instance's command line changed, van_vm_start() again: the
//          image's checks run, STOPPED with their result (before the
//          run's end a panic ended the process with SIGABRT)
//
//   pause  van_vm_pause() before a start refused (NOT_RUNNING), right
//          after van_vm_start() either paused or LOADING; a run of the
//          image's stop mode on 4 vCPUs (BOOTING: the stand-in reports no
//          boot completion) paused once its guest loop runs: van_vm_info
//          says paused, a second pause answers 0 at once, over 2 s no
//          engine run starts and the process uses at most 200 ms of CPU
//          time; resumed: not paused, one pause of at least 2 s counted,
//          the engine runs again; paused again and stopped: STOPPED within
//          5 s, not paused, and a pause then refused (NOT_RUNNING)
//   pause-stuck  a run of the image's stuck mode on 2 vCPUs: a pause with
//          500 ms fails with VAN_VM_PAUSE_E_TIMEOUT and its reason, nothing
//          paused, the vCPUs running on; the process ends without its exit
//          handlers
//   pause-end  a run of the image's end mode with "reboot" on 2 vCPUs
//          (they leave 1 s after the start with no stop point on the way;
//          each run asks for a reboot): a pause asked once both started
//          fails, when they leave, with VAN_VM_PAUSE_E_LOADING and "the run
//          ends by itself", not paused; every pause asked over the next
//          3 s of reboots is LOADING too, and the guest booted at least 3
//          times; then stopped (STOPPED), and a pause then NOT_RUNNING
//
//   van-runtime-test-vm-image <kernel package> mask|stuck|fatal|pause|pause-stuck|pause-end
//
// The instance and its logs go below VAN_TEST_SCRATCH (else a temporary
// directory).
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>

#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "van/vm.h"

namespace {

using Clock = std::chrono::steady_clock;

const int kFaultSignals[] = {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGTRAP};

struct Event {
    int state;
    int64_t detail;
    bool main_thread;
    std::string blocked;  // the fault signals blocked on the callback's thread
};

struct Events {
    std::mutex mu;
    std::condition_variable cv;
    std::vector<Event> all;
    pthread_t main = pthread_self();
};

Events g_events;

void on_state(void*, int state, int64_t detail)
{
    sigset_t cur;
    sigemptyset(&cur);
    pthread_sigmask(SIG_BLOCK, nullptr, &cur);
    std::string blocked;
    for (int s : kFaultSignals)
        if (sigismember(&cur, s)) blocked += std::string(blocked.empty() ? "" : " ") + strsignal(s);
    std::lock_guard lock(g_events.mu);
    g_events.all.push_back({state, detail, pthread_equal(pthread_self(), g_events.main) != 0, blocked});
    g_events.cv.notify_all();
}

// The first event in that state after index from, up to the deadline
bool wait_state(int state, size_t from, Clock::time_point deadline, Event* out)
{
    std::unique_lock lock(g_events.mu);
    for (;;) {
        for (size_t i = from; i < g_events.all.size(); i++)
            if (g_events.all[i].state == state) {
                *out = g_events.all[i];
                return true;
            }
        if (g_events.cv.wait_until(lock, deadline) == std::cv_status::timeout) return false;
    }
}

std::string scratch_dir(const char* mode)
{
    const char* s = std::getenv("VAN_TEST_SCRATCH");
    std::error_code ec;
    const std::filesystem::path base = s && *s ? std::filesystem::path(s) : std::filesystem::temp_directory_path(ec);
    const std::filesystem::path dir = base / (std::string("van-vm-host-") + mode);
    std::filesystem::remove_all(dir, ec);
    if (!std::filesystem::create_directories(dir / "instance", ec)) {
        std::fprintf(stderr, "FAIL: cannot make %s\n", dir.c_str());
        return "";
    }
    return dir.string();
}

std::string read_file(const std::string& path)
{
    std::ifstream in(path, std::ios::binary);
    std::stringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

size_t count_of(const std::string& text, const char* what)
{
    size_t n = 0;
    for (size_t at = text.find(what); at != std::string::npos; at = text.find(what, at + 1)) n++;
    return n;
}

// Waits up to the deadline for more than `after` lines of the stuck vCPU
// in the log; their count
size_t wait_lines(const std::string& log, size_t after, Clock::time_point deadline)
{
    for (;;) {
        const size_t n = count_of(read_file(log), "van-kernel-test: vCPU 1 still spins");
        if (n > after || Clock::now() >= deadline) return n;
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
}

void write_boot(const std::string& dir, const char* cmdline)
{
    std::ofstream(dir + "/instance/boot.json")
        << "{\"format\": 2, \"ram_mib\": 4, \"kernel_cmdline\": \"" << cmdline << "\"}\n";
}

van_vm* create(const std::string& package, const std::string& dir, const char* cmdline, uint64_t vcpus)
{
    write_boot(dir, cmdline);
    const std::string instance = dir + "/instance", logs = dir + "/logs";
    van_vm_options o{};
    o.size = sizeof(o);
    o.kernel = package.c_str();
    o.instance = instance.c_str();
    o.logs = logs.c_str();
    o.working_set = "none";
    o.vcpus = vcpus;
    van_vm_callbacks cb{};
    cb.size = sizeof(cb);
    cb.state = on_state;
    van_vm* vm = nullptr;
    char error[512] = {};
    if (van_vm_create(&o, &cb, &vm, error, sizeof(error)) != 0) {
        std::fprintf(stderr, "FAIL: van_vm_create: %s\n", error);
        return nullptr;
    }
    if (van_vm_start(vm, error, sizeof(error)) != 0) {
        std::fprintf(stderr, "FAIL: van_vm_start: %s\n", error);
        return nullptr;
    }
    return vm;
}

int mask_test(const std::string& package)
{
    const std::string dir = scratch_dir("mask");
    if (dir.empty()) return 1;
    van_vm* vm = create(package, dir, "", 1);
    if (!vm) return 1;
    const auto deadline = Clock::now() + std::chrono::seconds(60);
    Event booting{}, stopped{};
    int rc = 0;
    if (!wait_state(VAN_VM_BOOTING, 0, deadline, &booting) || !wait_state(VAN_VM_STOPPED, 0, deadline, &stopped)) {
        std::fprintf(stderr, "FAIL: no BOOTING and STOPPED within 60 s\n");
        return 1;
    }
    for (const Event* e : {&booting, &stopped}) {
        std::fprintf(stderr, "state %d (%lld) on %s: fault signals blocked: %s\n", e->state,
                     static_cast<long long>(e->detail), e->main_thread ? "the main thread" : "the boot thread",
                     e->blocked.empty() ? "none" : e->blocked.c_str());
        if (e->main_thread) {
            std::fprintf(stderr, "FAIL: the state callback did not run on the boot thread\n");
            rc = 1;
        } else if (!e->blocked.empty()) {
            std::fprintf(stderr, "FAIL: the first boot thread's state callback runs with fault signals blocked\n");
            rc = 1;
        }
    }
    if (stopped.detail < 0) {
        std::fprintf(stderr, "FAIL: the run did not halt (%lld)\n", static_cast<long long>(stopped.detail));
        rc = 1;
    }
    van_vm_destroy(vm);
    if (!rc) std::fprintf(stderr, "ok\n");
    return rc;
}

[[noreturn]] void stuck_test(const std::string& package)
{
    const std::string dir = scratch_dir("stuck");
    if (dir.empty()) _exit(1);
    const std::string log = dir + "/logs/kernel.log";
    van_vm* vm = create(package, dir, "stuck", 2);
    if (!vm) _exit(1);
    int rc = 0;
    // both vCPUs spinning, then the stop
    van_vm_info info{};
    info.size = sizeof(info);
    for (int i = 0; i < 10000; i++) {
        if (van_vm_get_info(vm, &info) == 0 && info.vcpus_started == 2) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    if (info.vcpus_started != 2) {
        std::fprintf(stderr, "FAIL: the run did not start 2 vCPUs (%u)\n", info.vcpus_started);
        _exit(1);
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    const auto asked = Clock::now();
    const int stop_rc = van_vm_stop(vm, 40000);
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - asked).count();
    info = van_vm_info{};
    info.size = sizeof(info);
    van_vm_get_info(vm, &info);
    std::fprintf(stderr, "stuck: stop %d after %lld ms, state %d (%s)\n", stop_rc, static_cast<long long>(ms),
                 info.state, info.error);
    if (stop_rc != 0 || info.state != VAN_VM_FAILED || !std::strstr(info.error, "did not leave the kernel")) {
        std::fprintf(stderr, "FAIL: the stop did not end the guest with the vCPUs that did not leave\n");
        _exit(1);
    }
    if (ms < 30000 || ms > 34000) {
        std::fprintf(stderr, "FAIL: the stop did not give up 30 s after the request\n");
        rc = 1;
    }
    // the vCPU that still runs logs on: its lines reach kernel.log, now and
    // after van_vm_destroy(), never a file opened since
    const size_t at_stop = wait_lines(log, 0, Clock::now());
    const size_t after_stop = wait_lines(log, at_stop, Clock::now() + std::chrono::seconds(12));
    std::fprintf(stderr, "stuck: the vCPU's lines in kernel.log: %zu at the stop's return, %zu 12 s later at most\n",
                 at_stop, after_stop);
    if (after_stop <= at_stop) {
        std::fprintf(stderr, "FAIL: the kernel's log was closed under the vCPU that still runs\n");
        rc = 1;
    }
    const std::string other = dir + "/other.log";
    const int fd = ::open(other.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    van_vm_destroy(vm);
    const size_t after_destroy = wait_lines(log, after_stop, Clock::now() + std::chrono::seconds(12));
    std::fprintf(stderr, "stuck: %zu after van_vm_destroy()\n", after_destroy);
    if (after_destroy <= after_stop) {
        std::fprintf(stderr, "FAIL: no line of the vCPU in kernel.log after van_vm_destroy()\n");
        rc = 1;
    }
    struct stat st{};
    if (fd < 0 || fstat(fd, &st) != 0 || st.st_size != 0) {
        std::fprintf(stderr, "FAIL: a file opened after the stop got %lld bytes\n", static_cast<long long>(st.st_size));
        rc = 1;
    }
    if (!rc) std::fprintf(stderr, "ok\n");
    std::fflush(stderr);
    _exit(rc);
}

uint64_t cpu_ms()
{
    rusage ru{};
    getrusage(RUSAGE_SELF, &ru);
    return static_cast<uint64_t>(ru.ru_utime.tv_sec + ru.ru_stime.tv_sec) * 1000ull +
           static_cast<uint64_t>(ru.ru_utime.tv_usec + ru.ru_stime.tv_usec) / 1000ull;
}

van_vm_info vm_info(van_vm* vm)
{
    van_vm_info info{};
    info.size = sizeof(info);
    van_vm_get_info(vm, &info);
    return info;
}

int pause_test(const std::string& package)
{
    const std::string dir = scratch_dir("pause");
    if (dir.empty()) return 1;
    write_boot(dir, "stop");
    const std::string instance = dir + "/instance", logs = dir + "/logs";
    van_vm_options o{};
    o.size = sizeof(o);
    o.kernel = package.c_str();
    o.instance = instance.c_str();
    o.logs = logs.c_str();
    o.working_set = "none";
    o.vcpus = 4;
    o.ram_mib = 64;
    van_vm_callbacks cb{};
    cb.size = sizeof(cb);
    cb.state = on_state;
    van_vm* vm = nullptr;
    char error[512] = {};
    if (van_vm_create(&o, &cb, &vm, error, sizeof(error)) != 0) {
        std::fprintf(stderr, "FAIL: van_vm_create: %s\n", error);
        return 1;
    }
    int p = van_vm_pause(vm, 1000, error, sizeof(error));
    std::fprintf(stderr, "pause before a start: %d (%s)\n", p, error);
    if (p != VAN_VM_PAUSE_E_NOT_RUNNING || van_vm_resume(vm) != 0 || van_vm_pause(nullptr, 0, nullptr, 0) != -1) {
        std::fprintf(stderr, "FAIL: a pause without a run was not refused as NOT_RUNNING\n");
        return 1;
    }
    if (van_vm_start(vm, error, sizeof(error)) != 0) {
        std::fprintf(stderr, "FAIL: van_vm_start: %s\n", error);
        return 1;
    }
    // right after the start: the kernel is loaded (LOADING) or already runs
    error[0] = 0;
    p = van_vm_pause(vm, 5000, error, sizeof(error));
    std::fprintf(stderr, "pause right after the start: %d (%s)\n", p, error);
    if (p != 0 && p != VAN_VM_PAUSE_E_LOADING) {
        std::fprintf(stderr, "FAIL: a pause during the start neither held nor said LOADING\n");
        return 1;
    }
    van_vm_resume(vm);
    for (int i = 0; i < 5000 && vm_info(vm).engine_runs < 1000; i++)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    van_vm_info info = vm_info(vm);
    if (info.engine_runs < 1000 || info.vcpus_started != 4 || info.state != VAN_VM_BOOTING) {
        std::fprintf(stderr, "FAIL: no guest loop on 4 vCPUs (state %d, %u vCPUs, %llu engine runs)\n", info.state,
                     info.vcpus_started, static_cast<unsigned long long>(info.engine_runs));
        return 1;
    }
    const uint32_t pauses_before = info.pauses;
    auto t0 = Clock::now();
    p = van_vm_pause(vm, 5000, error, sizeof(error));
    const auto held_ms = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t0).count();
    info = vm_info(vm);
    if (p != 0 || info.paused != 1 || info.state != VAN_VM_BOOTING) {
        std::fprintf(stderr, "FAIL: the pause did not hold (%d, %s; paused %u, state %d)\n", p, error, info.paused,
                     info.state);
        return 1;
    }
    t0 = Clock::now();
    if (van_vm_pause(vm, 5000, error, sizeof(error)) != 0 || Clock::now() - t0 > std::chrono::milliseconds(50)) {
        std::fprintf(stderr, "FAIL: a second pause did not answer 0 at once\n");
        return 1;
    }
    const uint64_t runs0 = info.engine_runs, cpu0 = cpu_ms();
    std::this_thread::sleep_for(std::chrono::seconds(2));
    const uint64_t paused_cpu = cpu_ms() - cpu0, runs1 = vm_info(vm).engine_runs;
    if (van_vm_resume(vm) != 0) {
        std::fprintf(stderr, "FAIL: the resume\n");
        return 1;
    }
    info = vm_info(vm);
    const uint64_t cpu1 = cpu_ms();
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    const uint64_t running_cpu = cpu_ms() - cpu1, runs2 = vm_info(vm).engine_runs;
    std::fprintf(stderr,
                 "pause: held in %lld ms; 2 s paused: %llu ms of CPU time, engine runs %llu -> %llu; resumed: "
                 "paused %u, pauses %u, paused %llu ms; 500 ms: %llu ms of CPU time, engine runs %llu\n",
                 static_cast<long long>(held_ms), static_cast<unsigned long long>(paused_cpu),
                 static_cast<unsigned long long>(runs0), static_cast<unsigned long long>(runs1), info.paused,
                 info.pauses, static_cast<unsigned long long>(info.paused_ms),
                 static_cast<unsigned long long>(running_cpu), static_cast<unsigned long long>(runs2));
    if (runs1 != runs0 || paused_cpu > 200) {
        std::fprintf(stderr, "FAIL: the guest ran while paused\n");
        return 1;
    }
    if (info.paused != 0 || info.pauses != pauses_before + 1 || info.paused_ms < 2000) {
        std::fprintf(stderr, "FAIL: the pause was not counted\n");
        return 1;
    }
    if (runs2 <= runs1 || running_cpu < 100) {
        std::fprintf(stderr, "FAIL: the guest did not run again\n");
        return 1;
    }
    // a stop while paused
    size_t from = 0;
    {
        std::lock_guard lock(g_events.mu);
        from = g_events.all.size();
    }
    if (van_vm_pause(vm, 5000, error, sizeof(error)) != 0) {
        std::fprintf(stderr, "FAIL: the last pause: %s\n", error);
        return 1;
    }
    t0 = Clock::now();
    const int stop_rc = van_vm_stop(vm, 5000);
    const auto stop_ms = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t0).count();
    Event stopped{};
    const bool got_stopped = wait_state(VAN_VM_STOPPED, from, Clock::now() + std::chrono::seconds(1), &stopped);
    info = vm_info(vm);
    p = van_vm_pause(vm, 1000, error, sizeof(error));
    std::fprintf(stderr, "pause: stop while paused: %d in %lld ms, STOPPED %s (%lld), paused %u; pause then %d (%s)\n",
                 stop_rc, static_cast<long long>(stop_ms), got_stopped ? "yes" : "no",
                 static_cast<long long>(stopped.detail), info.paused, p, error);
    if (stop_rc != 0 || !got_stopped || stopped.detail != 257 || info.paused != 0) {
        std::fprintf(stderr, "FAIL: the stop while paused did not end the run\n");
        return 1;
    }
    if (p != VAN_VM_PAUSE_E_NOT_RUNNING) {
        std::fprintf(stderr, "FAIL: a pause after the stop was not refused as NOT_RUNNING\n");
        return 1;
    }
    van_vm_destroy(vm);
    std::fprintf(stderr, "ok\n");
    return 0;
}

[[noreturn]] void pause_stuck_test(const std::string& package)
{
    const std::string dir = scratch_dir("pause-stuck");
    if (dir.empty()) _exit(1);
    van_vm* vm = create(package, dir, "stuck", 2);
    if (!vm) _exit(1);
    for (int i = 0; i < 10000 && vm_info(vm).vcpus_started != 2; i++)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    char error[512] = {};
    const auto t0 = Clock::now();
    const int p = van_vm_pause(vm, 500, error, sizeof(error));
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t0).count();
    const uint64_t cpu0 = cpu_ms();
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    const uint64_t cpu = cpu_ms() - cpu0;
    const van_vm_info info = vm_info(vm);
    std::fprintf(stderr, "pause-stuck: %d after %lld ms (%s); paused %u; %llu ms of CPU time in 500 ms\n", p,
                 static_cast<long long>(ms), error, info.paused, static_cast<unsigned long long>(cpu));
    int rc = 0;
    if (p != VAN_VM_PAUSE_E_TIMEOUT || !std::strstr(error, "vCPUs parked at once within 500 ms") || ms > 1500) {
        std::fprintf(stderr, "FAIL: the pause did not fail at its timeout with the reason\n");
        rc = 1;
    } else if (info.paused != 0 || info.state != VAN_VM_BOOTING || cpu < 300) {
        std::fprintf(stderr, "FAIL: the guest does not run on after the failed pause\n");
        rc = 1;
    }
    if (!rc) std::fprintf(stderr, "ok\n");
    std::fflush(stderr);
    _exit(rc);
}

// A pause while the run ends by itself (the image's end mode: its vCPUs
// leave 1 s after the start with no stop point on the way, and the run
// asks for a reboot): LOADING with the kernel's reason, as are the asks
// over the reboots that follow; then a stop, after which a pause is
// NOT_RUNNING
int pause_end_test(const std::string& package)
{
    const std::string dir = scratch_dir("pause-end");
    if (dir.empty()) return 1;
    van_vm* vm = create(package, dir, "end reboot", 2);
    if (!vm) return 1;
    for (int i = 0; i < 10000 && vm_info(vm).vcpus_started != 2; i++)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    char error[512] = {};
    auto t0 = Clock::now();
    int p = van_vm_pause(vm, 5000, error, sizeof(error));
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t0).count();
    van_vm_info info = vm_info(vm);
    std::fprintf(stderr, "pause-end: %d after %lld ms (%s); paused %u, boots %u\n", p, static_cast<long long>(ms),
                 error, info.paused, info.boots);
    if (p != VAN_VM_PAUSE_E_LOADING || !std::strstr(error, "the run ends by itself") || ms > 3000 || info.paused) {
        std::fprintf(stderr, "FAIL: a pause during the run's own end was not LOADING with the kernel's reason\n");
        return 1;
    }
    // over the reboots: LOADING each time (a run's own end, between two
    // runs, the kernel being loaded)
    int asks = 0, ends = 0;
    t0 = Clock::now();
    while (Clock::now() - t0 < std::chrono::seconds(3)) {
        error[0] = 0;
        p = van_vm_pause(vm, 2000, error, sizeof(error));
        if (p != VAN_VM_PAUSE_E_LOADING) {
            std::fprintf(stderr, "FAIL: a pause during the reboots answered %d (%s)\n", p, error);
            van_vm_resume(vm);
            return 1;
        }
        asks++;
        if (std::strstr(error, "the run ends by itself")) ends++;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    info = vm_info(vm);
    std::fprintf(stderr, "pause-end: %d asks over 3 s of reboots all LOADING (%d at a run's own end); boots %u\n",
                 asks, ends, info.boots);
    if (info.boots < 3 || info.paused) {
        std::fprintf(stderr, "FAIL: the guest did not reboot meanwhile\n");
        return 1;
    }
    const int stop_rc = van_vm_stop(vm, 10000);
    info = vm_info(vm);
    p = van_vm_pause(vm, 1000, error, sizeof(error));
    std::fprintf(stderr, "pause-end: stop %d, state %d; pause then %d (%s)\n", stop_rc, info.state, p, error);
    if (stop_rc != 0 || info.state != VAN_VM_STOPPED || p != VAN_VM_PAUSE_E_NOT_RUNNING) {
        std::fprintf(stderr, "FAIL: the stop did not end the guest, or a pause after it was not NOT_RUNNING\n");
        return 1;
    }
    van_vm_destroy(vm);
    std::fprintf(stderr, "ok\n");
    return 0;
}

int fatal_test(const std::string& package)
{
    const std::string dir = scratch_dir("fatal");
    if (dir.empty()) return 1;
    van_vm* vm = create(package, dir, "fatal", 2);
    if (!vm) return 1;
    Event failed{};
    if (!wait_state(VAN_VM_FAILED, 0, Clock::now() + std::chrono::seconds(10), &failed)) {
        std::fprintf(stderr, "FAIL: the panic did not fail the run within 10 s\n");
        return 1;
    }
    van_vm_info info{};
    info.size = sizeof(info);
    van_vm_get_info(vm, &info);
    std::fprintf(stderr, "fatal: state %d, exit status %lld, error \"%s\"\n", info.state,
                 static_cast<long long>(info.exit_status), info.error);
    const char* want = "the kernel panicked: van-kernel-test: the stand-in panics on vCPU 1";
    if (info.state != VAN_VM_FAILED || info.exit_status != -1 || std::strcmp(info.error, want) != 0) {
        std::fprintf(stderr, "FAIL: the guest did not fail with the panic's message (%s)\n", want);
        return 1;
    }
    const std::string log = read_file(dir + "/logs/kernel.log");
    if (log.find("Kernel panic - not syncing: van-kernel-test: the stand-in panics on vCPU 1") == std::string::npos) {
        std::fprintf(stderr, "FAIL: no panic line in kernel.log\n");
        return 1;
    }
    // the same guest again, now with the image's checks
    write_boot(dir, "");
    size_t from = 0;
    {
        std::lock_guard lock(g_events.mu);
        from = g_events.all.size();
    }
    char error[512] = {};
    if (van_vm_start(vm, error, sizeof(error)) != 0) {
        std::fprintf(stderr, "FAIL: van_vm_start after the panic: %s\n", error);
        return 1;
    }
    Event stopped{};
    if (!wait_state(VAN_VM_STOPPED, from, Clock::now() + std::chrono::seconds(60), &stopped)) {
        std::fprintf(stderr, "FAIL: no STOPPED of the run after the panic within 60 s\n");
        return 1;
    }
    std::fprintf(stderr, "fatal: the next start ran the image's checks: 0x%llx\n",
                 static_cast<unsigned long long>(stopped.detail));
    if (stopped.detail <= 0) {
        std::fprintf(stderr, "FAIL: the run after the panic did not halt with the checks\n");
        return 1;
    }
    van_vm_destroy(vm);
    std::fprintf(stderr, "ok\n");
    return 0;
}

}  // namespace

int main(int argc, char** argv)
{
    if (argc != 3 || (std::strcmp(argv[2], "mask") != 0 && std::strcmp(argv[2], "stuck") != 0 &&
                      std::strcmp(argv[2], "fatal") != 0 && std::strcmp(argv[2], "pause") != 0 &&
                      std::strcmp(argv[2], "pause-stuck") != 0 && std::strcmp(argv[2], "pause-end") != 0)) {
        std::fprintf(stderr,
                     "usage: van-runtime-test-vm-image <kernel package> mask|stuck|fatal|pause|pause-stuck|pause-end\n");
        return 2;
    }
    if (std::strcmp(argv[2], "stuck") == 0) stuck_test(argv[1]);
    if (std::strcmp(argv[2], "pause") == 0) return pause_test(argv[1]);
    if (std::strcmp(argv[2], "pause-stuck") == 0) pause_stuck_test(argv[1]);
    if (std::strcmp(argv[2], "pause-end") == 0) return pause_end_test(argv[1]);
    if (std::strcmp(argv[2], "fatal") == 0) return fatal_test(argv[1]);
    return mask_test(argv[1]);
}

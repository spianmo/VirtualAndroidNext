// SPDX-License-Identifier: GPL-2.0-or-later
//
// The in-process guest's native-code pipeline (native_code.h).
#include "native_code.h"

#include <fcntl.h>
#include <pthread.h>
#include <sys/resource.h>
#include <unistd.h>
#ifdef __APPLE__
#include <sys/qos.h>
#endif
#ifdef __linux__
#include <sys/syscall.h>
#endif

#include <algorithm>
#include <chrono>
#include <cinttypes>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <fstream>
#include <unordered_set>

#include "json.h"
#include "van/codegen.h"

namespace van::runtime::native {

namespace {

constexpr uint64_t kPage = 4096;
constexpr size_t kExaminePerRound = 512;
constexpr uint32_t kDecayRounds = 1200;      // 5 min at 250 ms
constexpr size_t kRateRounds = 40;           // 10 s at 250 ms
constexpr uint64_t kDiskRetryMs = 10 * 60 * 1000;

int64_t now_s() { return static_cast<int64_t>(std::time(nullptr)); }

uint64_t now_ms()
{
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
            .count());
}

std::string mib(uint64_t bytes)
{
    char b[32];
    std::snprintf(b, sizeof(b), "%.1f MiB", double(bytes) / double(1 << 20));
    return b;
}

std::string printable(std::string s, size_t max)
{
    for (char& c : s)
        if (c < 0x20 || c > 0x7e) c = '?';
    if (s.size() > max) s.resize(max);
    return s;
}

void utility_qos()
{
#ifdef __APPLE__
    pthread_set_qos_class_self_np(QOS_CLASS_UTILITY, 0);
#elif defined(__linux__)
    setpriority(PRIO_PROCESS, static_cast<id_t>(syscall(SYS_gettid)), 10);
#endif
}

}  // namespace

bool image_fingerprint(const std::string& instance, std::string* fingerprint, std::string* error)
{
    std::ifstream in(instance + "/boot.json", std::ios::binary);
    if (!in) {
        *error = "the instance has no boot.json";
        return false;
    }
    const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    json::Value v;
    std::string why;
    if (!json::parse(text, v, &why) || !v.is_object()) {
        *error = "boot.json: " + why;
        return false;
    }
    const json::Value* image = v.find("image");
    if (!image || !image->is_object()) {
        *error = "boot.json names no image";
        return false;
    }
    const json::Value* dir = image->find("dir");
    const json::Value* store = image->find("store_id");
    const json::Value* revision = image->find("revision");
    std::string fp;
    if (dir && dir->is_string()) {
        std::ifstream props(dir->as_string() + "/build.prop", std::ios::binary);
        std::string line, system;
        while (std::getline(props, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            static const char k1[] = "ro.build.fingerprint=", k2[] = "ro.system.build.fingerprint=";
            if (line.rfind(k1, 0) == 0 && fp.empty()) fp = line.substr(sizeof(k1) - 1);
            if (line.rfind(k2, 0) == 0 && system.empty()) system = line.substr(sizeof(k2) - 1);
        }
        if (fp.empty()) fp = system;
    }
    if (fp.empty() && store && store->is_string()) {
        fp = store->as_string();
        if (revision && revision->is_int()) fp += "-r" + std::to_string(revision->as_int());
    }
    if (fp.empty()) {
        *error = "the image has no build fingerprint";
        return false;
    }
    *fingerprint = printable(fp, 255);
    return true;
}

NativeCode::NativeCode(std::string instance, std::string root, Log log)
    : instance_(std::move(instance)), root_(std::move(root)), log_(std::move(log))
{
    clear_counters();
}

void NativeCode::clear_counters()
{
    for (auto* a : {&entries_, &taken_, &sampling_ns_})
        for (auto& e : *a) e.store(0, std::memory_order_relaxed);
}

NativeCode::~NativeCode() { stop_worker(); }

void NativeCode::say(const std::string& line)
{
    if (log_) log_("van-native: " + line);
}

void NativeCode::fail(Problem p, const std::string& why)
{
    status_.problem = p;
    status_.error = why;
    say(why);
}

Config NativeCode::config()
{
    std::lock_guard lock(mu_);
    return config_;
}

void NativeCode::configure(const Config& config)
{
    bool start = false, stop = false, begin = false;
    {
        std::lock_guard lock(mu_);
        const bool was = config_.enabled;
        config_ = config;
        if (config.enabled && !was) {
            say("on");
            std::lock_guard e(engine_mu_);
            start = engine_ != nullptr;
        } else if (!config.enabled && was) {
            say("off: no profile and no generation; units registered stay until the run ends");
            sampling_.store(false, std::memory_order_relaxed);
            stop = true;
        }
        if (start) {
            // a run in progress: its packs now, the profile from here on
            status_.problem = Problem::None;
            status_.error.clear();
            std::string why;
            Problem p = Problem::None;
            if (!pack_platform()) {
                fail(Problem::Unsupported, "this build cannot load native-code packs");
                start = false;
            } else if (!image_fingerprint(instance_, &fingerprint_, &why)) {
                fail(Problem::NoImage, why);
                start = false;
            } else {
                expect_ = expected_info(config_.map, fingerprint_);
                key_ = image_key(fingerprint_);
                store_ok_ = store_.open(root_, expect_, now_s(), [this](const std::string& l) { say(l); }, &why);
                if (!store_ok_) fail(Problem::Io, why);
                if (store_ok_ && store_.killed())
                    fail(Problem::Killed, "loading a pack ended the process before: it was deleted and is made again");
                if (store_ok_ && identity_usable_locked(&why, &p)) resign_locked();
                else if (store_ok_ && p != Problem::None) fail(p, why);
                if (store_ok_) {
                    enforce_budget_locked();
                    for (const PackFile& f : std::vector<PackFile>(store_.packs())) load_locked(f.name, true);
                    status_.last_generation = store_.last_generation();
                }
                // as before_run(): the run is profiled from here on
                status_.activity = Activity::Profiling;
                run_start_ms_ = now_ms();
                sampling_.store(true, std::memory_order_relaxed);
                begin = true;
            }
        }
    }
    if (stop) stop_worker();
    if (begin) start_worker();
}

void NativeCode::set_identity(std::shared_ptr<Identity> identity)
{
    std::lock_guard lock(mu_);
    identity_ = std::move(identity);
    compact_retry_ms_ = 0;
    std::string why;
    Problem p = Problem::None;
    if (identity_usable_locked(&why, &p) &&
        (status_.problem == Problem::NoIdentity || status_.problem == Problem::IdentityExpired ||
         status_.problem == Problem::IdentityInvalid)) {
        status_.problem = Problem::None;
        status_.error.clear();
    }
}

void NativeCode::set_paused(bool paused)
{
    std::lock_guard lock(mu_);
    paused_ = paused;
}

bool NativeCode::identity_usable_locked(std::string* why, Problem* problem)
{
    status_.identity_expiry = 0;
    if (!pack_platform()) {
        *problem = Problem::Unsupported;
        *why = "this build cannot load native-code packs";
        return false;
    }
    std::vector<uint8_t> der;
    if (identity_ && identity_->certificate(&der)) {
        const CertificateFacts c = certificate_facts(der);
        if (!c.valid || !c.rsa_bits) {
            *problem = Problem::IdentityInvalid;
            *why = "the signing identity's certificate cannot be read, or its key is not RSA";
            return false;
        }
        status_.identity_expiry = c.not_after;
        if (c.not_after <= now_s()) {
            *problem = Problem::IdentityExpired;
            *why = "the signing identity's certificate has expired: import a renewed one";
            return false;
        }
        return true;
    }
    if (pack_platform() == VAN_PACK_PLATFORM_IOS) {
        *problem = Problem::NoIdentity;
        *why = "no signing identity: import a development certificate (.p12) to make native code";
        return false;
    }
    return true;   // macOS: ad hoc
}

// Packs signed with another certificate than the identity's are signed again
// with it (the identity changed: a renewal, another account); one that cannot
// be is deleted
void NativeCode::resign_locked()
{
    std::vector<uint8_t> der;
    std::array<uint8_t, 32> want{};
    if (identity_ && identity_->certificate(&der)) want = certificate_facts(der).sha256;
    for (const PackFile& f : std::vector<PackFile>(store_.packs())) {
        if (f.certificate == want) continue;
        std::vector<uint8_t> file;
        std::array<uint8_t, 32> got{};
        std::string why;
        const uint64_t t0 = now_ms();
        if (store_.read(f.name, &file, &why) &&
            sign_again(&file, key_, f.sequence, identity_.get(), now_s(), &got, &why) &&
            store_.replace(f.name, file.data(), file.size(), got, &why)) {
            say("signed " + f.name + " again for the current identity in " + std::to_string(now_ms() - t0) + " ms");
        } else {
            store_.remove(f.name);
            fail(Problem::Io, "could not sign " + f.name + " again (" + why + "): deleted");
        }
    }
}

void NativeCode::enforce_budget_locked()
{
    for (const std::string& name : store_.over_budget(config_.budget)) {
        for (auto& p : loaded_)
            if (p->name == name) {
                {
                    std::lock_guard e(engine_mu_);
                    if (engine_ && p->registration) van_engine_unregister_units(engine_, p->registration);
                    p->registration = 0;
                }
                uncover_locked(*p);
                // its frames are candidates again (not covered: their
                // samples no longer count as covered)
                reexamine_ = true;
            }
        store_.remove(name);
        say("deleted " + name + ": the image's packs passed the budget of " + mib(config_.budget) +
            " (least recently used first)");
    }
    std::string why;
    store_.save(&why);
}

void NativeCode::register_locked(std::unique_ptr<Loaded>& pack)
{
    std::lock_guard e(engine_mu_);
    if (!engine_ || pack->registration || pack->units.empty()) return;
    uint64_t handle = 0;
    const int rc = van_engine_register_units(engine_, pack->units.data(), pack->units.size(), &handle);
    if (rc != 0) {
        fail(Problem::Generator, pack->name + ": the engine refused its units (" + std::to_string(rc) + ")");
        return;
    }
    pack->registration = handle;
}

void NativeCode::cover_locked(const Loaded& pack)
{
    for (const van_pack_unit& v : pack.views) {
        Key k{v.index, {}};
        std::memcpy(k.digest.data(), v.digest, 16);
        covered_[k] = Cover{v.entries, &pack};
    }
}

void NativeCode::uncover_locked(const Loaded& pack)
{
    for (const van_pack_unit& v : pack.views) {
        Key k{v.index, {}};
        std::memcpy(k.digest.data(), v.digest, 16);
        const auto it = covered_.find(k);
        if (it != covered_.end() && it->second.pack == &pack) covered_.erase(it);
    }
}

bool NativeCode::load_locked(const std::string& name, bool register_now)
{
    for (auto& p : loaded_)
        if (p->name == name && p->handle) {
            if (register_now) register_locked(p);
            return true;
        }
    const PackFile* f = store_.find(name);
    if (!f) return false;
    van_pack_native_info expect = expect_;
    std::memcpy(expect.certificate_sha256, f->certificate.data(), 32);
    auto pack = std::make_unique<Loaded>();
    pack->name = name;
    bool refused = false;
    std::string why;
    const uint64_t t0 = now_ms();
    store_.mark(name);
    const bool ok = load_pack(store_.path(name), expect, pack.get(), &refused, &why);
    store_.unmark(name);
    if (!ok) {
        store_.remove(name);
        fail(refused ? Problem::Refused : Problem::Io, name + ": " + why + "; deleted");
        return false;
    }
    max_sequence_ = std::max(max_sequence_, pack->info.sequence);
    cover_locked(*pack);
    say("loaded " + name + ": " + std::to_string(pack->units.size()) + " units, " + mib(pack->info.code_bytes) +
        " of code, in " + std::to_string(now_ms() - t0) + " ms");
    loaded_.push_back(std::move(pack));
    if (register_now) register_locked(loaded_.back());
    return true;
}

void NativeCode::before_run()
{
    stop_worker();
    bool start;
    {
        std::lock_guard lock(mu_);
        start = before_run_locked();
    }
    if (start) start_worker();
}

// mu_ held; true: the worker's thread is to be started
bool NativeCode::before_run_locked()
{
    status_.samples = status_.samples_covered = 0;
    status_.hot_pages = 0;
    status_.region_entries = 0;
    clear_counters();
    pipeline_ns_ = 0;
    generate_requested_ = false;
    last_attempt_ms_ = backlog_since_ms_ = 0;
    run_start_ms_ = now_ms();
    // packs whose files are gone (forgotten, merged, over the budget): no
    // engine runs now, so their code may go
    for (auto it = loaded_.begin(); it != loaded_.end();) {
        if (!store_ok_ || !store_.find((*it)->name)) {
            close_pack(it->get());
            it = loaded_.erase(it);
        } else {
            (*it)->registration = 0;
            ++it;
        }
    }
    if (!config_.enabled) {
        status_.activity = Activity::Off;
        return false;
    }
    status_.problem = Problem::None;
    status_.error.clear();
    if (!pack_platform()) {
        fail(Problem::Unsupported, "this build cannot load native-code packs");
        return false;
    }
    std::string why;
    if (!image_fingerprint(instance_, &fingerprint_, &why)) {
        fail(Problem::NoImage, why);
        return false;
    }
    status_.activity = Activity::Loading;
    expect_ = expected_info(config_.map, fingerprint_);
    key_ = image_key(fingerprint_);
    store_ok_ = store_.open(root_, expect_, now_s(), [this](const std::string& l) { say(l); }, &why);
    if (!store_ok_) {
        fail(Problem::Io, "the pack directory: " + why);
        return false;
    }
    if (store_.killed())
        fail(Problem::Killed, "loading a pack ended the process before: it was deleted and is made again");
    Problem p = Problem::None;
    if (identity_usable_locked(&why, &p)) resign_locked();
    else if (p != Problem::None) fail(p, why);
    enforce_budget_locked();
    covered_.clear();
    for (auto& l : loaded_)
        if (store_.find(l->name)) cover_locked(*l);
    for (const PackFile& f : std::vector<PackFile>(store_.packs())) load_locked(f.name, false);
    status_.last_generation = store_.last_generation();
    status_.activity = Activity::Profiling;
    return true;
}

void NativeCode::engine_created(van_engine* e, unsigned vcpus, const Frames& frames)
{
    // the hooks' data first (no sample comes before sampling_ is set)
    rings_.clear();
    for (unsigned i = 0; i < vcpus && i < entries_.size(); i++) rings_.push_back(std::make_unique<EventRing>());
    written_frames_ = frames.ram_size / kPage;
    written_.reset(new std::atomic<uint64_t>[(written_frames_ + 63) / 64]);
    for (uint64_t i = 0; i < (written_frames_ + 63) / 64; i++) written_[i].store(0, std::memory_order_relaxed);
    {
        std::lock_guard f(frames_mu_);
        frames_ = frames;
        frames_ok_ = true;
    }
    {
        std::lock_guard g(engine_mu_);
        engine_ = e;
    }
    std::lock_guard lock(mu_);
    if (!config_.enabled || !store_ok_) return;
    uint32_t n = 0, units = 0;
    for (auto& p : loaded_)
        if (store_.find(p->name)) {
            register_locked(p);
            if (p->registration) {
                n++;
                units += static_cast<uint32_t>(p->units.size());
            }
        }
    if (n) say("registered " + std::to_string(units) + " units of " + std::to_string(n) + " packs");
    sampling_.store(true, std::memory_order_release);
    cv_.notify_all();
}

void NativeCode::sample(unsigned cpu, const void* frame, uint32_t word, uint32_t prot)
{
    if (cpu >= rings_.size()) return;
    rings_[cpu]->push(make_event(frame, (prot & VAN_PROT_WRITE) ? EventKind::SampleWritable : EventKind::Sample, word));
}

void NativeCode::vcpu_counters(unsigned cpu, uint64_t entries, uint64_t samples, uint64_t sampling_ns)
{
    if (cpu >= entries_.size()) return;
    entries_[cpu].store(entries, std::memory_order_relaxed);
    taken_[cpu].store(samples, std::memory_order_relaxed);
    sampling_ns_[cpu].store(sampling_ns, std::memory_order_relaxed);
}

namespace {

// The calling thread's CPU time (ns)
uint64_t thread_cpu_ns()
{
    timespec ts{};
    if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts) != 0) return 0;
    return uint64_t(ts.tv_sec) * 1000000000ull + uint64_t(ts.tv_nsec);
}

}  // namespace

void NativeCode::code_written(const void* frame)
{
    const uint64_t off = reinterpret_cast<uint64_t>(frame) - reinterpret_cast<uint64_t>(frames_.ram);
    if (!written_ || reinterpret_cast<uint64_t>(frame) < reinterpret_cast<uint64_t>(frames_.ram) ||
        off / kPage >= written_frames_)
        return;
    written_[off / kPage / 64].fetch_or(uint64_t(1) << (off / kPage % 64), std::memory_order_relaxed);
}

void NativeCode::frames_changed(unsigned cpu, const void* host, uint64_t len)
{
    const auto lo = reinterpret_cast<uint64_t>(host) & ~(kPage - 1);
    const auto ram = reinterpret_cast<uint64_t>(frames_.ram);
    for (uint64_t p = lo, n = 0; p < reinterpret_cast<uint64_t>(host) + len && n < 4096; p += kPage, n++) {
        if (written_ && p >= ram && (p - ram) / kPage < written_frames_)
            written_[(p - ram) / kPage / 64].fetch_and(~(uint64_t(1) << ((p - ram) / kPage % 64)),
                                                       std::memory_order_relaxed);
        if (cpu < rings_.size()) rings_[cpu]->push(make_event(reinterpret_cast<const void*>(p), EventKind::FrameChanged, 0));
    }
}

bool NativeCode::written(uint64_t frame) const
{
    const auto ram = reinterpret_cast<uint64_t>(frames_.ram);
    if (!written_ || frame < ram || (frame - ram) / kPage >= written_frames_) return false;
    return (written_[(frame - ram) / kPage / 64].load(std::memory_order_relaxed) >> ((frame - ram) / kPage % 64)) & 1;
}

void NativeCode::run_ending()
{
    sampling_.store(false, std::memory_order_relaxed);
    {
        std::lock_guard f(frames_mu_);
        frames_ok_ = false;
    }
    {
        std::lock_guard g(engine_mu_);
        engine_ = nullptr;
    }
    stop_worker();
    std::lock_guard lock(mu_);
    for (auto& p : loaded_) p->registration = 0;
    std::string why;
    if (store_ok_) store_.save(&why);
    if (config_.enabled) {
        const ProfileTotals& t = profile_.totals();
        uint64_t taken = 0, ns = 0;
        for (auto& e : taken_) taken += e.load(std::memory_order_relaxed);
        for (auto& e : sampling_ns_) ns += e.load(std::memory_order_relaxed);
        char b[512];
        std::snprintf(b, sizeof(b),
                      "the run ended: %" PRIu64 " samples (%" PRIu64 " at covered words, %" PRIu64
                      " in code the guest writes, %" PRIu64 " in writable pages), %zu frames profiled; "
                      "the vCPUs took %" PRIu64 " samples in %.1f ms (%.0f ns each), the pipeline's thread "
                      "ran %.1f ms",
                      t.samples, t.covered, t.written, t.writable, profile_.size(), taken, double(ns) / 1e6,
                      taken ? double(ns) / double(taken) : 0.0, double(pipeline_ns_) / 1e6);
        say(b);
    }
    profile_.clear();
    status_.activity = config_.enabled ? Activity::Idle : Activity::Off;
}

// The worker's thread is made and joined only under worker_mu_, which no
// other lock is taken under mu_: the application's configure() (its switch),
// the boot thread's before_run() and the host's run_ending() may all reach
// them at once (a reboot or a stop while the user toggles), and joining a
// thread another thread joins or replaces ends the process
void NativeCode::start_worker()
{
    std::lock_guard w(worker_mu_);
    uint32_t round_ms;
    {
        std::lock_guard lock(mu_);
        stop_ = false;
        round_ms = config_.round_ms;
    }
    if (thread_.joinable() || !round_ms) return;
    thread_ = std::thread([this] { worker(); });
}

void NativeCode::stop_worker()
{
    std::lock_guard w(worker_mu_);
    {
        std::lock_guard lock(mu_);
        stop_ = true;
    }
    cv_.notify_all();
    if (thread_.joinable()) thread_.join();
}

void NativeCode::worker()
{
#ifdef __APPLE__
    pthread_setname_np("van-native");
#endif
    utility_qos();
    std::unique_lock lock(mu_);
    while (!stop_) {
        cv_.wait_for(lock, std::chrono::milliseconds(config_.round_ms));
        if (stop_) break;
        lock.unlock();
        round();
        lock.lock();
    }
}

void NativeCode::run_round() { round(); }

void NativeCode::round()
{
    const uint64_t t0 = thread_cpu_ns();
    round_work();
    const uint64_t t1 = thread_cpu_ns();
    std::lock_guard lock(mu_);
    pipeline_ns_ += t1 - t0;
}

void NativeCode::drain()
{
    uint64_t n = 0;
    for (auto& r : rings_) n += r->drain([this](uint64_t e) { profile_.add(e); });
    rate_.push_back(n);
    if (rate_.size() > kRateRounds) rate_.erase(rate_.begin());
}

bool NativeCode::snapshot(uint64_t frame, uint8_t out[4096])
{
    std::lock_guard f(frames_mu_);
    if (!frames_ok_ || !frames_.readable || !frames_.readable(reinterpret_cast<const void*>(frame))) return false;
    // the guest may write it meanwhile: a torn copy is bytes no page has,
    // which no page will match
    const auto* src = reinterpret_cast<const uint64_t*>(frame);
    auto* dst = reinterpret_cast<uint64_t*>(out);
    for (size_t i = 0; i < kPage / 8; i++) dst[i] = __atomic_load_n(src + i, __ATOMIC_RELAXED);
    return true;
}

void NativeCode::examine(size_t max)
{
    alignas(16) uint8_t page[kPage];
    for (uint64_t frame : profile_.unexamined(max)) {
        FrameStat* f = profile_.find(frame);
        if (!f) continue;
        if (written(frame) || f->writable) {
            f->state = FrameState::Written;
            continue;
        }
        if (!snapshot(frame, page)) {
            f->state = FrameState::Skipped;
            continue;
        }
        f->index = van_code_hash(reinterpret_cast<const uint32_t*>(page), 1024);
        van_unit_digest(page, f->digest.data());
        std::lock_guard lock(mu_);
        const auto it = covered_.find(Key{f->index, f->digest});
        if (it != covered_.end()) {
            f->state = FrameState::Covered;
            f->entries = it->second.entries;
            store_.touch(it->second.pack->name, now_s());
        } else {
            f->state = FrameState::Candidate;
        }
    }
}

bool NativeCode::auto_due(uint64_t now)
{
    if (!store_ok_ || now < disk_retry_ms_) return false;
    uint32_t n = 0;
    profile_.backlog(config_.min_samples, &n, nullptr);
    if (n < config_.auto_min_pages) {
        backlog_since_ms_ = 0;
        return false;
    }
    if (!backlog_since_ms_) backlog_since_ms_ = now;
    if (now - run_start_ms_ < uint64_t(config_.auto_first_s) * 1000) return false;
    if (last_attempt_ms_ && now - last_attempt_ms_ < uint64_t(config_.auto_every_s) * 1000) return false;
    uint64_t sum = 0;
    for (uint64_t r : rate_) sum += r;
    const double seconds = double(rate_.size()) * config_.round_ms / 1000.0;
    const bool idle = seconds > 0 && double(sum) / seconds < config_.idle_rate;
    return idle || now - backlog_since_ms_ >= uint64_t(config_.busy_wait_s) * 1000;
}

void NativeCode::round_work()
{
    bool due = false, compact_due = false;
    {
        std::lock_guard lock(mu_);
        if (paused_ || !config_.enabled) return;
        // the run's rings, frames and bitmap exist from engine_created()
        std::lock_guard e(engine_mu_);
        if (!engine_) return;
    }
    {
        // before the drain: samples of frames whose units went count as
        // covered no more
        std::lock_guard lock(mu_);
        if (reexamine_) {
            profile_.reexamine();
            reexamine_ = false;
        }
    }
    drain();
    if (++rounds_ % kDecayRounds == 0) profile_.decay();
    profile_.trim();
    examine(kExaminePerRound);
    {
        std::lock_guard lock(mu_);
        const ProfileTotals& t = profile_.totals();
        status_.samples = t.samples;
        status_.samples_covered = t.covered;
        profile_.backlog(config_.min_samples, &status_.hot_pages, nullptr);
        bool alive;
        {
            std::lock_guard e(engine_mu_);
            alive = engine_ != nullptr;
        }
        if (!alive) return;
        const uint64_t now = now_ms();
        due = generate_requested_ || auto_due(now);
        uint32_t on_disk = 0;
        for (auto& p : loaded_)
            if (p->handle && store_.find(p->name)) on_disk++;
        // a merge that failed waits (low disk, no identity, an error)
        compact_due = !due && on_disk > config_.max_packs && now >= compact_retry_ms_ && now >= disk_retry_ms_;
    }
    if (due) generate();
    else if (compact_due) compact();
}

void NativeCode::generate()
{
    std::shared_ptr<Identity> identity;
    Config c;
    van_pack_native_info info;
    std::string key;
    {
        std::lock_guard lock(mu_);
        generate_requested_ = false;
        last_attempt_ms_ = now_ms();
        std::string why;
        Problem p = Problem::None;
        if (!identity_usable_locked(&why, &p)) {
            fail(p, why);
            return;
        }
        if (!store_ok_) return;
        if (config_.budget <= kPackFixedBytes) {
            fail(Problem::Disk, "the storage limit of " + mib(config_.budget) + " holds no pack: raise it");
            return;
        }
        identity = identity_;
        c = config_;
        info = expect_;
        key = key_;
        status_.activity = Activity::Generating;
    }
    const uint64_t t0 = now_ms();
    alignas(16) uint8_t page[kPage];
    std::vector<Generated> units;
    std::unordered_set<uint64_t> frames_done;
    uint64_t code = 0, covered = 0, lint = 0, refused = 0;
    // the pack's file at most: the batch stops before it would outgrow the
    // budget (the budget would delete it as it is written)
    uint64_t estimate = kPackFixedBytes;
    bool full = false;
    for (uint64_t frame : profile_.candidates(c.min_samples, c.batch_units)) {
        {
            std::lock_guard lock(mu_);
            if (stop_) break;
        }
        FrameStat* f = profile_.find(frame);
        if (!f) continue;
        if (written(frame) || f->writable) {
            f->state = FrameState::Written;
            continue;
        }
        if (!snapshot(frame, page)) {
            f->state = FrameState::Skipped;
            continue;
        }
        const uint64_t index = van_code_hash(reinterpret_cast<const uint32_t*>(page), 1024);
        std::array<uint8_t, 16> digest;
        van_unit_digest(page, digest.data());
        if (index != f->index || digest != f->digest) {
            f->state = FrameState::New;   // its bytes changed since it was examined
            continue;
        }
        int err = 0;
        Generated g = generate_unit(page, f->hint_words(), c.map, &err);
        if (!g.unit) {
            f->state = FrameState::Skipped;
            if (err == VAN_CODEGEN_E_LINT) lint++;
            else if (err != VAN_CODEGEN_E_EMPTY) refused++;
            continue;
        }
        bool dup = g.index != index || g.digest != digest;
        for (const Generated& u : units) dup = dup || (u.index == g.index && u.digest == g.digest);
        if (dup) {
            std::vector<Generated> one{g};
            free_units(one);
            f->state = FrameState::New;
            continue;
        }
        const uint64_t bytes = pack_unit_bytes(g);
        if (estimate + bytes > c.budget) {
            std::vector<Generated> one{g};
            free_units(one);   // still a candidate, for a later pack
            full = true;
            break;
        }
        estimate += bytes;
        code += van_codegen_code_size(g.unit);
        covered += g.covered;
        units.push_back(g);
        frames_done.insert(frame);
        if (code >= c.batch_code) break;
    }
    const uint64_t t1 = now_ms();
    {
        std::lock_guard lock(mu_);
        if (lint)
            say("the generator's lint refused " + std::to_string(lint) +
                " pages (a generator bug; they stay on gadgets)");
        if (refused) say("the generator refused " + std::to_string(refused) + " pages (a limit; they stay on gadgets)");
        if (units.empty() && full && !stop_)
            fail(Problem::Disk, "the storage limit of " + mib(c.budget) + " holds no pack of the hottest page: raise it");
        if (units.empty() || stop_) {
            free_units(units);
            status_.activity = Activity::Profiling;
            return;
        }
        info.sequence = store_.next_sequence(max_sequence_);
    }
    info.units = static_cast<uint32_t>(units.size());
    info.code_bytes = code;
    std::vector<uint8_t> bytes;
    uint64_t header_offset = 0;
    std::string why;
    // the build and the signature (the identity's callback may take a
    // moment) without the lock
    const bool made = make_pack(units, info, key, identity.get(), now_s(), &bytes, &header_offset, &why);
    const uint64_t t2 = now_ms();
    std::lock_guard lock(mu_);
    if (!made) {
        free_units(units);
        fail(Problem::Generator, "the pack could not be made: " + why);
        status_.activity = Activity::Profiling;
        return;
    }
    if (bytes.size() > c.budget) {
        // the estimate's bound failed: a pack the budget would delete at once is not written
        free_units(units);
        fail(Problem::Disk, "the pack of " + mib(bytes.size()) + " is larger than the storage limit of " +
                                mib(c.budget) + ": not written");
        status_.activity = Activity::Profiling;
        return;
    }
    std::vector<uint8_t> der;
    std::memset(info.certificate_sha256, 0, 32);
    if (identity && identity->certificate(&der))
        std::memcpy(info.certificate_sha256, certificate_facts(der).sha256.data(), 32);
    info.created = now_s();
    if (!store_.add(bytes.data(), bytes.size(), info, header_offset, now_s(), c.reserve, &why)) {
        free_units(units);
        const bool disk = why.rfind("low disk", 0) == 0;
        fail(disk ? Problem::Disk : Problem::Io, "the pack could not be written: " + why);
        if (disk) disk_retry_ms_ = now_ms() + kDiskRetryMs;
        status_.activity = Activity::Profiling;
        return;
    }
    const uint64_t t3 = now_ms();
    char name[48];
    std::snprintf(name, sizeof(name), "pack-%06" PRIu64 ".dylib", info.sequence);
    enforce_budget_locked();
    const bool loaded = store_.find(name) && load_locked(name, true);
    const uint64_t t4 = now_ms();
    free_units(units);
    store_.set_last_generation(now_s());
    status_.last_generation = store_.last_generation();
    store_.save(&why);
    // the frames done are covered now (or examined again)
    for (uint64_t frame : frames_done)
        if (FrameStat* f = profile_.find(frame)) {
            const auto it = covered_.find(Key{f->index, f->digest});
            f->state = it != covered_.end() ? FrameState::Covered : FrameState::New;
            f->entries = it != covered_.end() ? it->second.entries : nullptr;
        }
    char b[384];
    std::snprintf(b, sizeof(b),
                  "made %s: %u units (%" PRIu64 " guest instructions), %s of code, %s on disk; generated in %" PRIu64
                  " ms, built and signed in %" PRIu64 " ms, written in %" PRIu64 " ms, %s in %" PRIu64 " ms",
                  name, info.units, covered, mib(code).c_str(), mib(bytes.size()).c_str(), t1 - t0, t2 - t1, t3 - t2,
                  loaded ? "loaded and registered" : "not loaded", t4 - t3);
    say(b);
    if (loaded && status_.problem != Problem::Killed) {
        status_.problem = Problem::None;
        status_.error.clear();
    }
    status_.activity = Activity::Profiling;
}

void NativeCode::compact()
{
    std::shared_ptr<Identity> identity;
    std::vector<van_pack_unit> views;
    std::vector<std::string> old;
    van_pack_native_info info;
    std::string key;
    uint64_t estimate = kPackFixedBytes;
    {
        std::lock_guard lock(mu_);
        // a failure waits as long as low disk does (the set_identity() of
        // a usable identity ends the wait); a merge that is done leaves no
        // more to merge
        compact_retry_ms_ = now_ms() + kDiskRetryMs;
        std::string why;
        Problem p = Problem::None;
        if (!identity_usable_locked(&why, &p)) return;
        identity = identity_;
        info = expect_;
        key = key_;
        // the most recently used packs first, each unit once
        std::vector<Loaded*> order;
        for (auto& l : loaded_)
            if (l->handle && store_.find(l->name)) order.push_back(l.get());
        std::sort(order.begin(), order.end(), [this](Loaded* a, Loaded* b) {
            return store_.find(a->name)->last_used > store_.find(b->name)->last_used;
        });
        // each pack's units in its code's order (the hottest first, as it was made)
        std::unordered_set<Key, KeyHash> seen;
        for (Loaded* l : order) {
            old.push_back(l->name);
            estimate += store_.find(l->name)->bytes;
            std::vector<van_pack_unit> by_code = l->views;
            std::sort(by_code.begin(), by_code.end(), [](const van_pack_unit& a, const van_pack_unit& b) {
                return reinterpret_cast<uintptr_t>(a.code) < reinterpret_cast<uintptr_t>(b.code);
            });
            for (const van_pack_unit& v : by_code) {
                Key k{v.index, {}};
                std::memcpy(k.digest.data(), v.digest, 16);
                if (seen.insert(k).second) views.push_back(v);
            }
        }
        // the disk first: no build nor signature of a pack that cannot be written
        const uint64_t avail = free_bytes(store_.dir());
        if (avail < estimate + config_.reserve) {
            fail(Problem::Disk, "the packs could not be merged: low disk: " + std::to_string(avail >> 20) +
                                    " MiB free, the merged pack needs " +
                                    std::to_string((estimate + config_.reserve) >> 20) + " MiB with the reserve");
            return;
        }
        info.sequence = store_.next_sequence(max_sequence_);
        status_.activity = Activity::Generating;
    }
    std::vector<uint8_t> bytes;
    uint64_t header_offset = 0;
    std::string why;
    const uint64_t t0 = now_ms();
    const bool made = make_pack(views, info, key, identity.get(), now_s(), &bytes, &header_offset, &why);
    std::lock_guard lock(mu_);
    status_.activity = Activity::Profiling;
    if (!made) {
        fail(Problem::Generator, "the packs could not be merged: " + why);
        return;
    }
    std::vector<uint8_t> der;
    if (identity && identity->certificate(&der))
        std::memcpy(info.certificate_sha256, certificate_facts(der).sha256.data(), 32);
    info.units = static_cast<uint32_t>(views.size());
    info.created = now_s();
    if (!store_.add(bytes.data(), bytes.size(), info, header_offset, now_s(), config_.reserve, &why)) {
        fail(why.rfind("low disk", 0) == 0 ? Problem::Disk : Problem::Io, "the merged pack could not be written: " + why);
        return;
    }
    // the old files go; their code stays loaded and registered for this run,
    // the next run loads the merged pack
    for (const std::string& n : old) store_.remove(n);
    store_.save(&why);
    compact_retry_ms_ = 0;
    say("merged " + std::to_string(old.size()) + " packs into one of " + std::to_string(views.size()) + " units (" +
        mib(bytes.size()) + ") in " + std::to_string(now_ms() - t0) + " ms; the next run loads it");
}

Status NativeCode::status()
{
    std::lock_guard lock(mu_);
    Status s = status_;
    s.enabled = config_.enabled;
    s.budget = config_.budget;
    s.packs = store_ok_ ? static_cast<uint32_t>(store_.packs().size()) : 0;
    s.bytes = store_ok_ ? store_.bytes() : 0;
    s.packs_loaded = 0;
    s.units = 0;
    for (auto& p : loaded_)
        if (p->registration) {
            s.packs_loaded++;
            s.units += static_cast<uint32_t>(p->units.size());
        }
    s.region_entries = 0;
    for (auto& e : entries_) s.region_entries += e.load(std::memory_order_relaxed);
    s.sampling_ns = 0;
    for (auto& e : sampling_ns_) s.sampling_ns += e.load(std::memory_order_relaxed);
    s.pipeline_ns = pipeline_ns_;
    if (!config_.enabled) s.activity = Activity::Off;
    return s;
}

bool NativeCode::generate_now(std::string* error)
{
    std::lock_guard lock(mu_);
    if (!config_.enabled) {
        *error = "native code is off";
        return false;
    }
    {
        std::lock_guard e(engine_mu_);
        if (!engine_) {
            *error = "no run in progress: native code is made from a running guest's profile";
            return false;
        }
    }
    generate_requested_ = true;
    cv_.notify_all();
    return true;
}

bool NativeCode::forget(std::string* error)
{
    std::lock_guard lock(mu_);
    {
        std::lock_guard e(engine_mu_);
        for (auto& p : loaded_) {
            if (engine_ && p->registration) van_engine_unregister_units(engine_, p->registration);
            p->registration = 0;
        }
    }
    covered_.clear();
    reexamine_ = true;
    (void)error;
    if (store_ok_) store_.forget([this](const std::string& l) { say(l); });
    else forget_all(root_, [this](const std::string& l) { say(l); });
    status_.last_generation = 0;
    if (status_.problem == Problem::Killed || status_.problem == Problem::Refused) {
        status_.problem = Problem::None;
        status_.error.clear();
    }
    return true;
}

}  // namespace van::runtime::native

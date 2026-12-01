// SPDX-License-Identifier: GPL-2.0-or-later
//
// The in-process guest's native-code pipeline (README.md, Native code):
// profile, generate, sign, store, load and register native units for the
// hot guest pages of the instance's image, in the background, with every
// failure leaving the guest on gadgets and a status the application shows.
//
// Threads: the boot thread calls before_run() before each kernel run; the
// kernel's host calls the Hooks (native_hooks.h) on its threads; the
// pipeline's own thread (utility QoS) drains the profile, examines frames,
// generates, signs, writes and loads packs; the API (configure, status,
// generate, forget) may be called from any other thread.
#pragma once

#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "native_hooks.h"
#include "native_packs.h"
#include "native_profile.h"
#include "native_store.h"

namespace van::runtime::native {

struct Config {
    bool enabled = false;
    uint64_t budget = uint64_t(256) << 20;     // bytes of packs per image
    // tuning (tests change them)
    uint32_t map = VAN_UNIT_MAP_PINNED;
    uint32_t min_samples = 2;                  // a frame's samples before it is generated
    uint32_t batch_units = 2048;               // units per pack at most
    uint64_t batch_code = uint64_t(64) << 20;  // code bytes per pack at most
    uint32_t auto_min_pages = 16;              // candidates before an automatic generation
    uint32_t auto_first_s = 60;                // run time before the first automatic one
    uint32_t auto_every_s = 120;               // time between automatic ones
    uint32_t idle_rate = 150;                  // samples per second below which the guest is idle
    uint32_t busy_wait_s = 600;                // a backlog that waited this long goes without idleness
    uint64_t reserve = uint64_t(1) << 30;      // free disk a new pack leaves at least
    uint32_t max_packs = 8;                    // more packs of an image are merged into one
    uint32_t round_ms = 250;                   // the pipeline thread's period
};

enum class Activity : int32_t { Off = 0, Idle = 1, Profiling = 2, Generating = 3, Loading = 4 };

// The last failure (the guest stays on gadgets where it applies)
enum class Problem : int32_t {
    None = 0,
    Unsupported = 1,      // this build or host cannot load packs
    NoIdentity = 2,       // no signing identity (an iPhone loads no ad hoc pack)
    IdentityExpired = 3,  // the identity's certificate has expired
    IdentityInvalid = 4,  // the identity's certificate cannot be read or used
    Refused = 5,          // the system refused a pack (its signature)
    Killed = 6,           // loading a pack ended the process before: it was deleted
    Disk = 7,             // not enough free disk
    Generator = 8,        // the generator or the pack's build failed
    Io = 9,               // a file could not be read or written
    NoImage = 10,         // the instance's image (boot.json) cannot be read
};

struct Status {
    bool enabled = false;
    Activity activity = Activity::Off;
    Problem problem = Problem::None;
    std::string error;
    uint32_t packs = 0;           // on disk for the image
    uint32_t packs_loaded = 0;    // registered with the run in progress
    uint32_t units = 0;           // in the registered packs
    uint64_t bytes = 0;           // packs on disk
    uint64_t budget = 0;
    int64_t last_generation = 0;  // Unix s
    int64_t identity_expiry = 0;  // the identity's NotAfter (Unix s); 0: none
    uint64_t samples = 0;         // profile samples since the run started
    uint64_t samples_covered = 0; // ... at a word a registered unit covers
    uint32_t hot_pages = 0;       // candidates not yet generated
    uint64_t region_entries = 0;  // unit entries of the run in progress (van_stats.rgn_enters)
    uint64_t sampling_ns = 0;     // the vCPUs' time taking samples in the run in progress
    uint64_t pipeline_ns = 0;     // the pipeline thread's CPU time in the run in progress
};

// The image's build fingerprint from an instance's boot.json and its image's
// build.prop (ro.build.fingerprint, else ro.system.build.fingerprint, else
// the image's store id and revision)
bool image_fingerprint(const std::string& instance, std::string* fingerprint, std::string* error);

class NativeCode final : public Hooks {
public:
    // root: where the packs go (<instance>/native); log: a line without
    // its newline (the pipeline prefixes "van-native: ")
    NativeCode(std::string instance, std::string root, Log log);
    ~NativeCode() override;
    NativeCode(const NativeCode&) = delete;
    NativeCode& operator=(const NativeCode&) = delete;

    // At any time: on starts profiling and generation (at once during a
    // run), off stops them (units registered stay until the run ends)
    void configure(const Config& config);
    Config config();
    // The signing identity (nullptr: none; ad hoc on macOS)
    void set_identity(std::shared_ptr<Identity> identity);

    // The boot thread, before each run: the image's packs checked, signed
    // again for a new identity, kept to the budget and loaded
    void before_run();
    // A run paused or resumed (the pipeline waits while paused)
    void set_paused(bool paused);

    Status status();
    // Generate now from the profile so far; false without a run or when off
    bool generate_now(std::string* error);
    // Every pack of the instance deleted; the run's units unregistered
    bool forget(std::string* error);

    // Hooks
    void engine_created(van_engine* e, unsigned vcpus, const Frames& frames) override;
    void sample(unsigned cpu, const void* frame, uint32_t word, uint32_t prot) override;
    void vcpu_counters(unsigned cpu, uint64_t entries, uint64_t samples, uint64_t sampling_ns) override;
    void code_written(const void* frame) override;
    void frames_changed(unsigned cpu, const void* host, uint64_t len) override;
    void run_ending() override;

    // Tests: one round of the pipeline's thread on this thread (the
    // thread must not run: configure() with round_ms 0 starts none)
    void run_round();

private:
    struct Key {
        uint64_t index;
        std::array<uint8_t, 16> digest;
        bool operator==(const Key& o) const { return index == o.index && digest == o.digest; }
    };
    struct KeyHash {
        size_t operator()(const Key& k) const { return size_t(k.index); }
    };

    void say(const std::string& line);
    void fail(Problem p, const std::string& why);
    // The worker's thread: started and stopped only here, with neither mu_
    // nor engine_mu_ held, under worker_mu_ (the application's switch, the
    // boot thread's before_run() and the host's run_ending() may all call)
    void start_worker();
    void stop_worker();
    bool before_run_locked();
    void worker();
    void round();
    void round_work();
    void clear_counters();
    void drain();
    void examine(size_t max);
    bool snapshot(uint64_t frame, uint8_t out[4096]);
    bool written(uint64_t frame) const;
    bool auto_due(uint64_t now_ms);
    void generate();
    void compact();
    void enforce_budget_locked();
    bool load_locked(const std::string& name, bool register_now);
    void register_locked(std::unique_ptr<Loaded>& pack);
    bool identity_usable_locked(std::string* why, Problem* problem);
    void resign_locked();

    const std::string instance_, root_;
    Log log_;

    std::mutex mu_;   // everything below but the hooks' data
    Config config_;
    std::shared_ptr<Identity> identity_;
    Store store_;
    std::string fingerprint_, key_;
    van_pack_native_info expect_{};
    bool store_ok_ = false;
    std::vector<std::unique_ptr<Loaded>> loaded_;   // for the process (never closed while an engine runs)
    uint64_t max_sequence_ = 0;                     // the highest pack number loaded in this process
    struct Cover {
        const uint16_t* entries;
        const Loaded* pack;
    };
    std::unordered_map<Key, Cover, KeyHash> covered_;   // the loaded packs' units
    void cover_locked(const Loaded& pack);
    void uncover_locked(const Loaded& pack);
    Status status_;
    bool generate_requested_ = false;
    bool reexamine_ = false;
    bool paused_ = false;
    uint64_t run_start_ms_ = 0, last_attempt_ms_ = 0, backlog_since_ms_ = 0, disk_retry_ms_ = 0;
    uint64_t compact_retry_ms_ = 0;   // a merge that failed waits until then

    // the run: the engine (registrations), the frames (reads)
    std::mutex engine_mu_;
    van_engine* engine_ = nullptr;
    std::mutex frames_mu_;
    Frames frames_{};
    bool frames_ok_ = false;

    // the hooks' data: rings per vCPU, written code frames (one bit per RAM frame)
    std::vector<std::unique_ptr<EventRing>> rings_;
    std::unique_ptr<std::atomic<uint64_t>[]> written_;
    uint64_t written_frames_ = 0;
    std::array<std::atomic<uint64_t>, 64> entries_{}, taken_{}, sampling_ns_{};
    uint64_t pipeline_ns_ = 0;   // the pipeline thread's CPU time this run (under mu_)

    // the pipeline's thread and its profile (the thread's own); worker_mu_
    // is held while the thread is made or joined, before mu_, never after it
    std::mutex worker_mu_;
    std::thread thread_;
    std::condition_variable cv_;
    std::atomic<bool> stop_{false};
    Profile profile_;
    std::vector<uint64_t> rate_;   // samples per round, the last 40
    uint32_t rounds_ = 0;
};

}  // namespace van::runtime::native

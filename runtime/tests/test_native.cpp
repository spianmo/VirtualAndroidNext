// SPDX-License-Identifier: GPL-2.0-or-later
//
// runtime-native: the in-process guest's native-code pipeline (README.md,
// Native code) without a kernel. Every host: the profile (samples, hints,
// frame changes, decay, the limit), the pack directory (other images',
// leftovers, load markers, headers of another generator or image, damaged
// files, the budget's order, low disk, forget) and the image's fingerprint.
// macOS on arm64, the whole path on an engine of its own: samples of a
// guest page, a pack generated, signed ad hoc, written, loaded with dlopen
// and registered, the guest's code then run in units (region entries) with
// the gadgets' result; the next launch loading it from disk; code the guest
// writes never generated; the fallbacks (an unsigned pack refused, low disk,
// an expired or unreadable identity, a forgotten pack) leaving the result
// the gadgets'; a new identity signing the packs again.
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <fstream>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#ifdef __APPLE__
#include <Security/Security.h>
#endif

#include "check.h"
#include "native_code.h"
#include "native_packs.h"
#include "native_profile.h"
#include "native_store.h"
#include "van/codegen.h"
#include "van/engine.h"
#include "van/pack.h"

using namespace van::runtime::native;

namespace {

// ---- a temporary instance ----

std::string make_temp()
{
    char t[] = "/tmp/van-native-XXXXXX";
    REQUIRE(mkdtemp(t) != nullptr);
    return t;
}

void remove_tree(const std::string& p)
{
    struct stat st{};
    if (lstat(p.c_str(), &st) != 0) return;
    if (S_ISDIR(st.st_mode)) {
        if (DIR* d = opendir(p.c_str())) {
            while (dirent* e = readdir(d)) {
                const std::string n = e->d_name;
                if (n != "." && n != "..") remove_tree(p + "/" + n);
            }
            closedir(d);
        }
        rmdir(p.c_str());
    } else {
        unlink(p.c_str());
    }
}

void write_text(const std::string& path, const std::string& text)
{
    std::ofstream(path, std::ios::binary) << text;
}

bool exists(const std::string& p)
{
    struct stat st{};
    return stat(p.c_str(), &st) == 0;
}

std::vector<std::string> names(const std::string& dir)
{
    std::vector<std::string> out;
    if (DIR* d = opendir(dir.c_str())) {
        while (dirent* e = readdir(d)) {
            const std::string n = e->d_name;
            if (n != "." && n != "..") out.push_back(n);
        }
        closedir(d);
    }
    return out;
}

struct Instance {
    std::string tmp, dir, root;
    explicit Instance(const std::string& fingerprint = "Test/test_image/test:17/T1/1:user/test-keys")
    {
        tmp = make_temp();
        dir = tmp + "/instance";
        root = dir + "/native";
        mkdir(dir.c_str(), 0755);
        mkdir((tmp + "/image").c_str(), 0755);
        set_fingerprint(fingerprint);
    }
    void set_fingerprint(const std::string& fp)
    {
        write_text(tmp + "/image/build.prop", "ro.product.name=test\nro.build.fingerprint=" + fp + "\n");
        write_text(dir + "/boot.json", "{\"format\":2,\"image\":{\"dir\":\"" + tmp +
                                           "/image\",\"store_id\":\"test-store\",\"revision\":3}}");
    }
    ~Instance() { remove_tree(tmp); }
};

std::vector<std::string>* g_lines = nullptr;
Log collect()
{
    return [](const std::string& l) {
        std::fprintf(stderr, "  %s\n", l.c_str());
        if (g_lines) g_lines->push_back(l);
    };
}
bool logged(const std::vector<std::string>& lines, const std::string& part)
{
    for (const std::string& l : lines)
        if (l.find(part) != std::string::npos) return true;
    return false;
}

// a pack file of one synthetic unit with this header
std::vector<uint8_t> synthetic_pack(const van_pack_native_info& info, uint64_t index)
{
    static uint32_t code[4] = {0xd503201f, 0xd503201f, 0xd65f03c0, 0xd503201f};
    static int32_t entries[1024] = {};
    entries[0] = 1;
    van_pack_unit u{};
    u.index = index;
    u.digest[0] = uint8_t(index);
    u.code = code;
    u.code_size = sizeof(code);
    u.entries = entries;
    van_pack_bytes out{};
    char err[256];
    REQUIRE(van_pack_native_build(VAN_PACK_PLATFORM_MACOS, "@rpath/t.dylib", &info, &u, 1, &out, err, sizeof(err)) == 0);
    std::vector<uint8_t> v(out.data, out.data + out.size);
    van_pack_bytes_free(&out);
    return v;
}

void put_file(const std::string& path, const std::vector<uint8_t>& bytes)
{
    std::string why;
    REQUIRE(write_atomically(path, bytes.data(), bytes.size(), &why));
}

}  // namespace

// ---- the profile ----

TEST(profile_counts_hints_and_changes)
{
    Profile p(8);
    alignas(4096) static uint8_t frames[3 * 4096];
    const void* a = frames;
    const void* b = frames + 4096;
    for (int i = 0; i < 5; i++) p.add(make_event(a, EventKind::Sample, 7));
    p.add(make_event(a, EventKind::Sample, 9));
    p.add(make_event(b, EventKind::SampleWritable, 3));
    CHECK_EQ(p.totals().samples, uint64_t(7));
    CHECK_EQ(p.totals().writable, uint64_t(1));
    FrameStat* fa = p.find(reinterpret_cast<uint64_t>(a));
    REQUIRE(fa != nullptr);
    CHECK_EQ(fa->samples, 6u);
    CHECK(fa->hinted(7) && fa->hinted(9) && !fa->hinted(8));
    CHECK((fa->hint_words() == std::vector<uint16_t>{7, 9}));
    CHECK(p.find(reinterpret_cast<uint64_t>(b))->writable);
    // a page the guest may write is never examined nor generated
    CHECK(p.find(reinterpret_cast<uint64_t>(b))->state == FrameState::Written);
    // the hottest first; only New frames are examined, only candidates generated
    CHECK((p.unexamined(10) == std::vector<uint64_t>{reinterpret_cast<uint64_t>(a)}));
    CHECK(p.candidates(1, 10).empty());
    fa->state = FrameState::Candidate;
    CHECK((p.candidates(2, 10) == std::vector<uint64_t>{reinterpret_cast<uint64_t>(a)}));
    uint32_t n = 0;
    uint64_t s = 0;
    p.backlog(2, &n, &s);
    CHECK(n == 1 && s == 6);
    // a covered frame's samples count where its unit has an entry
    static int32_t entries[1024] = {};
    entries[7] = 1;
    fa->state = FrameState::Covered;
    fa->entries = entries;
    p.add(make_event(a, EventKind::Sample, 7));
    p.add(make_event(a, EventKind::Sample, 8));
    CHECK_EQ(p.totals().covered, uint64_t(1));
    // the kernel changed the frame: its counts and hints go
    p.add(make_event(a, EventKind::FrameChanged, 0));
    CHECK(p.find(reinterpret_cast<uint64_t>(a)) == nullptr);
    CHECK_EQ(p.totals().changes, uint64_t(1));
    // decay halves; reexamine makes covered frames New again
    FrameStat* fb = p.find(reinterpret_cast<uint64_t>(b));
    for (int i = 0; i < 9; i++) p.add(make_event(b, EventKind::Sample, 3));
    CHECK_EQ(fb->samples, 10u);
    p.decay();
    CHECK_EQ(fb->samples, 5u);
    fb->state = FrameState::Covered;
    p.reexamine();
    CHECK(fb->state == FrameState::New);
    // a candidate sampled later through a writable mapping: never generated
    const void* c = frames + 2 * 4096;
    p.add(make_event(c, EventKind::Sample, 1));
    p.add(make_event(c, EventKind::Sample, 1));
    p.find(reinterpret_cast<uint64_t>(c))->state = FrameState::Candidate;
    p.add(make_event(c, EventKind::SampleWritable, 1));
    CHECK(p.find(reinterpret_cast<uint64_t>(c))->state == FrameState::Written);
    for (uint64_t f : p.candidates(1, 10)) CHECK(f != reinterpret_cast<uint64_t>(c));
    // the limit: the coldest go
    alignas(4096) static uint8_t many[20 * 4096];
    for (int f = 0; f < 20; f++)
        for (int k = 0; k <= f; k++) p.add(make_event(many + 4096 * f, EventKind::Sample, 0));
    p.trim();
    CHECK(p.size() <= 6);
    CHECK(p.find(reinterpret_cast<uint64_t>(many + 4096 * 19)) != nullptr);
    CHECK(p.find(reinterpret_cast<uint64_t>(many)) == nullptr);
    CHECK(p.totals().evicted > 0);
}

TEST(event_ring_bounded)
{
    auto r = std::make_unique<EventRing>();
    for (uint64_t i = 0; i < EventRing::kSize + 10; i++) r->push(i << 12);
    CHECK_EQ(r->dropped(), uint64_t(10));
    uint64_t n = 0, last = 0;
    r->drain([&](uint64_t e) {
        n++;
        last = e;
    });
    CHECK_EQ(n, EventRing::kSize);
    CHECK_EQ(last, (EventRing::kSize - 1) << 12);
    CHECK(r->push(1));
}

// ---- the image and the directory ----

TEST(image_fingerprint_from_boot_json)
{
    Instance in;
    std::string fp, why;
    REQUIRE(image_fingerprint(in.dir, &fp, &why));
    CHECK_EQ(fp, std::string("Test/test_image/test:17/T1/1:user/test-keys"));
    // without ro.build.fingerprint: the system's, then the store id and revision
    write_text(in.tmp + "/image/build.prop", "ro.system.build.fingerprint=Sys/fp:1\n");
    REQUIRE(image_fingerprint(in.dir, &fp, &why));
    CHECK_EQ(fp, std::string("Sys/fp:1"));
    write_text(in.tmp + "/image/build.prop", "nothing=here\n");
    REQUIRE(image_fingerprint(in.dir, &fp, &why));
    CHECK_EQ(fp, std::string("test-store-r3"));
    unlink((in.dir + "/boot.json").c_str());
    CHECK(!image_fingerprint(in.dir, &fp, &why));
    CHECK(image_key("a") != image_key("b"));
    CHECK_EQ(image_key("a").size(), size_t(16));
}

TEST(the_header_names_the_unit_abi_and_the_generator_version)
{
    const van_pack_native_info i = expected_info(VAN_UNIT_MAP_PINNED, "Test/fp");
    CHECK_EQ(i.unit_abi, uint32_t(VAN_UNIT_ABI_VERSION));
    CHECK_EQ(i.map_hash, van_unit_map_hash(VAN_UNIT_MAP_PINNED));
    char want[64];
    std::snprintf(want, sizeof(want), "codegen abi %u version %u build ", unsigned(VAN_UNIT_ABI_VERSION),
                  van_codegen_version());
    CHECK(std::strncmp(i.generator, want, std::strlen(want)) == 0);
    CHECK(std::strlen(i.generator) > std::strlen(want));    // the build follows
}

TEST(store_keeps_what_matches)
{
    Instance in;
    std::vector<std::string> lines;
    g_lines = &lines;
    const std::string fp = "Test/test_image/test:17/T1/1:user/test-keys";
    van_pack_native_info expect = expected_info(VAN_UNIT_MAP_PINNED, fp);
    const std::string dir = in.root + "/" + image_key(fp);
    mkdir(in.root.c_str(), 0755);
    mkdir(dir.c_str(), 0755);
    mkdir((in.root + "/0123456789abcdef").c_str(), 0755);    // another image's
    write_text(in.root + "/0123456789abcdef/pack-000001.dylib", "old");
    // a good pack (any certificate), one of another generator, of another
    // image, of a number other than its name's, a damaged one, a non-pack,
    // a leftover, and one whose load ended the process
    van_pack_native_info good = expect;
    good.sequence = 1;
    good.created = 1000;
    good.certificate_sha256[0] = 0x42;
    put_file(dir + "/pack-000001.dylib", synthetic_pack(good, 11));
    van_pack_native_info gen = expect;
    gen.sequence = 2;
    std::snprintf(gen.generator, sizeof(gen.generator), "codegen abi 1 build other");
    put_file(dir + "/pack-000002.dylib", synthetic_pack(gen, 12));
    van_pack_native_info img = expect;
    img.sequence = 3;
    std::snprintf(img.fingerprint, sizeof(img.fingerprint), "Other/image");
    put_file(dir + "/pack-000003.dylib", synthetic_pack(img, 13));
    van_pack_native_info seq = expect;
    seq.sequence = 9;
    put_file(dir + "/pack-000004.dylib", synthetic_pack(seq, 14));
    std::vector<uint8_t> cut = synthetic_pack(good, 15);
    cut.resize(cut.size() / 2);
    put_file(dir + "/pack-000005.dylib", cut);
    write_text(dir + "/pack-000006.dylib", "not a dylib");
    write_text(dir + "/pack-000007.dylib.tmp", "partial");
    van_pack_native_info killed = expect;
    killed.sequence = 8;
    put_file(dir + "/pack-000008.dylib", synthetic_pack(killed, 18));
    write_text(dir + "/pack-000008.dylib.attempt", "");
    write_text(dir + "/stray", "x");
    // a pack of format 1 (one code range per unit), as an earlier app left on a device: its header's
    // format field rewritten, everything else valid
    van_pack_native_info f1 = expect;
    f1.sequence = 9;
    std::vector<uint8_t> old_format = synthetic_pack(f1, 19);
    uint64_t at = 0;
    char err[128];
    REQUIRE(van_pack_native_header_offset(old_format.data(), old_format.size(), &at, err, sizeof(err)) == 0);
    REQUIRE(at + 12 <= old_format.size() && old_format[at + 8] == VAN_PACK_FORMAT_VERSION);
    old_format[at + 8] = 1;
    put_file(dir + "/pack-000009.dylib", old_format);

    Store s;
    std::string why;
    REQUIRE(s.open(in.root, expect, 2000, collect(), &why));
    REQUIRE(s.packs().size() == 1);
    CHECK_EQ(s.packs()[0].name, std::string("pack-000001.dylib"));
    CHECK_EQ(s.packs()[0].units, 1u);
    CHECK_EQ(s.packs()[0].certificate[0], uint8_t(0x42));
    CHECK_EQ(s.killed(), 1u);
    CHECK(!exists(in.root + "/0123456789abcdef"));
    CHECK(logged(lines, "another generator"));
    CHECK(logged(lines, "another image"));
    CHECK(logged(lines, "loading it ended the process"));
    CHECK(!exists(dir + "/pack-000009.dylib"));
    CHECK(logged(lines, "deleted pack-000009.dylib: pack: format 1, this reader knows 2"));
    const std::vector<std::string> left = names(dir);
    CHECK(left.size() == 2);   // the good pack and state.json
    CHECK(s.next_sequence() >= 2);
    g_lines = nullptr;
    remove_tree(in.root);
}

TEST(store_budget_state_and_disk)
{
    Instance in;
    const std::string fp = "Test/test_image/test:17/T1/1:user/test-keys";
    van_pack_native_info expect = expected_info(VAN_UNIT_MAP_PINNED, fp);
    Store s;
    std::string why;
    REQUIRE(s.open(in.root, expect, 100, collect(), &why));
    std::vector<std::vector<uint8_t>> files;
    for (uint64_t k = 1; k <= 3; k++) {
        van_pack_native_info i = expect;
        i.sequence = s.next_sequence();
        i.units = 1;
        files.push_back(synthetic_pack(i, 20 + k));
        uint64_t hoff = 0;
        REQUIRE(van_pack_native_header_offset(files.back().data(), files.back().size(), &hoff, nullptr, 0) == 0);
        REQUIRE(s.add(files.back().data(), files.back().size(), i, hoff, int64_t(100 + k), 0, &why));
    }
    CHECK_EQ(s.packs().size(), size_t(3));
    const uint64_t one = s.packs()[0].bytes;
    // the first one used last: the second goes first
    s.touch("pack-000001.dylib", 500);
    std::vector<std::string> over = s.over_budget(one * 2);
    CHECK((over == std::vector<std::string>{"pack-000002.dylib"}));
    over = s.over_budget(one);
    CHECK((over == std::vector<std::string>{"pack-000002.dylib", "pack-000003.dylib"}));
    CHECK(s.over_budget(one * 3).empty());
    REQUIRE(s.save(&why));
    // state.json keeps the order across an open
    Store again;
    REQUIRE(again.open(in.root, expect, 1000, collect(), &why));
    REQUIRE(again.find("pack-000001.dylib") != nullptr);
    CHECK_EQ(again.find("pack-000001.dylib")->last_used, int64_t(500));
    CHECK(again.next_sequence() >= 4);
    CHECK(again.next_sequence(100) == 101);
    // a pack that would leave too little free disk is refused
    van_pack_native_info i = expect;
    i.sequence = again.next_sequence();
    const std::vector<uint8_t> f = synthetic_pack(i, 40);
    CHECK(!again.add(f.data(), f.size(), i, 0, 2000, uint64_t(1) << 62, &why));
    CHECK(why.rfind("low disk", 0) == 0);
    // forget: nothing left of any image
    again.forget(collect());
    CHECK(again.packs().empty());
    CHECK_EQ(names(in.root).size(), size_t(1));   // the image's directory, empty but for state.json
}

// The pipeline's thread started and stopped from three threads at once:
// the API's (configure off and on: the application's switch), the boot
// thread's before_run() and the host's run_ending() (a reboot or a stop
// while the user toggles). Each start and stop is serialised: no thread
// joins the worker while another joins or replaces it (std::thread's join
// of a joined thread ends the process). Linux starts no worker (no packs
// load there): it checks that nothing deadlocks.
TEST(the_worker_started_and_stopped_from_three_threads)
{
    Instance in;
    NativeCode nc(in.dir, in.root, [](const std::string&) {});
    Config on;
    on.enabled = true;
    on.round_ms = 1;
    on.reserve = 0;
    Config off = on;
    off.enabled = false;
    nc.configure(on);
    std::atomic<bool> done{false};
    std::atomic<uint64_t> pairs{0};
    std::thread toggler([&] {
        for (int i = 0; i < 3000 && !(i > 200 && pairs.load() > 400); i++) {
            nc.configure(off);
            nc.configure(on);
        }
        done = true;
    });
    std::thread ender([&] {
        while (!done) nc.run_ending();
    });
    while (!done) {
        nc.before_run();
        nc.run_ending();
        pairs++;
    }
    toggler.join();
    ender.join();
    nc.configure(off);
    std::fprintf(stderr, "  %llu before_run/run_ending pairs against the toggles\n",
                 static_cast<unsigned long long>(pairs.load()));
    CHECK(pairs.load() > 0);
    CHECK(nc.status().activity == Activity::Off);
}

#if defined(__APPLE__) && defined(__aarch64__)

namespace {

// ---- a guest page on an engine of its own ----

constexpr uint64_t kCode = 0x40000000, kData = 0x50000000;
alignas(16384) uint8_t g_ram[4 * 16384];
uint8_t* const g_code = g_ram;
uint8_t* const g_data = g_ram + 16384;

uint32_t movz(uint32_t rd, uint32_t imm) { return 0xD2800000u | (imm << 5) | rd; }
uint32_t addr(uint32_t rd, uint32_t rn, uint32_t rm) { return 0x8B000000u | (rm << 16) | (rn << 5) | rd; }
uint32_t addi(uint32_t rd, uint32_t rn, uint32_t imm) { return 0x91000000u | (imm << 10) | (rn << 5) | rd; }
uint32_t subsi(uint32_t rd, uint32_t rn, uint32_t imm) { return 0xF1000000u | (imm << 10) | (rn << 5) | rd; }
uint32_t str8(uint32_t rt, uint32_t rn, uint32_t off) { return 0xF9000000u | ((off / 8) << 10) | (rn << 5) | rt; }
uint32_t ldr8(uint32_t rt, uint32_t rn, uint32_t off) { return 0xF9400000u | ((off / 8) << 10) | (rn << 5) | rt; }
uint32_t bl(int32_t words) { return 0x94000000u | (uint32_t(words) & 0x3ffffff); }
uint32_t bne(int32_t words) { return 0x54000000u | ((uint32_t(words) & 0x7ffff) << 5) | 1; }
uint32_t brk(uint32_t imm) { return 0xD4200000u | (imm << 5); }
constexpr uint32_t kRet = 0xD65F03C0u;

void make_program()
{
    auto* w = reinterpret_cast<uint32_t*>(g_code);
    for (int i = 0; i < 1024; i++) w[i] = brk(1);
    // x0 = sum, x1 = counter; 5000 times: x0 += x1; [x2+8] = x0; bl f; then brk #0
    // f: ldr x3, [x2, #8]; add x0, x3, #1; ret
    const uint32_t p[] = {movz(0, 0), movz(1, 5000), addr(0, 0, 1), str8(0, 2, 8), bl(4), subsi(1, 1, 1),
                          bne(-4),    brk(0),        ldr8(3, 2, 8), addi(0, 3, 1), kRet};
    std::memcpy(w, p, sizeof(p));
}

int provider(void*, uint64_t va, uint32_t, van_page* out)
{
    if (va == kCode) {
        out->host = g_code;
        out->prot = VAN_PROT_READ | VAN_PROT_EXEC;
        return 0;
    }
    if (va == kData) {
        out->host = g_data;
        out->prot = VAN_PROT_READ | VAN_PROT_WRITE;
        return 0;
    }
    return -1;
}

bool readable(const void* page)
{
    const auto* p = static_cast<const uint8_t*>(page);
    return p >= g_ram && p + 4096 <= g_ram + sizeof(g_ram);
}

Frames frames()
{
    Frames f;
    f.ram = g_ram;
    f.ram_size = sizeof(g_ram);
    f.readable = readable;
    return f;
}

struct RunResult {
    uint64_t value = 0;
    uint64_t entries = 0;
};

RunResult run(van_engine* e)
{
    const van_mmu_ops ops{&provider};
    van_aspace* as = van_aspace_create(e, &ops, nullptr);
    van_cpu* cpu = van_cpu_create(e);
    van_cpu_set_aspace(cpu, as);
    std::memset(g_data, 0, 4096);
    van_cpu_state s;
    van_cpu_state_init(&s);
    s.pc = kCode;
    s.x[2] = kData;
    s.sp = kData + 4096;
    van_exit ex{};
    CHECK_EQ(van_run(cpu, &s, 0, &ex), uint32_t(VAN_EXIT_BREAKPOINT));
    van_stats st{};
    van_cpu_get_stats(cpu, &st);
    uint64_t mem = 0;
    std::memcpy(&mem, g_data + 8, 8);
    RunResult r;
    r.value = s.x[0] ^ (s.x[1] << 32) ^ (mem * 0x9e3779b97f4a7c15ull) ^ s.pc;
    r.entries = st.rgn_enters;
    van_cpu_destroy(cpu);
    van_aspace_destroy(as);
    return r;
}

uint64_t gadgets_result()
{
    van_engine* e = van_engine_create(nullptr);
    const uint64_t v = run(e).value;
    van_engine_destroy(e);
    return v;
}

Config test_config()
{
    Config c;
    c.enabled = true;
    c.round_ms = 0;              // no thread: the test runs the rounds
    c.min_samples = 1;
    c.auto_min_pages = 1u << 30; // no automatic generation
    c.reserve = 0;
    return c;
}

// One run of the pipeline: before_run, an engine, samples of the program's
// block starts, the rounds; the guest then run once
struct Run {
    NativeCode& nc;
    van_engine* e = nullptr;
    explicit Run(NativeCode& n) : nc(n)
    {
        nc.before_run();
        van_engine_config cfg{};
        cfg.code_invalidated = [](void* ctx, uint64_t, const void* page) {
            static_cast<NativeCode*>(ctx)->code_written(page);
        };
        cfg.hook_ctx = &nc;
        e = van_engine_create(&cfg);
        nc.engine_created(e, 1, frames());
    }
    void samples()
    {
        for (uint32_t w : {0u, 2u, 8u, 2u}) nc.sample(0, g_code, w, VAN_PROT_READ | VAN_PROT_EXEC);
        nc.run_round();
    }
    bool generate()
    {
        std::string why;
        if (!nc.generate_now(&why)) return false;
        nc.run_round();
        return true;
    }
    ~Run()
    {
        nc.run_ending();
        van_engine_destroy(e);
    }
};

// ---- a throwaway identity: a leaf named as issued by Apple's WWDR G3 (no
// Team ID; its signature filler), its key made now in this process ----

void der(std::vector<uint8_t>& out, uint8_t tag, const std::vector<uint8_t>& body)
{
    out.push_back(tag);
    const size_t n = body.size();
    if (n < 128) {
        out.push_back(uint8_t(n));
    } else if (n < 256) {
        out.push_back(0x81);
        out.push_back(uint8_t(n));
    } else {
        out.push_back(0x82);
        out.push_back(uint8_t(n >> 8));
        out.push_back(uint8_t(n));
    }
    out.insert(out.end(), body.begin(), body.end());
}
std::vector<uint8_t> tlv(uint8_t tag, const std::vector<uint8_t>& body)
{
    std::vector<uint8_t> o;
    der(o, tag, body);
    return o;
}
std::vector<uint8_t> cat(std::initializer_list<std::vector<uint8_t>> parts)
{
    std::vector<uint8_t> o;
    for (const auto& p : parts) o.insert(o.end(), p.begin(), p.end());
    return o;
}
std::vector<uint8_t> bytes(const std::string& s) { return std::vector<uint8_t>(s.begin(), s.end()); }

// the WWDR G3 certificate's subject Name, from pack/'s copy of it
std::vector<uint8_t> wwdr_subject()
{
    std::ifstream in(VAN_PACK_DATA_DIR "/AppleWWDRCAG3.cer", std::ios::binary);
    const std::vector<uint8_t> c((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    REQUIRE(c.size() > 100);
    // Certificate SEQ > tbs SEQ > [0] version, serial, algorithm, issuer, validity, subject
    size_t at = 0;
    auto header = [&](size_t& p, size_t* len) {
        p++;   // tag
        size_t n = c[p++];
        if (n & 0x80) {
            const size_t k = n & 0x7f;
            n = 0;
            for (size_t i = 0; i < k; i++) n = n << 8 | c[p++];
        }
        *len = n;
    };
    size_t len = 0;
    header(at, &len);   // Certificate
    header(at, &len);   // tbs
    for (int field = 0; field < 5; field++) {
        size_t start = at;
        header(at, &len);
        at += len;
        (void)start;
    }
    const size_t subject = at;
    header(at, &len);
    return std::vector<uint8_t>(c.begin() + long(subject), c.begin() + long(at + len));
}

std::string utc(int64_t t)
{
    std::time_t tt = static_cast<std::time_t>(t);
    std::tm tm{};
    gmtime_r(&tt, &tm);
    char b[32];
    std::strftime(b, sizeof(b), "%y%m%d%H%M%SZ", &tm);
    return b;
}

class TestIdentity final : public Identity {
public:
    // ec: the certificate names an EC P-256 public key (a valid
    // certificate whose key is not RSA; its signatures stay RSA)
    explicit TestIdentity(int64_t not_after, bool ec = false)
    {
        const void* keys[] = {kSecAttrKeyType, kSecAttrKeySizeInBits};
        int bits = 2048;
        CFNumberRef n = CFNumberCreate(nullptr, kCFNumberIntType, &bits);
        const void* values[] = {kSecAttrKeyTypeRSA, n};
        CFDictionaryRef attrs = CFDictionaryCreate(nullptr, keys, values, 2, &kCFTypeDictionaryKeyCallBacks,
                                                   &kCFTypeDictionaryValueCallBacks);
        key_ = SecKeyCreateRandomKey(attrs, nullptr);
        CFRelease(attrs);
        CFRelease(n);
        REQUIRE(key_ != nullptr);
        SecKeyRef pub = SecKeyCopyPublicKey(key_);
        CFDataRef rsa = SecKeyCopyExternalRepresentation(pub, nullptr);
        std::vector<uint8_t> rsapub(CFDataGetBytePtr(rsa), CFDataGetBytePtr(rsa) + CFDataGetLength(rsa));
        CFRelease(rsa);
        CFRelease(pub);
        const std::vector<uint8_t> sha256rsa = tlv(0x30, cat({tlv(0x06, {0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x01, 0x01, 0x0b}),
                                                             tlv(0x05, {})}));
        const std::vector<uint8_t> rsa_alg = tlv(0x30, cat({tlv(0x06, {0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x01, 0x01, 0x01}),
                                                           tlv(0x05, {})}));
        std::vector<uint8_t> bits_body = {0};
        bits_body.insert(bits_body.end(), rsapub.begin(), rsapub.end());
        std::vector<uint8_t> spki = tlv(0x30, cat({rsa_alg, tlv(0x03, bits_body)}));
        if (ec) {
            // id-ecPublicKey, prime256v1; an uncompressed point
            const std::vector<uint8_t> ec_alg = tlv(0x30, cat({tlv(0x06, {0x2a, 0x86, 0x48, 0xce, 0x3d, 0x02, 0x01}),
                                                               tlv(0x06, {0x2a, 0x86, 0x48, 0xce, 0x3d, 0x03, 0x01, 0x07})}));
            std::vector<uint8_t> point = {0, 0x04};
            point.resize(2 + 64, 0x11);
            spki = tlv(0x30, cat({ec_alg, tlv(0x03, point)}));
        }
        const std::vector<uint8_t> cn = tlv(0x31, tlv(0x30, cat({tlv(0x06, {0x55, 0x04, 0x03}),
                                                                  tlv(0x0c, bytes("Throwaway native-code test"))})));
        const std::vector<uint8_t> subject = tlv(0x30, cn);
        const int64_t now = std::time(nullptr);
        const std::vector<uint8_t> validity =
            tlv(0x30, cat({tlv(0x17, bytes(utc(now - 86400))), tlv(0x17, bytes(utc(not_after)))}));
        const std::vector<uint8_t> tbs =
            tlv(0x30, cat({tlv(0xa0, tlv(0x02, {0x02})), tlv(0x02, {0x01, 0x23, 0x45}), sha256rsa, wwdr_subject(),
                           validity, subject, spki}));
        std::vector<uint8_t> sig = {0};
        sig.resize(257, 0x5a);
        certificate_ = tlv(0x30, cat({tbs, sha256rsa, tlv(0x03, sig)}));
    }
    ~TestIdentity() override
    {
        if (key_) CFRelease(key_);
    }
    bool certificate(std::vector<uint8_t>* der) override
    {
        *der = certificate_;
        return true;
    }
    bool sign(const uint8_t* message, size_t len, const uint8_t*, std::vector<uint8_t>* signature) override
    {
        CFDataRef m = CFDataCreate(nullptr, message, CFIndex(len));
        CFDataRef s = SecKeyCreateSignature(key_, kSecKeyAlgorithmRSASignatureMessagePKCS1v15SHA256, m, nullptr);
        CFRelease(m);
        if (!s) return false;
        signature->assign(CFDataGetBytePtr(s), CFDataGetBytePtr(s) + CFDataGetLength(s));
        CFRelease(s);
        signs++;
        return true;
    }
    std::vector<uint8_t> certificate_;
    int signs = 0;

private:
    SecKeyRef key_ = nullptr;
};

class BrokenIdentity final : public Identity {
public:
    bool certificate(std::vector<uint8_t>* der) override
    {
        *der = {0x30, 0x03, 0x02, 0x01, 0x00};
        return true;
    }
    bool sign(const uint8_t*, size_t, const uint8_t*, std::vector<uint8_t>*) override { return false; }
};

}  // namespace

TEST(whole_path_units_run_with_the_gadgets_result)
{
    make_program();
    const uint64_t want = gadgets_result();
    Instance in;
    std::vector<std::string> lines;
    g_lines = &lines;
    {
        NativeCode nc(in.dir, in.root, collect());
        nc.configure(test_config());
        {
            Run r(nc);
            CHECK(nc.sampling());
            const RunResult gadgets = run(r.e);
            CHECK_EQ(gadgets.value, want);
            CHECK_EQ(gadgets.entries, uint64_t(0));
            r.samples();
            Status s = nc.status();
            CHECK_EQ(s.samples, uint64_t(4));
            CHECK_EQ(s.hot_pages, 1u);
            REQUIRE(r.generate());
            s = nc.status();
            CHECK(s.problem == Problem::None);
            CHECK_EQ(s.packs, 1u);
            CHECK_EQ(s.packs_loaded, 1u);
            CHECK_EQ(s.units, 1u);
            CHECK(s.last_generation > 0);
            CHECK(s.bytes > 0);
            CHECK(logged(lines, "made pack-000001.dylib: 1 units"));
            const RunResult units = run(r.e);
            CHECK_EQ(units.value, want);
            CHECK(units.entries > 0);
            // the frame is covered now: its samples count as such
            r.samples();
            CHECK(nc.status().samples_covered > 0);
            CHECK_EQ(nc.status().hot_pages, 0u);
            // the vCPUs' counters as the host reports them, the pipeline's time
            nc.vcpu_counters(0, 7, 512, 300000);
            s = nc.status();
            CHECK_EQ(s.region_entries, uint64_t(7));
            CHECK_EQ(s.sampling_ns, uint64_t(300000));
            CHECK(s.pipeline_ns > 0);
        }
        CHECK(nc.status().activity == Activity::Idle);
        CHECK(logged(lines, "the vCPUs took 512 samples in 0.3 ms (586 ns each)"));
    }
    // the header of the loaded image compared again (its file may have
    // changed since its header was read alone): another image's, generator's
    // or certificate's is refused after dlopen, without a refusal of the system
    {
        std::string fp, why;
        REQUIRE(image_fingerprint(in.dir, &fp, &why));
        const std::string path = in.root + "/" + image_key(fp) + "/pack-000001.dylib";
        van_pack_native_info expect = expected_info(VAN_UNIT_MAP_PINNED, fp);
        Loaded same;
        bool refused = true;
        REQUIRE(load_pack(path, expect, &same, &refused, &why));
        CHECK(!refused);
        CHECK_EQ(same.units.size(), size_t(1));
        close_pack(&same);
        van_pack_native_info other = expect;
        std::snprintf(other.fingerprint, sizeof(other.fingerprint), "Other/image");
        Loaded l;
        CHECK(!load_pack(path, other, &l, &refused, &why));
        CHECK(!refused);
        CHECK(why.find("its header names another image") != std::string::npos);
        CHECK(l.handle == nullptr);
        other = expect;
        other.certificate_sha256[0] ^= 1;
        CHECK(!load_pack(path, other, &l, &refused, &why));
        CHECK(why.find("its header names another signing certificate") != std::string::npos);
    }
    // the next launch: the pack from disk, checked and registered at the engine's creation
    {
        NativeCode nc(in.dir, in.root, collect());
        nc.configure(test_config());
        Run r(nc);
        const Status s = nc.status();
        CHECK_EQ(s.packs_loaded, 1u);
        const RunResult units = run(r.e);
        CHECK_EQ(units.value, want);
        CHECK(units.entries > 0);
    }
    // off: nothing registered, the gadgets' result
    {
        NativeCode nc(in.dir, in.root, collect());
        Config c = test_config();
        c.enabled = false;
        nc.configure(c);
        Run r(nc);
        CHECK(!nc.sampling());
        const RunResult g = run(r.e);
        CHECK_EQ(g.value, want);
        CHECK_EQ(g.entries, uint64_t(0));
        CHECK(nc.status().activity == Activity::Off);
        // on during the run: the pack registered at once, the profile collected
        nc.configure(test_config());
        CHECK_EQ(nc.status().packs_loaded, 1u);
        CHECK(nc.status().activity == Activity::Profiling);
        CHECK(nc.status().last_generation > 0);
        CHECK(nc.sampling());
        CHECK(run(r.e).entries > 0);
        // forget: unregistered and deleted, the gadgets' result again
        std::string why;
        CHECK(nc.forget(&why));
        CHECK_EQ(nc.status().packs, 0u);
        const RunResult after = run(r.e);
        CHECK_EQ(after.value, want);
        CHECK_EQ(after.entries, uint64_t(0));
    }
    g_lines = nullptr;
}

TEST(code_the_guest_writes_is_not_generated)
{
    make_program();
    Instance in;
    NativeCode nc(in.dir, in.root, collect());
    nc.configure(test_config());
    Run r(nc);
    nc.code_written(g_code);   // as IC IVAU on it
    r.samples();
    CHECK(r.generate());
    CHECK_EQ(nc.status().packs, 0u);
    CHECK_EQ(nc.status().hot_pages, 0u);
    // the kernel freed the frame: it may be generated again
    nc.frames_changed(0, g_code, 4096);
    r.samples();
    CHECK(r.generate());
    CHECK_EQ(nc.status().packs, 1u);
}

TEST(a_writable_and_executable_page_is_not_generated)
{
    make_program();
    Instance in;
    NativeCode nc(in.dir, in.root, collect());
    nc.configure(test_config());
    Run r(nc);
    // samples of the frame through a mapping the guest may write (a JIT's
    // RWX region): never generated, whatever its other samples
    for (uint32_t w : {0u, 2u, 8u}) nc.sample(0, g_code, w, VAN_PROT_READ | VAN_PROT_WRITE | VAN_PROT_EXEC);
    r.samples();
    CHECK(r.generate());
    CHECK_EQ(nc.status().packs, 0u);
    CHECK_EQ(nc.status().hot_pages, 0u);
    // the kernel freed or wrote the frame: it starts again from nothing
    nc.frames_changed(0, g_code, 4096);
    r.samples();
    CHECK(r.generate());
    CHECK_EQ(nc.status().packs, 1u);
}

TEST(fallbacks_leave_the_gadgets_result)
{
    make_program();
    const uint64_t want = gadgets_result();
    Instance in;
    std::vector<std::string> lines;
    g_lines = &lines;
    // low disk: no pack, the problem said, the guest on gadgets
    {
        NativeCode nc(in.dir, in.root, collect());
        Config c = test_config();
        c.reserve = uint64_t(1) << 62;
        nc.configure(c);
        Run r(nc);
        r.samples();
        REQUIRE(r.generate());
        const Status s = nc.status();
        CHECK(s.problem == Problem::Disk);
        CHECK_EQ(s.packs, 0u);
        CHECK(std::string(s.error).find("low disk") != std::string::npos);
        CHECK_EQ(run(r.e).value, want);
    }
    // an identity whose certificate cannot be read: nothing made
    {
        NativeCode nc(in.dir, in.root, collect());
        nc.configure(test_config());
        nc.set_identity(std::make_shared<BrokenIdentity>());
        Run r(nc);
        r.samples();
        REQUIRE(r.generate());
        CHECK(nc.status().problem == Problem::IdentityInvalid);
        CHECK_EQ(nc.status().packs, 0u);
        CHECK_EQ(run(r.e).value, want);
    }
    // an identity whose certificate is valid but whose key is not RSA (an
    // embedder without the application's profile check): nothing made
    {
        auto ec = std::make_shared<TestIdentity>(std::time(nullptr) + 7 * 86400, true);
        const CertificateFacts f = certificate_facts(ec->certificate_);
        REQUIRE(f.valid);
        CHECK_EQ(f.rsa_bits, 0u);
        NativeCode nc(in.dir, in.root, collect());
        nc.configure(test_config());
        nc.set_identity(ec);
        Run r(nc);
        CHECK(nc.status().problem == Problem::IdentityInvalid);
        r.samples();
        REQUIRE(r.generate());
        CHECK(nc.status().problem == Problem::IdentityInvalid);
        CHECK(nc.status().error.find("not RSA") != std::string::npos);
        CHECK_EQ(nc.status().packs, 0u);
        CHECK_EQ(ec->signs, 0);
        CHECK_EQ(run(r.e).value, want);
    }
    // an expired identity given before native code is turned on during a
    // run: its problem in the status at once, nothing made
    {
        NativeCode nc(in.dir, in.root, collect());
        Config off = test_config();
        off.enabled = false;
        nc.configure(off);
        nc.set_identity(std::make_shared<TestIdentity>(std::time(nullptr) - 3600));
        Run r(nc);
        nc.configure(test_config());
        CHECK(nc.status().problem == Problem::IdentityExpired);
        CHECK(nc.status().activity == Activity::Profiling);
        r.samples();
        REQUIRE(r.generate());
        CHECK_EQ(nc.status().packs, 0u);
        CHECK_EQ(run(r.e).value, want);
    }
    // an expired identity: nothing made, its end in the status
    {
        NativeCode nc(in.dir, in.root, collect());
        nc.configure(test_config());
        const int64_t ended = std::time(nullptr) - 3600;
        nc.set_identity(std::make_shared<TestIdentity>(ended));
        Run r(nc);
        r.samples();
        REQUIRE(r.generate());
        const Status s = nc.status();
        CHECK(s.problem == Problem::IdentityExpired);
        CHECK(s.identity_expiry > 0 && s.identity_expiry <= std::time(nullptr));
        CHECK_EQ(s.packs, 0u);
        CHECK_EQ(run(r.e).value, want);
    }
    // an unsigned pack with a good header: dlopen refuses it, it is deleted
    {
        std::string fp, why;
        REQUIRE(image_fingerprint(in.dir, &fp, &why));
        const van_pack_native_info expect = expected_info(VAN_UNIT_MAP_PINNED, fp);
        Store s;
        REQUIRE(s.open(in.root, expect, 1, collect(), &why));
        van_pack_native_info i = expect;
        i.sequence = s.next_sequence(1000);
        const std::vector<uint8_t> f = synthetic_pack(i, 77);
        uint64_t hoff = 0;
        REQUIRE(van_pack_native_header_offset(f.data(), f.size(), &hoff, nullptr, 0) == 0);
        REQUIRE(s.add(f.data(), f.size(), i, hoff, 1, 0, &why));
        NativeCode nc(in.dir, in.root, collect());
        nc.configure(test_config());
        Run r(nc);
        const Status st = nc.status();
        CHECK(st.problem == Problem::Refused);
        CHECK_EQ(st.packs, 0u);
        CHECK_EQ(run(r.e).value, want);
    }
    // a marker left by a load that ended the process: that pack is deleted and said
    {
        NativeCode nc(in.dir, in.root, collect());
        nc.configure(test_config());
        {
            Run r(nc);
            r.samples();
            REQUIRE(r.generate());
            REQUIRE(nc.status().packs == 1u);
        }
        const std::string dir = in.root + "/" + image_key("Test/test_image/test:17/T1/1:user/test-keys");
        std::string pack;
        for (const std::string& n : names(dir))
            if (n.rfind("pack-", 0) == 0) pack = n;
        write_text(dir + "/" + pack + ".attempt", "");
        {
            // found when native code is turned on during a run as well
            NativeCode later(in.dir, in.root, collect());
            Config off = test_config();
            off.enabled = false;
            later.configure(off);
            Run r(later);
            later.configure(test_config());
            CHECK(later.status().problem == Problem::Killed);
            CHECK_EQ(later.status().packs, 0u);
            CHECK_EQ(run(r.e).value, want);
        }
        {
            Run r(nc);
            r.samples();
            REQUIRE(r.generate());
            REQUIRE(nc.status().packs == 1u);
        }
        pack.clear();
        for (const std::string& n : names(dir))
            if (n.rfind("pack-", 0) == 0 && n.find(".attempt") == std::string::npos) pack = n;
        write_text(dir + "/" + pack + ".attempt", "");
        NativeCode next(in.dir, in.root, collect());
        next.configure(test_config());
        Run r(next);
        const Status s = next.status();
        CHECK(s.problem == Problem::Killed);
        CHECK_EQ(s.packs, 0u);
        CHECK_EQ(run(r.e).value, want);
    }
    // another image: its packs dropped
    {
        NativeCode nc(in.dir, in.root, collect());
        nc.configure(test_config());
        {
            Run r(nc);
            r.samples();
            REQUIRE(r.generate());
        }
        in.set_fingerprint("Test/test_image/test:17/T2/2:user/test-keys");
        NativeCode next(in.dir, in.root, collect());
        next.configure(test_config());
        Run r(next);
        CHECK_EQ(next.status().packs, 0u);
        CHECK(logged(lines, "dropped the packs of another image"));
        CHECK_EQ(run(r.e).value, want);
    }
    g_lines = nullptr;
}

TEST(a_new_identity_signs_the_packs_again)
{
    make_program();
    const uint64_t want = gadgets_result();
    Instance in;
    std::vector<std::string> lines;
    g_lines = &lines;
    // made ad hoc
    {
        NativeCode nc(in.dir, in.root, collect());
        nc.configure(test_config());
        Run r(nc);
        r.samples();
        REQUIRE(r.generate());
        REQUIRE(nc.status().packs == 1u);
    }
    const std::string dir = in.root + "/" + image_key("Test/test_image/test:17/T1/1:user/test-keys");
    const std::string pack = dir + "/pack-000001.dylib";
    // an identity now: signed again before it loads, its header naming the certificate
    auto id = std::make_shared<TestIdentity>(std::time(nullptr) + 7 * 86400);
    {
        NativeCode nc(in.dir, in.root, collect());
        nc.configure(test_config());
        nc.set_identity(id);
        Run r(nc);
        CHECK(logged(lines, "signed pack-000001.dylib again"));
        CHECK(id->signs >= 1);
        const Status s = nc.status();
        CHECK(s.identity_expiry > std::time(nullptr));
        CHECK_EQ(s.packs, 1u);
        std::ifstream f(pack, std::ios::binary);
        const std::vector<uint8_t> file((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        van_pack_native_info info;
        REQUIRE(van_pack_native_read_file(file.data(), file.size(), &info, nullptr, 0, nullptr, nullptr, 0) == 0);
        const CertificateFacts c = certificate_facts(id->certificate_);
        CHECK(std::memcmp(info.certificate_sha256, c.sha256.data(), 32) == 0);
        van_pack_signature_info sig;
        REQUIRE(van_pack_signature_read(file.data(), file.size(), &sig, nullptr, 0) == 0);
        CHECK(sig.has_cms == 1);
        // a pack made now is signed with it too
        CHECK_EQ(run(r.e).value, want);
    }
    g_lines = nullptr;
}

namespace {

// More guest pages (pipeline tests only: the guest runs page A): page A's
// bytes with another loop count, so their units' digests differ
uint8_t* other_page(int k)
{
    uint8_t* p = g_ram + 4096 * k;
    std::memcpy(p, g_code, 4096);
    reinterpret_cast<uint32_t*>(p)[1] = movz(1, 5000 - 1000 * uint32_t(k));
    return p;
}
uint8_t* page_b() { return other_page(1); }
uint8_t* page_c() { return other_page(2); }

void sample_page(NativeCode& nc, const uint8_t* page)
{
    for (uint32_t w : {0u, 2u, 8u}) nc.sample(0, page, w, VAN_PROT_READ | VAN_PROT_EXEC);
    nc.run_round();
}
void sample_b(NativeCode& nc) { sample_page(nc, page_b()); }

size_t count(const std::vector<std::string>& lines, const std::string& part)
{
    size_t n = 0;
    for (const std::string& l : lines)
        if (l.find(part) != std::string::npos) n++;
    return n;
}

// What a pack of page's unit adds to its file, as the pipeline estimates it
uint64_t unit_bytes(const uint8_t* page)
{
    int err = 0;
    Generated g = generate_unit(page, {0, 2, 8}, VAN_UNIT_MAP_PINNED, &err);
    REQUIRE(g.unit != nullptr);
    const uint64_t n = pack_unit_bytes(g);
    std::vector<Generated> one{g};
    free_units(one);
    return n;
}

}  // namespace

// A merge of more than max_packs packs that cannot be written (low disk)
// waits: the disk checked before the merged pack is built and signed, one
// failure, then nothing until the deadline; a merge that can be written
// leaves one pack, which the next run loads
TEST(a_merge_waits_after_a_failure_and_the_next_run_loads_it)
{
    make_program();
    const uint64_t want = gadgets_result();
    Instance in;
    std::vector<std::string> lines;
    g_lines = &lines;
    {
        NativeCode nc(in.dir, in.root, collect());
        Config c = test_config();
        c.max_packs = 1;
        nc.configure(c);
        Run r(nc);
        r.samples();
        REQUIRE(r.generate());
        sample_b(nc);
        REQUIRE(r.generate());
        REQUIRE(nc.status().packs_loaded == 2u);
        c.reserve = uint64_t(1) << 62;   // the disk is low from here on
        nc.configure(c);
        for (int k = 0; k < 6; k++) nc.run_round();
        CHECK_EQ(count(lines, "the packs could not be merged: low disk"), size_t(1));
        CHECK_EQ(count(lines, "merged pack could not be written"), size_t(0));
        CHECK(nc.status().problem == Problem::Disk);
        CHECK_EQ(nc.status().packs, 2u);
        CHECK_EQ(run(r.e).value, want);
    }
    {
        // the next run with room: merged into one pack of both units
        NativeCode nc(in.dir, in.root, collect());
        Config c = test_config();
        c.max_packs = 1;
        nc.configure(c);
        Run r(nc);
        REQUIRE(nc.status().packs_loaded == 2u);
        nc.run_round();
        CHECK_EQ(count(lines, "merged 2 packs into one of 2 units"), size_t(1));
        CHECK_EQ(nc.status().packs, 1u);
        // this run keeps the old packs' units registered
        CHECK_EQ(nc.status().packs_loaded, 2u);
        CHECK(run(r.e).entries > 0);
        nc.run_round();
        CHECK_EQ(count(lines, "merged 2 packs"), size_t(1));
    }
    {
        NativeCode nc(in.dir, in.root, collect());
        nc.configure(test_config());
        Run r(nc);
        const Status s = nc.status();
        CHECK_EQ(s.packs, 1u);
        CHECK_EQ(s.packs_loaded, 1u);
        CHECK_EQ(s.units, 2u);
        const RunResult units = run(r.e);
        CHECK_EQ(units.value, want);
        CHECK(units.entries > 0);
    }
    g_lines = nullptr;
}

// The budget holds every pack made: a batch stops before its pack would
// outgrow it (that pack was deleted as it was written, and made again at
// every interval); a budget that holds no pack says so and makes nothing
TEST(a_pack_is_never_larger_than_the_budget)
{
    make_program();
    const uint64_t want = gadgets_result();
    const uint64_t ua = unit_bytes(g_code), ub = unit_bytes(page_b());
    Instance in;
    std::vector<std::string> lines;
    g_lines = &lines;
    {
        NativeCode nc(in.dir, in.root, collect());
        Config c = test_config();
        c.budget = 1024;
        nc.configure(c);
        Run r(nc);
        r.samples();
        REQUIRE(r.generate());
        Status s = nc.status();
        CHECK(s.problem == Problem::Disk);
        CHECK(s.error.find("holds no pack") != std::string::npos);
        CHECK_EQ(s.packs, 0u);
        CHECK_EQ(count(lines, "made pack-"), size_t(0));
        // room for the fixed part but not the hottest page's unit
        c.budget = kPackFixedBytes + ua / 2;
        nc.configure(c);
        REQUIRE(r.generate());
        s = nc.status();
        CHECK(s.problem == Problem::Disk);
        CHECK(s.error.find("holds no pack of the hottest page") != std::string::npos);
        CHECK_EQ(count(lines, "made pack-"), size_t(0));
        CHECK_EQ(count(lines, "deleted pack-"), size_t(0));
        CHECK_EQ(run(r.e).value, want);
    }
    {
        // room for one of the two hot pages: the hotter one, loaded; the other waits
        NativeCode nc(in.dir, in.root, collect());
        Config c = test_config();
        c.budget = kPackFixedBytes + std::max(ua, ub) + std::min(ua, ub) / 2;
        nc.configure(c);
        Run r(nc);
        r.samples();
        r.samples();
        sample_b(nc);
        REQUIRE(r.generate());
        nc.run_round();
        const Status s = nc.status();
        CHECK(s.problem == Problem::None);
        CHECK_EQ(s.packs, 1u);
        CHECK_EQ(s.packs_loaded, 1u);
        CHECK_EQ(s.units, 1u);
        CHECK_EQ(s.hot_pages, 1u);
        CHECK(s.bytes <= kPackFixedBytes + ua);   // the estimate bounds the file
        CHECK_EQ(count(lines, "deleted pack-"), size_t(0));
        const RunResult units = run(r.e);
        CHECK_EQ(units.value, want);
        CHECK(units.entries > 0);
        std::fprintf(stderr, "  one unit's pack: %llu bytes, estimated at most %llu\n",
                     static_cast<unsigned long long>(s.bytes), static_cast<unsigned long long>(kPackFixedBytes + ua));
    }
    {
        // signed with an identity (the CMS with the leaf and Apple's chain):
        // the bound holds for the pack of both pages too
        NativeCode nc(in.dir, in.root, collect());
        Config c = test_config();
        nc.configure(c);
        auto id = std::make_shared<TestIdentity>(std::time(nullptr) + 7 * 86400);
        nc.set_identity(id);
        nc.forget(nullptr);
        Run r(nc);
        r.samples();
        sample_b(nc);
        REQUIRE(r.generate());
        const Status s = nc.status();
        CHECK(s.problem == Problem::None);
        CHECK_EQ(s.units, 2u);
        CHECK(id->signs >= 1);
        CHECK(s.bytes <= kPackFixedBytes + ua + ub);
        std::fprintf(stderr, "  two units' pack signed with an identity: %llu bytes, estimated at most %llu\n",
                     static_cast<unsigned long long>(s.bytes),
                     static_cast<unsigned long long>(kPackFixedBytes + ua + ub));
    }
    g_lines = nullptr;
}

// A pack deleted for the budget during a run: its units unregistered and
// its frames candidates again (their samples no longer counted as covered),
// made again by the next generation
TEST(a_pack_deleted_for_the_budget_leaves_its_frames_candidates)
{
    make_program();
    const uint64_t want = gadgets_result();
    Instance in;
    std::vector<std::string> lines;
    g_lines = &lines;
    NativeCode nc(in.dir, in.root, collect());
    Config c = test_config();
    nc.configure(c);
    Run r(nc);
    r.samples();
    REQUIRE(r.generate());
    REQUIRE(nc.status().packs_loaded == 1u);
    const uint64_t one = nc.status().bytes;
    CHECK(run(r.e).entries > 0);
    r.samples();
    CHECK(nc.status().samples_covered > 0);
    sample_b(nc);
    REQUIRE(r.generate());
    REQUIRE(nc.status().packs_loaded == 2u);
    // a budget a pack of page C fits, which three packs pass: C's deletes
    // the least recently used, page A's
    c.budget = std::max(kPackFixedBytes + unit_bytes(page_c()), 2 * one + one / 2);
    REQUIRE(c.budget < 3 * one);
    nc.configure(c);
    sample_page(nc, page_c());
    REQUIRE(r.generate());
    CHECK_EQ(count(lines, "deleted pack-000001.dylib: the image's packs passed the budget"), size_t(1));
    CHECK_EQ(nc.status().packs, 2u);
    CHECK_EQ(nc.status().packs_loaded, 2u);
    const RunResult a = run(r.e);
    CHECK_EQ(a.value, want);
    CHECK_EQ(a.entries, uint64_t(0));
    const uint64_t covered = nc.status().samples_covered;
    r.samples();
    Status s = nc.status();
    CHECK_EQ(s.samples_covered, covered);
    CHECK_EQ(s.hot_pages, 1u);
    // page A made again (its pack deletes B's now)
    REQUIRE(r.generate());
    CHECK_EQ(count(lines, "made pack-"), size_t(4));
    CHECK_EQ(count(lines, "deleted pack-000002.dylib: the image's packs passed the budget"), size_t(1));
    s = nc.status();
    CHECK_EQ(s.packs_loaded, 2u);
    const RunResult again = run(r.e);
    CHECK_EQ(again.value, want);
    CHECK(again.entries > 0);
    g_lines = nullptr;
}

#endif

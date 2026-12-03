// SPDX-License-Identifier: GPL-2.0-or-later
//
// The Mac and Linux units tier (development and measurement; abi.md §18):
// reads a page-set file (engine/codegen/README.md, "Page sets"), generates a
// unit for every page with the given register map, places the code in one
// executable arena (every unit's hot part in the file's order, then their
// cold parts, in segments that B and BL span) and registers the units with
// the engine. Never built for iOS (jit_memory.cc refuses it).
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <new>
#include <vector>

#include "van/codegen.h"
#include "van/engine.h"

struct van_codegen_tier {
    van_jit_arena* arena = nullptr;
    std::vector<van_codegen_unit*> units;
    van_codegen_tier_info info{};
    ~van_codegen_tier() {
        for (van_codegen_unit* u : units) van_codegen_free(u);
        van_jit_arena_destroy(arena);
    }
};

namespace {

void say(char* err, size_t len, const char* fmt, ...) {
    if (!err || !len) return;
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(err, len, fmt, ap);
    va_end(ap);
}

bool read_all(const char* path, std::vector<uint8_t>* out) {
    const int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    struct stat st{};
    if (fstat(fd, &st) != 0 || st.st_size < 16) {
        close(fd);
        return false;
    }
    out->resize(size_t(st.st_size));
    size_t got = 0;
    while (got < out->size()) {
        const ssize_t n = read(fd, out->data() + got, out->size() - got);
        if (n <= 0) break;
        got += size_t(n);
    }
    close(fd);
    return got == out->size();
}

// A segment's hot and cold parts together stay within B/BL's +-128 MiB.
constexpr size_t kSegment = size_t(120) << 20;

size_t align16(size_t n) { return (n + 15) & ~size_t(15); }

template <typename T>
T get(const uint8_t* p) {
    T v;
    std::memcpy(&v, p, sizeof v);
    return v;
}

}  // namespace

extern "C" {

van_codegen_tier* van_codegen_tier_load(van_engine* e, const char* path, uint32_t map, char* err, size_t errlen) {
    std::vector<uint8_t> f;
    if (!read_all(path, &f)) {
        say(err, errlen, "cannot read %s", path);
        return nullptr;
    }
    if (std::memcmp(f.data(), VAN_CODEGEN_PAGESET_MAGIC, 8) != 0) {
        say(err, errlen, "%s is not a page set", path);
        return nullptr;
    }
    const uint32_t npages = get<uint32_t>(f.data() + 8);
    auto* t = new (std::nothrow) van_codegen_tier;
    if (!t) return nullptr;
    size_t at = 16, code_bytes = 0;
    std::vector<uint16_t> hints;
    for (uint32_t p = 0; p < npages; ++p) {
        if (at + 16 > f.size()) break;
        const uint64_t index = get<uint64_t>(f.data() + at);
        const uint32_t nh = get<uint32_t>(f.data() + at + 8);
        const size_t hbytes = (size_t(nh) * 2 + 7) & ~size_t(7);
        if (at + 16 + hbytes + 4096 > f.size()) break;
        hints.resize(nh);
        std::memcpy(hints.data(), f.data() + at + 16, size_t(nh) * 2);
        const uint8_t* page = f.data() + at + 16 + hbytes;
        at += 16 + hbytes + 4096;
        t->info.pages++;
        if (van_code_hash(reinterpret_cast<const uint32_t*>(page), 1024) != index) {
            t->info.bad_pages++;
            continue;
        }
        int gerr = 0;
        van_codegen_unit* u =
            van_codegen_generate(page, hints.data(), hints.size(), map, VAN_CODEGEN_F_EVERY_START, &gerr);
        if (!u) {
            if (gerr != VAN_CODEGEN_E_EMPTY) t->info.failed++;
            continue;
        }
        t->units.push_back(u);
        code_bytes += align16(van_codegen_hot_size(u)) + align16(van_codegen_code_size(u) - van_codegen_hot_size(u));
        t->info.covered_words += van_codegen_unit_stats(u)->covered;
    }
    if (t->info.pages != npages) {
        say(err, errlen, "%s: cut short after %u of %u pages", path, t->info.pages, npages);
        delete t;
        return nullptr;
    }
    std::vector<van_unit> descs(t->units.size());
    if (!t->units.empty()) {
        t->arena = van_jit_arena_create(code_bytes + 4096);
        if (!t->arena) {
            say(err, errlen, "no executable memory for %zu bytes of units", code_bytes);
            delete t;
            return nullptr;
        }
        // segments of units in the file's order: their hot parts, then their cold parts
        std::vector<void*> hot(t->units.size()), cold(t->units.size());
        std::vector<uint32_t> hw, cw;
        for (size_t first = 0; first < t->units.size();) {
            size_t end = first, bytes = 0;
            while (end < t->units.size()) {
                const size_t n = align16(van_codegen_code_size(t->units[end])) + 16;
                if (end > first && bytes + n > kSegment) break;
                bytes += n;
                ++end;
            }
            bool ok = true;
            for (size_t k = first; k < end && ok; ++k)
                ok = (hot[k] = van_jit_arena_reserve(t->arena, van_codegen_hot_size(t->units[k]))) != nullptr;
            for (size_t k = first; k < end && ok; ++k) {
                const size_t n = van_codegen_code_size(t->units[k]) - van_codegen_hot_size(t->units[k]);
                cold[k] = n ? van_jit_arena_reserve(t->arena, n) : hot[k];
                ok = cold[k] != nullptr;
            }
            for (size_t k = first; k < end && ok; ++k) {
                van_codegen_unit* u = t->units[k];
                const size_t nh = van_codegen_hot_size(u), nc = van_codegen_code_size(u) - nh;
                hw.resize(nh / 4);
                cw.resize(nc / 4 + 1);
                ok = van_codegen_place(u, hot[k], cold[k], hw.data(), cw.data()) == 0 &&
                     van_jit_arena_write(t->arena, hot[k], hw.data(), nh) == 0 &&
                     (!nc || van_jit_arena_write(t->arena, cold[k], cw.data(), nc) == 0);
                van_codegen_describe_split(u, hot[k], cold[k], &descs[k]);
                t->info.hot_bytes += nh;
            }
            if (!ok) {
                say(err, errlen, "the units' arena is full");
                delete t;
                return nullptr;
            }
            first = end;
        }
        if (van_jit_arena_seal(t->arena) != 0) {
            say(err, errlen, "cannot make the units executable");
            delete t;
            return nullptr;
        }
        uint64_t handle = 0;
        const int rc = van_engine_register_units(e, descs.data(), descs.size(), &handle);
        if (rc != 0) {
            say(err, errlen, "van_engine_register_units: %d", rc);
            delete t;
            return nullptr;
        }
    }
    t->info.units = uint32_t(t->units.size());
    t->info.code_bytes = t->arena ? van_jit_arena_used(t->arena) : 0;
    return t;
}

const van_codegen_tier_info* van_codegen_tier_info_of(const van_codegen_tier* t) { return &t->info; }

void van_codegen_tier_destroy(van_codegen_tier* t) { delete t; }

}  // extern "C"

// SPDX-License-Identifier: GPL-2.0-or-later
//
// Test fixture: a guest address space backed by host pages that the test
// maps one 4 KiB guest page at a time, with per-page permissions.
#pragma once

#include <atomic>
#include <cstdlib>
#include <cstring>
#include <map>
#include <vector>

#include "a64_asm.h"
#include "van/engine.h"

namespace testenv {

struct Guest {
    struct Page {
        uint8_t* host;
        uint32_t prot;
    };
    std::map<uint64_t, Page> pages;
    std::vector<uint8_t*> owned;
    van_engine* e = nullptr;
    van_aspace* as = nullptr;
    van_cpu* c = nullptr;
    van_cpu_state st{};
    van_exit ex{};
    std::atomic<uint64_t> translate_calls{0};  // several vCPUs may share the guest

    static int translate(void* ctx, uint64_t va, uint32_t, van_page* out) {
        auto* g = static_cast<Guest*>(ctx);
        g->translate_calls.fetch_add(1, std::memory_order_relaxed);
        auto it = g->pages.find(va);
        if (it == g->pages.end()) return -1;
        out->host = it->second.host;
        out->prot = it->second.prot;
        return 0;
    }

    explicit Guest(const van_engine_config* cfg = nullptr) {
        e = van_engine_create(cfg);
        const van_mmu_ops ops{&Guest::translate};
        as = van_aspace_create(e, &ops, this);
        c = van_cpu_create(e);
        van_cpu_set_aspace(c, as);
        van_cpu_state_init(&st);
    }
    ~Guest() {
        van_engine_destroy(e);
        for (uint8_t* p : owned) std::free(p);
    }
    Guest(const Guest&) = delete;
    Guest& operator=(const Guest&) = delete;

    uint8_t* map(uint64_t va, uint32_t prot = VAN_PROT_READ | VAN_PROT_WRITE) {
        auto* h = static_cast<uint8_t*>(std::aligned_alloc(VAN_GUEST_PAGE_SIZE, VAN_GUEST_PAGE_SIZE));
        std::memset(h, 0, VAN_GUEST_PAGE_SIZE);
        owned.push_back(h);
        pages[va] = {h, prot};
        return h;
    }
    uint8_t* host(uint64_t va) {
        auto it = pages.find(va & ~uint64_t(VAN_GUEST_PAGE_SIZE - 1));
        return it == pages.end() ? nullptr : it->second.host + (va & (VAN_GUEST_PAGE_SIZE - 1));
    }
    // Writes code at va (pages must be mapped).
    void code(uint64_t va, const std::vector<uint32_t>& words) {
        for (size_t i = 0; i < words.size(); ++i) std::memcpy(host(va + 4 * i), &words[i], 4);
    }
    // Maps an RX page at va and fills it with code.
    void load(uint64_t va, const std::vector<uint32_t>& words) {
        for (uint64_t p = va & ~uint64_t(VAN_GUEST_PAGE_SIZE - 1); p < va + 4 * words.size();
             p += VAN_GUEST_PAGE_SIZE)
            if (!pages.count(p)) map(p, VAN_PROT_READ | VAN_PROT_EXEC);
        code(va, words);
    }
    uint32_t run(uint64_t pc, uint64_t budget = 0) {
        st.pc = pc;
        return van_run(c, &st, budget, &ex);
    }
    uint32_t resume(uint64_t budget = 0) { return van_run(c, &st, budget, &ex); }
    uint64_t rd64(uint64_t va) {
        uint64_t v;
        std::memcpy(&v, host(va), 8);
        return v;
    }
    void wr64(uint64_t va, uint64_t v) { std::memcpy(host(va), &v, 8); }
    van_stats stats() {
        van_stats s;
        van_cpu_get_stats(c, &s);
        return s;
    }
};

}  // namespace testenv

// SPDX-License-Identifier: GPL-2.0-or-later
//
// A test-only stand-in for the engine's region runtime (abi.md §4, §6-§11):
// it runs generated units with the ABI's register roles, vCPU-block layout,
// bindings, link slots, inline caches, native target table and region ring,
// and its own TLBs, so the generator's differential tests run units before
// the engine can register them. Its trampolines and tails are generated with
// the generator's encoder (x18-free by construction). Exits return to the
// caller, which continues on the engine's gadgets (van_run of one block) and
// re-enters unit code at the next covered PC.
#pragma once

#include <cstdint>
#include <map>
#include <memory>
#include <vector>

#include "van/codegen.h"
#include "van/engine.h"

namespace standin {

// Where the run of unit code ended (the tail it left through).
enum class Tail : uint32_t { kExit, kStep, kPoll, kInsn, kIndirect, kLinkGadgets };

struct Result {
    Tail tail;
    uint64_t pc;         // the guest PC to continue at
    uint32_t mode;       // kExit: VAN_UNIT_EXIT_*; kStep/kInsn: the instruction runs on gadgets
};

// One page's unit, placed in executable memory: its hot and cold parts
// apart (van_codegen_place), the cold part before the hot part for every
// other unit, so entries and branches between the parts reach both ways.
struct Page {
    uint64_t va = 0;  // untagged page VA
    van_codegen_unit* unit = nullptr;
    const void* code = nullptr;  // the hot part
    const void* cold = nullptr;
};

class Runtime {
public:
    // map: VAN_UNIT_MAP_*. provider: the address space's translate().
    Runtime(uint32_t map, const van_mmu_ops* ops, void* ctx, size_t arena_bytes = 64 << 20);
    ~Runtime();
    Runtime(const Runtime&) = delete;
    Runtime& operator=(const Runtime&) = delete;

    // Adds (and owns) a unit for the page at va; replaces nothing.
    void add(uint64_t va, van_codegen_unit* u);
    // Whether pc has a native entry.
    bool covered(uint64_t pc) const;
    // Runs unit code from pc with st (budget in guest instructions) until a
    // tail; st holds the guest state afterwards (NZCV in pstate, FPSR).
    Result run(van_cpu_state* st, uint64_t pc, int64_t* budget);
    // Drops every TLB entry, the page memo and the SP window (as a flush does).
    void flush_tlb();
    // Sets the pending word polls read.
    void set_pending(uint32_t v);

    // statistics
    uint64_t enters = 0, fills = 0, spw_fills = 0, resolves = 0, link_resolves = 0;
    uint64_t tails[6] = {};

    // called from the trampolines (public for the C linkage glue)
    uint64_t fill(uint64_t va, uint64_t desc);
    uint64_t spw(uint64_t va, uint64_t desc);
    uint64_t resolve(uint64_t target, uint64_t ic_slot);
    void link_resolve(uint64_t* slot, uint8_t* owner);

private:
    struct Binding;
    Binding* binding_of(uint64_t va);  // null: no unit for the page
    uint8_t* record(Binding* b, uint32_t word);  // {native entry, binding}
    bool translate(uint64_t page, uint32_t access, uint64_t* addend);
    void build_trampolines();

    uint32_t map_;
    van_mmu_ops ops_;
    void* ctx_;
    std::map<uint64_t, Page> pages_;
    std::map<uint64_t, std::unique_ptr<Binding>> bindings_;
    van_jit_arena* arena_ = nullptr;  // trampolines and unit code
    bool dirty_ = false;              // code placed since the last seal
    uint8_t* vc_ = nullptr;           // the vCPU block (2 KiB, 1 KiB aligned)
    struct Tlb {
        uint64_t tag, addend;
    };
    std::vector<Tlb> rtlb_, wtlb_;
    std::vector<uint64_t> ntab_;      // native target table: {pc, record} pairs
    std::vector<uint8_t> dummy_;      // the empty ring entries' binding
    // trampoline addresses
    const void* enter_ = nullptr;
    const void* rh_[16] = {};
    const void* ring_empty_ = nullptr;
};

}  // namespace standin

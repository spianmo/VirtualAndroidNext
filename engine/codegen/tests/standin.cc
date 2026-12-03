// SPDX-License-Identifier: GPL-2.0-or-later
//
// Test-only stand-in for the region runtime (standin.h). The enter
// trampoline and the tails follow abi.md §7-§8 (register roles, write-back of
// the pinned registers, NZCV in the host flags), but return to the C++ caller
// instead of continuing in gadget code.
#include "standin.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "../src/a64enc.h"
#include "internal.h"
#include "van_unit_abi.h"
#include "vclobber.h"

namespace standin {

using namespace van::cg;

namespace {

constexpr uint64_t kInvalid = VAN_RGN_TLB_INVALID;
constexpr uint32_t kCtxSlot = 0x70;  // the stand-in's vCPU block keeps its context pointer here

struct Ctx {
    van_cpu_state* st;   // 0
    uint8_t* vc;         // 8
    void* rtlb;          // 16
    void* wtlb;          // 24
    int64_t budget;      // 32
    uint8_t* binding;    // 40
    const void* entry;   // 48
    uint64_t host_sp;    // 56
    uint64_t kind;       // 64
    uint64_t x16, x17;   // 72, 80
    uint64_t x27;        // 88
    uint64_t fpcr, fpsr; // 96, 104
    Runtime* rt;         // 112
    void* fill_fn;       // 120
    void* spw_fn;        // 128
    void* resolve_fn;    // 136
    void* link_fn;       // 144
};
static_assert(offsetof(Ctx, link_fn) == 144);

constexpr uint8_t kPinned[32] = VAN_RGN_MAP_INIT;

extern "C" uint64_t standin_fill(Runtime* rt, uint64_t va, uint64_t desc) { return rt->fill(va, desc); }
extern "C" uint64_t standin_spw(Runtime* rt, uint64_t va, uint64_t desc) { return rt->spw(va, desc); }
extern "C" uint64_t standin_resolve(Runtime* rt, uint64_t t, uint64_t ic) { return rt->resolve(t, ic); }
extern "C" uint64_t standin_link(Runtime* rt, uint64_t slot, uint64_t owner) {
    rt->link_resolve(reinterpret_cast<uint64_t*>(slot), reinterpret_cast<uint8_t*>(owner));
    return 0;
}

}  // namespace

struct Runtime::Binding {
    uint8_t* mem = nullptr;  // the ABI's binding (64-byte aligned)
    size_t size = 0;
    const Page* page = nullptr;
    van_unit u{};
    std::map<uint32_t, uint64_t*> recs;
    ~Binding() {
        std::free(mem);
        for (auto& r : recs) std::free(r.second);
    }
};

Runtime::Runtime(uint32_t map, const van_mmu_ops* ops, void* ctx, size_t arena_bytes)
    : map_(map), ops_(*ops), ctx_(ctx) {
    arena_ = van_jit_arena_create(arena_bytes);
    if (!arena_) std::abort();
    vc_ = static_cast<uint8_t*>(std::aligned_alloc(1024, VAN_VC_ASM_SIZE));
    std::memset(vc_, 0, VAN_VC_ASM_SIZE);
    // the page memo (VAN_RGN_TLB_MEMO_SLOTS entries) lies just below each TLB
    rtlb_.assign(VAN_RGN_TLB_MEMO_SLOTS + VAN_TLB_ENTRIES, Tlb{kInvalid, 0});
    wtlb_.assign(VAN_RGN_TLB_MEMO_SLOTS + VAN_TLB_ENTRIES, Tlb{kInvalid, 0});
    ntab_.assign(2 * VAN_RGN_NT_ENTRIES, 0);
    for (size_t i = 0; i < ntab_.size(); i += 2) ntab_[i] = VAN_RGN_NO_PC;
    dummy_.assign(0x100, 0);
    build_trampolines();
    auto put = [&](uint32_t off, uint64_t v) { std::memcpy(vc_ + off, &v, 8); };
    put(VAN_RGN_VC_SPW_VA, kInvalid);
    put(VAN_RGN_VC_NTAB, reinterpret_cast<uint64_t>(ntab_.data()));
    put(VAN_RGN_VC_RR_TOP, reinterpret_cast<uint64_t>(vc_ + VAN_RGN_VC_RR));
    for (uint32_t k = 0; k < VAN_RGN_RR_ENTRIES; ++k) {
        uint8_t* e = vc_ + VAN_RGN_VC_RR + k * VAN_RGN_RR_SIZE;
        uint64_t v[3] = {VAN_RGN_NO_PC, reinterpret_cast<uint64_t>(ring_empty_),
                         reinterpret_cast<uint64_t>(dummy_.data())};
        std::memcpy(e, v, sizeof v);
    }
    for (uint32_t k = 0; k < VAN_RGN_RH_COUNT; ++k) put(VAN_RGN_VC_RH + 8 * k, reinterpret_cast<uint64_t>(rh_[k]));
}

Runtime::~Runtime() {
    for (auto& p : pages_) van_codegen_free(p.second.unit);
    van_jit_arena_destroy(arena_);
    std::free(vc_);
}

void Runtime::build_trampolines() {
    Asm a;
    Label tails[6];
    for (Label& l : tails) l = a.label();
    const Label enter = a.label(), fill = a.label(), spw = a.label(), resolve = a.label(), link = a.label(),
                ring_empty = a.label();
    auto pinned = [&](bool store) {
        if (map_ != VAN_UNIT_MAP_PINNED) return;
        for (uint32_t g = 0; g < 32; ++g) {
            if (kPinned[g] == 0xff) continue;
            if (store) a.str_u(3, R(kPinned[g]), kState, 8 * g);
            else a.ldr_u(3, R(kPinned[g]), kState, 8 * g);
        }
    };
    // enter(Ctx* x0)
    a.bind(enter);
    a.stp_pre(R(29), R(30), kSP, -16);
    a.stp_pre(R(27), R(28), kSP, -16);
    a.stp_pre(R(25), R(26), kSP, -16);
    a.stp_pre(R(23), R(24), kSP, -16);
    a.stp_pre(R(21), R(22), kSP, -16);
    a.stp_pre(R(19), R(20), kSP, -16);
    for (uint32_t d = 8; d < 16; d += 2) a.stp_d_pre(d, d + 1, kSP, -16);
    a.add_imm(true, R(9), kSP, 0);
    a.str_u(3, R(9), R(0), 56);
    a.ldr_u(3, kVcpu, R(0), 8);
    a.str_u(3, R(0), kVcpu, kCtxSlot);
    a.ldr_u(3, kState, R(0), 0);
    a.ldp(true, kRtlb, kWtlb, R(0), 16);
    a.ldr_u(3, kBudget, R(0), 32);
    a.ldr_u(3, kBinding, R(0), 40);
    a.mrs(R(9), kSysFpcr);
    a.str_u(3, R(9), R(0), 96);
    a.mrs(R(9), kSysFpsr);
    a.str_u(3, R(9), R(0), 104);
    a.ldr_u(2, R(9), kState, VAN_ST_FPCR);
    a.msr(kSysFpcr, R(9));
    a.ldr_u(2, R(9), kState, VAN_ST_FPSR);
    a.msr(kSysFpsr, R(9));
    a.ldr_u(3, R(9), kState, VAN_ST_PSTATE);
    a.msr(kSysNzcv, R(9));
    a.ldr_u(3, kS16, R(0), 48);
    pinned(false);
    a.br(kS16);
    // tails: write back, record, return to the C++ caller
    for (uint32_t k = 0; k < 6; ++k) {
        a.bind(tails[k]);
        pinned(true);
        a.mrs(R(9), kSysNzcv);
        a.str_u(3, R(9), kState, VAN_ST_PSTATE);
        a.mrs(R(9), kSysFpsr);
        a.str_u(2, R(9), kState, VAN_ST_FPSR);
        a.ldr_u(3, R(0), kVcpu, kCtxSlot);
        a.movz(true, R(9), k, 0);
        a.str_u(3, R(9), R(0), 64);
        a.stp(true, kS16, kS17, R(0), 72);
        a.str_u(3, kBinding, R(0), 88);
        a.str_u(3, kBudget, R(0), 32);
        a.ldr_u(3, R(9), R(0), 96);
        a.msr(kSysFpcr, R(9));
        a.ldr_u(3, R(9), R(0), 104);
        a.msr(kSysFpsr, R(9));
        a.ldr_u(3, R(9), R(0), 56);
        a.add_imm(true, kSP, R(9), 0);
        for (int32_t d = 14; d >= 8; d -= 2) a.ldp_d_post(uint32_t(d), uint32_t(d + 1), kSP, 16);
        a.ldp_post(R(19), R(20), kSP, 16);
        a.ldp_post(R(21), R(22), kSP, 16);
        a.ldp_post(R(23), R(24), kSP, 16);
        a.ldp_post(R(25), R(26), kSP, 16);
        a.ldp_post(R(27), R(28), kSP, 16);
        a.ldp_post(R(29), R(30), kSP, 16);
        a.ret(R(30));
    }
    // call trampolines: save x0-x15, x30, x16, x17 and NZCV, call fn(rt, x16, x17)
    auto call = [&](Label l, uint32_t fn_off, bool to17, bool keep16) {
        a.bind(l);
        for (uint32_t r = 0; r < 16; r += 2) a.stp(true, R(r), R(r + 1), kVcpu, int32_t(VAN_RGN_VC_RGN_SPILL + 8 * r));
        a.str_u(3, kS30, kVcpu, VAN_RGN_VC_RGN_LR);
        a.str_u(3, kS16, kVcpu, VAN_RGN_VC_RGN_X16);
        a.str_u(3, kS17, kVcpu, VAN_RGN_VC_RGN_X17);
        a.mrs(R(0), kSysNzcv);
        a.str_u(3, R(0), kVcpu, VAN_VC_NZCV_SPILL);
        a.ldr_u(3, R(0), kVcpu, kCtxSlot);
        a.ldr_u(3, R(9), R(0), fn_off);
        a.ldr_u(3, R(0), R(0), 112);
        a.mov(R(1), kS16);
        a.mov(R(2), fn_off == 144 ? kBinding : kS17);
        if (fn_off == 144) a.mov(R(1), kS17);
        a.blr(R(9));
        if (fn_off != 144) a.mov(to17 ? kS17 : kS16, R(0));
        a.ldr_u(3, R(0), kVcpu, VAN_VC_NZCV_SPILL);
        a.msr(kSysNzcv, R(0));
        a.ldr_u(3, kS30, kVcpu, VAN_RGN_VC_RGN_LR);
        if (keep16) a.ldr_u(3, kS16, kVcpu, VAN_RGN_VC_RGN_X16);
        if (fn_off == 144) a.ldr_u(3, kS17, kVcpu, VAN_RGN_VC_RGN_X17);
        for (uint32_t r = 0; r < 16; r += 2) a.ldp(true, R(r), R(r + 1), kVcpu, int32_t(VAN_RGN_VC_RGN_SPILL + 8 * r));
        if (fn_off == 144) {  // re-run the slot: ldp x16, x27, [x17]; br x16
            a.ldp(true, kS16, kBinding, kS17, 0);
            a.br(kS16);
        } else {
            a.ret(kS30);
        }
    };
    call(fill, 120, false, false);
    call(spw, 128, false, false);
    call(resolve, 136, true, true);
    call(link, 144, false, false);
    // empty ring entry: X5 with BranchAddr(guest x30)
    a.bind(ring_empty);
    if (map_ == VAN_UNIT_MAP_PINNED) a.sbfx(kS16, R(kPinned[30]), 0, 56);
    else {
        a.ldr_u(3, kS16, kState, 8 * 30);
        a.sbfx(kS16, kS16, 0, 56);
    }
    a.b(tails[uint32_t(Tail::kIndirect)]);
    std::vector<uint32_t> code, relocs;
    if (!a.finish(&code, &relocs) || !relocs.empty()) std::abort();
    auto* base = static_cast<const uint8_t*>(van_jit_arena_place(arena_, code.data(), code.size() * 4));
    if (!base || van_jit_arena_seal(arena_) != 0) std::abort();
    if (std::getenv("VAN_UNIT_DUMP")) std::fprintf(stderr, "trampolines at %p (%zu words)\n", static_cast<const void*>(base), code.size());
    auto at = [&](Label l) { return static_cast<const void*>(base + 4 * a.offset_of(l)); };
    enter_ = at(enter);
    rh_[VAN_RGN_RH_EXIT] = at(tails[0]);
    rh_[VAN_RGN_RH_STEP] = at(tails[1]);
    rh_[VAN_RGN_RH_POLL] = at(tails[2]);
    rh_[VAN_RGN_RH_INSN] = at(tails[3]);
    rh_[VAN_RGN_RH_INDIRECT] = at(tails[4]);
    rh_[VAN_RGN_RH_LINK_GADGETS] = at(tails[5]);
    rh_[VAN_RGN_RH_FILL] = at(fill);
    rh_[VAN_RGN_RH_SPW] = at(spw);
    rh_[VAN_RGN_RH_RESOLVE] = at(resolve);
    rh_[VAN_RGN_RH_LINK_RESOLVE] = at(link);
    ring_empty_ = at(ring_empty);
    // the dummy binding of empty ring entries: page VA 0, nothing else
}

void Runtime::add(uint64_t va, van_codegen_unit* u) {
    Page& p = pages_[va];
    if (p.unit) std::abort();
    p.va = va;
    p.unit = u;
    // the parts 256 KiB apart (past TBZ's reach), in either order
    const size_t nh = van_codegen_hot_size(u), nc = van_codegen_code_size(u) - nh;
    void* first = van_jit_arena_reserve(arena_, (pages_.size() & 1) ? nh : nc + 4);
    void* gap = van_jit_arena_reserve(arena_, 256 << 10);
    void* second = van_jit_arena_reserve(arena_, (pages_.size() & 1) ? nc + 4 : nh);
    if (!first || !gap || !second) std::abort();
    void* hot = (pages_.size() & 1) ? first : second;
    void* cold = (pages_.size() & 1) ? second : first;
    std::vector<uint32_t> hw(nh / 4), cw(nc / 4 + 1);
    if (van_codegen_place(u, hot, cold, hw.data(), cw.data()) != 0 ||
        van_jit_arena_write(arena_, hot, hw.data(), nh) != 0 || van_jit_arena_write(arena_, cold, cw.data(), nc) != 0)
        std::abort();
    p.code = hot;
    p.cold = cold;
    if (std::getenv("VAN_UNIT_DUMP")) {
        std::fprintf(stderr, "unit va %llx at %p (%zu words)\n", (unsigned long long)va, p.code,
                     van_codegen_code_size(u) / 4);
        const uint32_t* w = van_codegen_code(u);
        for (size_t k = 0; k < van_codegen_code_size(u) / 4; ++k)
            std::fprintf(stderr, "  %p: %08x\n", static_cast<const void*>(static_cast<const uint8_t*>(p.code) + 4 * k), w[k]);
        for (uint32_t i = 0; i < 1024; ++i)
            if (van_codegen_entry(u, i)) std::fprintf(stderr, "  entry word %u -> %u\n", i, van_codegen_entry(u, i));
    }
    dirty_ = true;
}

bool Runtime::covered(uint64_t pc) const {
    auto it = pages_.find(pc & ~0xfffull);
    return it != pages_.end() && !(pc & 3) && van_codegen_entry(it->second.unit, uint32_t((pc & 0xfff) / 4)) != 0;
}

Runtime::Binding* Runtime::binding_of(uint64_t va) {
    va &= ~0xfffull;
    auto it = bindings_.find(va);
    if (it != bindings_.end()) return it->second.get();
    auto pit = pages_.find(va);
    if (pit == pages_.end()) return nullptr;
    auto b = std::make_unique<Binding>();
    b->page = &pit->second;
    van_codegen_describe_split(b->page->unit, b->page->code, b->page->cold, &b->u);
    b->size = (VAN_RGN_BND_SIZE(b->u.nlinks, b->u.nics, b->u.nexits) + 63) & ~size_t(63);
    b->mem = static_cast<uint8_t*>(std::aligned_alloc(64, b->size));
    std::memset(b->mem, 0, b->size);
    auto put = [&](uint32_t off, uint64_t v) { std::memcpy(b->mem + off, &v, 8); };
    put(VAN_RGN_BND_VA, va);
    put(VAN_RGN_BND_CODE, reinterpret_cast<uint64_t>(b->page->code));
    put(VAN_RGN_BND_ENTRIES, reinterpret_cast<uint64_t>(b->u.entries));
    for (uint32_t k = 0; k < b->u.nlinks; ++k) {
        put(VAN_RGN_BND_LINK(k), reinterpret_cast<uint64_t>(rh_[VAN_RGN_RH_LINK_RESOLVE]));
        put(VAN_RGN_BND_LINK(k) + 8, reinterpret_cast<uint64_t>(b->mem));
    }
    for (uint32_t j = 0; j < b->u.nics; ++j) put(VAN_RGN_BND_IC(b->u.nlinks, j), VAN_RGN_NO_PC);
    for (uint32_t e = 0; e < b->u.nexits; ++e) {
        const uint32_t o = VAN_RGN_BND_EXIT(b->u.nlinks, b->u.nics, e);
        put(o + VAN_LK_PC, va + uint64_t(int64_t(b->u.exits[e].target)));
        put(o + 0x48, b->u.exits[e].mode);
    }
    Binding* r = b.get();
    bindings_[va] = std::move(b);
    return r;
}

uint8_t* Runtime::record(Binding* b, uint32_t word) {
    auto it = b->recs.find(word);
    if (it != b->recs.end()) return reinterpret_cast<uint8_t*>(it->second);
    auto* rec = static_cast<uint64_t*>(std::aligned_alloc(16, 16));
    rec[0] = reinterpret_cast<uint64_t>(b->page->code) + uint64_t(4 * int64_t(b->u.entries[word]));
    rec[1] = reinterpret_cast<uint64_t>(b->mem);
    b->recs[word] = rec;
    return reinterpret_cast<uint8_t*>(rec);
}

bool Runtime::translate(uint64_t page, uint32_t access, uint64_t* addend) {
    van_page pg{};
    if (ops_.translate(ctx_, page, access, &pg) != 0 || !pg.host) return false;
    const uint32_t need = access == VAN_ACCESS_WRITE ? VAN_PROT_WRITE : VAN_PROT_READ;
    if (!(pg.prot & need)) return false;
    *addend = reinterpret_cast<uint64_t>(pg.host) - page;
    return true;
}

// The helpers clobber the host V registers as any callee may (vclobber.h).
uint64_t Runtime::fill(uint64_t va, uint64_t desc) {
    van_test::clobber_host_v();
    ++fills;
    const uint64_t size = (desc & 0xff) + 1;
    if ((va & 0xfff) + size > 4096) return 1;  // page crossing: the gadget path
    const uint64_t page = va & ~0xfffull;
    const bool write = desc & 0x100, rw = desc & 0x200;
    uint64_t add = 0, add_r = 0;
    if (write) {
        if (!translate(page, VAN_ACCESS_WRITE, &add)) return 1;
        if (rw && (!translate(page, VAN_ACCESS_READ, &add_r) || add_r != add)) return 1;
        wtlb_[VAN_RGN_TLB_MEMO_SLOTS + ((page >> 12) & (VAN_TLB_ENTRIES - 1))] = {page, add};
    } else {
        if (!translate(page, VAN_ACCESS_READ, &add)) return 1;
        rtlb_[VAN_RGN_TLB_MEMO_SLOTS + ((page >> 12) & (VAN_TLB_ENTRIES - 1))] = {page, add};
    }
    return 0;
}

uint64_t Runtime::spw(uint64_t va, uint64_t desc) {
    van_test::clobber_host_v();
    ++spw_fills;
    const uint64_t size = (desc & 0xff) + 1;
    if ((va & 0xfff) + size > 4096) return 1;
    const uint64_t page = va & ~0xfffull;
    uint64_t ar = 0, aw = 0;
    if (!translate(page, VAN_ACCESS_READ, &ar) || !translate(page, VAN_ACCESS_WRITE, &aw) || ar != aw) return 1;
    rtlb_[VAN_RGN_TLB_MEMO_SLOTS + ((page >> 12) & (VAN_TLB_ENTRIES - 1))] = {page, ar};
    wtlb_[VAN_RGN_TLB_MEMO_SLOTS + ((page >> 12) & (VAN_TLB_ENTRIES - 1))] = {page, aw};
    std::memcpy(vc_ + VAN_RGN_VC_SPW_VA, &page, 8);
    std::memcpy(vc_ + VAN_RGN_VC_SPW_ADDEND, &ar, 8);
    return 0;
}

uint64_t Runtime::resolve(uint64_t t, uint64_t ic) {
    van_test::clobber_host_v();
    ++resolves;
    if (t & 3) return 0;
    Binding* b = binding_of(t);
    if (!b) return 0;
    const uint32_t word = uint32_t((t & 0xfff) / 4);
    if (!b->u.entries[word]) return 0;
    uint8_t* rec = record(b, word);
    if (ic) {
        auto* slot = reinterpret_cast<uint64_t*>(ic);
        if (slot[0] == VAN_RGN_NO_PC) {
            slot[1] = reinterpret_cast<uint64_t>(rec);
            slot[0] = t;
        }
    }
    const uint64_t idx = ((t ^ (t >> VAN_RGN_NT_SHIFT)) >> 2) & (VAN_RGN_NT_ENTRIES - 1);
    ntab_[2 * idx] = t;
    ntab_[2 * idx + 1] = reinterpret_cast<uint64_t>(rec);
    return reinterpret_cast<uint64_t>(rec);
}

void Runtime::link_resolve(uint64_t* slot, uint8_t* owner) {
    van_test::clobber_host_v();
    ++link_resolves;
    Binding* ob = nullptr;
    for (auto& b : bindings_)
        if (b.second->mem == owner) ob = b.second.get();
    if (!ob) std::abort();
    const uint32_t k = uint32_t((reinterpret_cast<uint8_t*>(slot) - (owner + VAN_RGN_BND_SLOTS)) / VAN_RGN_SLOT_SIZE);
    const van_unit_link& lk = ob->u.links[k];
    uint64_t va = 0;
    std::memcpy(&va, owner + VAN_RGN_BND_VA, 8);
    const uint64_t t = va + uint64_t(int64_t(lk.target));
    Binding* tb = (t & 3) ? nullptr : binding_of(t);
    const uint32_t word = uint32_t((t & 0xfff) / 4);
    if (tb && tb->u.entries[word]) {
        slot[0] = reinterpret_cast<uint64_t>(tb->page->code) + uint64_t(4 * int64_t(tb->u.entries[word]));
        slot[1] = reinterpret_cast<uint64_t>(tb->mem);
    } else {
        slot[0] = reinterpret_cast<uint64_t>(rh_[VAN_RGN_RH_LINK_GADGETS]);
        slot[1] = reinterpret_cast<uint64_t>(owner + VAN_RGN_BND_EXIT(ob->u.nlinks, ob->u.nics, lk.exit));
    }
}

void Runtime::flush_tlb() {
    for (auto& e : rtlb_) e = {kInvalid, 0};
    for (auto& e : wtlb_) e = {kInvalid, 0};
    const uint64_t inv = kInvalid;
    std::memcpy(vc_ + VAN_RGN_VC_SPW_VA, &inv, 8);
}

void Runtime::set_pending(uint32_t v) { std::memcpy(vc_ + VAN_VC_PENDING, &v, 4); }

#if defined(__clang__)
__attribute__((no_sanitize("function")))
#endif
Result Runtime::run(van_cpu_state* st, uint64_t pc, int64_t* budget) {
    if (dirty_) {
        if (van_jit_arena_seal(arena_) != 0) std::abort();
        dirty_ = false;
    }
    Binding* b = binding_of(pc);
    const uint32_t word = uint32_t((pc & 0xfff) / 4);
    if (!b || (pc & 3) || !b->u.entries[word]) std::abort();
    Ctx c{};
    c.st = st;
    c.vc = vc_;
    c.rtlb = rtlb_.data() + VAN_RGN_TLB_MEMO_SLOTS;
    c.wtlb = wtlb_.data() + VAN_RGN_TLB_MEMO_SLOTS;
    c.budget = *budget;
    c.binding = b->mem;
    c.entry = static_cast<const uint8_t*>(b->page->code) + 4 * ptrdiff_t(b->u.entries[word]);
    c.rt = this;
    c.fill_fn = reinterpret_cast<void*>(&standin_fill);
    c.spw_fn = reinterpret_cast<void*>(&standin_spw);
    c.resolve_fn = reinterpret_cast<void*>(&standin_resolve);
    c.link_fn = reinterpret_cast<void*>(&standin_link);
    ++enters;
    reinterpret_cast<void (*)(Ctx*)>(const_cast<void*>(enter_))(&c);
    *budget = c.budget;
    const Tail t = Tail(c.kind);
    tails[c.kind]++;
    uint64_t bva = 0;
    if (c.x27) std::memcpy(&bva, reinterpret_cast<uint8_t*>(c.x27) + VAN_RGN_BND_VA, 8);
    Result r{t, 0, VAN_UNIT_EXIT_BLOCK};
    switch (t) {
    case Tail::kExit: {
        const auto* lk = reinterpret_cast<const uint8_t*>(c.x17);
        std::memcpy(&r.pc, lk + VAN_LK_PC, 8);
        uint64_t mode = 0;
        std::memcpy(&mode, lk + 0x48, 8);
        r.mode = uint32_t(mode);
        break;
    }
    case Tail::kStep:
    case Tail::kInsn:
        r.pc = bva + 4 * (c.x17 & 0xffffffffu);
        r.mode = VAN_UNIT_EXIT_STEP;
        break;
    case Tail::kPoll: r.pc = bva + 4 * (c.x17 & 0xffffffffu); break;
    case Tail::kIndirect: r.pc = c.x16; break;
    case Tail::kLinkGadgets: {
        const auto* lk = reinterpret_cast<const uint8_t*>(c.x27);
        std::memcpy(&r.pc, lk + VAN_LK_PC, 8);
        break;
    }
    }
    st->pc = r.pc;
    return r;
}

}  // namespace standin

// SPDX-License-Identifier: GPL-2.0-or-later
//
// Generator internals: the page being generated, its descent result, the
// register map, and the helpers the per-class lowerings (lower_*.cc) share.
// Everything here follows the region ABI (abi.md; van_unit_abi.h).
#pragma once

#include <array>
#include <cstdint>
#include <map>
#include <utility>
#include <vector>

#include "a64enc.h"
#include "internal.h"
#include "van/codegen.h"
#include "van/engine.h"
#include "van_unit_abi.h"

namespace van::cg {

constexpr uint32_t kWords = 1024;
constexpr uint32_t kNoReg = 0xff;

// How an instruction leaves its successor set (descent).
enum class Flow : uint8_t {
    kNext,     // falls through
    kCond,     // conditional direct branch: falls through and branches
    kJump,     // B
    kCall,     // BL: branches, returns to the next word
    kCallInd,  // BLR: returns to the next word
    kInd,      // BR, RET
    kSvc,      // falls through to the next word (a return point)
    kIsb,      // falls through, then polls
};

// Lowering classes (lower_*.cc).
enum class Cls : uint8_t {
    kNone,     // not covered: runs on gadgets (an exit before it)
    kDp,       // integer data processing, renamed host instruction
    kAdr,      // ADR, ADRP
    kBranch,   // B, B.cond, CBZ/CBNZ, TBZ/TBNZ, BL
    kInd,      // BR, BLR, RET
    kMem,      // integer loads and stores
    kExcl,     // LDXR/LDAXR, STXR/STLXR, CLREX
    kLse,      // LD<op>, SWP, CAS
    kSys,      // MRS/MSR, barriers, hints, DC, SVC
    kFp,       // FP/SIMD data processing (T1 style)
    kFpMem,    // FP/SIMD loads and stores
};

struct Insn {
    uint32_t w = 0;
    const FormDesc* f = nullptr;
    Cls cls = Cls::kNone;
    Flow flow = Flow::kNext;
    bool reached = false;   // descent reached it
    bool covered = false;   // the unit implements it (entries[i] != 0)
    bool start = false;     // a basic block starts here
    bool hint = false;      // a descent start: an entry hint or a landing pad
    bool profiled = false;  // an entry hint (a block start the profile saw)
    bool rare = false;      // in a basic block the profile does not show running: the cold part
    int32_t target = 0;     // direct branch target, byte offset from the page start
    uint16_t charge = 0;    // block start: guest instructions of its basic block
};

// Emits out of line (in the stubs, kCold) for its lifetime; safe while the
// stubs are current (the code before it never falls into it), and from
// either guest stream (it returns to the stream it found).
struct ColdScope {
    Asm& a;
    Asm::Sec s;
    Label over;
    explicit ColdScope(Asm& x);
    ~ColdScope();
    ColdScope(const ColdScope&) = delete;
    ColdScope& operator=(const ColdScope&) = delete;
};

struct Gen {
    // inputs
    const uint32_t* words = nullptr;
    uint32_t map = VAN_UNIT_MAP_PINNED;
    uint32_t flags = 0;
    // internal: the second attempt of a unit whose TBZ/TBNZ to its cold
    // stubs did not reach (long forms)
    static constexpr uint32_t kLongTb = 1u << 30;
    uint8_t host[32];  // guest x0..x30, SP -> host register or kNoReg

    // descent
    Insn in[kWords];

    // code
    Asm a;
    Label entry[kWords];  // where an entry at word i starts (block start: its charge)
    Label body[kWords];   // the instruction's own code (after its block's charge)
    std::vector<Label> step_stub, poll_stub, exit_stub;  // lazily bound cold stubs
    // the unit's credit routine for entries inside a block (x16 = words
    // before the entry; saturating; returns with x30), made after the code
    Label credit;
    std::vector<uint16_t> entries = std::vector<uint16_t>(kWords, 0);

    // binding data
    std::vector<van_unit_link> links;
    std::map<int32_t, uint32_t> link_of;  // target -> link index
    std::vector<van_unit_exit> exits;
    std::map<std::pair<int32_t, uint32_t>, uint32_t> exit_of;
    uint32_t nics = 0;
    std::vector<uint32_t> ic_of = std::vector<uint32_t>(kWords, UINT32_MAX);

    // same-base merging (lower_mem.cc): runs of consecutive accesses with one
    // unchanged base, probed once for their window [base + lo, + bytes)
    struct MergeRun {
        uint32_t first, last, base;
        int64_t lo;
        uint32_t bytes;
        bool write;
    };
    std::vector<MergeRun> runs;
    std::vector<int32_t> run_of = std::vector<int32_t>(kWords, -1);
    // per run: its member-by-member path (a label at each word), made once
    std::vector<std::vector<Label>> split;

    // the page memo (lower_mem.cc plan_memo): per word, before it, where each
    // guest register's value (x0-x30, SP) points (the memo slot 0-31 of the
    // register its value came from through ADD/SUB/MOV, else its own), and
    // the slots this run has written on every path to it (bit s: read memo
    // slot s, bit 32 + s: write memo slot s): a warm slot is checked first,
    // a cold one gets the TLB probe and the entry it read
    std::vector<std::array<uint8_t, 32>> prov;
    std::vector<uint64_t> warm;
    uint64_t memo_used = 0;  // the slots some access checks warm (a cold probe copies its entry only to these)

    // per-instruction state while lowering
    uint32_t cur = 0;           // word being lowered
    bool sp_ok = false;         // SP known 16-byte aligned on every path to here (this block)
    // guest V registers whose values host V registers hold here (guest vN in
    // host vN), this basic block; every write goes to van_cpu_state as well.
    // At most kVHeld, the least recently used dropped (a reload of the held
    // registers after a helper call or at an entry stays short).
    static constexpr uint32_t kVHeld = 12;
    uint32_t vmask = 0;
    uint32_t vclock = 0;
    uint32_t vage[32] = {};

    // statistics
    van_codegen_stats st{};

    bool pinned() const { return map == VAN_UNIT_MAP_PINNED; }
    // The stream guest word w is lowered into.
    Asm::Sec sec(uint32_t w) const { return in[w].rare ? Asm::kRare : Asm::kHot; }
    // Host register holding guest register g (0-30, 31 = SP), or kNoReg.
    uint32_t hreg(uint32_t g) const { return host[g]; }
    int32_t off_of(uint32_t word) const { return int32_t(word * 4); }

    // ---- binding offsets ----
    uint32_t link_index(int32_t target);
    uint32_t exit_index(int32_t target, uint32_t mode);
    uint32_t ic_index(uint32_t word);
    uint32_t link_off(uint32_t k) const { return VAN_RGN_BND_LINK(k); }
    uint32_t ic_off(uint32_t j) const { return VAN_RGN_BND_IC(nlinks_fixed, j); }
    uint32_t exit_off(uint32_t e) const { return VAN_RGN_BND_EXIT(nlinks_fixed, nics_fixed, e); }
    uint32_t nlinks_fixed = 0, nics_fixed = 0;  // known before code is emitted
    bool tables_fixed = false;

    // ---- stubs (cold) ----
    Label step(uint32_t word);        // X2 at word
    Label poll(uint32_t word);        // X3 at word
    Label exit_to(int32_t target, uint32_t mode);  // X1
    // Poll inline (3 instructions) leaving through X3 at word.
    void emit_poll(uint32_t word);
    // Leaves for the target (byte offset from the page): an intra-unit host
    // branch when it is covered, else a link (other page) or an exit. A poll
    // there (before a link, or poll_first) exits at word poll_word: the
    // transfer instruction when it has not run (the default, the current
    // word), 1024 for the fall-through at the page end, whose last
    // instruction has run.
    void goto_target(int32_t target, bool poll_first, uint32_t poll_word = UINT32_MAX);
    // The binding's page VA into rd.
    void page_va(Reg rd) { a.ldr_u(3, rd, kBinding, VAN_RGN_BND_VA); }
    // rd = page_va + off (any off).
    void pc_value(Reg rd, int64_t off, Reg tmp);
};

// ---- operands ----------------------------------------------------------------
//
// A guest register operand: the host register that holds it (pinned), the
// zero register, or a scratch it was loaded into / is written through.
struct Scratch {
    std::vector<Reg> free;
    Reg get();
};
Scratch scratch_for(const Gen& g, bool mem);  // mem: x16/x17/x30 reserved for the probe

// Reads guest register r (31 = SP when sp, else XZR) into a host register.
Reg rd_src(Gen& g, uint32_t r, bool sp, Scratch& s);
struct Dst {
    Reg h = kZR;
    uint32_t store = kNoReg;  // guest register to store h to afterwards
};
// The host register to write guest register r (31 = SP when sp, else XZR).
Dst rd_dst(Gen& g, uint32_t r, bool sp, Scratch& s);
// Read and written (MOVK, BFM, CAS's Rs ...): loaded first when in the state.
Dst rd_rw(Gen& g, uint32_t r, bool sp, Scratch& s);
void commit(Gen& g, const Dst& d);
inline uint32_t state_off(uint32_t r) { return 8 * r; }  // x0..x30, SP at 0xf8

// ---- per-class entry points ----------------------------------------------------
// classify_*: whether and how the class lowers insn (sets cls, flow, target).
bool classify_int(Insn& i);
bool classify_branch(Insn& i, uint32_t word);
bool classify_mem(Insn& i);
bool classify_atomic(Insn& i);
bool classify_sys(Insn& i);
bool classify_fp(Insn& i);

void lower_dp(Gen& g, const Insn& i);
// The guest registers a data-processing instruction reads and writes (bit r:
// xr, bit 31: SP), whether its lowering uses the scratch registers (a
// register in the state, pinned map; the state map's scratch is x0-x11), and
// the register whose pointer the result keeps (from: ADD/SUB and logical
// immediates from Rn, MOV from Rm; -1 none, also for an immediate shifted
// by 12, which leaves the page).
struct DpRegs {
    uint32_t read = 0, write = 0;
    bool scratch = false;
    int32_t from = -1;
};
bool dp_regs(const Gen& g, const Insn& i, DpRegs* out);
void lower_adr(Gen& g, const Insn& i);
void lower_branch(Gen& g, const Insn& i);
void lower_ind(Gen& g, const Insn& i);
void lower_mem(Gen& g, const Insn& i);
void lower_excl(Gen& g, const Insn& i);
void lower_lse(Gen& g, const Insn& i);
void lower_sys(Gen& g, const Insn& i);
void lower_fp(Gen& g, const Insn& i);
void lower_fpmem(Gen& g, const Insn& i);
// The register whose page memo slot an FP/SIMD load or store uses: the
// index of a register offset, else the base.
uint32_t fp_slot_reg(const Insn& i);
// Loads the V registers of g.vmask from van_cpu_state again: after a helper
// call (which may clobber host V registers) and in mid-block entry stubs. A
// guest call needs nothing: it ends its block, and the block after it starts
// with nothing held (the callee wrote the state, not the caller's host
// registers).
void v_reload(Gen& g);

// Descent (descent.cc): classifies every word reached from the hints.
void descend(Gen& g, const uint16_t* hints, size_t nhints);
// Which basic blocks are rare (Insn::rare): with VAN_CODEGEN_F_EVERY_START
// those outside the straight-line extents of the hints, else those the
// descent reaches only from landing pads; none with VAN_CODEGEN_F_NO_RARE.
void plan_rare(Gen& g);

// Memory helpers (lower_mem.cc), shared with exclusives, LSE and FP.
struct Probe {
    Label start;  // where the address computation starts (retried after a fill)
};
// x16 = untagged guest address of [base + off] (base: guest register, 31 = SP);
// returns false when it emitted nothing usable (never).
void addr_imm(Gen& g, uint32_t base, int64_t off);
// TLB probe of x16 for size bytes in the read (write = false) or write TLB;
// on a hit x17 = addend; a miss fills or leaves X2 at the current word.
// desc_extra: VAN_RGN fill descriptor bits beyond size and write.
// refuse: where a miss the fill helper cannot satisfy goes (default: X2 at the current word).
// slot: the page-memo slot to check first (the guest base register, 0-30,
// or VAN_RGN_TLB_MEMO_SP), kNoMemo for none: a memo hit needs no TLB load,
// a TLB hit refills the slot.
constexpr uint32_t kNoMemo = 0xff;
void probe(Gen& g, Label start, uint32_t size, bool write, uint32_t desc_extra = 0, const Label* refuse = nullptr,
           uint32_t slot = kNoMemo);
// The memo slot of an access through guest base register r (31 = SP), or
// kNoMemo when the unit is made without the memo.
uint32_t memo_slot(const Gen& g, uint32_t r);
// Whether the current word checks slot (of the read or write memo) before
// the TLB: the run wrote it on every path here (VAN_CODEGEN_F_MEMO_ALL:
// always).
bool memo_warm(const Gen& g, uint32_t slot, bool write);
// SP alignment check (once per path; X2 at the current word); sp_test emits
// the check without recording it (entry stubs).
void sp_check(Gen& g);
void sp_test(Gen& g);
// Whether insn may leave SP misaligned when it was aligned (the gadget
// translator's rule); the SP fact is dropped after it.
bool may_misalign_sp(const Insn& i);
// Same-base merging (lower_mem.cc): plans the runs before lowering;
// mid_entry() re-establishes a run's probe at an entry inside it.
void plan_merges(Gen& g);
// Where each base register points (Gen::prov), from the unit's control flow.
void plan_memo(Gen& g);
void mid_entry(Gen& g, uint32_t word);

inline uint32_t bits(uint32_t v, unsigned hi, unsigned lo) { return (v >> lo) & ((1u << (hi - lo + 1)) - 1); }
inline int64_t sext(uint64_t v, unsigned width) {
    const uint64_t m = 1ull << (width - 1);
    v &= (width == 64) ? ~0ull : ((1ull << width) - 1);
    return int64_t((v ^ m) - m);
}
bool emitter_is(const FormDesc* f, EmitFn fn);

}  // namespace van::cg

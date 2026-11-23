// SPDX-License-Identifier: GPL-2.0-or-later
//
// Differential test: random instruction sequences run natively on the host
// (the oracle; both supported hosts are arm64) and through the engine, from
// the same register, flag and memory state; every GPR, SP, NZCV, V register,
// FPCR, FPSR, the whole data window and the exit (normal end, fault,
// undefined, breakpoint) must match.
//
// Native side: the sequence sits in an executable page between a generated
// prologue, which loads the register file from a state block, and an
// epilogue, which stores it back. One register R (random per case, never
// used by the sequence) holds the state block pointer; x18 is never named.
// Faults, SIGILL and SIGTRAP are caught on an alternate stack, and the
// register file (V registers, FPSR and FPCR included) is read from the signal
// context. A signal inside the engine is reported as a failure.
//
// Engine side: the code pages are mapped at the same guest VA, from a copy in
// which the epilogue's first word is a BRK; the data window is mapped at the
// same guest VA onto a separate host buffer, so guest addresses agree with the
// native run while every data access goes through a non-zero TLB addend.
//
// Every case is bounded: the native run by a SIGALRM watchdog, the engine by
// an instruction budget; a case that hits either is a failure.
//
//   native_diff [--cases N] [--seed S] [--class NAME] [--verbose] [--inventory TSV]
//
// With --inventory, every form the inventory attributes to a class that ran
// ("diff:<class>") must have been reached by that class.
#include <setjmp.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/time.h>
#include <unistd.h>

#include <algorithm>
#include <cinttypes>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#if defined(__APPLE__)
#include <libkern/OSCacheControl.h>
#include <pthread.h>
#include <sys/ucontext.h>
#else
#include <ucontext.h>
#endif

#include "a64_asm.h"
#include "gadget_names.h"
#include "internal.h"

namespace {

using van::FormDesc;
using van::FormStatus;
using van::kFormFields;
using van::kForms;

// ---- random numbers -----------------------------------------------------------------------

struct Rng {
    uint64_t s;
    explicit Rng(uint64_t seed) : s(seed * 0x9E3779B97F4A7C15ull + 1) {}
    uint64_t next() {
        s ^= s << 13;
        s ^= s >> 7;
        s ^= s << 17;
        return s * 0x2545F4914F6CDD1Dull;
    }
    uint32_t u32() { return uint32_t(next() >> 32); }
    uint64_t below(uint64_t n) { return n ? next() % n : 0; }
    bool chance(unsigned pct) { return below(100) < pct; }
    int64_t range(int64_t lo, int64_t hi) { return lo + int64_t(below(uint64_t(hi - lo + 1))); }
    uint64_t interesting() {
        switch (below(16)) {
        case 0: return 0;
        case 1: return ~0ull;
        case 2: return 1;
        case 3: return 0x8000000000000000ull;
        case 4: return 0x7fffffffffffffffull;
        case 5: return 0x80000000ull;
        case 6: return 0xffffffffull;
        case 7: return 0x7fffffffull;
        case 8: return below(64);
        case 9: return ~below(64);
        case 10: return 0xffffffff80000000ull;
        case 11: return next() & 0xffffffffull;
        default: return next();
        }
    }
};

// ---- host memory --------------------------------------------------------------------------

constexpr size_t kCodeSize = 64 * 1024;
constexpr size_t kSeqOff = 0x400;       // sequence start inside the code region
constexpr size_t kSeqMax = 0x2c00;      // bytes available for sequence + epilogue
constexpr size_t kPoolOff = 0x4000;     // literal pool: [kPoolOff, kCodeSize)
constexpr size_t kWin = 256 * 1024;     // data window
constexpr size_t kGuard = 64 * 1024;    // PROT_NONE on both sides
constexpr uint32_t kEndBrk = 0xD4200000u | (0x7e7u << 5);

struct NState {  // offsets are baked into the trampoline
    uint64_t x[31];      // 0x000
    uint64_t sp;         // 0x0f8
    uint64_t nzcv;       // 0x100
    uint64_t fpcr;       // 0x108
    uint64_t fpsr;       // 0x110
    uint64_t tpidr;      // 0x118
    uint64_t host_sp;    // 0x120
    uint64_t host_tpidr; // 0x128
    uint64_t pad[2];     // 0x130
    alignas(16) uint64_t v[32][2];  // 0x140
};
constexpr uint32_t kOffSp = 0xf8, kOffNzcv = 0x100, kOffFpcr = 0x108, kOffFpsr = 0x110,
                   kOffTpidr = 0x118, kOffHostSp = 0x120, kOffHostTpidr = 0x128, kOffV = 0x140;
static_assert(offsetof(NState, v) == kOffV);

uint8_t* g_code = nullptr;   // native code region (executable)
uint8_t* g_copy = nullptr;   // engine's view of the code region
uint8_t* g_win = nullptr;    // data window (native run; also the guest VAs)
uint8_t* g_ewin = nullptr;   // the engine's host memory behind the data window
uint8_t* g_resv = nullptr;   // the PROT_NONE reservation around the data window (guards and alignment slack)
size_t g_resv_len = 0;
uint64_t g_seed = 0;
constexpr uint64_t kEngineBudget = 10000000;  // guest instructions per case
constexpr int kNativeSeconds = 10;            // watchdog per native run

void code_write_begin() {
#if defined(__APPLE__)
    pthread_jit_write_protect_np(0);
#else
    if (mprotect(g_code, kCodeSize, PROT_READ | PROT_WRITE) != 0) std::abort();
#endif
}
void code_write_end() {
#if defined(__APPLE__)
    pthread_jit_write_protect_np(1);
    sys_icache_invalidate(g_code, kCodeSize);
#else
    if (mprotect(g_code, kCodeSize, PROT_READ | PROT_EXEC) != 0) std::abort();
    __builtin___clear_cache(reinterpret_cast<char*>(g_code),
                            reinterpret_cast<char*>(g_code + kCodeSize));
#endif
}

bool host_init() {
    const size_t align = 64 * 1024;
#if defined(__APPLE__)
    void* m = mmap(nullptr, kCodeSize + align, PROT_READ | PROT_WRITE | PROT_EXEC,
                   MAP_PRIVATE | MAP_ANON | MAP_JIT, -1, 0);
#else
    void* m = mmap(nullptr, kCodeSize + align, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
#endif
    if (m == MAP_FAILED) return false;
    g_code = reinterpret_cast<uint8_t*>((reinterpret_cast<uintptr_t>(m) + align - 1) & ~(align - 1));
    g_copy = static_cast<uint8_t*>(std::aligned_alloc(4096, kCodeSize));
    void* d = mmap(nullptr, kWin + 2 * kGuard + align, PROT_NONE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (d == MAP_FAILED || !g_copy) return false;
    g_resv = static_cast<uint8_t*>(d);
    g_resv_len = kWin + 2 * kGuard + align;
    uint8_t* base = reinterpret_cast<uint8_t*>((reinterpret_cast<uintptr_t>(d) + align - 1) & ~(align - 1));
    g_win = base + kGuard;
    if (mprotect(g_win, kWin, PROT_READ | PROT_WRITE) != 0) return false;
    g_ewin = static_cast<uint8_t*>(std::aligned_alloc(4096, kWin));
    if (!g_ewin) return false;
    code_write_begin();
    std::memset(g_code, 0, kCodeSize);
    code_write_end();
    return true;
}

int provider(void*, uint64_t va, uint32_t, van_page* out) {
    const uint64_t code = reinterpret_cast<uint64_t>(g_code);
    const uint64_t win = reinterpret_cast<uint64_t>(g_win);
    if (va >= code && va < code + kCodeSize) {
        out->host = g_copy + (va - code);
        out->prot = VAN_PROT_READ | VAN_PROT_EXEC;
        return 0;
    }
    if (va >= win && va < win + kWin) {
        out->host = g_ewin + (va - win);
        out->prot = VAN_PROT_READ | VAN_PROT_WRITE;
        return 0;
    }
    return -1;
}

// ---- native execution ------------------------------------------------------------------------

struct NativeResult {
    int sig = 0;          // 0: ran to the end
    int code = 0;
    uint64_t addr = 0;
    uint64_t pc = 0;
    NState st{};
};

sigjmp_buf g_jb, g_jb_engine;
volatile sig_atomic_t g_in_native = 0, g_in_engine = 0;
volatile sig_atomic_t g_engine_sig = 0;
volatile uint64_t g_engine_sig_pc = 0;
NativeResult g_nres;

#if !defined(__APPLE__)
struct FpsimdCtx {  // Linux arm64 struct fpsimd_context
    uint32_t magic, size;
    uint32_t fpsr, fpcr;
    __uint128_t vregs[32];
};
constexpr uint32_t kFpsimdMagic = 0x46508001u;
#endif

void on_signal(int sig, siginfo_t* si, void* ctx) {
    auto* uc = static_cast<ucontext_t*>(ctx);
    if (sig == SIGALRM && !g_in_native) return;  // the watchdog fired after the run
    if (!g_in_native) {
        if (g_in_engine) {
            g_in_engine = 0;
            g_engine_sig = sig;
#if defined(__APPLE__)
            g_engine_sig_pc = uc->uc_mcontext->__ss.__pc;
#else
            g_engine_sig_pc = uc->uc_mcontext.pc;
#endif
            siglongjmp(g_jb_engine, 1);
        }
        signal(sig, SIG_DFL);
        return;
    }
    g_in_native = 0;
    g_nres.sig = sig;
    g_nres.code = si->si_code;
    g_nres.addr = reinterpret_cast<uint64_t>(si->si_addr);
#if defined(__APPLE__)
    const auto& ss = uc->uc_mcontext->__ss;
    for (int i = 0; i < 29; ++i) g_nres.st.x[i] = ss.__x[i];
    g_nres.st.x[29] = ss.__fp;
    g_nres.st.x[30] = ss.__lr;
    g_nres.st.sp = ss.__sp;
    g_nres.pc = ss.__pc;
    g_nres.st.nzcv = ss.__cpsr & 0xf0000000u;
    const auto& ns = uc->uc_mcontext->__ns;
    for (int i = 0; i < 32; ++i) std::memcpy(g_nres.st.v[i], &ns.__v[i], 16);
    g_nres.st.fpsr = ns.__fpsr;
    g_nres.st.fpcr = ns.__fpcr;
#else
    const auto& mc = uc->uc_mcontext;
    for (int i = 0; i < 31; ++i) g_nres.st.x[i] = mc.regs[i];
    g_nres.st.sp = mc.sp;
    g_nres.pc = mc.pc;
    g_nres.st.nzcv = mc.pstate & 0xf0000000u;
    const uint8_t* p = reinterpret_cast<const uint8_t*>(&mc.__reserved);
    for (int guard = 0; guard < 64; ++guard) {
        uint32_t head[2];
        std::memcpy(head, p, 8);
        if (head[0] == 0 || head[1] == 0) break;
        if (head[0] == kFpsimdMagic) {
            const auto* f = reinterpret_cast<const FpsimdCtx*>(p);
            for (int i = 0; i < 32; ++i) std::memcpy(g_nres.st.v[i], &f->vregs[i], 16);
            g_nres.st.fpsr = f->fpsr;
            g_nres.st.fpcr = f->fpcr;
            break;
        }
        p += head[1];
    }
#endif
    siglongjmp(g_jb, 1);
}

void install_signals() {
    static std::vector<uint8_t> alt(256 * 1024);
    stack_t ss{};
    ss.ss_sp = alt.data();
    ss.ss_size = alt.size();
    sigaltstack(&ss, nullptr);
    struct sigaction sa{};
    sa.sa_sigaction = on_signal;
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigemptyset(&sa.sa_mask);
    for (int s : {SIGSEGV, SIGBUS, SIGILL, SIGTRAP, SIGFPE, SIGALRM}) sigaction(s, &sa, nullptr);
}

inline uint64_t mrs_fpcr() {
    uint64_t v;
    __asm__ volatile("mrs %0, fpcr" : "=r"(v));
    return v;
}
inline uint64_t mrs_fpsr() {
    uint64_t v;
    __asm__ volatile("mrs %0, fpsr" : "=r"(v));
    return v;
}
inline void msr_fpcr(uint64_t v) { __asm__ volatile("msr fpcr, %0" ::"r"(v)); }
inline void msr_fpsr(uint64_t v) { __asm__ volatile("msr fpsr, %0" ::"r"(v)); }
inline uint64_t mrs_tpidrro() {
    uint64_t v;
    __asm__ volatile("mrs %0, tpidrro_el0" : "=r"(v));
    return v;
}

// ---- trampoline ------------------------------------------------------------------------------

uint32_t stp_pre(uint32_t a, uint32_t b, int32_t off) {
    return 0xA9800000u | ((uint32_t(off / 8) & 0x7f) << 15) | (b << 10) | (31u << 5) | a;
}
uint32_t ldp_post(uint32_t a, uint32_t b, int32_t off) {
    return 0xA8C00000u | ((uint32_t(off / 8) & 0x7f) << 15) | (b << 10) | (31u << 5) | a;
}

struct Case {
    std::vector<uint32_t> seq;
    NState init{};
    uint32_t R = 0;
    bool tpidr = false;
};

// Writes prologue, sequence, epilogue and pool; returns the engine start PC.
size_t emit_case(const Case& c, Rng& pool_rng) {
    using namespace a64;
    std::vector<uint32_t> pro;
    pro.push_back(stp_pre(29, 30, -16));
    pro.push_back(stp_pre(27, 28, -16));
    pro.push_back(stp_pre(25, 26, -16));
    pro.push_back(stp_pre(23, 24, -16));
    pro.push_back(stp_pre(21, 22, -16));
    pro.push_back(stp_pre(19, 20, -16));
    for (uint32_t d = 8; d < 16; d += 2) pro.push_back(stp_d_pre(d, d + 1, -16));
    pro.push_back(addi(9, SP, 0));
    pro.push_back(str_u(3, 9, 0, kOffHostSp));
    if (c.tpidr) {
        pro.push_back(mrs(9, TPIDR_EL0));
        pro.push_back(str_u(3, 9, 0, kOffHostTpidr));
        pro.push_back(ldr_u(3, 9, 0, kOffTpidr));
        pro.push_back(msr(TPIDR_EL0, 9));
    }
    pro.push_back(ldr_u(3, 9, 0, kOffFpcr));
    pro.push_back(msr(FPCR, 9));
    pro.push_back(ldr_u(3, 9, 0, kOffFpsr));
    pro.push_back(msr(FPSR, 9));
    pro.push_back(ldr_u(3, 9, 0, kOffSp));
    pro.push_back(addi(SP, 9, 0));
    pro.push_back(ldr_u(3, 9, 0, kOffNzcv));
    pro.push_back(msr(NZCV, 9));
    for (uint32_t i = 0; i < 32; i += 2) pro.push_back(ldp_q(i, i + 1, 0, int32_t(kOffV + 16 * i)));
    if (c.R != 0) pro.push_back(mov(c.R, 0));
    for (uint32_t i = 0; i < 31; ++i)
        if (i != 18 && i != c.R) pro.push_back(ldr_u(3, i, c.R, 8 * i));
    pro.push_back(clrex());  // the sequence starts with an open exclusive monitor
    pro.push_back(b(int32_t(kSeqOff / 4 - pro.size())));
    while (pro.size() * 4 < kSeqOff) pro.push_back(brk(0x7e6));

    std::vector<uint32_t> epi;
    for (uint32_t i = 0; i < 31; ++i)
        if (i != 18 && i != c.R) epi.push_back(str_u(3, i, c.R, 8 * i));
    for (uint32_t i = 0; i < 32; i += 2) epi.push_back(stp_q(i, i + 1, c.R, int32_t(kOffV + 16 * i)));
    epi.push_back(addi(9, SP, 0));
    epi.push_back(str_u(3, 9, c.R, kOffSp));
    epi.push_back(mrs(9, NZCV));
    epi.push_back(str_u(3, 9, c.R, kOffNzcv));
    epi.push_back(mrs(9, FPCR));
    epi.push_back(str_u(3, 9, c.R, kOffFpcr));
    epi.push_back(mrs(9, FPSR));
    epi.push_back(str_u(3, 9, c.R, kOffFpsr));
    if (c.tpidr) {
        epi.push_back(mrs(9, TPIDR_EL0));
        epi.push_back(str_u(3, 9, c.R, kOffTpidr));
        epi.push_back(ldr_u(3, 9, c.R, kOffHostTpidr));
        epi.push_back(msr(TPIDR_EL0, 9));
    }
    epi.push_back(ldr_u(3, 9, c.R, kOffHostSp));
    epi.push_back(addi(SP, 9, 0));
    for (int32_t d = 14; d >= 8; d -= 2) epi.push_back(ldp_d_post(uint32_t(d), uint32_t(d + 1), 16));
    epi.push_back(ldp_post(19, 20, 16));
    epi.push_back(ldp_post(21, 22, 16));
    epi.push_back(ldp_post(23, 24, 16));
    epi.push_back(ldp_post(25, 26, 16));
    epi.push_back(ldp_post(27, 28, 16));
    epi.push_back(ldp_post(29, 30, 16));
    epi.push_back(ret());
    if ((c.seq.size() + epi.size()) * 4 > kSeqMax) std::abort();

    code_write_begin();
    std::memcpy(g_code, pro.data(), pro.size() * 4);
    std::memcpy(g_code + kSeqOff, c.seq.data(), c.seq.size() * 4);
    const size_t end = kSeqOff + c.seq.size() * 4;
    std::memcpy(g_code + end, epi.data(), epi.size() * 4);
    static bool pool_done = false;
    if (!pool_done) {
        for (size_t i = kPoolOff; i < kCodeSize; i += 8) {
            const uint64_t v = pool_rng.interesting();
            std::memcpy(g_code + i, &v, 8);
        }
        pool_done = true;
    }
    code_write_end();
    std::memcpy(g_copy, g_code, kCodeSize);
    std::memcpy(g_copy + end, &kEndBrk, 4);
    return end;
}

// UBSan's -fsanitize=function (clang) reads the 8 bytes before the target of
// an indirect call; before the generated code that may be another mapping's
// guard page.
#if defined(__clang__)
__attribute__((no_sanitize("function")))
#endif
NativeResult run_native(const Case& c) {
    using Fn = void (*)(NState*);
    static NState st;
    st = c.init;
    g_nres = NativeResult{};
    const uint64_t host_fpcr = mrs_fpcr(), host_fpsr = mrs_fpsr();
    itimerval watchdog{};
    watchdog.it_value.tv_sec = kNativeSeconds;
    if (sigsetjmp(g_jb, 1) == 0) {
        setitimer(ITIMER_REAL, &watchdog, nullptr);
        g_in_native = 1;
        reinterpret_cast<Fn>(reinterpret_cast<uintptr_t>(g_code))(&st);
        g_in_native = 0;
        g_nres.st = st;
    }
    watchdog.it_value.tv_sec = 0;
    setitimer(ITIMER_REAL, &watchdog, nullptr);
    msr_fpcr(host_fpcr);
    msr_fpsr(host_fpsr);
    return g_nres;
}

// ---- form helpers ----------------------------------------------------------------------------

bool field_of(const FormDesc* f, const char* name, uint32_t* lsb, uint32_t* width) {
    for (uint16_t i = 0; i < f->nfields; ++i) {
        const auto& d = kFormFields[f->field0 + i];
        if (std::strcmp(d.name, name) == 0) {
            *lsb = d.lsb;
            *width = d.width;
            return true;
        }
    }
    return false;
}
bool has(const FormDesc* f, const char* name) {
    uint32_t l, w;
    return field_of(f, name, &l, &w);
}
void setf(const FormDesc* f, uint32_t& insn, const char* name, uint32_t v) {
    uint32_t lsb, width;
    if (!field_of(f, name, &lsb, &width)) return;
    const uint32_t m = (width == 32 ? ~0u : ((1u << width) - 1)) << lsb;
    insn = (insn & ~m) | ((v << lsb) & m);
}
uint32_t getf(const FormDesc* f, uint32_t insn, const char* name) {
    uint32_t lsb, width;
    if (!field_of(f, name, &lsb, &width)) return 0;
    return (insn >> lsb) & ((1u << width) - 1);
}
bool named(const FormDesc* f, const char* prefix) {
    return std::strncmp(f->name, prefix, std::strlen(prefix)) == 0;
}

std::vector<const FormDesc*> forms_where(bool (*pred)(const FormDesc*)) {
    std::vector<const FormDesc*> out;
    for (const FormDesc& f : kForms)
        if (f.status == FormStatus::Impl && pred(&f)) out.push_back(&f);
    return out;
}

// ---- generators --------------------------------------------------------------------------------

struct Gen {
    Rng& r;
    Case c;
    std::vector<bool> avoid = std::vector<bool>(32, false);  // registers the sequence must not name
    uint64_t win = reinterpret_cast<uint64_t>(g_win);
    uint64_t code = reinterpret_cast<uint64_t>(g_code);

    explicit Gen(Rng& rng) : r(rng) {
        static const uint32_t kR[] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 10, 11, 12, 13, 14, 15, 16, 17,
                                      19, 20, 21, 22, 23, 24, 25, 26, 27, 28};
        c.R = kR[r.below(sizeof(kR) / sizeof(kR[0]))];
        avoid[18] = avoid[c.R] = true;
        for (int i = 0; i < 31; ++i) c.init.x[i] = r.interesting();
        for (auto& v : c.init.v) {
            v[0] = r.next();
            v[1] = r.next();
        }
        c.init.sp = r.interesting();
        c.init.nzcv = uint64_t(r.below(16)) << 28;
        c.init.tpidr = r.next();
    }
    uint64_t pc() const { return code + kSeqOff + 4 * c.seq.size(); }
    uint32_t reg(bool allow31 = true) {
        for (;;) {
            const uint32_t n = uint32_t(r.below(allow31 ? 32 : 31));
            if (!avoid[n]) return n;
        }
    }
    uint32_t reg_not(const std::vector<uint32_t>& also, bool allow31 = true) {
        for (;;) {
            const uint32_t n = reg(allow31);
            bool bad = false;
            for (uint32_t a : also) bad |= a == n;
            if (!bad) return n;
        }
    }
    void put(uint32_t w) { c.seq.push_back(w); }
};

bool is_alu(const FormDesc* f) {
    return (std::strcmp(f->cls, "dp_imm") == 0 || std::strcmp(f->cls, "dp_reg") == 0) &&
           !named(f, "ADR");
}

// Whether the translator accepts insn as an implemented form. Used only to
// steer generation toward valid encodings; results still come from the host.
bool translator_accepts(uint32_t insn) {
    const FormDesc* f = van::decode(insn);
    if (!f || f->status != FormStatus::Impl) return false;
    static uint8_t page[VAN_GUEST_PAGE_SIZE];
    std::memcpy(page, &insn, 4);
    van::Tx t;
    t.page = page;
    t.max_insns = 1;
    t.slot_start.push_back(0);
    t.form = f;
    return f->emit(t, insn);
}

uint32_t random_alu(Gen& g, const std::vector<const FormDesc*>& forms, uint32_t avoid_rd = 99,
                    unsigned invalid_pct = 10) {
    const bool want_valid = !g.r.chance(invalid_pct);
    for (int tries = 0;; ++tries) {
        const FormDesc* f = forms[g.r.below(forms.size())];
        uint32_t insn = f->value | (g.r.u32() & ~f->mask);
        for (const char* n : {"rn", "rm", "ra"}) setf(f, insn, n, g.reg());
        std::vector<uint32_t> no;
        if (avoid_rd != 99) no.push_back(avoid_rd);
        setf(f, insn, "rd", g.reg_not(no));
        if (!want_valid || tries > 64 || translator_accepts(insn)) return insn;
    }
}

void gen_alu(Gen& g, int n) {
    static const auto forms = forms_where(is_alu);
    for (int i = 0; i < n; ++i) g.put(random_alu(g, forms));
}

// Random words in the data-processing spaces: checks that the engine never
// executes what the host rejects, and matches the host on what both run.
void gen_fuzz(Gen& g, int n) {
    for (int i = 0; i < n; ++i) {
        for (;;) {
            uint32_t w = g.r.u32();
            if (g.r.chance(50)) w = (w & ~0x1C000000u) | 0x10000000u;  // dp immediate
            else w = (w & ~0x0E000000u) | 0x0A000000u;                 // dp register
            bool bad = false;
            for (uint32_t sh : {0u, 5u, 10u, 16u}) {
                const uint32_t f = (w >> sh) & 31;
                bad |= g.avoid[f];
            }
            if (!bad) {
                g.put(w);
                break;
            }
        }
    }
}

void gen_pcrel(Gen& g, int n) {
    using namespace a64;
    for (int i = 0; i < n; ++i) {
        const uint32_t rd = g.reg(false);
        switch (g.r.below(5)) {
        case 0: g.put(adr(rd, int32_t(g.r.range(-(1 << 20), (1 << 20) - 1)))); break;
        case 1: g.put(adrp(rd, int32_t(g.r.range(-(1 << 20), (1 << 20) - 1)))); break;
        case 2: {  // ADRP + ADD (fused)
            g.put(adrp(rd, int32_t(g.r.range(-1000, 1000))));
            const uint32_t rd2 = g.r.chance(50) ? rd : g.reg();
            g.put(addi(rd2, rd, uint32_t(g.r.below(4096)), true, g.r.chance(20)));
            break;
        }
        default: {  // ADRP + LDR from the literal pool (fused)
            const bool x = g.r.chance(50);
            const uint32_t pages = uint32_t(g.r.range(4, x ? 8 : 11));
            const uint64_t pagebase = (g.pc() & ~0xfffull) + pages * 4096ull;
            const uint64_t limit = g.code + kCodeSize - pagebase - (x ? 8 : 4);
            const uint64_t maxoff = std::min<uint64_t>(limit, x ? 32760 : 16380);
            const uint32_t off = uint32_t(g.r.below(maxoff / (x ? 8 : 4) + 1)) * (x ? 8 : 4);
            g.put(adrp(rd, int32_t(pages)));
            const uint32_t rt = g.r.chance(40) ? rd : g.reg();
            g.put(ldr_u(x ? 3 : 2, rt, rd, off));
            break;
        }
        }
    }
}

// Branches with forward targets inside the sequence, mixed with ALU and
// compare + B.cond pairs (the fused form).
void gen_branch(Gen& g, int slots) {
    using namespace a64;
    static const auto forms = forms_where(is_alu);
    struct Fix {
        size_t word;
        int slot;
        uint32_t kind;  // 0 imm26, 1 imm19, 2 imm14, 3 adr
    };
    std::vector<size_t> slot_word;
    std::vector<Fix> fixes;
    for (int s = 0; s < slots; ++s) {
        slot_word.push_back(g.c.seq.size());
        const int target = int(g.r.range(s + 1, slots));
        switch (g.r.below(12)) {
        case 0:
        case 1:
            g.put(random_alu(g, forms));
            break;
        case 2: {  // compare + B.cond
            const uint32_t rn = g.reg(), rm = g.reg();
            switch (g.r.below(4)) {
            case 0: g.put(cmpi(rn == 31 ? 31 : rn, uint32_t(g.r.below(4096)), g.r.chance(50))); break;
            case 1: g.put(cmpr(rn, rm, g.r.chance(50))); break;
            case 2: g.put((g.r.chance(50) ? 0xEA000000u : 0x6A000000u) | (rm << 16) | (rn << 5) | 31); break;  // tst reg
            default: g.put((g.r.chance(50) ? 0xB100001Fu : 0x3100001Fu) | (uint32_t(g.r.below(4096)) << 10) | (rn << 5)); break;  // cmn imm
            }
            fixes.push_back({g.c.seq.size(), target, 1});
            g.put(bcond(uint32_t(g.r.below(16)), 0));
            break;
        }
        case 3:
            fixes.push_back({g.c.seq.size(), target, 1});
            g.put(bcond(uint32_t(g.r.below(16)), 0));
            break;
        case 4:
            fixes.push_back({g.c.seq.size(), target, 0});
            g.put(g.r.chance(50) ? b(0) : bl(0));
            break;
        case 5:
        case 6: {
            const uint32_t rt = g.reg();
            fixes.push_back({g.c.seq.size(), target, 1});
            g.put(g.r.chance(50) ? cbz(rt, 0, g.r.chance(50)) : cbnz(rt, 0, g.r.chance(50)));
            break;
        }
        case 7:
        case 8: {
            const uint32_t rt = g.reg();
            const uint32_t bit = uint32_t(g.r.below(64));
            fixes.push_back({g.c.seq.size(), target, 2});
            g.put((g.r.chance(50) ? 0x36000000u : 0x37000000u) | ((bit >> 5) << 31) |
                  ((bit & 31) << 19) | rt);
            break;
        }
        case 9:
        case 10: {  // ADR + BR/BLR/RET
            const uint32_t rt = g.reg(false);
            fixes.push_back({g.c.seq.size(), target, 3});
            g.put(adr(rt, 0));
            const uint32_t k = uint32_t(g.r.below(3));
            g.put(k == 0 ? br(rt) : k == 1 ? blr(rt) : ret(rt));
            break;
        }
        default:
            g.put(nop());
            break;
        }
    }
    slot_word.push_back(g.c.seq.size());  // the end
    for (const Fix& f : fixes) {
        const int32_t delta = int32_t(slot_word[size_t(f.slot)]) - int32_t(f.word);
        uint32_t& w = g.c.seq[f.word];
        switch (f.kind) {
        case 0: w |= uint32_t(delta) & 0x3ffffff; break;
        case 1: w |= (uint32_t(delta) & 0x7ffff) << 5; break;
        case 2: w |= (uint32_t(delta) & 0x3fff) << 5; break;
        default: w = a64::adr(w & 31, delta * 4); break;
        }
    }
}

// A counted loop whose body has ALU work and inner forward branches.
void gen_loop(Gen& g, int body) {
    using namespace a64;
    static const auto forms = forms_where(is_alu);
    const uint32_t ctr = g.reg(false);
    g.avoid[ctr] = true;
    g.put(movz(ctr, uint32_t(g.r.range(1, 40))));
    const size_t top = g.c.seq.size();
    for (int i = 0; i < body; ++i) {
        if (g.r.chance(15) && i + 2 < body) {
            const uint32_t rt = g.reg();
            g.put(cbz(rt, 2));
            g.put(random_alu(g, forms));
            ++i;
        } else {
            g.put(random_alu(g, forms));
        }
    }
    const int32_t back = int32_t(top) - int32_t(g.c.seq.size() + 1);
    if (g.r.chance(50)) {
        g.put(subsi(ctr, ctr, 1));
        g.put(bcond(NE, back));
    } else {
        g.put(subi(ctr, ctr, 1));
        g.put(cbnz(ctr, back));
    }
    g.avoid[ctr] = false;
}

// ---- loads and stores --------------------------------------------------------------------------

bool is_ldst(const FormDesc* f) { return std::strcmp(f->cls, "ldst") == 0; }

struct Mem {
    std::vector<uint32_t> bases;  // never written except by writeback
    uint32_t aligned_base = 0;    // 16-byte aligned (ordered accesses)
    uint32_t index = 0;           // set by MOVZ/MOVN before each register-offset access
};

void setup_bases(Gen& g, Mem& m, bool edges) {
    for (int i = 0; i < 3; ++i) {
        const uint32_t b = g.reg(false);
        g.avoid[b] = true;
        m.bases.push_back(b);
        uint64_t v;
        if (edges) {
            v = g.r.chance(50) ? g.win + kWin - uint64_t(g.r.range(0, 96))
                               : g.win + uint64_t(g.r.range(0, 96));
        } else {
            v = g.win + 32 * 1024 + g.r.below(168 * 1024);
        }
        if (i == 0) v &= ~15ull;
        if (g.r.chance(30)) v |= uint64_t(g.r.below(256)) << 56;  // TBI tag
        g.c.init.x[b] = v;
    }
    m.aligned_base = m.bases[0];
    m.index = g.reg(false);
    g.avoid[m.index] = true;
    g.c.init.sp = (g.win + 128 * 1024) & ~15ull;
    if (edges && g.r.chance(30)) g.c.init.sp = (g.win + kWin - 16 * uint64_t(g.r.range(0, 4))) & ~15ull;
}

// The align class: sometimes an SP that is not 16-byte aligned, so accesses
// with SP as their base raise SP alignment faults.
void misalign_sp(Gen& g) {
    if (g.r.chance(30)) g.c.init.sp = ((g.win + 128 * 1024) & ~15ull) + uint64_t(g.r.range(1, 15));
}

void gen_ldst_one(Gen& g, Mem& m, const std::vector<const FormDesc*>& forms, bool align_faults) {
    using namespace a64;
    const FormDesc* f = forms[g.r.below(forms.size())];
    uint32_t insn = f->value | (g.r.u32() & ~f->mask);
    const bool ordered_off = named(f, "STLUR") || named(f, "LDAPUR");
    const bool ordered = named(f, "STLR") || named(f, "LDAR") || named(f, "LDAPR") || ordered_off;
    const bool literal = has(f, "imm19");
    const bool pair = has(f, "imm7");
    const bool imm9 = has(f, "imm9");
    const bool regoff = has(f, "option");
    const bool load = (insn >> 22) & 1;
    const bool prfm = named(f, "PRF");

    const bool writeback = (imm9 && (((insn >> 10) & 3) == 1 || ((insn >> 10) & 3) == 3)) ||
                           (pair && (((insn >> 23) & 7) == 1 || ((insn >> 23) & 7) == 3));
    // The aligned base never takes writeback, so ordered accesses stay aligned.
    uint32_t rn = g.r.chance(20) ? 31
                  : writeback    ? m.bases[1 + g.r.below(m.bases.size() - 1)]
                                 : m.bases[g.r.below(m.bases.size())];
    if (ordered) rn = g.r.chance(25) ? 31 : m.aligned_base;
    std::vector<uint32_t> taken;
    const uint32_t rt = prfm ? uint32_t(g.r.below(32)) : g.reg();
    taken.push_back(rt);
    uint32_t rt2 = 31;
    if (pair) {
        // Loads into the same register twice are UNPREDICTABLE.
        rt2 = load ? g.reg_not({rt}) : g.reg();
    }
    if (literal) {
        const bool x = (insn >> 30) == 1;
        const uint64_t target = g.code + kPoolOff + g.r.below((kCodeSize - kPoolOff - 8) / 4) * 4;
        const int64_t delta = (int64_t(target) - int64_t(g.pc())) / 4;
        (void)x;
        setf(f, insn, "imm19", uint32_t(delta));
        setf(f, insn, "rt", rt);
        g.put(insn);
        return;
    }
    if (regoff) {
        const uint32_t option = getf(f, insn, "option") | 2;  // only extend options with bit 1 set
        setf(f, insn, "option", option);
        const uint64_t k = g.r.below(200);
        const bool neg = g.r.chance(40);
        switch (option) {
        case 2:  // UXTW: low 32 bits, upper ignored
            g.put(movz(m.index, uint32_t(k)));
            if (g.r.chance(50)) g.put(movk(m.index, uint32_t(g.r.below(65536)), 2 + uint32_t(g.r.below(2))));
            break;
        case 6:  // SXTW
            g.put(neg ? movn(m.index, uint32_t(k), 0, false) : movz(m.index, uint32_t(k), 0, false));
            if (g.r.chance(50)) g.put(movk(m.index, uint32_t(g.r.below(65536)), 2 + uint32_t(g.r.below(2))));
            break;
        default:  // LSL / SXTX
            g.put(neg && option == 7 ? movn(m.index, uint32_t(k)) : movz(m.index, uint32_t(k)));
            break;
        }
        setf(f, insn, "rm", m.index);
    }
    if (imm9) {
        const uint32_t mode = (insn >> 10) & 3;
        if (rn == 31 && (mode == 1 || mode == 3)) setf(f, insn, "imm9", uint32_t(g.r.range(-16, 15) * 16));
    }
    if (pair) {
        const uint32_t cls = (insn >> 23) & 7;
        const bool wb = cls == 1 || cls == 3;
        if (rn == 31 && wb) {
            const uint32_t scale = (insn >> 31) ? 8 : 4;
            const int32_t k = int32_t(g.r.range(-4, 3)) * int32_t(16 / scale);
            setf(f, insn, "imm7", uint32_t(k));
        }
    }
    if (ordered_off) {
        // The offset keeps the address aligned, or (align class) makes it
        // cross a 16-byte granule, which faults on both hosts and here.
        const uint32_t size = 1u << (insn >> 30);
        int32_t off = int32_t(g.r.range(-256 / int64_t(size), 255 / int64_t(size))) * int32_t(size);
        if (align_faults && size > 1)
            off = int32_t(g.r.range(-15, 14)) * 16 + int32_t(g.r.range(16 - size + 1, 15));
        setf(f, insn, "imm9", uint32_t(off));
    } else if (ordered) {
        setf(f, insn, "rs", 31);
        setf(f, insn, "rt2", 31);
        if (align_faults && rn != 31) {
            // A misaligned base that crosses a 16-byte granule faults on both
            // hosts and in the engine (aligned bases never fault).
            const uint32_t size = 1u << (insn >> 30);
            if (size > 1) {
                const uint64_t lo = 16 - size + 1;
                g.put(addi(rn, rn, uint32_t(g.r.range(int64_t(lo), 15))));
            }
        }
    }
    setf(f, insn, "rn", rn);
    setf(f, insn, "rt", rt);
    if (pair) setf(f, insn, "rt2", rt2);
    g.put(insn);
}

void gen_ldst(Gen& g, int n, bool edges, bool align_faults) {
    static const auto forms = forms_where(is_ldst);
    Mem m;
    setup_bases(g, m, edges);
    if (align_faults) misalign_sp(g);
    for (int i = 0; i < n; ++i) {
        if (!align_faults && g.r.chance(15)) {
            static const auto alu = forms_where(is_alu);
            g.put(random_alu(g, alu, 31, 2));  // never writes a base (avoided) or SP
        } else {
            gen_ldst_one(g, m, forms, align_faults);
        }
        if (g.c.seq.size() > 600) break;
    }
}

// ---- pair gadgets ------------------------------------------------------------------------------
//
// The pairs class: each slot runs one entry of kPairs (gen/gen_gadgets.py's
// PAIRS) as two instructions whose gadgets the translator pairs. A forward
// variant (_f) reads the register the instruction before it wrote (an ADD
// before a first); a second that has a forward variant but is not one never
// reads the first's result, a second without one may. An SP gadget with the
// alignment check (_c) is its block's first SP access (the slot starts a
// block), one without follows an SP access. Branches go to the slot's end;
// an indirect branch's target is computed or loaded by the first. A load
// whose value the second uses as an address reads a pointer into the data
// window that the slot stored, or an address below 0x8000 (unmapped on both
// hosts: a page fault). Before each pair comes a separator that no pair
// starts or ends with and whose result nothing reads. The class must
// substitute every pair gadget in blocks that ran (on Darwin all but those
// that read TPIDR_EL0, see pair_runs_here).

constexpr uint32_t kNoReg = 99;

bool forward_variant(van::Gid g) {
    for (const auto& v : van::kFwdVariants)
        if (v.f == g) return true;
    return false;
}
bool has_forward(van::Gid g) {
    for (const auto& v : van::kFwdVariants)
        if (v.g == g) return true;
    return false;
}
bool starts(const std::string& s, const char* p) { return s.rfind(p, 0) == 0; }
bool ends(const std::string& s, const char* p) {
    const size_t n = std::strlen(p);
    return s.size() >= n && s.compare(s.size() - n, n, p) == 0;
}

// An entry of kPairs: its gadgets' names without the forward suffix.
struct PairSpec {
    size_t index;  // in kPairs
    std::string a, b;
    bool a_fwd, b_fwd;   // the forward variants
    bool b_has_fwd;      // the second (not a forward variant) has one
    bool tpidr;          // reads TPIDR_EL0
};

const std::vector<PairSpec>& pair_specs() {
    static const std::vector<PairSpec> specs = [] {
        std::vector<PairSpec> v;
        auto base = [](van::Gid g) {
            std::string n = van::kGadgetName[g];
            if (forward_variant(g)) n.resize(n.size() - 2);  // "_f"
            return n;
        };
        for (size_t i = 0; i < std::size(van::kPairs); ++i) {
            const auto& p = van::kPairs[i];
            if (p.a == van::G_COUNT) continue;
            PairSpec s{i, base(p.a), base(p.b), forward_variant(p.a), forward_variant(p.b), has_forward(p.b), false};
            s.tpidr = s.a == "mrs_tpidr" || s.b == "mrs_tpidr";
            v.push_back(s);
        }
        return v;
    }();
    return specs;
}

// Whether the class can run the pair on this host: TPIDR_EL0 is the
// guest's only in a case that sets it, which Darwin's harness cannot (the
// host keeps its CPU number there).
bool pair_runs_here(const PairSpec& p) {
#if defined(__APPLE__)
    return !p.tpidr;
#else
    (void)p;
    return true;
#endif
}

uint32_t ldst_reg(uint32_t size, bool load, uint32_t rt, uint32_t rn, uint32_t rm, uint32_t option, bool s) {
    return (size << 30) | (load ? 0x38600800u : 0x38200800u) | (rm << 16) | (option << 13) | (uint32_t(s) << 12) |
           (rn << 5) | rt;
}

// Where a load with an unsigned offset loads from, relative to its base.
uint32_t load_offset(uint32_t w) { return ((w >> 10) & 0xfff) << (w >> 30); }

struct PairSlot {
    Gen& g;
    const Mem& m;
    std::vector<uint32_t> setup;  // before the separator
    std::vector<uint32_t> body;   // the pair (a fused second takes two words)
    std::vector<size_t> to_end;   // body words that branch to the slot's end
    std::vector<std::pair<size_t, int32_t>> adr_to_end;  // setup ADRs of the slot's end (+ bytes)
};

// A register of the pool (not avoided, not 31) other than those given.
uint32_t pool(Gen& g, std::initializer_list<uint32_t> no) {
    for (;;) {
        const uint32_t n = g.reg(false);
        bool bad = false;
        for (uint32_t x : no) bad |= x == n;
        if (!bad) return n;
    }
}

// Emits the instruction of gadget `name` (no _f suffix) into s.body. src:
// the register of its operand that a forward variant reads (kNoReg: B for a
// load's address, any register but `avoid` otherwise); others: kNoReg, or a
// register its other source operands may read (sometimes do). Returns the
// register it writes first (kNoReg: none); *dst2 the second one of a pair
// load.
uint32_t emit_pair_insn(PairSlot& s, const std::string& name, uint32_t src, uint32_t avoid, uint32_t others,
                        uint32_t* dst2) {
    using namespace a64;
    Gen& g = s.g;
    const Mem& m = s.m;
    const uint32_t B = m.bases[0];
    const bool given = src != kNoReg;
    if (!given) src = pool(g, {avoid});
    auto other = [&] { return others != kNoReg && g.r.chance(30) ? others : pool(g, {avoid}); };
    const uint32_t d = pool(g, {avoid, src});
    auto put = [&](uint32_t w) { s.body.push_back(w); };
    auto rrr = [&](uint32_t op) { put(op | (other() << 16) | (src << 5) | d); return d; };
    const bool x = ends(name, "_x");
    // data processing
    if (name == "mov_x" || name == "mov_w") return put(mov(d, src, x)), d;
    if (name == "movc") return put(g.r.chance(70) ? movz(d, uint32_t(g.r.below(65536)), uint32_t(g.r.below(4)))
                                                  : movn(d, uint32_t(g.r.below(65536)))), d;
    if (name == "mrs_tpidr") return put(mrs(d, TPIDR_EL0)), d;
    if (name == "add_imm_x" || name == "add_imm_w") return put(addi(d, src, uint32_t(g.r.below(4096)), x)), d;
    if (name == "sub_imm_x" || name == "sub_imm_w") return put(subi(d, src, uint32_t(g.r.below(4096)), x)), d;
    if (name == "subs_imm_x" || name == "subs_imm_w") return put(subsi(d, src, uint32_t(g.r.below(4096)), x)), d;
    static const struct { const char* name; uint32_t op; } kRRR[] = {
        {"add_none_x", 0x8B000000u}, {"sub_none_x", 0xCB000000u}, {"sub_none_w", 0x4B000000u},
        {"subs_none_x", 0xEB000000u}, {"subs_none_w", 0x6B000000u}, {"and_none_w", 0x0A000000u},
        {"eor_none_w", 0x4A000000u}, {"lsrv_x", 0x9AC02400u}, {"lsrv_w", 0x1AC02400u}, {"lslv_x", 0x9AC02000u},
        {"udiv_x", 0x9AC00800u}, {"csel_w_cs", 0x1A802000u}, {"csel_x_cs", 0x9A802000u},
    };
    for (const auto& k : kRRR)
        if (name == k.name) return rrr(k.op);
    static const struct { const char* name; uint32_t op; } kShifted[] = {  // shift amount 1-31
        {"orr_lsl_w", 0x2A000000u}, {"add_lsr_w", 0x0B400000u}, {"sub_lsr_w", 0x4B400000u},
    };
    for (const auto& k : kShifted)
        if (name == k.name) return rrr(k.op | (uint32_t(g.r.range(1, 31)) << 10));
    if (name == "madd_w" || name == "msub_x") {  // never MUL/MNEG (ra is not ZR)
        const uint32_t ra = other();
        return rrr((name == "madd_w" ? 0x1B000000u : 0x9B008000u) | (ra << 10));
    }
    if (name == "orr_imm_x")
        return put(0xB2400000u | (uint32_t(g.r.below(64)) << 16) | (uint32_t(g.r.below(63)) << 10) | (src << 5) | d), d;
    if (name == "rev_x") return put(0xDAC00C00u | (src << 5) | d), d;
    if (name == "lsl_amt_w" || name == "lsr_amt_w" || name == "lsl_amt_x" || name == "lsr_amt_x") {
        const uint32_t bits = x ? 64 : 32, sh = uint32_t(g.r.range(1, bits - 1));
        const bool lsl = name[2] == 'l';
        const uint32_t immr = lsl ? bits - sh : sh, imms = lsl ? bits - 1 - sh : bits - 1;
        return put((x ? 0xD3400000u : 0x53000000u) | (immr << 16) | (imms << 10) | (src << 5) | d), d;
    }
    if (name == "ubfm_w") {  // not an LSL, LSR, UXTB or UXTH
        uint32_t immr, imms;
        do {
            immr = uint32_t(g.r.range(1, 30));
            imms = uint32_t(g.r.range(1, 29));
        } while (imms + 1 == immr);
        return put(0x53000000u | (immr << 16) | (imms << 10) | (src << 5) | d), d;
    }
    if (name == "bfm_x")
        return put(0xB3400000u | (uint32_t(g.r.below(64)) << 16) | (uint32_t(g.r.below(64)) << 10) | (src << 5) | d), d;
    // loads and stores: through the data window's base B, a load also
    // through a given address register
    static const struct { const char* name; uint32_t size; bool load; } kOff[] = {
        {"ldrx_off", 3, true}, {"ldrw_off", 2, true}, {"ldrb_off", 0, true},
        {"strx_off", 3, false}, {"strw_off", 2, false}, {"strb_off", 0, false},
    };
    for (const auto& k : kOff)
        if (name == k.name) {
            const uint32_t off = uint32_t(g.r.below(512)) << k.size;
            if (k.load) return put(ldr_u(k.size, d, given ? src : B, off)), d;
            return put(str_u(k.size, src, B, off)), kNoReg;
        }
    if (name == "ldrb_post" || name == "ldrh_pre") {  // writeback to a base other than B
        const uint32_t wb = m.bases[1 + g.r.below(2)];
        const uint32_t imm = uint32_t(g.r.range(-64, 63)) & 0x1ff;
        return put((name == "ldrb_post" ? 0x38400400u : 0x78400C00u) | (imm << 12) | (wb << 5) | d), d;
    }
    static const struct { const char* name; uint32_t size; bool load; uint32_t option; bool s; } kReg[] = {
        {"ldrw_reg_lsl_s2", 2, true, 3, true}, {"ldrw_reg_uxtw_s2", 2, true, 2, true},
        {"ldrx_reg_uxtw_s3", 3, true, 2, true}, {"ldrh_reg_lsl_s1", 1, true, 3, true},
        {"strh_reg_lsl_s1", 1, false, 3, true}, {"strw_reg_lsl_s0", 2, false, 3, false},
        {"strw_reg_uxtw_s2", 2, false, 2, true},
    };
    for (const auto& k : kReg)
        if (name == k.name) {  // the index register holds 0-255 (set in the setup)
            s.setup.push_back(movz(m.index, uint32_t(g.r.below(256))));
            return put(ldst_reg(k.size, k.load, k.load ? d : src, B, m.index, k.option, k.s)), k.load ? d : kNoReg;
        }
    if (name == "ldpx_off" || name == "ldpw_off" || name == "ldpx_off_sp" || name == "ldpx_off_sp_c") {
        const uint32_t t2 = pool(g, {avoid, src, d});
        const uint32_t rn = ends(name, "_off") ? B : SP;
        if (dst2) *dst2 = t2;
        if (name == "ldpw_off")
            return put(0x29400000u | ((uint32_t(g.r.range(-32, 31)) & 0x7f) << 15) | (t2 << 10) | (rn << 5) | d), d;
        return put(ldp_x(d, t2, rn, int32_t(g.r.range(-32, 31)) * 8)), d;
    }
    if (name == "stpq_v_off")
        return put(stp_q(uint32_t(g.r.below(32)), uint32_t(g.r.below(32)), B, int32_t(g.r.range(-32, 31)) * 16)),
               kNoReg;
    if (name == "stpx_off_sp" || name == "stpx_off_sp_c")
        return put(stp_x(src, other(), SP, int32_t(g.r.range(-32, 31)) * 8)), kNoReg;
    if (name == "stpx_pre_sp_c") return put(stp_pre(src, other(), -16)), kNoReg;
    if (name == "strx_pre_sp_c") return put(0xF8000C00u | ((uint32_t(-16) & 0x1ff) << 12) | (31u << 5) | src), kNoReg;
    if (name == "ldpx_post_sp") {
        const uint32_t t2 = pool(g, {avoid, src, d});
        if (dst2) *dst2 = t2;
        return put(ldp_post(d, t2, 16)), d;
    }
    if (name == "ldrx_off_sp") return put(ldr_u(3, d, SP, uint32_t(g.r.below(64)) * 8)), d;
    if (name == "strx_off_sp") return put(str_u(3, src, SP, uint32_t(g.r.below(64)) * 8)), kNoReg;
    // branches to the slot's end
    static const char* const kCond[] = {"eq", "ne", "cs", "cc", "mi", "pl", "vs",
                                        "vc", "hi", "ls", "ge", "lt", "gt", "le"};
    auto cond_of = [&](const std::string& c) {
        for (uint32_t i = 0; i < 14; ++i)
            if (c == kCond[i]) return i;
        std::fprintf(stderr, "pairs: no condition in %s\n", name.c_str());
        std::abort();
    };
    auto branch = [&](uint32_t w) { s.to_end.push_back(s.body.size()); put(w); return kNoReg; };
    if (name == "b") return branch(b(0));
    if (name == "bl") return branch(bl(0));
    if (starts(name, "bcc_")) return branch(bcond(cond_of(name.substr(4)), 0));
    if (name == "cbz_x" || name == "cbz_w") return branch(cbz(src, 0, x));
    if (name == "cbnz_x" || name == "cbnz_w") return branch(cbnz(src, 0, x));
    if (name == "tbz" || name == "tbnz") {
        const uint32_t bit = uint32_t(g.r.below(64));
        return branch((name == "tbz" ? 0x36000000u : 0x37000000u) | ((bit >> 5) << 31) | ((bit & 31) << 19) | src);
    }
    if (starts(name, "fcb_cmp_reg_x_")) {
        put(cmpr(src, other(), true));
        return branch(bcond(cond_of(name.substr(14)), 0));
    }
    if (starts(name, "fcb_cmp_imm_w_")) {
        put(cmpi(src, uint32_t(g.r.below(4096)), false));
        return branch(bcond(cond_of(name.substr(14)), 0));
    }
    if (name == "ret") return put(ret(src)), kNoReg;
    if (name == "br") return put(br(src)), kNoReg;
    if (name == "blr") return put(blr(src)), kNoReg;
    std::fprintf(stderr, "pairs: no encoding for gadget %s (gen_gadgets.py's PAIRS changed?)\n", name.c_str());
    std::abort();
}

bool is_mem(const std::string& n) {
    return starts(n, "ldr") || starts(n, "str") || starts(n, "ldp") || starts(n, "stp");
}
bool is_sp(const std::string& n) { return ends(n, "_sp") || ends(n, "_sp_c"); }

void gen_pairs(Gen& g, int slots) {
    using namespace a64;
    g.avoid[30] = true;  // BL and BLR write it
    Mem m;
    setup_bases(g, m, false);
    const uint32_t B = m.bases[0];
    // TPIDR_EL0 is the guest's only in a case that sets it; such a case has
    // only pairs that read it, which never fault (the harness's signal
    // handler runs on the host's thread pointer). Linux only.
#if defined(__APPLE__)
    const bool tp_case = false;
#else
    const bool tp_case = g.r.chance(3);
#endif
    g.c.tpidr = tp_case;
    static const auto lists = [] {
        std::vector<const PairSpec*> l[2];
        for (const PairSpec& p : pair_specs()) l[p.tpidr].push_back(&p);
        return std::vector<std::vector<const PairSpec*>>{l[0], l[1]};
    }();
    const auto& list = lists[tp_case];
    if (list.empty()) return;
    static const auto alu = forms_where(is_alu);
    const uint32_t Z = pool(g, {}), S = pool(g, {Z});
    g.avoid[Z] = g.avoid[S] = true;
    const uint32_t separator = 0xCA000000u | (S << 16) | (Z << 5) | Z;  // eor xZ, xZ, xS
    for (int k = 0; k < slots && g.c.seq.size() < 500; ++k) {
        const PairSpec& p = *list[g.r.below(list.size())];
        PairSlot s{g, m, {}, {}, {}, {}};
        // a checked SP access is the block's first, an unchecked one follows one
        const bool sp_check = ends(p.a, "_sp_c") || ends(p.b, "_sp_c");
        if (sp_check || g.r.chance(40)) s.setup.push_back(b(1));  // a new block starts behind it
        if (!sp_check && (is_sp(p.a) || is_sp(p.b)))
            s.setup.push_back(ldr_u(3, pool(g, {}), SP, uint32_t(g.r.below(64)) * 8));
        // a forward variant first reads what an ADD (a producer) wrote: an
        // address in the window for a load
        std::vector<uint32_t> pre;
        uint32_t pd = kNoReg, poff = 0;
        if (p.a_fwd) {
            pd = pool(g, {});
            if (is_mem(p.a)) {
                poff = uint32_t(g.r.below(64)) * 8;
                pre.push_back(addi(pd, B, poff));
            } else {
                pre.push_back(addi(pd, pool(g, {pd}), uint32_t(g.r.below(4096))));
            }
        }
        // the first; its result is the second's address or branch target when
        // the second uses it so
        const bool b_addr = p.b_fwd && is_mem(p.b);
        const bool b_ind = p.b == "ret" || p.b == "br" || p.b == "blr";
        const bool a_addsub = p.a == "add_imm_x" || p.a == "sub_imm_x";
        uint32_t a2 = kNoReg;
        const uint32_t ad = emit_pair_insn(s, p.a, p.a_fwd ? pd : b_addr && a_addsub ? B : kNoReg, kNoReg, pd, &a2);
        if (s.body.size() != 1) {
            std::fprintf(stderr, "pairs: %s is not one instruction\n", p.a.c_str());
            std::abort();
        }
        uint32_t& aw = s.body[0];
        const uint32_t a_rn = (aw >> 5) & 31;
        // a load's address: [B + poff + its offset] (B or the producer's B + poff)
        const uint32_t a_at = poff + (is_mem(p.a) ? load_offset(aw) : 0);
        uint32_t target = ad;
        if (b_addr) {
            if (p.a == "ldrx_off") {  // a pointer into the window
                s.setup.push_back(str_u(3, B, B, a_at));
            } else if (p.a == "ldrw_off" || p.a == "ldrb_off") {  // an address below 0x8000
                const uint32_t t = pool(g, {});
                s.setup.push_back(movz(t, 0x1000 + uint32_t(g.r.below(0x5000))));
                s.setup.push_back(str_u(aw >> 30, t, B, a_at));
            } else if (p.a == "movc") {  // an address below 0x8000
                aw = movz(ad, 0x1000 + uint32_t(g.r.below(0x5000)));
            } else if (!a_addsub) {
                std::fprintf(stderr, "pairs: no address from %s for %s\n", p.a.c_str(), p.b.c_str());
                std::abort();
            }
        }
        if (b_ind) {
            if (p.a == "add_imm_x") {  // the target minus a multiple of 4 plus it
                const uint32_t k4 = 4 * uint32_t(g.r.range(1, 8));
                aw = addi(ad, a_rn, k4);
                s.adr_to_end.push_back({s.setup.size(), -int32_t(k4)});
                s.setup.push_back(adr(a_rn, 0));
            } else if (p.a == "bfm_x") {  // a copy of the target (BFXIL #0, #64)
                aw = 0xB3400000u | (63u << 10) | (a_rn << 5) | ad;
                s.adr_to_end.push_back({s.setup.size(), 0});
                s.setup.push_back(adr(a_rn, 0));
            } else if (p.a == "ldrx_off") {  // the target in memory
                const uint32_t t = pool(g, {});
                s.adr_to_end.push_back({s.setup.size(), 0});
                s.setup.push_back(adr(t, 0));
                s.setup.push_back(str_u(3, t, B, a_at));
            } else if (p.a == "ldpx_post_sp") {  // the target pushed, its second register
                const uint32_t t = pool(g, {});
                s.adr_to_end.push_back({s.setup.size(), 0});
                s.setup.push_back(adr(t, 0));
                s.setup.push_back(stp_pre(t, t, -16));
                target = a2;
            } else {
                std::fprintf(stderr, "pairs: no branch target from %s for %s\n", p.a.c_str(), p.b.c_str());
                std::abort();
            }
        } else if (p.a == "ldpx_post_sp") {  // the pair it loads pushed first
            s.setup.push_back(stp_pre(pool(g, {}), pool(g, {}), -16));
        }
        // the second: a forward variant reads the first's result, a gadget
        // with a forward variant never reads it, one without may
        if (p.b_fwd || b_ind) {
            emit_pair_insn(s, p.b, p.b_fwd ? ad : target, kNoReg, kNoReg, nullptr);
        } else if (p.b_has_fwd || ad == kNoReg) {
            emit_pair_insn(s, p.b, kNoReg, ad, kNoReg, nullptr);
        } else {
            emit_pair_insn(s, p.b, g.r.chance(50) ? ad : kNoReg, kNoReg, ad, nullptr);
        }
        // instructions a taken branch skips
        std::vector<uint32_t> fill;
        for (int i = int(g.r.below(3)); i > 0; --i) fill.push_back(random_alu(g, alu, 31, 0));
        // setup, separator, producer, the pair, fillers; branches to the end
        std::vector<uint32_t> words = s.setup;
        words.push_back(separator);
        words.insert(words.end(), pre.begin(), pre.end());
        const size_t at = words.size();
        words.insert(words.end(), s.body.begin(), s.body.end());
        words.insert(words.end(), fill.begin(), fill.end());
        const size_t end = words.size();
        for (size_t f : s.to_end) {
            uint32_t& w = words[at + f];
            const uint32_t delta = uint32_t(end - (at + f));
            if ((w & 0x7C000000u) == 0x14000000u) w |= delta & 0x3ffffff;          // B, BL
            else if ((w & 0x7E000000u) == 0x36000000u) w |= (delta & 0x3fff) << 5;  // TBZ, TBNZ
            else w |= (delta & 0x7ffff) << 5;                                      // B.cond, CBZ, CBNZ
        }
        for (const auto& [i, adj] : s.adr_to_end) words[i] = adr(words[i] & 31, int32_t(end - i) * 4 + adj);
        for (uint32_t w : words) g.put(w);
    }
}

// The pair gadgets in the blocks of the address space (the blocks the case
// ran): counts per kPairs entry.
void count_pairs(van_aspace* as, std::vector<uint64_t>& hits) {
    static const auto by_addr = [] {
        std::vector<std::pair<uint64_t, uint32_t>> v;
        for (const PairSpec& p : pair_specs()) v.push_back({van::gaddr(van::kPairs[p.index].p), uint32_t(p.index)});
        std::sort(v.begin(), v.end());
        return v;
    }();
    hits.resize(std::size(van::kPairs));
    std::lock_guard<van::EngineMutex> lock(as->e->mu);
    as->blocks.for_each([&](uint64_t, const van::Block* b) {
        for (uint32_t i = 0; i < b->nwords; ++i) {
            const auto it = std::lower_bound(by_addr.begin(), by_addr.end(), std::make_pair(b->stream[i], 0u));
            if (it != by_addr.end() && it->first == b->stream[i]) hits[it->second]++;
        }
    });
}

// ---- system instructions -----------------------------------------------------------------------

void gen_sys(Gen& g, int n, bool tpidr) {
    using namespace a64;
    static const auto alu = forms_where(is_alu);
    Mem m;
    setup_bases(g, m, false);
    g.c.init.fpcr = g.r.next() & VAN_PROFILE_FPCR_WRITABLE;
    g.c.init.fpsr = g.r.next() & VAN_PROFILE_FPSR_WRITABLE;
    g.c.tpidr = tpidr;
    static const uint32_t kHints[] = {0, 1, 4, 5, 6, 20, 32, 34, 36, 38};
    for (int i = 0; i < n; ++i) {
        const uint32_t t = g.reg();
        const uint32_t base = m.bases[g.r.below(m.bases.size())];
        switch (g.r.below(tpidr ? 16 : 14)) {
        case 0: g.put(mrs(t, NZCV)); break;
        case 1: g.put(msr(NZCV, t)); break;
        case 2: g.put(mrs(t, FPCR)); break;
        case 3: {
            const uint32_t v = uint32_t(g.r.next()) & VAN_PROFILE_FPCR_WRITABLE;
            const uint32_t tt = g.reg(false);
            g.put(movz(tt, v >> 16, 1));
            g.put(msr(FPCR, tt));
            break;
        }
        case 4: g.put(mrs(t, FPSR)); break;
        case 5: {
            const uint32_t v = uint32_t(g.r.next()) & VAN_PROFILE_FPSR_WRITABLE;
            const uint32_t tt = g.reg(false);
            g.put(movz(tt, v & 0xffff));
            g.put(movk(tt, v >> 16, 1));
            g.put(msr(FPSR, tt));
            break;
        }
        case 6: g.put(0xD50330BFu | (uint32_t(g.r.below(16)) << 8)); break;  // DMB
        case 7: g.put(0xD503309Fu | (uint32_t(g.r.below(16)) << 8)); break;  // DSB
        case 8: g.put(g.r.chance(50) ? isb() : (0xD503305Fu | (uint32_t(g.r.below(16)) << 8))); break;
        case 9: g.put(hint(kHints[g.r.below(sizeof(kHints) / 4)])); break;
        case 10: {
            static const uint32_t kDc[] = {0xD50B7A20u, 0xD50B7B20u, 0xD50B7E20u, 0xD50B7420u, 0xD50B7520u};
            if (tpidr || !g.r.chance(10)) {
                g.put(kDc[g.r.below(5)] | base);  // DC CVAC/CVAU/CIVAC/ZVA, IC IVAU
                break;
            }
            // Cache maintenance on a guard page (PROT_NONE natively, unmapped
            // in the engine) faults; not with the guest TPIDR_EL0 installed.
            // The build server's cores run DC CVAU there without a fault
            // (Apple cores and the engine fault), so it is left out on Linux.
#if defined(__APPLE__)
            const uint32_t op = kDc[g.r.below(5)];
#else
            static const uint32_t kFaulting[] = {0xD50B7A20u, 0xD50B7E20u, 0xD50B7420u, 0xD50B7520u};
            const uint32_t op = kFaulting[g.r.below(4)];
#endif
            const uint32_t a = g.reg_not({31}, false);
            uint64_t v = g.r.chance(50) ? g.win - 8 - 8 * uint64_t(g.r.below(kGuard / 8 - 1))
                                        : g.win + kWin + 8 * uint64_t(g.r.below(kGuard / 8));
            if (g.r.chance(30)) v |= uint64_t(g.r.below(256)) << 56;
            for (uint32_t hw = 0; hw < 4; ++hw)
                g.put(hw == 0 ? movz(a, uint32_t(v) & 0xffff) : movk(a, uint32_t(v >> (16 * hw)) & 0xffff, hw));
            g.put(op | a);
            break;
        }
        case 11: g.put(mrs(t, TPIDRRO_EL0)); break;
        case 12: g.put(mrs(t, CNTFRQ_EL0)); break;
        case 13:
            // While the guest TPIDR_EL0 is installed natively nothing may trap.
            if (tpidr) g.put(a64::addsi(g.reg_not({31}), g.reg(), uint32_t(g.r.below(4096)), g.r.chance(50)));
            else g.put(random_alu(g, alu, 31, 2));
            break;
        case 14: g.put(mrs(t, TPIDR_EL0)); break;
        default: g.put(msr(TPIDR_EL0, t)); break;
        }
    }
}

// ---- FP and Advanced SIMD -----------------------------------------------------------------------

const van::FpInfo& fp_info(const FormDesc* f) { return van::kFpInfo[van::kFpInfoOf(van::form_id(f))]; }
bool is_fp_dp(const FormDesc* f) {
    return !std::strcmp(f->cls, "simd") || !std::strcmp(f->cls, "fp") || !std::strcmp(f->cls, "crypto");
}
bool is_fp_ldst(const FormDesc* f) { return !std::strcmp(f->cls, "fpldst"); }

// An interesting value of a binary16/32/64 lane.
uint64_t fp_lane(Rng& r, unsigned bits) {
    const unsigned e = bits == 16 ? 5 : bits == 32 ? 8 : 11, f = bits - e - 1;
    const uint64_t sign = uint64_t(r.below(2)) << (bits - 1);
    const uint64_t emax = (1ull << e) - 1, fmask = (1ull << f) - 1, bias = emax >> 1;
    switch (r.below(16)) {
    case 0: return sign;                                                       // zero
    case 1: return sign | (emax << f);                                         // infinity
    case 2: return sign | (emax << f) | (1ull << (f - 1)) | (r.next() & (fmask >> 1));  // quiet NaN
    case 3: return sign | (emax << f) | ((r.next() & (fmask >> 1)) | 1);       // signalling NaN
    case 4: return sign | (r.next() & fmask);                                  // subnormal
    case 5: return sign | 1;
    case 6: return sign | (1ull << f);                                         // smallest normal
    case 7: return sign | ((emax - 1) << f) | fmask;                           // largest normal
    case 8: return sign | (bias << f);                                         // 1.0
    case 9: return sign | ((bias - 1) << f);                                   // 0.5
    case 10: case 11: {  // small integers and halves: rounding and conversions
        const uint64_t ex = bias + uint64_t(r.below(std::min<uint64_t>(bias, 66)));
        return sign | (ex << f) | (r.next() & fmask & ~(fmask >> std::min<uint64_t>(f, 3)));
    }
    case 12: {  // near the integer limits
        const uint64_t ex = bias + (r.chance(50) ? 31 : 63) - r.below(2);
        return ex < emax ? (sign | (ex << f) | (r.next() & fmask)) : sign;
    }
    default: return r.next() & (bits == 64 ? ~0ull : ((1ull << bits) - 1));
    }
}

void random_vreg(Rng& r, uint64_t v[2]) {
    const unsigned kind = unsigned(r.below(6));
    if (kind >= 3) {
        if (kind == 3) {
            v[0] = r.interesting();
            v[1] = r.interesting();
        } else {
            v[0] = r.next();
            v[1] = r.next();
        }
        return;
    }
    const unsigned bits = 16u << kind;
    v[0] = v[1] = 0;
    for (unsigned i = 0; i < 128; i += bits) v[i / 64] |= fp_lane(r, bits) << (i % 64);
}

void random_fp_state(Gen& g) {
    for (auto& v : g.c.init.v) random_vreg(g.r, v);
    g.c.init.fpcr = g.r.chance(30) ? 0 : (g.r.next() & VAN_PROFILE_FPCR_WRITABLE);
    g.c.init.fpsr = g.r.chance(50) ? 0 : (g.r.next() & VAN_PROFILE_FPSR_WRITABLE);
}

// Register fields of an FP/SIMD form get random registers: any V register,
// general registers other than R and x18 (31 is the zero register).
uint32_t fp_with_regs(Gen& g, const FormDesc* f, uint32_t insn) {
    for (const van::FpRole& ro : fp_info(f).roles) {
        if (!ro.width || ro.kind > 3) continue;
        const uint32_t m = ((1u << ro.width) - 1) << ro.lsb;
        const uint32_t v = ro.kind == 1 ? uint32_t(g.r.below(1u << ro.width)) : g.reg();
        insn = (insn & ~m) | (v << ro.lsb);
    }
    return insn;
}

// A valid encoding of a stub-backed form, or random fields for the others.
uint32_t random_fp_key(Gen& g, const FormDesc* f) {
    const van::FpInfo& fi = fp_info(f);
    if (fi.count) return van::kFpKeys[fi.first + g.r.below(fi.count)] | f->value;
    return f->value | (g.r.u32() & ~f->mask);
}

void gen_simd(Gen& g, int n) {
    using namespace a64;
    static const auto forms = forms_where(is_fp_dp);
    random_fp_state(g);
    for (int i = 0; i < n; ++i) {
        if (g.r.chance(4)) {  // FPCR changes inside the sequence
            const uint32_t v = uint32_t(g.r.next()) & VAN_PROFILE_FPCR_WRITABLE;
            const uint32_t tt = g.reg(false);
            g.put(movz(tt, v >> 16, 1));
            g.put(msr(FPCR, tt));
            continue;
        }
        if (g.r.chance(3)) {
            g.put(mrs(g.reg(), FPSR));
            continue;
        }
        const FormDesc* f = forms[g.r.below(forms.size())];
        g.put(fp_with_regs(g, f, random_fp_key(g, f)));
    }
}

// Every valid FP/SIMD data-processing encoding (registers excluded), in order:
// each stub key once, and every field value of the forms without stubs.
struct SweepItem {
    const FormDesc* f;
    uint32_t word;
};
const std::vector<SweepItem>& sweep_items() {
    static const std::vector<SweepItem> items = [] {
        std::vector<SweepItem> v;
        for (const FormDesc& f : kForms) {
            if (f.status != FormStatus::Impl || !is_fp_dp(&f)) continue;
            const van::FpInfo& fi = fp_info(&f);
            if (fi.count) {
                for (uint32_t k = 0; k < fi.count; ++k) v.push_back({&f, van::kFpKeys[fi.first + k] | f.value});
                continue;
            }
            uint32_t roles = 0;
            for (const van::FpRole& ro : fi.roles)
                if (ro.width) roles |= ((1u << ro.width) - 1) << ro.lsb;
            const uint32_t free_bits = ~f.mask & ~roles;
            const int nb = __builtin_popcount(free_bits);
            for (uint32_t x = 0; x < (1u << nb); ++x) {
                uint32_t w = f.value, bit = 0;
                for (int i = 0; i < 32; ++i)
                    if (free_bits & (1u << i)) w |= ((x >> bit++) & 1u) << i;
                if (translator_accepts(w)) v.push_back({&f, w});  // the rest SIGILL (simd, simd_fuzz)
            }
        }
        return v;
    }();
    return items;
}
constexpr size_t kSweepPerCase = 24;
size_t g_sweep_cursor = 0;

void gen_sweep(Gen& g) {
    random_fp_state(g);
    const auto& items = sweep_items();
    for (size_t i = 0; i < kSweepPerCase && g_sweep_cursor < items.size(); ++i, ++g_sweep_cursor)
        g.put(fp_with_regs(g, items[g_sweep_cursor].f, items[g_sweep_cursor].word));
}

// Random words of the FP/SIMD data-processing space.
void gen_simd_fuzz(Gen& g, int n) {
    random_fp_state(g);
    for (int i = 0; i < n; ++i) {
        for (;;) {
            const uint32_t w = g.r.u32() | 0x0E000000u;  // bits 27:25 = 111
            bool bad = false;
            for (uint32_t sh : {0u, 5u, 10u, 16u}) bad |= g.avoid[(w >> sh) & 31];
            if (!bad) {
                g.put(w);
                break;
            }
        }
    }
}

void gen_vldst_one(Gen& g, Mem& m, const std::vector<const FormDesc*>& forms) {
    using namespace a64;
    const FormDesc* f = forms[g.r.below(forms.size())];
    const van::FpInfo& fi = fp_info(f);
    uint32_t insn = random_fp_key(g, f);
    const bool structure = fi.count != 0;
    const bool literal = has(f, "imm19");
    const bool pair = has(f, "imm7");
    const bool imm9 = has(f, "imm9");
    const bool regoff = has(f, "option");
    const bool post_struct = structure && has(f, "rm");
    const uint32_t rt = uint32_t(g.r.below(32));
    if (!structure && !pair && !literal) {  // single register: a valid size and o1
        const bool q = g.r.chance(25);
        setf(f, insn, "o1", q);
        setf(f, insn, "size", q ? 0 : uint32_t(g.r.below(4)));
    }
    if ((pair || literal) && g.r.chance(97)) setf(f, insn, "opc", uint32_t(g.r.below(3)));
    if (literal) {
        const uint64_t target = g.code + kPoolOff + g.r.below((kCodeSize - kPoolOff - 16) / 4) * 4;
        setf(f, insn, "imm19", uint32_t((int64_t(target) - int64_t(g.pc())) / 4));
        setf(f, insn, "rt", rt);
        g.put(insn);
        return;
    }
    const uint32_t mode9 = imm9 ? (insn >> 10) & 3 : 0;
    const uint32_t pcls = pair ? (insn >> 23) & 7 : 0;
    const bool writeback = (imm9 && (mode9 == 1 || mode9 == 3)) || (pair && (pcls == 1 || pcls == 3)) ||
                           post_struct;
    // SP is a base only without writeback, or with writeback in multiples of
    // 16 (natively a misaligned SP base faults).
    uint32_t rn = (g.r.chance(15) && !post_struct) ? 31
                  : writeback ? m.bases[1 + g.r.below(m.bases.size() - 1)]
                              : m.bases[g.r.below(m.bases.size())];
    if (regoff) {
        const uint32_t option = getf(f, insn, "option") | 2;
        setf(f, insn, "option", option);
        const uint64_t k = g.r.below(200);
        const bool neg = g.r.chance(40);
        if (option == 6) g.put(neg ? movn(m.index, uint32_t(k), 0, false) : movz(m.index, uint32_t(k), 0, false));
        else if (option == 7 && neg) g.put(movn(m.index, uint32_t(k)));
        else g.put(movz(m.index, uint32_t(k)));
        setf(f, insn, "rm", m.index);
    }
    if (imm9 && rn == 31 && (mode9 == 1 || mode9 == 3)) setf(f, insn, "imm9", uint32_t(g.r.range(-16, 15) * 16));
    if (pair) {
        if (rn == 31 && (pcls == 1 || pcls == 3)) {
            const uint32_t scale = 4u << getf(f, insn, "opc");
            setf(f, insn, "imm7", uint32_t(int32_t(g.r.range(-4, 3)) * int32_t(16 / std::min(scale, 16u))));
        }
        const uint32_t rt2 = (insn >> 22) & 1 ? (rt + 1 + uint32_t(g.r.below(31))) & 31 : uint32_t(g.r.below(32));
        setf(f, insn, "rt2", rt2);
    }
    if (has(f, "imm12")) setf(f, insn, "imm12", uint32_t(g.r.below(g.r.chance(50) ? 64 : 4096)));
    if (post_struct) {
        if (g.r.chance(40)) {
            setf(f, insn, "rm", 31);
        } else {
            g.put(g.r.chance(30) ? movn(m.index, uint32_t(g.r.below(100))) : movz(m.index, uint32_t(g.r.below(300))));
            setf(f, insn, "rm", m.index);
        }
    }
    setf(f, insn, "rn", rn);
    setf(f, insn, "rt", rt);
    g.put(insn);
}

void gen_vldst(Gen& g, int n, bool edges) {
    static const auto forms = forms_where(is_fp_ldst);
    Mem m;
    setup_bases(g, m, edges);
    random_fp_state(g);
    for (int i = 0; i < n; ++i) {
        gen_vldst_one(g, m, forms);
        if (g.c.seq.size() > 600) break;
    }
}

// ---- atomics and exclusives ------------------------------------------------------------------

// Address register for an atomic access of 2^lg bytes: an aligned offset
// from a 16-byte aligned base, or (rarely) one that crosses a 16-byte
// granule, which faults on both hosts and here.
uint32_t atomic_addr(Gen& g, Mem& m, uint32_t lg, bool misalign) {
    using namespace a64;
    const uint32_t base = m.bases[g.r.below(m.bases.size())];
    if (!misalign && g.r.chance(30)) return base;
    int64_t off = g.r.range(-32, 32) * 16;
    off += misalign ? g.r.range(16 - (1 << lg) + 1, 15) : int64_t(g.r.below(16 >> lg)) << lg;
    g.put(off >= 0 ? addi(m.index, base, uint32_t(off)) : subi(m.index, base, uint32_t(-off)));
    return m.index;
}

void setup_atomic_bases(Gen& g, Mem& m, bool edges) {
    setup_bases(g, m, edges);
    for (uint32_t b : m.bases) {
        g.c.init.x[b] &= ~15ull;
        if (!edges) g.c.init.x[b] |= 1024;  // room for negative offsets
    }
}

void gen_atomic(Gen& g, int n, bool edges) {
    using namespace a64;
    Mem m;
    setup_atomic_bases(g, m, edges);
    for (int i = 0; i < n && g.c.seq.size() < 600; ++i) {
        const uint32_t size = uint32_t(g.r.below(4));
        const bool a = g.r.chance(50), r = g.r.chance(50);
        switch (g.r.below(9)) {
        case 0: case 1: case 2: {  // LD<op>, ST<op>, SWP
            const uint32_t rn = atomic_addr(g, m, size, g.r.chance(3));
            g.put(lse(uint32_t(g.r.below(9)), size, g.reg(), g.r.chance(15) ? 31 : g.reg(), rn, a, r));
            break;
        }
        case 3: case 4: {  // CAS, usually with the current memory value as the comparand
            const uint32_t rn = atomic_addr(g, m, size, g.r.chance(3));
            const uint32_t rs = g.reg();
            if (rs != 31 && g.r.chance(70)) g.put(ldr_u(size, rs, rn, 0));
            g.put(cas(size, rs, g.reg(), rn, a, r));
            break;
        }
        case 5: {  // CASP on an even register pair
            const bool x = g.r.chance(50);
            auto even_pair = [&] {
                for (;;) {
                    const uint32_t s = uint32_t(g.r.below(16)) * 2;
                    if (!g.avoid[s] && (s == 30 || !g.avoid[s + 1])) return s;
                }
            };
            const uint32_t s = even_pair(), t = even_pair();
            const uint32_t rn = atomic_addr(g, m, x ? 4 : 3, g.r.chance(3));
            if (s != 30 && g.r.chance(70))
                g.put((x ? 0xA9400000u : 0x29400000u) | ((s + 1) << 10) | (rn << 5) | s);  // ldp
            g.put(casp(x, s, t, rn, a, r));
            break;
        }
        case 6: {  // LDAR, STLR, LDAPR
            const uint32_t rn = atomic_addr(g, m, size, false);
            const uint32_t rt = g.reg();
            const uint32_t k = uint32_t(g.r.below(3));
            g.put(k == 0 ? ldar(size, rt, rn) : k == 1 ? stlr(size, rt, rn)
                                              : (0x38BFC000u | (size << 30) | (rn << 5) | rt));
            break;
        }
        case 7: {  // LDAPUR*/STLUR* with an aligned offset
            const uint32_t rn = atomic_addr(g, m, size, false);
            const uint32_t opc = size == 3 ? uint32_t(g.r.below(2)) : size == 2 ? uint32_t(g.r.below(3))
                                                                               : uint32_t(g.r.below(4));
            const int32_t off = int32_t(g.r.range(-8, 8)) * (1 << size);
            g.put(0x19000000u | (size << 30) | (opc << 22) | ((uint32_t(off) & 0x1ff) << 12) | (rn << 5) |
                  g.reg());
            break;
        }
        default:  // observe memory
            g.put(ldr_u(3, g.reg(), atomic_addr(g, m, 3, false), 0));
            break;
        }
    }
}

void gen_excl(Gen& g, int n, bool edges) {
    using namespace a64;
    Mem m;
    setup_atomic_bases(g, m, edges);
    auto pick = [&](std::vector<uint32_t>& used) {
        const uint32_t v = g.reg_not(used, false);
        used.push_back(v);
        return v;
    };
    for (int i = 0; i < n && g.c.seq.size() < 600; ++i) {
        const uint32_t size = uint32_t(g.r.below(4));
        const bool acq = g.r.chance(50), rel = g.r.chance(50);
        std::vector<uint32_t> used;
        switch (g.r.below(8)) {
        case 0: case 1: {  // retry loop: L: ldxr t; op v, t, k; stxr s, v; cbnz s, L
            const uint32_t rn = atomic_addr(g, m, size, g.r.chance(2));
            used.push_back(rn);
            const uint32_t t = pick(used), v = pick(used), s = pick(used), k = pick(used);
            const bool x = size == 3;
            const uint32_t opk = uint32_t(g.r.below(3));
            const uint32_t opw = opk == 0 ? addr(v, t, k, x) : opk == 1 ? (x ? 0xCA000000u : 0x4A000000u) | (k << 16) | (t << 5) | v
                                                             : orrr(v, t, k, x);
            g.put(ldxr(size, t, rn, acq));
            g.put(opw);
            g.put(stxr(size, s, v, rn, rel));
            g.put(cbnz(s, -3, false));
            break;
        }
        case 2: {  // pair loop: L: ldxp t, t2; stxp s, t2, t; cbnz s, L
            const bool x = g.r.chance(50);
            const uint32_t rn = atomic_addr(g, m, x ? 4 : 3, g.r.chance(2));
            used.push_back(rn);
            const uint32_t t = pick(used), t2 = pick(used), s = pick(used);
            g.put(ldxp(x, t, t2, rn, acq));
            g.put(stxp(x, s, t2, t, rn, rel));
            g.put(cbnz(s, -2, false));
            break;
        }
        case 3: {  // no reservation: the store fails, memory is unchanged
            const uint32_t rn = atomic_addr(g, m, size, false);
            used.push_back(rn);
            const uint32_t t = pick(used), s = pick(used);
            if (g.r.chance(50)) {
                g.put(ldxr(size, t, rn, acq));
                g.put(clrex());
            } else {
                g.put(clrex());
            }
            g.put(stxr(size, s, t, rn, rel));
            break;
        }
        case 4: {  // reservation on another page: the store fails
            const uint32_t base = m.bases[g.r.below(m.bases.size())];
            const uint32_t t = g.reg_not({base, m.index}, false);
            const uint32_t s = g.reg_not({base, m.index, t}, false);
            g.put(addi(m.index, base, 1, true, true));  // base + 4096
            g.put(ldxr(size, t, base, acq));
            g.put(stxr(size, s, t, m.index, rel));
            break;
        }
        default: {  // the compare-and-swap loop of ART code (fused when its page is writable in the TLB)
            const bool x = g.r.chance(50);
            const uint32_t lg = x ? 3 : 2;
            const uint32_t rn = atomic_addr(g, m, lg, g.r.chance(2));
            used.push_back(rn);
            const uint32_t t = pick(used), e = pick(used), v = pick(used);
            const uint32_t s = g.r.chance(50) ? t : pick(used);
            if (g.r.chance(50)) g.put(lse(0, lg, 31, 31, rn));  // stadd xzr: write TLB entry, memory unchanged
            if (g.r.chance(60)) g.put(ldr_u(lg, e, rn, 0));
            // L: ldxr t; cmp t, e; b.ne F; stxr s, v; cbnz s, L; [alu...] F:
            const int32_t fail = int32_t(g.r.range(3, 5));
            g.put(ldxr(lg, t, rn, acq));
            g.put(cmpr(t, e, x));
            g.put(bcond(NE, fail));
            g.put(stxr(lg, s, v, rn, rel));
            g.put(cbnz(s, -4, false));
            for (int32_t k = 3; k < fail; ++k) g.put(random_alu(g, forms_where(is_alu), 31, 2));
            break;
        }
        }
    }
}

// BRK, UDF and HLT among ALU instructions: SIGTRAP or SIGILL natively.
void gen_exc(Gen& g, int n) {
    using namespace a64;
    static const auto alu = forms_where(is_alu);
    const int at = int(g.r.below(uint64_t(n) + 1));
    for (int i = 0; i <= n; ++i) {
        if (i == at) {
            const uint32_t imm = uint32_t(g.r.below(0x10000));
            const uint32_t k = uint32_t(g.r.below(3));
            // Darwin kills the process (SIGKILL) on BRK #0xb000-#0xbfff.
            const uint32_t bimm = (imm & 0xf000) == 0xb000 || imm == 0x7e7 ? imm ^ 0x4000 : imm;
            g.put(k == 0 ? brk(bimm) : k == 1 ? udf(imm) : hlt(imm));
        } else {
            g.put(random_alu(g, alu));
        }
    }
}

// SVC on Linux: a real getpid natively; the harness serves the engine's
// Syscall exit the same way and resumes at the PC after the SVC.
constexpr uint32_t kLinuxGetpid = 172;
void gen_svc(Gen& g, int n) {
    using namespace a64;
    static const auto alu = forms_where(is_alu);
    if (g.c.R == 8 || g.c.R == 0) {  // x8 carries the syscall number, x0 the result
        g.avoid[g.c.R] = false;
        g.c.R = 7;
        g.avoid[7] = true;
    }
    g.avoid[8] = true;
    for (int i = 0; i < n; ++i) {
        if (g.r.chance(30)) {
            g.put(movz(8, kLinuxGetpid));
            g.put(svc(uint32_t(g.r.below(0x10000))));
        } else {
            g.put(random_alu(g, alu));
        }
    }
}

// ---- comparison ----------------------------------------------------------------------------------

struct Stats {
    uint64_t cases = 0, insns = 0, mismatches = 0, native_faults = 0, native_sigill = 0,
             host_only = 0, fused_cas = 0, sp_align = 0;
    std::vector<uint64_t> reached = std::vector<uint64_t>(van::F_COUNT, 0);  // per form
    std::vector<uint64_t> pair_hits;  // pairs class: per kPairs entry, its gadget in the blocks that ran
};

void dump(const Case& c, size_t end) {
    std::fprintf(stderr, "  R=x%u fpcr %" PRIx64 " fpsr %" PRIx64 " sequence (%zu words, end at +0x%zx):\n",
                 c.R, c.init.fpcr, c.init.fpsr, c.seq.size(), end - kSeqOff);
    for (size_t i = 0; i < c.seq.size(); ++i) {
        const van::FormDesc* f = van::decode(c.seq[i]);
        std::fprintf(stderr, "    +0x%03zx: %08x  %s\n", i * 4, c.seq[i], f ? f->name : "-");
    }
}

bool compare_case(const Case& c, const char* cls, van_cpu* cpu, van_aspace* as, Stats& s,
                  bool verbose, Rng& pool_rng) {
    const size_t end = emit_case(c, pool_rng);
    const uint64_t seq_pc = reinterpret_cast<uint64_t>(g_code) + kSeqOff;
    const uint64_t end_pc = reinterpret_cast<uint64_t>(g_code) + end;

    static std::vector<uint8_t> mem0(kWin), mem_native(kWin);
    static Rng mem_rng(12345);
    for (size_t i = 0; i < kWin; i += 8) {
        const uint64_t v = mem_rng.next();
        std::memcpy(mem0.data() + i, &v, 8);
    }
    std::memcpy(g_win, mem0.data(), kWin);
    static const bool trace = std::getenv("VAN_DIFF_TRACE") != nullptr;
    if (trace) {
        std::fprintf(stderr, "[%s] case %" PRIu64 "\n", cls, s.cases + 1);
        dump(c, end);
    }
    NativeResult nr = run_native(c);
    std::memcpy(mem_native.data(), g_win, kWin);
    std::memcpy(g_ewin, mem0.data(), kWin);

    van_aspace_invalidate_all(as);
    if (!std::strcmp(cls, "excl")) {  // the CAS loops must reach the fused head
        van_exit fx{};
        if (van::Block* b = van::translate_block(as->e, as, nullptr, seq_pc, &fx)) {
            for (size_t i = 0; i + 1 < b->nwords; i += 2)
                for (const auto& a : van::kCasLoop)
                    for (const auto& r : a)
                        for (van::Gid gid : r) s.fused_cas += b->stream[i] == van::gaddr(gid);
            van::free_block(b);
        }
    }
    van_cpu_state st;
    van_cpu_state_init(&st);
    for (int i = 0; i < 31; ++i) st.x[i] = c.init.x[i];
    st.sp = c.init.sp;
    st.pc = seq_pc;
    st.pstate = c.init.nzcv;
    st.fpcr = uint32_t(c.init.fpcr);
    st.fpsr = uint32_t(c.init.fpsr);
    st.tpidr_el0 = c.init.tpidr;
    st.tpidrro_el0 = mrs_tpidrro();
    std::memcpy(st.v, c.init.v, sizeof st.v);
    van_exit ex{};
    uint32_t kind = 0;
    if (sigsetjmp(g_jb_engine, 1) == 0) {
        g_in_engine = 1;
        kind = van_run(cpu, &st, kEngineBudget, &ex);
        while (kind == VAN_EXIT_SYSCALL && !std::strcmp(cls, "svc") && st.x[8] == kLinuxGetpid) {
            st.x[0] = uint64_t(getpid());
            kind = van_run(cpu, &st, kEngineBudget, &ex);
        }
        g_in_engine = 0;
    } else {
        std::fprintf(stderr, "ENGINE SIGNAL %d [%s] case %" PRIu64 " (seed %" PRIu64 ") at host pc %" PRIx64 "\n",
                     int(g_engine_sig), cls, s.cases + 1, g_seed, uint64_t(g_engine_sig_pc));
        dump(c, end);
        std::exit(1);
    }
    if (!std::strcmp(cls, "pairs")) count_pairs(as, s.pair_hits);

    s.cases++;
    s.insns += c.seq.size();
    std::string why;
    char buf[256];
    const NState& n = nr.st;
    // the PROT_NONE pages around the window: its guards and the alignment slack
    const uint64_t guard_lo = reinterpret_cast<uint64_t>(g_resv);
    const uint64_t guard_hi = guard_lo + g_resv_len;
    const uint64_t win_lo = reinterpret_cast<uint64_t>(g_win);
    auto in_guard = [&](uint64_t a) {
        a &= 0x00ffffffffffffffull;
        return a >= guard_lo && a < guard_hi && !(a >= win_lo && a < win_lo + kWin);
    };
    bool compare_regs = true;
    if (nr.sig == SIGALRM || kind == VAN_EXIT_BUDGET) {
        std::snprintf(buf, sizeof buf, "%s did not finish (%s)",
                      nr.sig == SIGALRM ? "native run" : "engine",
                      nr.sig == SIGALRM ? "watchdog" : "instruction budget");
        why = buf;
        compare_regs = false;
    } else if (nr.sig == 0) {
        if (kind != VAN_EXIT_BREAKPOINT || ex.pc != end_pc) {
            std::snprintf(buf, sizeof buf, "native ran to the end; engine exit %u at +0x%" PRIx64 " flags %u insn %08x",
                          kind, ex.pc - seq_pc, ex.flags, ex.insn);
            why = buf;
        }
    } else if (nr.sig == SIGILL) {
        s.native_sigill++;
        if (kind != VAN_EXIT_UNDEFINED || ex.pc != nr.pc) {
            std::snprintf(buf, sizeof buf, "native SIGILL at +0x%" PRIx64 "; engine exit %u at +0x%" PRIx64,
                          nr.pc - seq_pc, kind, ex.pc - seq_pc);
            why = buf;
        }
    } else if (nr.sig == SIGTRAP) {
        if (kind != VAN_EXIT_BREAKPOINT || ex.pc != nr.pc) {
            std::snprintf(buf, sizeof buf, "native SIGTRAP at +0x%" PRIx64 "; engine exit %u at +0x%" PRIx64,
                          nr.pc - seq_pc, kind, ex.pc - seq_pc);
            why = buf;
        }
    } else if (nr.sig == SIGSEGV || nr.sig == SIGBUS) {
        s.native_faults++;
#if defined(__APPLE__)
        // Darwin reports alignment faults and accesses to PROT_NONE pages both
        // as SIGBUS/BUS_ADRALN, so in the guard pages (the whole PROT_NONE
        // reservation around the window) either exit is accepted (the build
        // server's run checks the kind strictly); unmapped addresses give
        // SIGSEGV.
        const bool native_align = nr.sig == SIGBUS && !in_guard(nr.addr);
        const bool either = nr.sig == SIGBUS && in_guard(nr.addr) && kind == VAN_EXIT_ALIGNMENT;
#else
        const bool native_align = nr.sig == SIGBUS && nr.code == BUS_ADRALN;
        const bool either = false;
        (void)in_guard;
#endif
        const uint32_t want = either ? VAN_EXIT_ALIGNMENT : native_align ? VAN_EXIT_ALIGNMENT : VAN_EXIT_PAGE_FAULT;
        // An SP alignment fault: SIGBUS (on Linux BUS_ADRALN with the SP
        // as the address) at the access.
#if defined(__APPLE__)
        const bool sp_align = kind == VAN_EXIT_SP_ALIGNMENT && nr.sig == SIGBUS && ex.pc == nr.pc;
#else
        const bool sp_align = kind == VAN_EXIT_SP_ALIGNMENT && nr.sig == SIGBUS && nr.code == BUS_ADRALN &&
                              nr.addr == ex.fault_addr && ex.fault_addr == st.sp && ex.pc == nr.pc;
#endif
        if (sp_align) {
            s.sp_align++;
        } else if (kind != want || ex.pc != nr.pc) {
            std::snprintf(buf, sizeof buf, "native sig %d code %d addr %" PRIx64 " at +0x%" PRIx64 "; engine exit %u addr %" PRIx64 " at +0x%" PRIx64,
                          nr.sig, nr.code, nr.addr, nr.pc - seq_pc, kind, ex.fault_addr, ex.pc - seq_pc);
            why = buf;
        } else if (want == VAN_EXIT_PAGE_FAULT &&
                   ((ex.fault_addr ^ nr.addr) & 0x00fffffffffff000ull) != 0) {
            std::snprintf(buf, sizeof buf, "fault address: native %" PRIx64 " engine %" PRIx64, nr.addr,
                          ex.fault_addr);
            why = buf;
        }
    } else {
        std::snprintf(buf, sizeof buf, "native signal %d at %" PRIx64, nr.sig, nr.pc);
        why = buf;
        compare_regs = false;
    }
    // Encodings the host runs but the profile leaves undefined (fuzz only):
    // the engine stops there while the host went past it. Which encodings
    // the profile allows is engine-llvm-profile's check.
    if (kind == VAN_EXIT_UNDEFINED && (!std::strcmp(cls, "fuzz") || !std::strcmp(cls, "simd_fuzz")) &&
        (nr.sig == 0 || nr.pc > ex.pc)) {
        if (!translator_accepts(ex.insn)) {
            s.host_only++;
            return true;
        }
        const van::FormDesc* f = van::decode(ex.insn);
        why = std::string("host executes ") + (f ? f->name : "?") + " and the engine exits Undefined";
    }
    if (why.empty() && compare_regs) {
        for (int i = 0; i < 31 && why.empty(); ++i) {
            if (i == 18 || uint32_t(i) == c.R) continue;
            if (n.x[i] != st.x[i]) {
                std::snprintf(buf, sizeof buf, "x%d: native %016" PRIx64 " engine %016" PRIx64, i, n.x[i], st.x[i]);
                why = buf;
            }
        }
        if (why.empty() && n.sp != st.sp) {
            std::snprintf(buf, sizeof buf, "sp: native %016" PRIx64 " engine %016" PRIx64, n.sp, st.sp);
            why = buf;
        }
        if (why.empty() && (n.nzcv & 0xf0000000u) != (st.pstate & 0xf0000000u)) {
            std::snprintf(buf, sizeof buf, "nzcv: native %" PRIx64 " engine %" PRIx64, n.nzcv, st.pstate);
            why = buf;
        }
        // A FP/SIMD load that faults part-way may have written some of its
        // destination registers natively (the architecture leaves them
        // UNKNOWN); the engine leaves them unchanged.
        uint32_t vskip = 0;
        if ((nr.sig == SIGSEGV || nr.sig == SIGBUS) && kind == VAN_EXIT_PAGE_FAULT && ex.pc == nr.pc) {
            uint32_t w = 0;
            std::memcpy(&w, g_code + (nr.pc - reinterpret_cast<uint64_t>(g_code)), 4);
            const van::FormDesc* f = van::decode(w);
            if (f && is_fp_ldst(f) && f->name[0] == 'L' && f->name[1] == 'D') {
                const uint32_t rt = w & 31;
                uint32_t k = 1;
                if (((w >> 27) & 7) == 5) {
                    vskip |= 1u << ((w >> 10) & 31);  // pair
                } else if (fp_info(f).count) {
                    k = (w >> 24) & 1 ? ((((w >> 13) & 1) << 1) | ((w >> 21) & 1)) + 1 : fp_info(f).nregs;
                }
                for (uint32_t i = 0; i < k; ++i) vskip |= 1u << ((rt + i) & 31);
            }
        }
        for (int i = 0; i < 32 && why.empty(); ++i) {
            if (vskip & (1u << i)) continue;
            if (n.v[i][0] != st.v[i][0] || n.v[i][1] != st.v[i][1]) {
                std::snprintf(buf, sizeof buf, "v%d: native %016" PRIx64 "%016" PRIx64 " engine %016" PRIx64
                              "%016" PRIx64, i, n.v[i][1], n.v[i][0], st.v[i][1], st.v[i][0]);
                why = buf;
            }
        }
        if (why.empty() && ((n.fpcr & VAN_PROFILE_FPCR_WRITABLE) != st.fpcr ||
                            (n.fpsr & VAN_PROFILE_FPSR_WRITABLE) != st.fpsr)) {
            std::snprintf(buf, sizeof buf, "fpcr/fpsr: native %" PRIx64 "/%" PRIx64 " engine %x/%x", n.fpcr,
                          n.fpsr, st.fpcr, st.fpsr);
            why = buf;
        }
        if (why.empty() && nr.sig == 0 && c.tpidr && n.tpidr != st.tpidr_el0) why = "tpidr_el0 differs";
        // A store that faults on its second page may have written the bytes
        // of its first page natively (the architecture allows it for
        // multi-register stores); the engine writes nothing. The 64 bytes
        // below the faulting page may differ.
        size_t plo = 0, phi = 0;
        if ((nr.sig == SIGSEGV || nr.sig == SIGBUS) && kind == VAN_EXIT_PAGE_FAULT && ex.pc == nr.pc) {
            uint32_t w = 0;
            std::memcpy(&w, g_code + (nr.pc - reinterpret_cast<uint64_t>(g_code)), 4);
            const van::FormDesc* f = van::decode(w);
            const uint64_t page = ex.fault_addr & 0x00fffffffffff000ull;
            const uint64_t win = reinterpret_cast<uint64_t>(g_win);
            if (f && f->name[0] == 'S' && f->name[1] == 'T' && page > win && page <= win + kWin) {
                phi = size_t(page - win);
                plo = phi >= 64 ? phi - 64 : 0;
            }
        }
        if (why.empty() && std::memcmp(mem_native.data(), g_ewin, kWin) != 0) {
            for (size_t i = 0; i < kWin; ++i)
                if (mem_native[i] != g_ewin[i] && !(i >= plo && i < phi)) {
                    std::snprintf(buf, sizeof buf, "memory at window+0x%zx: native %02x engine %02x", i,
                                  mem_native[i], g_ewin[i]);
                    why = buf;
                    break;
                }
        }
    }
    if (why.empty()) {
        // Forms of the instructions the host reached (all of them when it ran
        // to the end; with branches some were skipped, which only overcounts).
        // The instruction that stopped the native run counts when its exit
        // was the comparison: a fault, BRK, UDF or HLT.
        uint64_t stop = nr.sig == 0 ? end_pc : nr.pc;
        if (nr.sig != 0 && nr.pc >= seq_pc && nr.pc < end_pc) {
            const van::FormDesc* f = van::decode(c.seq[(nr.pc - seq_pc) / 4]);
            const bool exc = f && (!std::strcmp(f->name, "UDF") || !std::strcmp(f->name, "HLT"));
            if (nr.sig == SIGTRAP || nr.sig == SIGSEGV || nr.sig == SIGBUS || (nr.sig == SIGILL && exc)) stop += 4;
        }
        for (size_t i = 0; i < c.seq.size() && seq_pc + 4 * i < stop; ++i)
            if (const van::FormDesc* f = van::decode(c.seq[i])) s.reached[size_t(f - kForms)]++;
    }
    if (!why.empty()) {
        s.mismatches++;
        if (s.mismatches <= 10 || verbose) {
            std::fprintf(stderr, "MISMATCH [%s] case %" PRIu64 " (seed %" PRIu64 "): %s\n", cls, s.cases,
                         g_seed, why.c_str());
            dump(c, end);
        }
        return false;
    }
    return true;
}

struct ClassRun {
    std::string name;
    std::vector<uint64_t> reached;
};

bool check_inventory(const char* path, const std::vector<ClassRun>& ran) {
    FILE* f = std::fopen(path, "r");
    if (!f) {
        std::fprintf(stderr, "cannot read %s\n", path);
        return false;
    }
    char line[1024];
    int missing = 0, claims = 0;
    while (std::fgets(line, sizeof line, f)) {
        if (line[0] == '#' || !std::strncmp(line, "form\t", 5)) continue;
        char* save = nullptr;
        const char* form = strtok_r(line, "\t\n", &save);
        strtok_r(nullptr, "\t\n", &save);  // class
        strtok_r(nullptr, "\t\n", &save);  // status
        const char* tests = strtok_r(nullptr, "\t\n", &save);
        if (!form || !tests) continue;
        size_t id = van::F_COUNT;
        for (size_t i = 0; i < van::F_COUNT; ++i)
            if (!std::strcmp(kForms[i].name, form)) id = i;
        std::string t = tests;
        size_t pos = 0;
        while (pos <= t.size()) {
            size_t comma = t.find(',', pos);
            if (comma == std::string::npos) comma = t.size();
            const std::string ref = t.substr(pos, comma - pos);
            pos = comma + 1;
            if (ref.rfind("diff:", 0) != 0) continue;
            const std::string cls = ref.substr(5);
            for (const ClassRun& r : ran) {
                if (r.name != cls) continue;
                ++claims;
                if (id == van::F_COUNT || r.reached[id] == 0) {
                    std::fprintf(stderr, "inventory: %s claims %s, which that class never reached\n",
                                 form, ref.c_str());
                    ++missing;
                }
            }
        }
    }
    std::fclose(f);
    std::printf("inventory: %d differential claims checked, %d not reached\n", claims, missing);
    return missing == 0;
}

}  // namespace

int main(int argc, char** argv) {
    uint64_t cases = 2000, seed = 1;
    const char* only = nullptr;
    const char* inventory = nullptr;
    bool verbose = false;
    for (int i = 1; i < argc; ++i) {
        if (!std::strcmp(argv[i], "--cases") && i + 1 < argc) cases = std::strtoull(argv[++i], nullptr, 0);
        else if (!std::strcmp(argv[i], "--seed") && i + 1 < argc) seed = std::strtoull(argv[++i], nullptr, 0);
        else if (!std::strcmp(argv[i], "--class") && i + 1 < argc) only = argv[++i];
        else if (!std::strcmp(argv[i], "--verbose")) verbose = true;
        else if (!std::strcmp(argv[i], "--inventory") && i + 1 < argc) inventory = argv[++i];
        else {
            std::fprintf(stderr, "usage: %s [--cases N] [--seed S] [--class NAME] [--verbose] [--inventory TSV]\n", argv[0]);
            return 2;
        }
    }
    g_seed = seed;
    if (!host_init()) {
        std::fprintf(stderr, "cannot map the test regions\n");
        return 1;
    }
    install_signals();
    van_engine* e = van_engine_create(nullptr);
    const van_mmu_ops ops{&provider};
    van_aspace* as = van_aspace_create(e, &ops, nullptr);
    van_cpu* cpu = van_cpu_create(e);
    van_cpu_set_aspace(cpu, as);

#if defined(__APPLE__)
    const bool host_tpidr = false;  // Darwin keeps the CPU number in TPIDR_EL0
    const bool host_linux = false;
#else
    const bool host_tpidr = true;
    const bool host_linux = true;
#endif
    struct Cls {
        const char* name;
        void (*gen)(Gen&);
    };
    // The differential classes (engine-inventory reads this list's names).
    static const Cls classes[] = {
        {"alu", [](Gen& g) { gen_alu(g, int(g.r.range(1, 32))); }},
        {"fuzz", [](Gen& g) { gen_fuzz(g, int(g.r.range(1, 16))); }},
        {"pcrel", [](Gen& g) { gen_pcrel(g, int(g.r.range(1, 12))); }},
        {"branch", [](Gen& g) { gen_branch(g, int(g.r.range(1, 24))); }},
        {"loop", [](Gen& g) { gen_loop(g, int(g.r.range(1, 12))); }},
        {"ldst", [](Gen& g) { gen_ldst(g, int(g.r.range(1, 32)), false, false); }},
        {"fault", [](Gen& g) { gen_ldst(g, int(g.r.range(1, 8)), true, false); }},
        {"align", [](Gen& g) { gen_ldst(g, int(g.r.range(1, 4)), false, true); }},
        {"sys", [](Gen& g) { gen_sys(g, int(g.r.range(1, 24)), false); }},
        {"sys_tpidr", [](Gen& g) { gen_sys(g, int(g.r.range(1, 24)), true); }},
        {"exc", [](Gen& g) { gen_exc(g, int(g.r.range(0, 8))); }},
        {"simd", [](Gen& g) { gen_simd(g, int(g.r.range(1, 24))); }},
        {"simd_sweep", [](Gen& g) { gen_sweep(g); }},
        {"simd_fuzz", [](Gen& g) { gen_simd_fuzz(g, int(g.r.range(1, 16))); }},
        {"simd_ldst", [](Gen& g) { gen_vldst(g, int(g.r.range(1, 24)), false); }},
        {"simd_fault", [](Gen& g) { gen_vldst(g, int(g.r.range(1, 6)), true); }},
        {"atomic", [](Gen& g) { gen_atomic(g, int(g.r.range(1, 24)), false); }},
        {"atomic_fault", [](Gen& g) { gen_atomic(g, int(g.r.range(1, 6)), true); }},
        {"excl", [](Gen& g) { gen_excl(g, int(g.r.range(1, 12)), false); }},
        {"svc", [](Gen& g) { gen_svc(g, int(g.r.range(1, 16))); }},
        {"pairs", [](Gen& g) { gen_pairs(g, int(g.r.range(1, 12))); }},
    };
    Rng pool_rng(seed ^ 0x5eed);
    int failed = 0;
    std::vector<ClassRun> ran;
    for (const Cls& k : classes) {
        if (only && std::strcmp(only, k.name) != 0) continue;
        if (!host_tpidr && std::strcmp(k.name, "sys_tpidr") == 0) continue;
        if (!host_linux && std::strcmp(k.name, "svc") == 0) continue;  // Linux syscall numbers
        Stats s;
        Rng r(seed * 1000003u + uint64_t(k.name[0]) * 31 + std::strlen(k.name));
        // The sweep covers every item once, whatever --cases says.
        const bool sweep = std::strcmp(k.name, "simd_sweep") == 0;
        const uint64_t n = sweep ? (sweep_items().size() + kSweepPerCase - 1) / kSweepPerCase : cases;
        g_sweep_cursor = 0;
        for (uint64_t i = 0; i < n; ++i) {
            Gen g(r);
            k.gen(g);
            const char* cls = std::strcmp(k.name, "sys_tpidr") == 0 ? "sys" : k.name;
            compare_case(g.c, cls, cpu, as, s, verbose, pool_rng);
        }
        std::printf("%-10s cases %7" PRIu64 "  insns %8" PRIu64 "  native faults %6" PRIu64
                    "  sigill %6" PRIu64 "  host-only %5" PRIu64 "  mismatches %" PRIu64 "\n",
                    k.name, s.cases, s.insns, s.native_faults, s.native_sigill, s.host_only, s.mismatches);
        if (s.mismatches) failed = 1;
        if (!std::strcmp(k.name, "excl") && s.cases >= 100 && s.fused_cas == 0) {
            std::fprintf(stderr, "excl: no case reached the fused CAS-loop head\n");
            failed = 1;
        } else if (!std::strcmp(k.name, "excl")) {
            std::printf("excl       fused CAS-loop heads translated: %" PRIu64 "\n", s.fused_cas);
        }
        if (!std::strcmp(k.name, "pairs")) {  // every pair gadget this host can run, substituted
            size_t listed = 0, hit = 0;
            s.pair_hits.resize(std::size(van::kPairs));
            for (const PairSpec& p : pair_specs()) {
                if (!pair_runs_here(p)) continue;
                ++listed;
                if (s.pair_hits[p.index]) ++hit;
                else if (s.cases >= 100)
                    std::fprintf(stderr, "pairs: %s never substituted\n", van::kGadgetName[van::kPairs[p.index].p]);
            }
            std::printf("pairs      pair gadgets substituted: %zu of %zu\n", hit, listed);
            if (s.cases >= 100 && hit < listed) failed = 1;
        }
        if (!std::strcmp(k.name, "align") && s.cases >= 100 && s.sp_align == 0) {
            std::fprintf(stderr, "align: no case raised an SP alignment fault\n");
            failed = 1;
        } else if (!std::strcmp(k.name, "align")) {
            std::printf("align      SP alignment faults: %" PRIu64 "\n", s.sp_align);
        }
        ran.push_back({k.name, s.reached});
    }
    van_engine_destroy(e);
    if (inventory && !check_inventory(inventory, ran)) failed = 1;
    return failed;
}

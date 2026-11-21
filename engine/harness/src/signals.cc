// SPDX-License-Identifier: GPL-2.0-or-later
//
// Signals of van-user. The guest's dispositions and blocked mask are
// mirrored onto the host process (minus the synchronous fault signals), so
// default actions, ignored signals and blocked-pending signals behave as
// they do natively. A host signal for which the guest has a handler is
// recorded and makes the engine leave the stream (VAN_PENDING_IRQ); faults
// from the engine are forced like the kernel's force_sig_fault. Frames have
// the arm64 kernel's rt_sigframe layout (siginfo, ucontext with sigcontext,
// fpsimd_context and esr_context records) and a frame record.
#include <sys/resource.h>
#include <sys/syscall.h>
#include <sys/ucontext.h>
#include <unistd.h>

#include <atomic>
#include <cinttypes>
#include <cstddef>
#include <cstdio>
#include <cstring>

#include "process.h"

#ifndef SA_RESTORER
#define SA_RESTORER 0x04000000
#endif
#ifndef SS_AUTODISARM
#define SS_AUTODISARM (1u << 31)
#endif

namespace vu {

namespace {

// arm64 rt_sigframe: siginfo (128) + ucontext; ucontext = uc_flags, uc_link,
// uc_stack (24), uc_sigmask (8) + 120 unused, uc_mcontext aligned to 16;
// sigcontext = fault_address, regs[31], sp, pc, pstate, __reserved[4096] at 16.
constexpr size_t kSiginfo = 128;
constexpr size_t kUcStack = 16;
constexpr size_t kUcSigmask = 40;
constexpr size_t kUcMcontext = 176;
constexpr size_t kScFault = 0;
constexpr size_t kScRegs = 8;
constexpr size_t kScSp = 256;
constexpr size_t kScPc = 264;
constexpr size_t kScPstate = 272;
constexpr size_t kScReserved = 288;
constexpr size_t kReservedSize = 4096;
constexpr size_t kFrameSize = kSiginfo + kUcMcontext + kScReserved + kReservedSize;  // 4688
constexpr uint32_t kFpsimdMagic = 0x46508001;
constexpr uint32_t kFpsimdSize = 528;
constexpr uint32_t kEsrMagic = 0x45535201;
constexpr uint32_t kEsrSize = 16;
constexpr uint64_t kMinSigStk = 5120;  // arm64 MINSIGSTKSZ
static_assert(kFrameSize == 4688);
static_assert(offsetof(ucontext_t, uc_mcontext) == kUcMcontext);
static_assert(offsetof(ucontext_t, uc_sigmask) == kUcSigmask);
static_assert(offsetof(mcontext_t, regs) == kScRegs && offsetof(mcontext_t, sp) == kScSp);
static_assert(offsetof(mcontext_t, pc) == kScPc && offsetof(mcontext_t, pstate) == kScPstate);
static_assert(offsetof(mcontext_t, __reserved) == kScReserved);
static_assert(sizeof(siginfo_t) == kSiginfo);

constexpr uint64_t bit(int sig) { return 1ull << (sig - 1); }
constexpr uint64_t kSyncMask = bit(SIGSEGV) | bit(SIGBUS) | bit(SIGILL) | bit(SIGFPE) | bit(SIGTRAP);
constexpr uint64_t kUnblockable = bit(SIGKILL) | bit(SIGSTOP);

struct KernelSigaction {
    uint64_t handler;
    uint64_t flags;
    uint64_t restorer;
    uint64_t mask;
};

Process* g_proc = nullptr;
std::atomic<uint64_t> g_host_pending{0};
siginfo_t g_host_info[65];

void on_host_signal(int sig, siginfo_t* info, void*) {
    if (info->si_code > 0 && (bit(sig) & kSyncMask)) {
        // A fault in van-user itself, not a guest signal: die of it.
        KernelSigaction dfl{};
        ::syscall(SYS_rt_sigaction, sig, &dfl, nullptr, 8);
        return;
    }
    g_host_info[sig] = *info;
    g_host_pending.fetch_or(bit(sig), std::memory_order_seq_cst);
    if (g_proc && g_proc->cpu) van_cpu_post(g_proc->cpu, VAN_PENDING_IRQ);
}

void apply_host_action(int sig, const GuestSigaction& a) {
    if (sig == SIGKILL || sig == SIGSTOP) return;
    KernelSigaction k{};
    if (a.handler == uint64_t(SIG_IGN) || a.handler == uint64_t(SIG_DFL)) {
        k.handler = a.handler;
    } else {
        k.handler = reinterpret_cast<uint64_t>(&on_host_signal);
        k.flags = SA_SIGINFO | SA_ONSTACK;
        k.mask = ~0ull;
    }
    ::syscall(SYS_rt_sigaction, sig, &k, nullptr, 8);
}

void set_host_mask(uint64_t mask) {
    const uint64_t m = mask & ~kSyncMask & ~kUnblockable;
    ::syscall(SYS_rt_sigprocmask, SIG_SETMASK, &m, nullptr, 8);
}

enum class Dfl { Term, Core, Ignore, Stop, Cont };

Dfl default_action(int sig) {
    switch (sig) {
    case SIGQUIT: case SIGILL: case SIGTRAP: case SIGABRT: case SIGBUS: case SIGFPE:
    case SIGSEGV: case SIGXCPU: case SIGXFSZ: case SIGSYS:
        return Dfl::Core;
    case SIGCHLD: case SIGURG: case SIGWINCH:
        return Dfl::Ignore;
    case SIGCONT:
        return Dfl::Cont;
    case SIGSTOP: case SIGTSTP: case SIGTTIN: case SIGTTOU:
        return Dfl::Stop;
    default:
        return Dfl::Term;
    }
}

template <class T>
void put(uint8_t* buf, size_t off, T v) {
    std::memcpy(buf + off, &v, sizeof v);
}
template <class T>
T get(const uint8_t* buf, size_t off) {
    T v;
    std::memcpy(&v, buf + off, sizeof v);
    return v;
}

}  // namespace

void Process::init_signals() {
    g_proc = this;
    // exec keeps ignored dispositions and the blocked mask.
    for (int sig = 1; sig <= 64; ++sig) {
        actions_[sig] = {};
        KernelSigaction cur{};
        if (::syscall(SYS_rt_sigaction, sig, nullptr, &cur, 8) == 0 && cur.handler == uint64_t(SIG_IGN))
            actions_[sig].handler = uint64_t(SIG_IGN);
    }
    uint64_t m = 0;
    ::syscall(SYS_rt_sigprocmask, SIG_BLOCK, nullptr, &m, 8);
    sigmask_ = m & ~kUnblockable;
}

void Process::set_sigmask(uint64_t mask) {
    sigmask_ = mask & ~kUnblockable;
    set_host_mask(sigmask_);
}

static void absorb_host_signals(Process& p, uint64_t* pending, siginfo_t* info, uint64_t* esr) {
    van_cpu_clear(p.cpu, VAN_PENDING_IRQ);
    const uint64_t hp = g_host_pending.exchange(0, std::memory_order_seq_cst);
    for (int sig = 1; sig <= 64; ++sig) {
        if (!(hp & bit(sig))) continue;
        *pending |= bit(sig);
        info[sig] = g_host_info[sig];
        esr[sig] = 0;
    }
}

bool Process::signal_deliverable() const {
    const uint64_t all = pending_ | g_host_pending.load(std::memory_order_seq_cst);
    return (all & ~sigmask_) != 0;
}

bool Process::restart_pending_syscall() const {
    const uint64_t d = (pending_ | g_host_pending.load()) & ~sigmask_;
    if (!d) return true;
    const int sig = __builtin_ctzll(d) + 1;
    const GuestSigaction& a = actions_[sig];
    if (a.handler == uint64_t(SIG_DFL) || a.handler == uint64_t(SIG_IGN)) return true;
    return (a.flags & SA_RESTART) != 0;
}

void Process::deliver_signals() {
    absorb_host_signals(*this, &pending_, pending_info_, pending_esr_);
    for (;;) {
        uint64_t d = pending_ & ~sigmask_;
        if (!d) return;
        if (d & kSyncMask) d &= kSyncMask;  // synchronous signals first, like the kernel
        const int sig = __builtin_ctzll(d) + 1;
        pending_ &= ~bit(sig);
        GuestSigaction& a = actions_[sig];
        if (a.handler == uint64_t(SIG_IGN)) continue;
        if (a.handler == uint64_t(SIG_DFL)) {
            switch (default_action(sig)) {
            case Dfl::Ignore:
            case Dfl::Cont:
                continue;
            case Dfl::Stop:
                ::kill(::getpid(), SIGSTOP);
                continue;
            default:
                die_by_signal(sig);
            }
        }
        const GuestSigaction act = a;
        if (act.flags & SA_RESETHAND) {
            a = {};
            apply_host_action(sig, a);
        }
        if (!setup_frame(sig, pending_info_[sig], act, pending_esr_[sig])) {
            // The frame could not be written: SIGSEGV with the default action.
            actions_[SIGSEGV] = {};
            std::fprintf(stderr, "van-user: cannot write the frame for signal %d at sp 0x%" PRIx64 "\n",
                         sig, st.sp);
            die_by_signal(SIGSEGV);
        }
    }
}

void Process::force_signal(int sig, int code, uint64_t addr, uint64_t esr) {
    GuestSigaction& a = actions_[sig];
    if (a.handler == uint64_t(SIG_IGN) || (sigmask_ & bit(sig))) {
        a = {};
        apply_host_action(sig, a);
        set_sigmask(sigmask_ & ~bit(sig));
    }
    if (a.handler == uint64_t(SIG_DFL)) {
        const int prot = mem.page_prot(st.pc);
        uint32_t insn = 0;
        if (prot >= 0) std::memcpy(&insn, mem.host_addr(st.pc), 4);
        std::string where = "unmapped";
        for (const auto& [start, v] : mem.vmas())
            if (st.pc >= start && st.pc < v.end) {
                char b[64];
                std::snprintf(b, sizeof b, "+0x%" PRIx64 " ", st.pc - start + v.offset);
                where = b + (v.name.empty() ? std::string("[anon]") : v.name);
            }
        std::fprintf(stderr,
                     "van-user: fatal %s (code %d) at pc 0x%" PRIx64 " (%s) insn 0x%08x addr 0x%" PRIx64
                     " esr 0x%" PRIx64 "\n",
                     sigabbrev_np(sig) ? sigabbrev_np(sig) : "signal", code, st.pc, where.c_str(), insn,
                     addr, esr);
        die_by_signal(sig);
    }
    siginfo_t info;
    std::memset(&info, 0, sizeof info);
    info.si_signo = sig;
    info.si_code = code;
    info.si_addr = reinterpret_cast<void*>(addr);
    pending_ |= bit(sig);
    pending_info_[sig] = info;
    pending_esr_[sig] = esr;
}

bool Process::setup_frame(int sig, const siginfo_t& info, const GuestSigaction& act, uint64_t esr) {
    uint64_t sp = st.sp;
    const bool on_alt = ss_flags_ != SS_DISABLE && sp > ss_sp_ && sp - ss_sp_ <= ss_size_;
    if ((act.flags & SA_ONSTACK) && ss_flags_ != SS_DISABLE && !on_alt) sp = ss_sp_ + ss_size_;
    sp = (sp - 16) & ~uint64_t(15);
    const uint64_t record = sp;
    sp = (sp - kFrameSize) & ~uint64_t(15);
    const uint64_t frame = sp;

    std::vector<uint8_t> buf(kFrameSize, 0);
    std::memcpy(buf.data(), &info, sizeof info);
    uint8_t* uc = buf.data() + kSiginfo;
    put<uint64_t>(uc, kUcStack, ss_sp_);
    put<int32_t>(uc, kUcStack + 8, on_alt ? SS_ONSTACK : ss_flags_);
    put<uint64_t>(uc, kUcStack + 16, ss_size_);
    put<uint64_t>(uc, kUcSigmask, sigmask_);
    uint8_t* sc = uc + kUcMcontext;
    const bool fault = sig == SIGSEGV || sig == SIGBUS || sig == SIGILL || sig == SIGFPE || sig == SIGTRAP;
    put<uint64_t>(sc, kScFault, fault && esr ? reinterpret_cast<uint64_t>(info.si_addr) : 0);
    std::memcpy(sc + kScRegs, st.x, sizeof st.x);
    put<uint64_t>(sc, kScSp, st.sp);
    put<uint64_t>(sc, kScPc, st.pc);
    put<uint64_t>(sc, kScPstate, st.pstate);
    uint8_t* r = sc + kScReserved;
    put<uint32_t>(r, 0, kFpsimdMagic);
    put<uint32_t>(r, 4, kFpsimdSize);
    put<uint32_t>(r, 8, st.fpsr);
    put<uint32_t>(r, 12, st.fpcr);
    std::memcpy(r + 16, st.v, sizeof st.v);
    size_t at = kFpsimdSize;
    if (esr) {
        put<uint32_t>(r, at, kEsrMagic);
        put<uint32_t>(r, at + 4, kEsrSize);
        put<uint64_t>(r, at + 8, esr);
        at += kEsrSize;
    }
    // The terminator record is already zero.
    if (!mem.write(frame, buf.data(), buf.size())) return false;
    const uint64_t rec[2] = {st.x[29], st.x[30]};
    if (!mem.write(record, rec, sizeof rec)) return false;

    st.x[0] = uint64_t(sig);
    st.x[1] = frame;
    st.x[2] = frame + kSiginfo;
    st.x[29] = record;
    st.x[30] = (act.flags & SA_RESTORER) ? act.restorer : sigtramp;
    st.sp = frame;
    st.pc = act.handler;
    uint64_t mask = sigmask_ | act.mask;
    if (!(act.flags & SA_NODEFER)) mask |= bit(sig);
    set_sigmask(mask);
    return true;
}

int64_t Process::sys_rt_sigreturn() {
    const uint64_t frame = st.sp;
    std::vector<uint8_t> buf(kFrameSize);
    if ((frame & 15) || !mem.read(frame, buf.data(), buf.size())) {
        force_signal(SIGSEGV, SI_KERNEL, 0, 0);
        return 0;
    }
    const uint8_t* uc = buf.data() + kSiginfo;
    const uint8_t* sc = uc + kUcMcontext;
    const uint8_t* r = sc + kScReserved;
    bool fp = false;
    for (size_t at = 0; at + 8 <= kReservedSize;) {
        const uint32_t magic = get<uint32_t>(r, at), size = get<uint32_t>(r, at + 4);
        if (magic == 0 && size == 0) break;
        if (size < 8 || at + size > kReservedSize || (size & 15)) break;
        if (magic == kFpsimdMagic && size == kFpsimdSize) {
            st.fpsr = get<uint32_t>(r, at + 8);
            st.fpcr = get<uint32_t>(r, at + 12);
            std::memcpy(st.v, r + at + 16, sizeof st.v);
            fp = true;
        }
        at += size;
    }
    if (!fp) {
        force_signal(SIGSEGV, SI_KERNEL, 0, 0);
        return 0;
    }
    std::memcpy(st.x, sc + kScRegs, sizeof st.x);
    st.sp = get<uint64_t>(sc, kScSp);
    st.pc = get<uint64_t>(sc, kScPc);
    st.pstate = get<uint64_t>(sc, kScPstate) & 0xf0000000ull;
    set_sigmask(get<uint64_t>(uc, kUcSigmask));
    // restore_altstack(): errors are ignored.
    const uint64_t ss_sp = get<uint64_t>(uc, kUcStack);
    const int32_t ss_flags = get<int32_t>(uc, kUcStack + 8);
    const uint64_t ss_size = get<uint64_t>(uc, kUcStack + 16);
    const bool on_alt = ss_flags_ != SS_DISABLE && st.sp > ss_sp_ && st.sp - ss_sp_ <= ss_size_;
    if (!on_alt) {
        if (ss_flags & SS_DISABLE) {
            ss_flags_ = SS_DISABLE;
            ss_sp_ = ss_size_ = 0;
        } else if (ss_size >= kMinSigStk) {
            ss_flags_ = 0;
            ss_sp_ = ss_sp;
            ss_size_ = ss_size;
        }
    }
    return int64_t(st.x[0]);
}

int64_t Process::sys_rt_sigaction(int sig, uint64_t act, uint64_t oact, uint64_t size) {
    if (size != 8) return -EINVAL;
    if (sig < 1 || sig > 64) return -EINVAL;
    if (act && (sig == SIGKILL || sig == SIGSTOP)) return -EINVAL;
    GuestSigaction n{};
    if (act && !mem.read(untag(act), &n, sizeof n)) return -EFAULT;
    if (oact && !mem.write(untag(oact), &actions_[sig], sizeof(GuestSigaction))) return -EFAULT;
    if (act) {
        n.mask &= ~kUnblockable;
        actions_[sig] = n;
        apply_host_action(sig, n);
        if (n.handler == uint64_t(SIG_IGN) ||
            (n.handler == uint64_t(SIG_DFL) && default_action(sig) == Dfl::Ignore))
            pending_ &= ~bit(sig);
    }
    return 0;
}

int64_t Process::sys_rt_sigprocmask(int how, uint64_t set, uint64_t oset, uint64_t size) {
    if (size != 8) return -EINVAL;
    uint64_t n = 0;
    if (set && !mem.read(untag(set), &n, 8)) return -EFAULT;
    const uint64_t old = sigmask_;
    if (set) {
        switch (how) {
        case SIG_BLOCK: set_sigmask(sigmask_ | n); break;
        case SIG_UNBLOCK: set_sigmask(sigmask_ & ~n); break;
        case SIG_SETMASK: set_sigmask(n); break;
        default: return -EINVAL;
        }
    }
    if (oset && !mem.write(untag(oset), &old, 8)) return -EFAULT;
    return 0;
}

int64_t Process::sys_rt_sigpending(uint64_t set, uint64_t size) {
    if (size > 8) return -EINVAL;
    uint64_t host = 0;
    ::syscall(SYS_rt_sigpending, &host, 8);
    const uint64_t all = (pending_ | g_host_pending.load() | host) & sigmask_;
    return mem.write(untag(set), &all, size) ? 0 : -EFAULT;
}

int64_t Process::sys_rt_sigsuspend(uint64_t set, uint64_t size) {
    if (size != 8) return -EINVAL;
    uint64_t n = 0;
    if (!mem.read(untag(set), &n, 8)) return -EFAULT;
    const uint64_t old = sigmask_;
    set_sigmask(n);
    while (!signal_deliverable()) {
        const uint64_t hm = sigmask_ & ~kSyncMask & ~kUnblockable;
        ::syscall(SYS_rt_sigsuspend, &hm, 8);
    }
    // The frame saves the mask from before the call; the handler runs with
    // the temporary one.
    absorb_host_signals(*this, &pending_, pending_info_, pending_esr_);
    st.x[0] = uint64_t(-EINTR);
    const uint64_t d = pending_ & ~sigmask_;
    const int sig = __builtin_ctzll(d) + 1;
    const GuestSigaction a = actions_[sig];
    if (a.handler != uint64_t(SIG_DFL) && a.handler != uint64_t(SIG_IGN)) {
        pending_ &= ~bit(sig);
        sigmask_ = old;  // saved in the frame
        GuestSigaction act = a;
        act.mask |= n;   // and blocked during the handler with the handler's mask
        if (actions_[sig].flags & SA_RESETHAND) {
            actions_[sig] = {};
            apply_host_action(sig, actions_[sig]);
        }
        if (!setup_frame(sig, pending_info_[sig], act, 0)) die_by_signal(SIGSEGV);
        if (!(act.flags & SA_NODEFER)) set_sigmask(sigmask_ | bit(sig));
        return -EINTR;
    }
    set_sigmask(old);
    return -EINTR;
}

int64_t Process::sys_sigaltstack(uint64_t ss, uint64_t old) {
    const bool on_alt = ss_flags_ != SS_DISABLE && st.sp > ss_sp_ && st.sp - ss_sp_ <= ss_size_;
    if (old) {
        uint8_t o[24] = {};
        put<uint64_t>(o, 0, ss_sp_);
        put<int32_t>(o, 8, on_alt ? SS_ONSTACK : ss_flags_);
        put<uint64_t>(o, 16, ss_size_);
        if (!mem.write(untag(old), o, sizeof o)) return -EFAULT;
    }
    if (ss) {
        uint8_t n[24];
        if (!mem.read(untag(ss), n, sizeof n)) return -EFAULT;
        if (on_alt) return -EPERM;
        const int32_t flags = get<int32_t>(n, 8) & ~int32_t(SS_AUTODISARM);
        if (flags == SS_DISABLE) {
            ss_flags_ = SS_DISABLE;
            ss_sp_ = ss_size_ = 0;
        } else if (flags == 0 || flags == SS_ONSTACK) {
            const uint64_t size = get<uint64_t>(n, 16);
            if (size < kMinSigStk) return -ENOMEM;
            ss_flags_ = 0;
            ss_sp_ = get<uint64_t>(n, 0);
            ss_size_ = size;
        } else {
            return -EINVAL;
        }
    }
    return 0;
}

void Process::die_by_signal(int sig) {
    write_profile();
    if (opt.stats) print_stats();
    std::fflush(stderr);
    if (default_action(sig) == Dfl::Core) {
        // The guest's core would be van-user's; do not write one.
        struct rlimit rl {0, 0};
        ::setrlimit(RLIMIT_CORE, &rl);
    }
    KernelSigaction dfl{};
    ::syscall(SYS_rt_sigaction, sig, &dfl, nullptr, 8);
    const uint64_t m = ~bit(sig) & ~kSyncMask;
    ::syscall(SYS_rt_sigprocmask, SIG_SETMASK, &m, nullptr, 8);
    ::syscall(SYS_tgkill, ::getpid(), ::gettid(), sig);
    ::_exit(128 + sig);
}

}  // namespace vu

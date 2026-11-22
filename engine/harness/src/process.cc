// SPDX-License-Identifier: GPL-2.0-or-later
//
// The run loop of van-user: van_run() until an exit, then the system call,
// fault or signal it stands for, on the same host thread.
#include "process.h"

#include <fcntl.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <cerrno>
#include <cinttypes>
#include <cstdio>
#include <cstring>

#include "hotset.h"

namespace vu {

namespace {

// System calls that return EINTR after a handler even with SA_RESTART.
bool never_restarts(uint64_t nr) {
    switch (nr) {
    case SYS_nanosleep:
    case SYS_clock_nanosleep:
    case SYS_ppoll:
    case SYS_pselect6:
    case SYS_epoll_pwait:
    case SYS_rt_sigsuspend:
    case SYS_rt_sigtimedwait:
        return true;
    default:
        return false;
    }
}

}  // namespace

Process::~Process() {
    if (cpu) van_cpu_set_aspace(cpu, nullptr);
    mem.attach(nullptr);
    if (aspace) van_aspace_destroy(aspace);
    if (cpu) van_cpu_destroy(cpu);
    if (engine) van_engine_destroy(engine);
}

int Process::init_engine() {
    van_engine_config cfg{};
    cfg.max_block_insns = opt.max_block;
    if (!opt.profile_dir.empty()) cfg.flags |= VAN_ENGINE_F_PROFILE;
    engine = van_engine_create(&cfg);
    if (!engine) return -ENOMEM;
    const van_mmu_ops ops{&GuestMemory::translate_cb};
    aspace = van_aspace_create(engine, &ops, &mem);
    cpu = van_cpu_create(engine);
    if (!aspace || !cpu) return -ENOMEM;
    van_cpu_set_aspace(cpu, aspace);
    mem.attach(aspace);
    return 0;
}

void Process::print_stats() {
    van_stats s{};
    van_cpu_get_stats(cpu, &s);
    std::fprintf(stderr,
                 "[van-user %d] runs %" PRIu64 " dispatches %" PRIu64 " blocks %" PRIu64 " insns %" PRIu64
                 " links %" PRIu64 " indirect_misses %" PRIu64 " tlb_fills %" PRIu64 " tlb_flushes %" PRIu64
                 " slow %" PRIu64 " invalidated %" PRIu64 " entered %" PRIu64 " translate_ns %" PRIu64
                 " pages %zu\n",
                 ::getpid(), s.runs, s.dispatches, s.blocks_translated, s.insns_translated, s.links_patched,
                 s.indirect_misses, s.tlb_fills, s.tlb_flushes, s.slow_accesses, s.blocks_invalidated,
                 s.insns_entered, s.translate_ns, mem.present_pages());
}

std::string Process::write_profile() {
    if (opt.profile_dir.empty() || !engine) return {};
    std::vector<van::hotset::File> files;
    for (const auto& [id, name] : mem.file_names()) files.push_back({id, name});
    const std::string text = van::hotset::text(engine, files);
    // Written as <path>.tmp (which merges skip) and renamed into place once
    // complete, so a failed or interrupted write leaves no partial hot set.
    // Only this process writes <pid>.*, one image at a time.
    int err = EEXIST;
    for (int n = 0; n < 1000; ++n) {
        const std::string path = opt.profile_dir + "/" + std::to_string(::getpid()) + "." + std::to_string(n) + ".hotset";
        const std::string tmp = path + ".tmp";
        if (::access(path.c_str(), F_OK) == 0) continue;
        const int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
        if (fd < 0 && errno == EEXIST) continue;
        if (fd < 0) {
            err = errno;
            break;
        }
        err = 0;
        size_t at = 0;
        while (at < text.size()) {
            const ssize_t w = ::write(fd, text.data() + at, text.size() - at);
            if (w < 0 && errno == EINTR) continue;
            if (w <= 0) {
                err = w < 0 ? errno : EIO;
                break;
            }
            at += size_t(w);
        }
        if (::close(fd) != 0 && err == 0) err = errno;
        if (err == 0 && ::rename(tmp.c_str(), path.c_str()) == 0) return path;
        if (err == 0) err = errno;
        ::unlink(tmp.c_str());
        break;
    }
    std::fprintf(stderr, "van-user: cannot write a profile into %s: %s\n", opt.profile_dir.c_str(),
                 std::strerror(err));
    return {};
}

void Process::exit_group(int status) {
    if (clear_child_tid) {
        const int32_t zero = 0;
        mem.write(untag(clear_child_tid), &zero, 4);
    }
    write_profile();
    if (opt.stats) print_stats();
    std::fflush(stderr);
    ::_exit(status & 0xff);
}

int Process::run() {
    init_signals();
    van_exit ex{};
    for (;;) {
        const uint32_t kind = van_run(cpu, &st, 0, &ex);
        switch (kind) {
        case VAN_EXIT_SYSCALL: {
            const uint64_t nr = st.x[8];
            const uint64_t orig_x0 = st.x[0];
            if (nr == SYS_rt_sigreturn) {
                sys_rt_sigreturn();  // restores x0 with the rest
                if (opt.strace) std::fprintf(stderr, "[van-user %d] rt_sigreturn() to 0x%" PRIx64 "\n", ::getpid(), st.pc);
                break;
            }
            const int64_t r = syscall(nr);
            if (nr == SYS_rt_sigsuspend) break;  // set up its own frame and x0
            if (r == -EINTR) {
                // Interrupted by a host signal: restart transparently when no
                // guest handler will run, or when the handler has SA_RESTART.
                if (!signal_deliverable() || (restart_pending_syscall() && !never_restarts(nr))) {
                    st.pc -= 4;
                    st.x[0] = orig_x0;
                    break;
                }
            }
            st.x[0] = uint64_t(r);
            break;
        }
        case VAN_EXIT_PAGE_FAULT:
            force_signal(SIGSEGV, ex.fault == VAN_FAULT_PERMISSION ? SEGV_ACCERR : SEGV_MAPERR, ex.fault_addr,
                         ex.esr);
            break;
        case VAN_EXIT_UNDEFINED:
            if (ex.flags & VAN_EXIT_F_UNIMPLEMENTED)
                std::fprintf(stderr, "van-user: unimplemented instruction 0x%08x at pc 0x%" PRIx64 "\n", ex.insn,
                             ex.pc);
            force_signal(SIGILL, ILL_ILLOPC, ex.pc, ex.esr);
            break;
        case VAN_EXIT_BREAKPOINT:
            force_signal(SIGTRAP, TRAP_BRKPT, ex.pc, ex.esr);
            break;
        case VAN_EXIT_ALIGNMENT:
            force_signal(SIGBUS, BUS_ADRALN, ex.fault_addr, ex.esr);
            break;
        case VAN_EXIT_PC_ALIGNMENT:
            force_signal(SIGBUS, BUS_ADRALN, ex.pc, ex.esr);
            break;
        case VAN_EXIT_SP_ALIGNMENT:
            force_signal(SIGBUS, BUS_ADRALN, ex.fault_addr, ex.esr);
            break;
        case VAN_EXIT_IRQ:
        case VAN_EXIT_STOP:
        case VAN_EXIT_BUDGET:
        default:
            break;
        }
        deliver_signals();
    }
}

}  // namespace vu

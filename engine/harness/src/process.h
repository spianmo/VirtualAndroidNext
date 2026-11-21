// SPDX-License-Identifier: GPL-2.0-or-later
//
// One guest process of van-user: its address space, path view, engine
// objects, the register file of its single thread, signal state, and the
// system call layer that runs on the host thread between van_run() calls.
#pragma once

#include <signal.h>
#include <sys/socket.h>

#include <cerrno>
#include <cstdint>
#include <string>
#include <vector>

#include "guest_mem.h"
#include "paths.h"
#include "van/engine.h"

namespace vu {

struct Options {
    std::string sysroot;      // guest root directory (empty: the host's)
    std::string cwd;          // initial guest working directory
    std::string argv0;        // argv[0] for the program, when has_argv0
    bool has_argv0 = false;
    bool strace = false;      // log system calls to stderr
    bool stats = false;       // print engine counters at exit
    uint32_t max_block = 0;   // van_engine_config.max_block_insns
    std::string profile_dir;  // write the block profile there at exit and exec (empty: no profile)
    bool env_clear = false;
    std::vector<std::string> env_set;    // NAME=VALUE
    std::vector<std::string> env_unset;  // NAME
};

// struct sigaction as the arm64 kernel stores it.
struct GuestSigaction {
    uint64_t handler = 0;  // SIG_DFL 0, SIG_IGN 1, else a guest address
    uint64_t flags = 0;
    uint64_t restorer = 0;
    uint64_t mask = 0;
};

struct ElfImage {
    uint64_t bias = 0;        // load bias (0 for ET_EXEC)
    uint64_t entry = 0;
    uint64_t phdr = 0;        // guest address of the program headers
    uint64_t phnum = 0;
    uint64_t end = 0;         // highest mapped address + 1
    bool dyn = false;
    std::string interp;       // PT_INTERP
};

class Process {
public:
    Process() = default;
    ~Process();
    Process(const Process&) = delete;
    Process& operator=(const Process&) = delete;

    Options opt;
    GuestMemory mem;
    PathMapper paths;
    van_engine* engine = nullptr;
    van_aspace* aspace = nullptr;
    van_cpu* cpu = nullptr;
    van_cpu_state st{};

    // The program image and its startup data.
    std::string exe_guest;            // guest path of the executable
    std::string exe_host;             // host path of the executable
    std::vector<std::string> argv;
    std::vector<std::string> envp;
    std::vector<uint64_t> auxv;       // key, value pairs, AT_NULL last
    std::string self_exe;             // host path of van-user (execve)
    uint64_t sigtramp = 0;            // guest address of the rt_sigreturn trampoline

    // Creates the engine objects. 0 or -errno.
    int init_engine();
    // Loads the program (argv[0] resolved by the caller into exe_guest) and
    // builds the initial stack; on failure returns -errno and sets *err.
    int load(const std::string& guest_path, std::string* err);
    // Runs the guest until it exits; returns the exit status for the host.
    int run();
    // Writes this process image's block profile as <profile_dir>/<pid>.<n>.hotset
    // (n the first free number), complete or not at all; returns the path, or
    // empty when there is no profile or it could not be written (a message
    // goes to stderr).
    std::string write_profile();

    // ---- system calls (syscalls.cc) ----
    int64_t syscall(uint64_t nr);

    // ---- signals (signals.cc) ----
    void init_signals();
    // A fault from the engine: delivers sig to the guest, or terminates.
    void force_signal(int sig, int code, uint64_t addr, uint64_t esr);
    // Delivers pending, unblocked signals (sets up frames).
    void deliver_signals();
    bool signal_deliverable() const;
    bool restart_pending_syscall() const;  // the next signal has SA_RESTART
    int64_t sys_rt_sigaction(int sig, uint64_t act, uint64_t oact, uint64_t size);
    int64_t sys_rt_sigprocmask(int how, uint64_t set, uint64_t oset, uint64_t size);
    int64_t sys_sigaltstack(uint64_t ss, uint64_t old);
    int64_t sys_rt_sigreturn();
    int64_t sys_rt_sigpending(uint64_t set, uint64_t size);
    int64_t sys_rt_sigsuspend(uint64_t set, uint64_t size);
    void set_sigmask(uint64_t mask);
    uint64_t guest_sigmask() const { return sigmask_; }
    [[noreturn]] void die_by_signal(int sig);
    [[noreturn]] void exit_group(int status);

    // Thread bookkeeping (single thread).
    uint64_t clear_child_tid = 0;
    uint64_t robust_list = 0;
    uint64_t robust_len = 0;

private:
    int64_t sys_mmap(uint64_t addr, uint64_t len, int prot, int flags, int fd, uint64_t off);
    int64_t sys_openat(int dirfd, uint64_t path, int flags, int mode);
    int64_t sys_execve(int dirfd, uint64_t path, uint64_t argv, uint64_t envp, int flags);
    int64_t sys_clone(uint64_t flags, uint64_t stack, uint64_t ptid, uint64_t tls, uint64_t ctid);
    int64_t sys_prctl(uint64_t a[6]);
    int64_t sys_ioctl(int fd, uint64_t cmd, uint64_t arg);
    int64_t sys_futex(uint64_t a[6]);
    int64_t sys_msg(bool send, int fd, uint64_t gmsg, int flags);
    int64_t map_unix_addr(void* addr, socklen_t* len, bool follow);
    int64_t special_proc(const std::string& guest, int flags, bool* handled);
    std::string proc_self_link(const std::string& guest, bool* handled);
    void print_stats();
    bool setup_frame(int sig, const siginfo_t& info, const GuestSigaction& act, uint64_t esr);
    void trace_syscall(uint64_t nr, const uint64_t a[6], int64_t r);

    GuestSigaction actions_[65];
    uint64_t sigmask_ = 0;
    uint64_t pending_ = 0;              // guest-pending signals (bit n-1 = signal n)
    siginfo_t pending_info_[65]{};
    uint64_t pending_esr_[65]{};
    uint64_t ss_sp_ = 0, ss_size_ = 0;  // sigaltstack
    int ss_flags_ = SS_DISABLE;
};

// Host-side helpers shared by the sources.
inline int64_t host_result(long r) { return r < 0 ? -int64_t(errno) : int64_t(r); }

}  // namespace vu

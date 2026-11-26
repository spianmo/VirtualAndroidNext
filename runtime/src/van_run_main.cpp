// SPDX-License-Identifier: GPL-2.0-or-later
//
// van-run: boots a prepared Android instance (vanimg prepare) with the
// freestanding kernel (runtime/README.md, Running Android with van-run).
// macOS and Linux.
//
//   van-run --kernel <image> --vm <instance dir> --logs <dir>
//           [--options <file>] [--mem MiB] [--timeout S] [--adb-port N]
//           [--extensions "<names>"] [--ext <name>.<key>=<value>]...
//           [--option <key>=<value>]... [--working-set <file>]
//           [--append "<kernel arguments>"] [--max-reboots N] [--stdin]
//           [--host-page N] [--vmalloc-mib N] [--vcpus N] [--low-window]
//
// --vcpus offers the kernel N vCPUs (default: 4 where the host has at least
// 4 cores, else 1: van_kernel_host_default_vcpus()).
// --low-window places the kernel's window below 2^39 as on an iPhone (the
// guest's user address space then ends at it: van_kernel_host_options).
//
// The image is a kernel package on Darwin and the kernel ELF on Linux. The
// instance's boot.json gives guest RAM (--mem overrides it), the command
// line and the initrd. The runtime's option file is <file> as given with
// --options, or <logs>/vanrt.conf written as runtime/scripts/run-android.sh
// writes it: boot.json, hvc0 to <logs>/console.log, hvc1 to
// <logs>/logcat.log, the runtime's log to <logs>/runtime.log, the adb
// forward 127.0.0.1:<port> (0, the default, picks a free port), the
// extensions and their options, the boot's working set (--working-set:
// <vm>/working-set by default, none for none) and the --option lines. The
// kernel's own log (its hostlog console
// and the host's lines) goes to <logs>/kernel.log. The logs are emptied
// first and appended to across guest reboots.
//
// The kernel runs in a child process (its own process group), started
// again by itself on a guest reboot; after --max-reboots reboots (default
// 0, counted by the runtime's board lines) van-run stops it and exits 3;
// after --timeout seconds (default 3600) it stops it and exits 124;
// SIGTERM, SIGINT or SIGHUP stop it and exit 128 + the signal. Stopping is
// SIGTERM, then SIGKILL 30 s later. Otherwise the exit status is the
// kernel's. --stdin passes van-run's standard input to the kernel (hvc0's
// input, console.input = stdin); otherwise it reads nothing.
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <cerrno>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "instance.h"
#include "instance_lock_spawn.h"
#include "kernel_host_platform.h"
#include "van/kernel_bridge.h"
#include "van/kernel_host.h"

extern char** environ;

namespace {

const char kUsage[] =
    "usage: van-run --kernel <image> --vm <instance dir> --logs <dir> [--options <file>] [--mem MiB]\n"
    "               [--timeout S] [--adb-port N] [--extensions \"<names>\"] [--ext <name>.<key>=<value>]...\n"
    "               [--option <key>=<value>]... [--working-set <file>|none]\n"
    "               [--append \"<kernel arguments>\"] [--max-reboots N] [--stdin] [--host-page N]\n"
    "               [--vmalloc-mib N] [--vcpus N] [--low-window]\n";

// The child's first argument: run the kernel in this process
const char kKernelProcess[] = "--kernel-process";

int usage(const char* why = nullptr)
{
    if (why) std::fprintf(stderr, "van-run: %s\n", why);
    std::fputs(kUsage, stderr);
    return 2;
}

bool number(const std::string& s, unsigned long long& out)
{
    if (s.empty()) return false;
    char* end = nullptr;
    errno = 0;
    out = std::strtoull(s.c_str(), &end, 10);
    return errno == 0 && end && *end == 0;
}

uint64_t now_s()
{
    timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<uint64_t>(ts.tv_sec);
}

// ---- the kernel process ----

// van-run --kernel-process <host page> <vmalloc MiB> <vCPUs> <low window 0|1> <image> <kernel arguments...>
int kernel_process(int argc, char** argv)
{
    if (argc < 7) return usage();
    unsigned long long page = 0, vmalloc = 0, vcpus = 0, low = 0;
    if (!number(argv[2], page) || !number(argv[3], vmalloc) || !number(argv[4], vcpus) || !number(argv[5], low))
        return usage();
    std::string cmdline;
    for (int i = 7; i < argc; i++) {
        if (!cmdline.empty()) cmdline += ' ';
        cmdline += argv[i];
    }
    // a write to a closed socket of the device runtime fails with EPIPE
    signal(SIGPIPE, SIG_IGN);
    van_kernel_host_options o{};
    o.size = sizeof(o);
    o.image = argv[6];
    o.cmdline = cmdline.c_str();
    o.host_page_size = page;
    o.vmalloc_size = vmalloc << 20;
    o.vcpus = vcpus;
    o.low_window = low;
    char error[512] = {};
    const int64_t rc = van_kernel_host_run(&o, error, sizeof(error));
    if (rc < 0) {
        std::fprintf(stderr, "van-run: %s\n", error);
        return 1;
    }
    if (rc == VAN_BRIDGE_REBOOT) {
        // a fresh process for the new boot
        std::fflush(nullptr);
        const std::string self = van::runtime::kernel::platform::self_executable();
        execv(self.c_str(), argv);
        std::fprintf(stderr, "van-run: reboot: %s\n", std::strerror(errno));
        return 1;
    }
    return static_cast<int>(rc);
}

// ---- the supervisor ----

volatile sig_atomic_t g_signal = 0;

void on_signal(int sig) { g_signal = sig; }

// Lines "van-rt: board: " in the runtime's log: one per boot
int boots(const std::string& runtime_log)
{
    std::ifstream in(runtime_log);
    int n = 0;
    for (std::string line; std::getline(in, line);)
        if (line.rfind("van-rt: board: ", 0) == 0) n++;
    return n;
}

void append_line(const std::string& path, const std::string& line)
{
    std::ofstream out(path, std::ios::app);
    out << line << '\n';
}

// Waits for pid until deadline_s (monotonic): its wait status, or -1
int wait_until(pid_t pid, uint64_t deadline_s)
{
    for (;;) {
        int status = 0;
        const pid_t r = waitpid(pid, &status, WNOHANG);
        if (r == pid) return status;
        if (r < 0 && errno != EINTR) return -1;
        if (now_s() >= deadline_s) return -1;
        usleep(100000);
    }
}

// SIGTERM, then SIGKILL 30 s later; the wait status
int stop(pid_t pid)
{
    kill(pid, SIGTERM);
    int status = wait_until(pid, now_s() + 30);
    if (status >= 0) return status;
    kill(pid, SIGKILL);
    waitpid(pid, &status, 0);
    return status;
}

int exit_code(int status)
{
    if (WIFEXITED(status)) return WEXITSTATUS(status);
    if (WIFSIGNALED(status)) return 128 + WTERMSIG(status);
    return 1;
}

}  // namespace

int main(int argc, char** argv)
{
    if (argc > 1 && std::strcmp(argv[1], kKernelProcess) == 0) return kernel_process(argc, argv);

    std::string kernel, vm, logs, options, append, extensions, working_set;
    std::vector<std::string> ext_opts, rt_opts;
    unsigned long long mem = 0, timeout_s = 3600, adb_port = 0, max_reboots = 0, vmalloc_mib = 4096;
    unsigned long long host_page = 0, vcpus = 0;
    bool use_stdin = false, low_window = false;
    for (int i = 1; i < argc; i++) {
        const std::string a = argv[i];
        const bool has = i + 1 < argc;
        if (a == "--stdin") {
            use_stdin = true;
        } else if (a == "--low-window") {
            low_window = true;
        } else if (!has) {
            return usage(("unknown or incomplete argument " + a).c_str());
        } else if (a == "--kernel") {
            kernel = argv[++i];
        } else if (a == "--vm") {
            vm = argv[++i];
        } else if (a == "--logs") {
            logs = argv[++i];
        } else if (a == "--options") {
            options = argv[++i];
        } else if (a == "--append") {
            append = argv[++i];
        } else if (a == "--extensions") {
            extensions = argv[++i];
        } else if (a == "--ext") {
            ext_opts.push_back(argv[++i]);
        } else if (a == "--option") {
            rt_opts.push_back(argv[++i]);
        } else if (a == "--working-set") {
            working_set = argv[++i];
        } else if (a == "--mem" || a == "--timeout" || a == "--adb-port" || a == "--max-reboots" ||
                   a == "--host-page" || a == "--vmalloc-mib" || a == "--vcpus") {
            unsigned long long v = 0;
            if (!number(argv[++i], v)) return usage((a + " takes a number").c_str());
            (a == "--mem"           ? mem
             : a == "--timeout"     ? timeout_s
             : a == "--adb-port"    ? adb_port
             : a == "--max-reboots" ? max_reboots
             : a == "--host-page"   ? host_page
             : a == "--vcpus"       ? vcpus
                                    : vmalloc_mib) = v;
        } else {
            return usage(("unknown argument " + a).c_str());
        }
    }
    if (kernel.empty() || vm.empty() || logs.empty()) return usage();
    if (!vcpus) vcpus = van_kernel_host_default_vcpus();
    if (vcpus < 1 || vcpus > VAN_BRIDGE_MAX_CPUS) return usage("--vcpus takes 1 to 64");
    if (access(kernel.c_str(), R_OK) != 0) return usage(("no kernel at " + kernel).c_str());
    kernel = van::runtime::absolute_path(kernel);

    // boot.json: guest RAM, the command line and the initrd; the runtime's
    // option file (src/instance.h)
    van::runtime::InstanceOptions io;
    io.vm = vm;
    io.logs = logs;
    io.options_file = options;
    io.mem_mib = mem;
    io.adb_port = adb_port;
    io.use_stdin = use_stdin;
    io.extensions = extensions;
    io.ext = ext_opts;
    io.option = rt_opts;
    io.working_set = working_set;
    io.append = append;
    van::runtime::InstancePlan plan;
    std::string why;
    if (!van::runtime::plan_instance(io, &plan, &why)) return usage(why.c_str());
    logs = plan.logs;
    // the instance's lock, held while van-run runs and, on kKernelLockFd,
    // by the kernel process (images/README.md, Snapshots;
    // src/instance_lock_spawn.h)
    const int instance_lock = van::runtime::lock_instance(plan.vm, &why);
    if (instance_lock < 0) {
        std::fprintf(stderr, "van-run: %s\n", why.c_str());
        return 1;
    }

    // the kernel's command line
    const std::string self = van::runtime::kernel::platform::self_executable();
    std::vector<std::string> args = {self,
                                     kKernelProcess,
                                     std::to_string(host_page),
                                     std::to_string(vmalloc_mib),
                                     std::to_string(vcpus),
                                     low_window ? "1" : "0",
                                     kernel};
    args.insert(args.end(), plan.kernel_args.begin(), plan.kernel_args.end());

    std::string command = "van-run: timeout " + std::to_string(timeout_s) + "s:";
    for (size_t i = 1; i < args.size(); i++) command += " " + args[i];
    std::fprintf(stderr, "%s\n", command.c_str());
    {
        std::ofstream(logs + "/command.txt", std::ios::trunc) << command << '\n';
        van::runtime::empty_logs(logs);
    }

    // the kernel process: its own process group; standard output and error
    // to kernel.log; the instance's lock on kKernelLockFd
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    if (van::runtime::add_lock_to_spawn(&fa, instance_lock, &why) < 0) {
        std::fprintf(stderr, "van-run: %s\n", why.c_str());
        posix_spawn_file_actions_destroy(&fa);
        return 1;
    }
    if (!use_stdin) posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
    const std::string kernel_log = logs + "/kernel.log";
    posix_spawn_file_actions_addopen(&fa, 1, kernel_log.c_str(), O_WRONLY | O_APPEND | O_CREAT, 0644);
    posix_spawn_file_actions_adddup2(&fa, 1, 2);
    posix_spawnattr_t attr;
    posix_spawnattr_init(&attr);
    sigset_t none, all;
    sigemptyset(&none);
    sigfillset(&all);
    posix_spawnattr_setsigmask(&attr, &none);
    posix_spawnattr_setsigdefault(&attr, &all);
    posix_spawnattr_setpgroup(&attr, 0);
    posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETPGROUP | POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF);
    std::vector<char*> cargv;
    for (std::string& a : args) cargv.push_back(a.data());
    cargv.push_back(nullptr);

    struct sigaction sa{};
    sa.sa_handler = on_signal;
    sigemptyset(&sa.sa_mask);
    for (int s : {SIGTERM, SIGINT, SIGHUP}) sigaction(s, &sa, nullptr);

    const uint64_t start = now_s();
    pid_t pid = -1;
    const int err = posix_spawn(&pid, self.c_str(), &fa, &attr, cargv.data(), environ);
    posix_spawn_file_actions_destroy(&fa);
    posix_spawnattr_destroy(&attr);
    if (err != 0) {
        std::fprintf(stderr, "van-run: cannot start the kernel: %s\n", std::strerror(err));
        return 1;
    }

    const std::string runtime_log = logs + "/runtime.log";
    const uint64_t deadline = start + timeout_s;
    int rc = -1;
    std::string reason;
    uint64_t last_boot_check = 0;
    for (;;) {
        int status = 0;
        const pid_t r = waitpid(pid, &status, WNOHANG);
        if (r == pid) {
            rc = exit_code(status);
            break;
        }
        if (g_signal) {
            const int sig = g_signal;
            reason = std::string(strsignal(sig)) + ": stopping the kernel";
            stop(pid);
            rc = 128 + sig;
            break;
        }
        if (now_s() >= deadline) {
            reason = "the timeout expired: stopping the kernel";
            stop(pid);
            rc = 124;
            break;
        }
        if (now_s() != last_boot_check) {
            last_boot_check = now_s();
            const int n = boots(runtime_log);
            if (n > static_cast<int>(max_reboots) + 1) {
                reason = "the guest rebooted " + std::to_string(n - 1) + " times; stopping the kernel";
                stop(pid);
                rc = 3;
                break;
            }
        }
        usleep(200000);
    }
    if (!reason.empty()) {
        std::fprintf(stderr, "van-run: %s\n", reason.c_str());
        append_line(logs + "/command.txt", "van-run: " + reason);
    }
    const std::string end =
        "van-run: kernel exited with status " + std::to_string(rc) + " after " + std::to_string(now_s() - start) + " s";
    std::fprintf(stderr, "%s\n", end.c_str());
    append_line(logs + "/command.txt", end);
    return rc;
}

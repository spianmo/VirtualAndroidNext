// SPDX-License-Identifier: GPL-2.0-or-later
//
// van-user: runs an AArch64 Linux program (static, or dynamic through its
// PT_INTERP) on the engine, with a user-mode system call layer.
#include <sys/prctl.h>
#include <unistd.h>

#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "process.h"

extern char** environ;

namespace {

void usage(FILE* f) {
    std::fputs(
        "usage: van-user [options] [--] PROGRAM [ARG...]\n"
        "Runs an AArch64 Linux program on the VirtualAndroidNext engine.\n"
        "  --sysroot DIR      DIR is the guest's root directory (/dev /proc /sys stay the host's)\n"
        "  --cwd DIR          initial guest working directory\n"
        "  --argv0 NAME       argv[0] for the program (default: PROGRAM)\n"
        "  --env NAME=VALUE   set a guest environment variable (repeatable)\n"
        "  --unset NAME       remove a guest environment variable (repeatable)\n"
        "  --clear-env        start from an empty environment\n"
        "  --strace           log system calls to stderr\n"
        "  --stats            print engine counters at exit\n"
        "  --max-block N      longest translated block in instructions\n"
        "  --profile-dir DIR  count block entries; each process image writes DIR/<pid>.<n>.hotset\n"
        "                     at exit and exec (merge them with engine/tools/van_hotset.py)\n"
        "PROGRAM without a '/' is looked up in the guest's PATH.\n",
        f);
}

bool executable_file(vu::PathMapper& paths, const std::string& guest) {
    vu::PathMapper::Resolved r;
    if (paths.resolve(-100, guest, true, &r) != 0) return false;
    return ::faccessat(r.dirfd, r.host.c_str(), X_OK, 0) == 0 && ::access(r.host.c_str(), F_OK) == 0;
}

}  // namespace

int main(int argc, char** argv) {
    vu::Process p;
    int i = 1;
    for (; i < argc; ++i) {
        const std::string a = argv[i];
        auto value = [&]() -> std::string {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "van-user: %s needs a value\n", a.c_str());
                std::exit(2);
            }
            return argv[++i];
        };
        if (a == "--") {
            ++i;
            break;
        }
        if (a.size() < 2 || a[0] != '-') break;
        if (a == "--sysroot") p.opt.sysroot = value();
        else if (a == "--cwd") p.opt.cwd = value();
        else if (a == "--argv0") {
            p.opt.argv0 = value();
            p.opt.has_argv0 = true;
        } else if (a == "--env") p.opt.env_set.push_back(value());
        else if (a == "--unset") p.opt.env_unset.push_back(value());
        else if (a == "--clear-env") p.opt.env_clear = true;
        else if (a == "--keep-env") {
        } else if (a == "--strace") p.opt.strace = true;
        else if (a == "--stats") p.opt.stats = true;
        else if (a == "--max-block") p.opt.max_block = uint32_t(std::strtoul(value().c_str(), nullptr, 0));
        else if (a == "--profile-dir") p.opt.profile_dir = value();
        else if (a == "--help" || a == "-h") {
            usage(stdout);
            return 0;
        } else {
            std::fprintf(stderr, "van-user: unknown option %s\n", a.c_str());
            usage(stderr);
            return 2;
        }
    }
    if (i >= argc) {
        usage(stderr);
        return 2;
    }
    if (::sysconf(_SC_PAGESIZE) != long(vu::kPageSize)) {
        std::fprintf(stderr, "van-user: needs a host with 4 KiB pages\n");
        return 2;
    }

    if (const int e = p.paths.set_root(p.opt.sysroot)) {
        std::fprintf(stderr, "van-user: --sysroot %s: %s\n", p.opt.sysroot.c_str(), std::strerror(-e));
        return 2;
    }
    if (p.paths.rooted()) {
        std::string cwd = p.opt.cwd;
        if (cwd.empty()) {
            char buf[PATH_MAX];
            if (::getcwd(buf, sizeof buf)) cwd = p.paths.to_guest(buf);
            if (cwd.empty()) cwd = "/";
        }
        if (const int e = p.paths.chdir(cwd)) {
            std::fprintf(stderr, "van-user: --cwd %s: %s\n", cwd.c_str(), std::strerror(-e));
            return 2;
        }
    } else if (!p.opt.cwd.empty() && ::chdir(p.opt.cwd.c_str()) != 0) {
        std::fprintf(stderr, "van-user: --cwd %s: %s\n", p.opt.cwd.c_str(), std::strerror(errno));
        return 2;
    }

    // Environment.
    if (!p.opt.env_clear)
        for (char** e = environ; *e; ++e) p.envp.push_back(*e);
    auto unset = [&](const std::string& name) {
        for (size_t k = 0; k < p.envp.size();)
            if (p.envp[k].compare(0, name.size() + 1, name + "=") == 0) p.envp.erase(p.envp.begin() + long(k));
            else ++k;
    };
    for (const std::string& n : p.opt.env_unset) unset(n);
    for (const std::string& kv : p.opt.env_set) {
        unset(kv.substr(0, kv.find('=')));
        p.envp.push_back(kv);
    }

    std::string program = argv[i];
    for (int k = i; k < argc; ++k) p.argv.push_back(argv[k]);
    if (p.opt.has_argv0) p.argv[0] = p.opt.argv0;
    if (program.find('/') == std::string::npos) {
        std::string path = "/usr/local/bin:/usr/bin:/bin";
        for (const std::string& e : p.envp)
            if (e.compare(0, 5, "PATH=") == 0) path = e.substr(5);
        std::string found;
        size_t at = 0;
        while (found.empty() && at <= path.size()) {
            const size_t c = path.find(':', at);
            const std::string dir = path.substr(at, c == std::string::npos ? std::string::npos : c - at);
            const std::string cand = (dir.empty() ? std::string(".") : dir) + "/" + program;
            if (executable_file(p.paths, cand)) found = cand;
            if (c == std::string::npos) break;
            at = c + 1;
        }
        if (found.empty()) {
            std::fprintf(stderr, "van-user: %s: not found\n", program.c_str());
            return 127;
        }
        program = found;
    }

    char self[PATH_MAX];
    const ssize_t n = ::readlink("/proc/self/exe", self, sizeof self - 1);
    if (n > 0) p.self_exe.assign(self, size_t(n));

    if (p.init_engine() != 0) {
        std::fprintf(stderr, "van-user: cannot create the engine\n");
        return 2;
    }
    std::string err;
    if (const int e = p.load(program, &err)) {
        std::fprintf(stderr, "van-user: %s\n", err.c_str());
        return e == -ENOENT ? 127 : 126;
    }
    // The host's process name follows the guest program, as exec would set it.
    const std::string base = program.substr(program.rfind('/') + 1);
    ::prctl(PR_SET_NAME, base.substr(0, 15).c_str());
    return p.run();
}

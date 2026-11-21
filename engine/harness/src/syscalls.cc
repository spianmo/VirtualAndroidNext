// SPDX-License-Identifier: GPL-2.0-or-later
//
// System calls of van-user. Numbers and structure layouts are the host's,
// because the host is arm64 Linux too: a call passes through to the host with
// its guest pointers translated (copied through host buffers, or handed to
// the host as iovecs of the guest's host pages), its paths resolved through
// the PathMapper, and memory management done by GuestMemory. File
// descriptors, process and thread ids are the host's. Anything not listed
// returns ENOSYS (logged with --strace).
#include <fcntl.h>
#include <linux/futex.h>
#include <sched.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/random.h>
#include <sys/resource.h>
#include <sys/sendfile.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/sysinfo.h>
#include <sys/time.h>
#include <sys/times.h>
#include <sys/uio.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

#include <algorithm>
#include <cinttypes>
#include <climits>
#include <cstdio>
#include <cstring>

#include "process.h"

#ifndef PR_SET_VMA
#define PR_SET_VMA 0x53564d41
#define PR_SET_VMA_ANON_NAME 0
#endif
#ifndef PR_GET_AUXV
#define PR_GET_AUXV 0x41555856
#endif
#ifndef PR_SET_TAGGED_ADDR_CTRL
#define PR_SET_TAGGED_ADDR_CTRL 55
#define PR_GET_TAGGED_ADDR_CTRL 56
#define PR_TAGGED_ADDR_ENABLE 1
#endif

namespace vu {

namespace {

long hs(long r) { return r < 0 ? -long(errno) : r; }

uint64_t g_tagged_addr_ctrl = 0;

// Old-style tty ioctls: (command, bytes in, bytes out).
struct TtyIoctl {
    uint32_t cmd;
    uint32_t in;
    uint32_t out;
};
constexpr uint32_t kKernelTermios = 36;  // struct termios of the kernel ABI
constexpr TtyIoctl kTty[] = {
    {TCGETS, 0, kKernelTermios},  {TCSETS, kKernelTermios, 0}, {TCSETSW, kKernelTermios, 0},
    {TCSETSF, kKernelTermios, 0}, {TIOCGWINSZ, 0, 8},           {TIOCSWINSZ, 8, 0},
    {TIOCGPGRP, 0, 4},            {TIOCSPGRP, 4, 0},            {FIONREAD, 0, 4},
    {FIONBIO, 4, 0},              {TIOCGSID, 0, 4},             {TIOCOUTQ, 0, 4},
    {TIOCGPTN, 0, 4},             {TIOCSPTLCK, 4, 0},           {FIOASYNC, 4, 0},
};

const char* syscall_name(uint64_t nr);

}  // namespace

// ---- helpers ----------------------------------------------------------------------------

namespace {

struct Sys {
    Process& p;
    bool in(uint64_t g, void* h, size_t n) const { return n == 0 || p.mem.read(untag(g), h, n); }
    bool out(uint64_t g, const void* h, size_t n) const { return n == 0 || p.mem.write(untag(g), h, n); }
    int str(uint64_t g, std::string* s, size_t max = PATH_MAX) const {
        if (!g) return -EFAULT;
        return p.mem.read_string(untag(g), s, max);
    }
    int path(int dirfd, uint64_t g, bool follow, PathMapper::Resolved* r, std::string* raw = nullptr) const {
        std::string s;
        if (const int e = str(g, &s)) return e;
        if (raw) *raw = s;
        return p.paths.resolve(dirfd, s, follow, r);
    }
    // Host iovecs for a guest buffer, cut at the first inaccessible byte;
    // -EFAULT when even the first byte is inaccessible.
    long iov(uint64_t g, size_t n, bool for_write, std::vector<iovec>* v) const {
        g = untag(g);
        size_t ok = 0;
        while (ok < n) {
            const int prot = p.mem.page_prot(g + ok);
            if (prot < 0 || !(prot & (for_write ? PROT_WRITE : PROT_READ))) break;
            ok += std::min<uint64_t>(n - ok, kPageSize - ((g + ok) & (kPageSize - 1)));
        }
        if (n && !ok) return -EFAULT;
        p.mem.segments(g, ok, for_write, v);
        if (v->size() > IOV_MAX) v->resize(IOV_MAX);
        return 0;
    }
    // A guest iovec array as host iovecs.
    long iovs(uint64_t g, int cnt, bool for_write, std::vector<iovec>* v) const {
        if (cnt < 0 || cnt > IOV_MAX) return -EINVAL;
        v->clear();
        for (int i = 0; i < cnt; ++i) {
            uint64_t e[2];
            if (!in(g + 16 * uint64_t(i), e, sizeof e)) return -EFAULT;
            if (!e[1]) continue;
            std::vector<iovec> part;
            if (const long r = iov(e[0], e[1], for_write, &part)) return r;
            v->insert(v->end(), part.begin(), part.end());
            size_t got = 0;
            for (const iovec& x : part) got += x.iov_len;
            if (got < e[1] || v->size() >= IOV_MAX) break;  // a short transfer
        }
        if (v->size() > IOV_MAX) v->resize(IOV_MAX);
        return 0;
    }
    // Out-parameter syscall through a host buffer of n bytes.
    template <class F>
    long out_call(uint64_t g, size_t n, F f) const {
        std::vector<uint8_t> b(n);
        const long r = f(g ? b.data() : nullptr);
        if (r >= 0 && g && !out(g, b.data(), n)) return -EFAULT;
        return r;
    }
};

enum class ProcFile { None, Exe, Maps, Auxv, Cmdline, Environ, Cwd, Root, FdLink };

ProcFile proc_file(const std::string& guest, int* fd) {
    if (guest.compare(0, 6, "/proc/") != 0) return ProcFile::None;
    std::vector<std::string> c = PathMapper::split(guest);
    if (c.size() < 3) return ProcFile::None;
    const std::string self = std::to_string(::getpid());
    if (!(c[1] == "self" || c[1] == "thread-self" || c[1] == self)) return ProcFile::None;
    if (c.size() == 3) {
        if (c[2] == "exe") return ProcFile::Exe;
        if (c[2] == "maps") return ProcFile::Maps;
        if (c[2] == "auxv") return ProcFile::Auxv;
        if (c[2] == "cmdline") return ProcFile::Cmdline;
        if (c[2] == "environ") return ProcFile::Environ;
        if (c[2] == "cwd") return ProcFile::Cwd;
        if (c[2] == "root") return ProcFile::Root;
    }
    if (c.size() == 4 && c[2] == "fd") {
        char* end = nullptr;
        const long n = std::strtol(c[3].c_str(), &end, 10);
        if (end && *end == 0 && n >= 0) {
            *fd = int(n);
            return ProcFile::FdLink;
        }
    }
    return ProcFile::None;
}

int memfd_with(const std::string& name, const std::string& data, int flags) {
    const int fd = int(::syscall(SYS_memfd_create, name.c_str(), (flags & O_CLOEXEC) ? MFD_CLOEXEC : 0u));
    if (fd < 0) return -errno;
    size_t off = 0;
    while (off < data.size()) {
        const ssize_t w = ::write(fd, data.data() + off, data.size() - off);
        if (w <= 0) {
            ::close(fd);
            return -EIO;
        }
        off += size_t(w);
    }
    ::lseek(fd, 0, SEEK_SET);
    return fd;
}

std::string join_nul(const std::vector<std::string>& v) {
    std::string s;
    for (const std::string& x : v) {
        s += x;
        s += '\0';
    }
    return s;
}

}  // namespace

std::string Process::proc_self_link(const std::string& guest, bool* handled) {
    int fd = -1;
    *handled = true;
    switch (proc_file(guest, &fd)) {
    case ProcFile::Exe:
        return exe_guest;
    case ProcFile::Cwd:
        return paths.getcwd();
    case ProcFile::Root:
        return "/";
    case ProcFile::FdLink: {
        const std::string h = fd_host_path(fd);
        if (h.empty()) {
            *handled = false;
            return {};
        }
        const std::string g = paths.to_guest(h);
        return g.empty() ? h : g;
    }
    default:
        *handled = false;
        return {};
    }
}

int64_t Process::special_proc(const std::string& guest, int flags, bool* handled) {
    int fd = -1;
    *handled = true;
    const ProcFile k = proc_file(guest, &fd);
    const bool writing = (flags & O_ACCMODE) != O_RDONLY;
    switch (k) {
    case ProcFile::Exe:
        return host_result(::open(exe_host.c_str(), flags & ~O_CREAT));
    case ProcFile::Maps:
        if (writing) return -EACCES;
        return memfd_with("van-maps", mem.maps_text(), flags);
    case ProcFile::Auxv:
        if (writing) return -EACCES;
        return memfd_with("van-auxv", std::string(reinterpret_cast<const char*>(auxv.data()), auxv.size() * 8),
                          flags);
    case ProcFile::Cmdline:
        if (writing) return -EACCES;
        return memfd_with("van-cmdline", join_nul(argv), flags);
    case ProcFile::Environ:
        if (writing) return -EACCES;
        return memfd_with("van-environ", join_nul(envp), flags);
    default:
        *handled = false;
        return 0;
    }
}

// ---- sockets ---------------------------------------------------------------------------------

int64_t Process::map_unix_addr(void* addr, socklen_t* len, bool follow) {
    auto* sa = static_cast<sockaddr_un*>(addr);
    if (sa->sun_family != AF_UNIX || *len <= offsetof(sockaddr_un, sun_path) || sa->sun_path[0] == 0 ||
        !paths.rooted())
        return 0;  // not a path, or the identity view
    const size_t max = *len - offsetof(sockaddr_un, sun_path);
    const std::string guest(sa->sun_path, strnlen(sa->sun_path, max));
    PathMapper::Resolved r;
    if (const int e = paths.resolve(AT_FDCWD, guest, follow, &r)) return e;
    if (r.host.size() >= sizeof sa->sun_path) return -ENAMETOOLONG;
    std::memset(sa->sun_path, 0, sizeof sa->sun_path);
    std::memcpy(sa->sun_path, r.host.c_str(), r.host.size());
    *len = socklen_t(offsetof(sockaddr_un, sun_path) + r.host.size() + 1);
    return 0;
}

int64_t Process::sys_msg(bool send, int fd, uint64_t gmsg, int flags) {
    Sys s{*this};
    // struct msghdr: name, namelen, iov, iovlen, control, controllen, flags.
    struct GMsg {
        uint64_t name;
        uint32_t namelen, pad0;
        uint64_t iov, iovlen, control, controllen;
        uint32_t flags, pad1;
    } g;
    static_assert(sizeof(GMsg) == sizeof(msghdr));
    if (!s.in(gmsg, &g, sizeof g)) return -EFAULT;
    std::vector<iovec> v;
    if (const long e = s.iovs(g.iov, int(g.iovlen), !send, &v)) return e;
    if (v.empty()) v.push_back({nullptr, 0});
    sockaddr_storage sa{};
    socklen_t salen = socklen_t(std::min<uint64_t>(g.namelen, sizeof sa));
    if (send && g.name) {
        if (!s.in(g.name, &sa, salen)) return -EFAULT;
        if (const int64_t e = map_unix_addr(&sa, &salen, true)) return e;
    }
    std::vector<uint8_t> ctl(std::min<uint64_t>(g.controllen, 65536));
    if (send && !ctl.empty() && !s.in(g.control, ctl.data(), ctl.size())) return -EFAULT;
    msghdr m{};
    m.msg_name = g.name ? &sa : nullptr;
    m.msg_namelen = g.name ? (send ? salen : socklen_t(sizeof sa)) : 0;
    m.msg_iov = v.data();
    m.msg_iovlen = v.size();
    m.msg_control = ctl.empty() ? nullptr : ctl.data();
    m.msg_controllen = ctl.size();
    const int64_t r = send ? hs(::sendmsg(fd, &m, flags)) : hs(::recvmsg(fd, &m, flags));
    if (r >= 0 && !send) {
        if (g.name && !s.out(g.name, &sa, std::min<uint64_t>(g.namelen, m.msg_namelen))) return -EFAULT;
        g.namelen = m.msg_namelen;
        if (m.msg_controllen && !s.out(g.control, ctl.data(), m.msg_controllen)) return -EFAULT;
        g.controllen = m.msg_controllen;
        g.flags = uint32_t(m.msg_flags);
        if (!s.out(gmsg, &g, sizeof g)) return -EFAULT;
    }
    return r;
}

// ---- memory ------------------------------------------------------------------------------

int64_t Process::sys_mmap(uint64_t addr, uint64_t len, int prot, int flags, int fd, uint64_t off) {
    if (flags & MAP_ANONYMOUS) return mem.mmap(addr, len, prot, flags, -1, 0);
    struct stat st_ {};
    if (::fstat(fd, &st_) != 0) return -EBADF;
    std::string name = paths.to_guest(fd_host_path(fd));
    if (name.empty()) name = fd_host_path(fd);
    return mem.mmap(addr, len, prot, flags, fd, off, name, uint64_t(st_.st_dev), uint64_t(st_.st_ino));
}

// ---- open ----------------------------------------------------------------------------------

int64_t Process::sys_openat(int dirfd, uint64_t gpath, int flags, int mode) {
    Sys s{*this};
    PathMapper::Resolved r;
    const bool follow = !(flags & O_NOFOLLOW) && !((flags & O_CREAT) && (flags & O_EXCL));
    if (const int e = s.path(dirfd, gpath, follow, &r)) return e;
    bool handled = false;
    const int64_t sp = special_proc(r.guest, flags, &handled);
    if (handled) return sp;
    return host_result(::openat(r.dirfd, r.host.c_str(), flags, mode));
}

// ---- execve and fork -------------------------------------------------------------------------

int64_t Process::sys_execve(int dirfd, uint64_t gpath, uint64_t gargv, uint64_t genvp, int flags) {
    Sys s{*this};
    std::string path;
    if (const int e = s.str(gpath, &path)) return e;
    if (path.empty() && (flags & AT_EMPTY_PATH)) {
        path = paths.to_guest(fd_host_path(dirfd));
        if (path.empty()) return -ENOENT;
    } else if (path[0] != '/' && dirfd != AT_FDCWD) {
        const std::string base = paths.to_guest(fd_host_path(dirfd));
        if (base.empty()) return -EBADF;
        path = base + "/" + path;
    }
    PathMapper::Resolved r;
    if (const int e = paths.resolve(AT_FDCWD, path, !(flags & AT_SYMLINK_NOFOLLOW), &r)) return e;
    int dummy;
    if (proc_file(r.guest, &dummy) == ProcFile::Exe) {  // not van-user itself
        path = exe_guest;
        r = {AT_FDCWD, exe_host, exe_guest};
    }
    struct stat stt {};
    if (::stat(r.host.c_str(), &stt) != 0) return -errno;
    if (S_ISDIR(stt.st_mode)) return -EACCES;
    if (::faccessat(r.dirfd, r.host.c_str(), X_OK, AT_EACCESS) != 0) return -errno;
    auto vec = [&](uint64_t g, std::vector<std::string>* v) -> int {
        v->clear();
        for (uint64_t i = 0; g; ++i) {
            uint64_t ptr;
            if (!s.in(g + 8 * i, &ptr, 8)) return -EFAULT;
            if (!ptr) break;
            std::string a;
            if (const int e = s.str(ptr, &a, 128 * 1024)) return e;
            v->push_back(a);
            if (v->size() > 65536) return -E2BIG;
        }
        return 0;
    };
    std::vector<std::string> nargv, nenvp;
    if (const int e = vec(gargv, &nargv)) return e;
    if (const int e = vec(genvp, &nenvp)) return e;

    // A new van-user process image runs the program.
    std::vector<std::string> h{self_exe};
    if (paths.rooted()) {
        h.push_back("--sysroot");
        h.push_back(paths.root());
        h.push_back("--cwd");
        h.push_back(paths.cwd());
    }
    if (opt.strace) h.push_back("--strace");
    if (opt.stats) h.push_back("--stats");
    if (opt.max_block) {
        h.push_back("--max-block");
        h.push_back(std::to_string(opt.max_block));
    }
    if (!opt.profile_dir.empty()) {
        h.push_back("--profile-dir");
        h.push_back(opt.profile_dir);
    }
    h.push_back("--keep-env");
    h.push_back("--argv0");
    h.push_back(nargv.empty() ? std::string() : nargv[0]);
    h.push_back("--");
    h.push_back(path);
    for (size_t i = 1; i < nargv.size(); ++i) h.push_back(nargv[i]);
    std::vector<char*> hv, he;
    for (std::string& x : h) hv.push_back(x.data());
    hv.push_back(nullptr);
    for (std::string& x : nenvp) he.push_back(x.data());
    he.push_back(nullptr);
    if (opt.stats) print_stats();
    // This image's profile; a failed exec continues with fresh counts.
    if (!write_profile().empty()) van_engine_profile_reset(engine);
    ::execve(self_exe.c_str(), hv.data(), he.data());
    return -errno;
}

int64_t Process::sys_clone(uint64_t flags, uint64_t stack, uint64_t ptid, uint64_t tls, uint64_t ctid) {
    // Only fork-like clones: threads need a vCPU per thread (not in the harness).
    const uint64_t known = CSIGNAL | CLONE_VM | CLONE_VFORK | CLONE_SETTLS | CLONE_PARENT_SETTID |
                           CLONE_CHILD_SETTID | CLONE_CHILD_CLEARTID;
    if ((flags & ~known) || ((flags & CLONE_VM) && !(flags & CLONE_VFORK))) return -ENOSYS;
    // vfork: the parent resumes when the child execs or exits. The child
    // holds the write end of a close-on-exec pipe (at a high descriptor,
    // away from the guest's), which both events close.
    int vf[2] = {-1, -1};
    if (flags & CLONE_VFORK) {
        int p[2];
        if (::pipe2(p, O_CLOEXEC) == 0) {
            vf[0] = ::fcntl(p[0], F_DUPFD_CLOEXEC, 900);
            vf[1] = ::fcntl(p[1], F_DUPFD_CLOEXEC, 900);
            ::close(p[0]);
            ::close(p[1]);
        }
    }
    const long pid = ::syscall(SYS_clone, flags & CSIGNAL, 0, nullptr, nullptr, 0);
    if (pid < 0) {
        const int e = errno;
        if (vf[0] >= 0) ::close(vf[0]);
        if (vf[1] >= 0) ::close(vf[1]);
        return -e;
    }
    Sys s{*this};
    if (pid == 0) {
        if (vf[0] >= 0) ::close(vf[0]);
        van_engine_profile_reset(engine);  // the parent reports what ran before the fork
        const int32_t tid = int32_t(::gettid());
        if (flags & CLONE_CHILD_SETTID) s.out(ctid, &tid, 4);
        if (flags & CLONE_CHILD_CLEARTID) clear_child_tid = ctid;
        if (flags & CLONE_SETTLS) st.tpidr_el0 = tls;
        if (stack) st.sp = stack;
        return 0;
    }
    if (flags & CLONE_PARENT_SETTID) {
        const int32_t t = int32_t(pid);
        s.out(ptid, &t, 4);
    }
    if (vf[0] >= 0) {
        // The child has its own memory (a fork); only the ordering is kept.
        ::close(vf[1]);
        char c;
        while (::read(vf[0], &c, 1) < 0 && errno == EINTR) {
        }
        ::close(vf[0]);
    }
    return pid;
}

// ---- prctl, ioctl, futex ---------------------------------------------------------------------

int64_t Process::sys_prctl(uint64_t a[6]) {
    Sys s{*this};
    const int op = int(a[0]);
    switch (op) {
    case PR_SET_NAME: {
        char name[16] = {};
        std::string n;
        if (const int e = s.str(a[1], &n, 4096)) return e;
        std::strncpy(name, n.c_str(), 15);
        return hs(::prctl(PR_SET_NAME, name));
    }
    case PR_GET_NAME: {
        char name[16] = {};
        if (::prctl(PR_GET_NAME, name) != 0) return -errno;
        return s.out(a[1], name, 16) ? 0 : -EFAULT;
    }
    case PR_SET_VMA:
        if (a[1] != PR_SET_VMA_ANON_NAME) return -EINVAL;
        {
            std::string n;
            if (a[4]) {
                if (const int e = s.str(a[4], &n, 256)) return e == -ENAMETOOLONG ? -EINVAL : e;
            }
            return mem.set_anon_name(untag(a[2]), a[3], n);
        }
    case PR_SET_TAGGED_ADDR_CTRL:
        if (a[2] || a[3] || a[4]) return -EINVAL;
        if (a[1] & ~uint64_t(PR_TAGGED_ADDR_ENABLE)) return -EINVAL;  // no MTE
        g_tagged_addr_ctrl = a[1];
        return 0;
    case PR_GET_TAGGED_ADDR_CTRL:
        if (a[1] || a[2] || a[3] || a[4]) return -EINVAL;
        return int64_t(g_tagged_addr_ctrl);
    case PR_GET_AUXV: {
        if (a[3] || a[4]) return -EINVAL;
        const size_t total = auxv.size() * 8;
        const size_t n = std::min<size_t>(total, a[2]);
        if (n && !s.out(a[1], auxv.data(), n)) return -EFAULT;
        return int64_t(total);
    }
    case PR_GET_PDEATHSIG:
    case PR_GET_CHILD_SUBREAPER: {
        int v = 0;
        if (::prctl(op, &v) != 0) return -errno;
        return s.out(a[1], &v, 4) ? 0 : -EFAULT;
    }
    case PR_SET_PDEATHSIG:
    case PR_GET_DUMPABLE:
    case PR_SET_DUMPABLE:
    case PR_GET_KEEPCAPS:
    case PR_SET_KEEPCAPS:
    case PR_CAPBSET_READ:
    case PR_SET_NO_NEW_PRIVS:
    case PR_GET_NO_NEW_PRIVS:
    case PR_GET_SECCOMP:
    case PR_SET_CHILD_SUBREAPER:
    case PR_GET_TIMERSLACK:
    case PR_SET_TIMERSLACK:
    case PR_GET_THP_DISABLE:
    case PR_SET_THP_DISABLE:
    case PR_MCE_KILL_GET:
    case PR_GET_SPECULATION_CTRL:
        return hs(::prctl(op, a[1], a[2], a[3], a[4]));
    default:
        // SVE, SME, PAC, MTE and the rest are not in the profile.
        return -EINVAL;
    }
}

int64_t Process::sys_ioctl(int fd, uint64_t cmd, uint64_t arg) {
    Sys s{*this};
    const uint32_t c = uint32_t(cmd);
    if (c == FIOCLEX || c == FIONCLEX || c == TIOCNOTTY || c == TIOCSCTTY || c == TIOCEXCL ||
        c == TIOCNXCL)
        return hs(::ioctl(fd, c, arg));
    for (const TtyIoctl& t : kTty) {
        if (t.cmd != c) continue;
        uint8_t buf[64] = {};
        if (t.in && !s.in(arg, buf, t.in)) return -EFAULT;
        const long r = hs(::ioctl(fd, c, buf));
        if (r >= 0 && t.out && !s.out(arg, buf, t.out)) return -EFAULT;
        return r;
    }
    // _IOC-encoded commands whose argument is a plain structure.
    const uint32_t dir = _IOC_DIR(c), size = _IOC_SIZE(c);
    if (size && size <= 4096 && dir != _IOC_NONE) {
        std::vector<uint8_t> buf(size);
        if ((dir & _IOC_WRITE) && !s.in(arg, buf.data(), size)) return -EFAULT;
        const long r = hs(::ioctl(fd, c, buf.data()));
        if (r >= 0 && (dir & _IOC_READ) && !s.out(arg, buf.data(), size)) return -EFAULT;
        return r;
    }
    if (dir == _IOC_NONE && _IOC_TYPE(c) != 'T') return hs(::ioctl(fd, c, arg));
    return -ENOTTY;
}

int64_t Process::sys_futex(uint64_t a[6]) {
    Sys s{*this};
    const uint64_t uaddr = untag(a[0]);
    const int op = int(a[1]);
    const int cmd = op & FUTEX_CMD_MASK;
    if (uaddr & 3) return -EINVAL;
    auto* h = static_cast<uint32_t*>(mem.host_addr(uaddr));
    if (!h || !(mem.page_prot(uaddr) & PROT_READ)) return -EFAULT;
    struct timespec ts {};
    struct timespec* tsp = nullptr;
    uint32_t* h2 = nullptr;
    switch (cmd) {
    case FUTEX_WAIT:
    case FUTEX_WAIT_BITSET:
    case FUTEX_LOCK_PI:
    case FUTEX_LOCK_PI2:
    case FUTEX_WAIT_REQUEUE_PI:
        if (a[3]) {
            if (!s.in(a[3], &ts, sizeof ts)) return -EFAULT;
            tsp = &ts;
        }
        break;
    default:
        break;
    }
    switch (cmd) {
    case FUTEX_REQUEUE:
    case FUTEX_CMP_REQUEUE:
    case FUTEX_WAKE_OP:
    case FUTEX_CMP_REQUEUE_PI:
    case FUTEX_WAIT_REQUEUE_PI: {
        const uint64_t u2 = untag(a[4]);
        if (u2 & 3) return -EINVAL;
        h2 = static_cast<uint32_t*>(mem.host_addr(u2));
        if (!h2) return -EFAULT;
        break;
    }
    default:
        break;
    }
    const bool val2_is_count = cmd == FUTEX_REQUEUE || cmd == FUTEX_CMP_REQUEUE || cmd == FUTEX_WAKE_OP ||
                               cmd == FUTEX_CMP_REQUEUE_PI;
    return hs(::syscall(SYS_futex, h, op, uint32_t(a[2]),
                        val2_is_count ? reinterpret_cast<void*>(a[3]) : static_cast<void*>(tsp), h2,
                        uint32_t(a[5])));
}

// ---- dispatch ----------------------------------------------------------------------------------

int64_t Process::syscall(uint64_t nr) {
    uint64_t a[6];
    std::memcpy(a, st.x, sizeof a);
    Sys s{*this};
    const int fd = int(a[0]);
    int64_t r = -ENOSYS;
    PathMapper::Resolved pr, pr2;

    switch (nr) {
    // -- files and descriptors
    case SYS_openat:
        r = sys_openat(int(a[0]), a[1], int(a[2]), int(a[3]));
        break;
    case SYS_close:
        r = hs(::close(fd));
        break;
    case SYS_close_range:
        r = hs(::syscall(SYS_close_range, uint32_t(a[0]), uint32_t(a[1]), uint32_t(a[2])));
        break;
    case SYS_read: {
        std::vector<iovec> v;
        if ((r = s.iov(a[1], a[2], true, &v)) == 0) r = v.empty() ? hs(::read(fd, nullptr, 0)) : hs(::readv(fd, v.data(), int(v.size())));
        break;
    }
    case SYS_write: {
        std::vector<iovec> v;
        if ((r = s.iov(a[1], a[2], false, &v)) == 0) r = v.empty() ? hs(::write(fd, nullptr, 0)) : hs(::writev(fd, v.data(), int(v.size())));
        break;
    }
    case SYS_pread64: {
        std::vector<iovec> v;
        if ((r = s.iov(a[1], a[2], true, &v)) == 0) r = v.empty() ? hs(::pread(fd, nullptr, 0, off_t(a[3]))) : hs(::preadv(fd, v.data(), int(v.size()), off_t(a[3])));
        break;
    }
    case SYS_pwrite64: {
        std::vector<iovec> v;
        if ((r = s.iov(a[1], a[2], false, &v)) == 0) r = v.empty() ? hs(::pwrite(fd, nullptr, 0, off_t(a[3]))) : hs(::pwritev(fd, v.data(), int(v.size()), off_t(a[3])));
        break;
    }
    case SYS_readv:
    case SYS_writev:
    case SYS_preadv:
    case SYS_pwritev:
    case SYS_preadv2:
    case SYS_pwritev2: {
        const bool rd = nr == SYS_readv || nr == SYS_preadv || nr == SYS_preadv2;
        std::vector<iovec> v;
        if ((r = s.iovs(a[1], int(a[2]), rd, &v)) != 0) break;
        if (v.empty()) v.push_back({nullptr, 0});
        const int n = int(v.size());
        if (nr == SYS_readv) r = hs(::readv(fd, v.data(), n));
        else if (nr == SYS_writev) r = hs(::writev(fd, v.data(), n));
        else if (nr == SYS_preadv) r = hs(::preadv(fd, v.data(), n, off_t(a[3])));
        else if (nr == SYS_pwritev) r = hs(::pwritev(fd, v.data(), n, off_t(a[3])));
        else if (nr == SYS_preadv2) r = hs(::preadv2(fd, v.data(), n, off_t(a[3]), int(a[5])));
        else r = hs(::pwritev2(fd, v.data(), n, off_t(a[3]), int(a[5])));
        break;
    }
    case SYS_lseek:
        r = hs(::lseek(fd, off_t(a[1]), int(a[2])));
        break;
    case SYS_getdents64: {
        const size_t n = std::min<uint64_t>(a[2], 1u << 20);
        std::vector<uint8_t> b(n);
        r = hs(::syscall(SYS_getdents64, fd, b.data(), n));
        if (r > 0 && !s.out(a[1], b.data(), size_t(r))) r = -EFAULT;
        break;
    }
    case SYS_dup:
        r = hs(::dup(fd));
        break;
    case SYS_dup3:
        r = hs(::dup3(fd, int(a[1]), int(a[2])));
        break;
    case SYS_fcntl: {
        const int cmd = int(a[1]);
        if (cmd == F_GETLK || cmd == F_SETLK || cmd == F_SETLKW || cmd == F_OFD_GETLK ||
            cmd == F_OFD_SETLK || cmd == F_OFD_SETLKW) {
            struct flock fl {};
            static_assert(sizeof(struct flock) == 32);
            if (!s.in(a[2], &fl, sizeof fl)) { r = -EFAULT; break; }
            r = hs(::fcntl(fd, cmd, &fl));
            if (r >= 0 && !s.out(a[2], &fl, sizeof fl)) r = -EFAULT;
        } else if (cmd == F_GETOWN_EX || cmd == F_SETOWN_EX) {
            uint8_t b[8];
            if (!s.in(a[2], b, 8)) { r = -EFAULT; break; }
            r = hs(::fcntl(fd, cmd, b));
            if (r >= 0 && !s.out(a[2], b, 8)) r = -EFAULT;
        } else {
            r = hs(::fcntl(fd, cmd, a[2]));
        }
        break;
    }
    case SYS_ioctl:
        r = sys_ioctl(fd, a[1], a[2]);
        break;
    case SYS_pipe2: {
        int p[2];
        r = hs(::pipe2(p, int(a[1])));
        if (r == 0 && !s.out(a[0], p, sizeof p)) r = -EFAULT;
        break;
    }
    case SYS_fstat:
        r = s.out_call(a[1], sizeof(struct stat), [&](void* b) { return hs(::fstat(fd, static_cast<struct stat*>(b))); });
        break;
    case SYS_newfstatat: {
        const int flags = int(a[3]);
        std::string raw;
        if ((r = s.str(a[1], &raw)) != 0) break;
        if (raw.empty() && (flags & AT_EMPTY_PATH)) {
            r = s.out_call(a[2], sizeof(struct stat), [&](void* b) { return hs(::fstatat(fd, "", static_cast<struct stat*>(b), flags)); });
            break;
        }
        if ((r = paths.resolve(fd, raw, !(flags & AT_SYMLINK_NOFOLLOW), &pr)) != 0) break;
        int dummy;
        if (proc_file(pr.guest, &dummy) == ProcFile::Exe && !(flags & AT_SYMLINK_NOFOLLOW)) pr = {AT_FDCWD, exe_host, pr.guest};
        r = s.out_call(a[2], sizeof(struct stat), [&](void* b) { return hs(::fstatat(pr.dirfd, pr.host.c_str(), static_cast<struct stat*>(b), flags & ~AT_EMPTY_PATH)); });
        break;
    }
    case SYS_statx: {
        const int flags = int(a[2]);
        std::string raw;
        if ((r = s.str(a[1], &raw)) != 0) break;
        if (raw.empty() && (flags & AT_EMPTY_PATH)) {
            r = s.out_call(a[4], 256, [&](void* b) { return hs(::syscall(SYS_statx, fd, "", flags, uint32_t(a[3]), b)); });
            break;
        }
        if ((r = paths.resolve(fd, raw, !(flags & AT_SYMLINK_NOFOLLOW), &pr)) != 0) break;
        int dummy;
        if (proc_file(pr.guest, &dummy) == ProcFile::Exe && !(flags & AT_SYMLINK_NOFOLLOW)) pr = {AT_FDCWD, exe_host, pr.guest};
        r = s.out_call(a[4], 256, [&](void* b) { return hs(::syscall(SYS_statx, pr.dirfd, pr.host.c_str(), flags & ~AT_EMPTY_PATH, uint32_t(a[3]), b)); });
        break;
    }
    case SYS_faccessat:
    case SYS_faccessat2: {
        const int flags = nr == SYS_faccessat2 ? int(a[3]) : 0;
        if ((r = s.path(fd, a[1], !(flags & AT_SYMLINK_NOFOLLOW), &pr)) != 0) break;
        int dummy;
        if (proc_file(pr.guest, &dummy) == ProcFile::Exe) pr = {AT_FDCWD, exe_host, pr.guest};
        r = hs(::syscall(SYS_faccessat2, pr.dirfd, pr.host.c_str(), int(a[2]), flags));
        if (r == -ENOSYS && flags == 0) r = hs(::faccessat(pr.dirfd, pr.host.c_str(), int(a[2]), 0));
        break;
    }
    case SYS_readlinkat: {
        if ((r = s.path(fd, a[1], false, &pr)) != 0) break;
        bool handled = false;
        std::string target = proc_self_link(pr.guest, &handled);
        if (!handled) {
            std::string b(PATH_MAX, '\0');
            r = hs(::readlinkat(pr.dirfd, pr.host.c_str(), b.data(), b.size()));
            if (r < 0) break;
            target = b.substr(0, size_t(r));
        }
        if (int64_t(a[3]) <= 0) { r = -EINVAL; break; }
        const size_t n = std::min<size_t>(target.size(), a[3]);
        r = s.out(a[2], target.data(), n) ? int64_t(n) : -EFAULT;
        break;
    }
    case SYS_getcwd: {
        const std::string c = paths.getcwd();
        if (a[1] < c.size() + 1) { r = -ERANGE; break; }
        r = s.out(a[0], c.c_str(), c.size() + 1) ? int64_t(c.size() + 1) : -EFAULT;
        break;
    }
    case SYS_chdir: {
        std::string raw;
        if ((r = s.str(a[0], &raw)) == 0) r = paths.chdir(raw);
        break;
    }
    case SYS_fchdir:
        r = paths.fchdir(fd);
        break;
    case SYS_chroot:
        r = -EPERM;
        break;
    case SYS_mkdirat:
        if ((r = s.path(fd, a[1], false, &pr)) == 0) r = hs(::mkdirat(pr.dirfd, pr.host.c_str(), mode_t(a[2])));
        break;
    case SYS_mknodat:
        if ((r = s.path(fd, a[1], false, &pr)) == 0) r = hs(::mknodat(pr.dirfd, pr.host.c_str(), mode_t(a[2]), dev_t(a[3])));
        break;
    case SYS_unlinkat:
        if ((r = s.path(fd, a[1], false, &pr)) == 0) r = hs(::unlinkat(pr.dirfd, pr.host.c_str(), int(a[2])));
        break;
    case SYS_symlinkat: {
        std::string target;
        if ((r = s.str(a[0], &target)) != 0) break;
        if ((r = s.path(int(a[1]), a[2], false, &pr)) == 0) r = hs(::symlinkat(target.c_str(), pr.dirfd, pr.host.c_str()));
        break;
    }
    case SYS_linkat:
        if ((r = s.path(fd, a[1], (a[4] & AT_SYMLINK_FOLLOW) != 0, &pr)) != 0) break;
        if ((r = s.path(int(a[2]), a[3], false, &pr2)) != 0) break;
        r = hs(::linkat(pr.dirfd, pr.host.c_str(), pr2.dirfd, pr2.host.c_str(), int(a[4]) & ~AT_SYMLINK_FOLLOW));
        break;
    case SYS_renameat:
    case SYS_renameat2:
        if ((r = s.path(fd, a[1], false, &pr)) != 0) break;
        if ((r = s.path(int(a[2]), a[3], false, &pr2)) != 0) break;
        r = hs(::syscall(SYS_renameat2, pr.dirfd, pr.host.c_str(), pr2.dirfd, pr2.host.c_str(),
                         nr == SYS_renameat2 ? uint32_t(a[4]) : 0u));
        break;
    case SYS_fchmodat:
        if ((r = s.path(fd, a[1], true, &pr)) == 0) r = hs(::fchmodat(pr.dirfd, pr.host.c_str(), mode_t(a[2]), 0));
        break;
    case SYS_fchownat:
        if ((r = s.path(fd, a[1], !(a[4] & AT_SYMLINK_NOFOLLOW), &pr)) == 0)
            r = hs(::fchownat(pr.dirfd, pr.host.c_str(), uid_t(a[2]), gid_t(a[3]), int(a[4]) & ~AT_EMPTY_PATH));
        break;
    case SYS_utimensat: {
        struct timespec t[2];
        const bool have = a[2] != 0;
        if (have && !s.in(a[2], t, sizeof t)) { r = -EFAULT; break; }
        if (!a[1]) {
            r = hs(::syscall(SYS_utimensat, fd, nullptr, have ? t : nullptr, int(a[3])));
            break;
        }
        if ((r = s.path(fd, a[1], !(a[3] & AT_SYMLINK_NOFOLLOW), &pr)) == 0)
            r = hs(::utimensat(pr.dirfd, pr.host.c_str(), have ? t : nullptr, int(a[3])));
        break;
    }
    case SYS_truncate:
        if ((r = s.path(AT_FDCWD, a[0], true, &pr)) == 0) r = hs(::truncate(pr.host.c_str(), off_t(a[1])));
        break;
    case SYS_statfs:
        if ((r = s.path(AT_FDCWD, a[0], true, &pr)) == 0)
            r = s.out_call(a[1], 120, [&](void* b) { return hs(::syscall(SYS_statfs, pr.host.c_str(), b)); });
        break;
    case SYS_fstatfs:
        r = s.out_call(a[1], 120, [&](void* b) { return hs(::syscall(SYS_fstatfs, fd, b)); });
        break;
    case SYS_getxattr:
    case SYS_lgetxattr: {
        std::string name;
        if ((r = s.path(AT_FDCWD, a[0], nr == SYS_getxattr, &pr)) != 0) break;
        if ((r = s.str(a[1], &name, 256)) != 0) break;
        const size_t n = std::min<uint64_t>(a[3], 65536);
        r = s.out_call(a[2], n, [&](void* b) { return hs(::syscall(nr, pr.host.c_str(), name.c_str(), b, n)); });
        break;
    }
    case SYS_fgetxattr: {
        std::string name;
        if ((r = s.str(a[1], &name, 256)) != 0) break;
        const size_t n = std::min<uint64_t>(a[3], 65536);
        r = s.out_call(a[2], n, [&](void* b) { return hs(::syscall(nr, fd, name.c_str(), b, n)); });
        break;
    }
    case SYS_listxattr:
    case SYS_llistxattr: {
        if ((r = s.path(AT_FDCWD, a[0], nr == SYS_listxattr, &pr)) != 0) break;
        const size_t n = std::min<uint64_t>(a[2], 65536);
        r = s.out_call(a[1], n, [&](void* b) { return hs(::syscall(nr, pr.host.c_str(), b, n)); });
        break;
    }
    case SYS_flistxattr: {
        const size_t n = std::min<uint64_t>(a[2], 65536);
        r = s.out_call(a[1], n, [&](void* b) { return hs(::syscall(nr, fd, b, n)); });
        break;
    }
    case SYS_ftruncate:
        r = hs(::ftruncate(fd, off_t(a[1])));
        break;
    case SYS_fallocate:
        r = hs(::fallocate(fd, int(a[1]), off_t(a[2]), off_t(a[3])));
        break;
    case SYS_fsync:
        r = hs(::fsync(fd));
        break;
    case SYS_fdatasync:
        r = hs(::fdatasync(fd));
        break;
    case SYS_sync:
        ::sync();
        r = 0;
        break;
    case SYS_syncfs:
        r = hs(::syncfs(fd));
        break;
    case SYS_fadvise64:
        r = -::posix_fadvise(fd, off_t(a[1]), off_t(a[2]), int(a[3]));
        break;
    case SYS_flock:
        r = hs(::syscall(SYS_flock, fd, int(a[1])));
        break;
    case SYS_fchmod:
        r = hs(::fchmod(fd, mode_t(a[1])));
        break;
    case SYS_fchown:
        r = hs(::fchown(fd, uid_t(a[1]), gid_t(a[2])));
        break;
    case SYS_umask:
        r = ::umask(mode_t(a[0]));
        break;
    case SYS_sendfile: {
        off_t off = 0;
        if (a[2] && !s.in(a[2], &off, 8)) { r = -EFAULT; break; }
        r = hs(::sendfile(fd, int(a[1]), a[2] ? &off : nullptr, a[3]));
        if (a[2] && r >= 0 && !s.out(a[2], &off, 8)) r = -EFAULT;
        break;
    }
    case SYS_copy_file_range: {
        loff_t o1 = 0, o2 = 0;
        if ((a[1] && !s.in(a[1], &o1, 8)) || (a[3] && !s.in(a[3], &o2, 8))) { r = -EFAULT; break; }
        r = hs(::syscall(SYS_copy_file_range, fd, a[1] ? &o1 : nullptr, int(a[2]), a[3] ? &o2 : nullptr, a[4], uint32_t(a[5])));
        if (r >= 0 && ((a[1] && !s.out(a[1], &o1, 8)) || (a[3] && !s.out(a[3], &o2, 8)))) r = -EFAULT;
        break;
    }
    case SYS_splice: {
        loff_t o1 = 0, o2 = 0;
        if ((a[1] && !s.in(a[1], &o1, 8)) || (a[3] && !s.in(a[3], &o2, 8))) { r = -EFAULT; break; }
        r = hs(::syscall(SYS_splice, fd, a[1] ? &o1 : nullptr, int(a[2]), a[3] ? &o2 : nullptr, a[4], uint32_t(a[5])));
        if (r >= 0 && ((a[1] && !s.out(a[1], &o1, 8)) || (a[3] && !s.out(a[3], &o2, 8)))) r = -EFAULT;
        break;
    }
    case SYS_memfd_create: {
        std::string name;
        if ((r = s.str(a[0], &name, 256)) == 0) r = hs(::syscall(SYS_memfd_create, name.c_str(), uint32_t(a[1])));
        break;
    }
    case SYS_eventfd2:
        r = hs(::syscall(SYS_eventfd2, uint32_t(a[0]), int(a[1])));
        break;
    case SYS_epoll_create1:
        r = hs(::syscall(SYS_epoll_create1, int(a[0])));
        break;
    case SYS_epoll_ctl: {
        uint8_t ev[16] = {};
        if (a[3] && !s.in(a[3], ev, sizeof ev)) { r = -EFAULT; break; }
        r = hs(::syscall(SYS_epoll_ctl, fd, int(a[1]), int(a[2]), a[3] ? ev : nullptr));
        break;
    }
    case SYS_epoll_pwait: {
        const int maxev = int(a[2]);
        if (maxev <= 0 || maxev > 4096) { r = -EINVAL; break; }
        uint64_t mask = 0;
        if (a[4] && !s.in(a[4], &mask, 8)) { r = -EFAULT; break; }
        std::vector<uint8_t> ev(size_t(maxev) * 16);
        r = hs(::syscall(SYS_epoll_pwait, fd, ev.data(), maxev, int(a[3]), a[4] ? &mask : nullptr, 8));
        if (r > 0 && !s.out(a[1], ev.data(), size_t(r) * 16)) r = -EFAULT;
        break;
    }
    case SYS_ppoll: {
        const uint64_t n = a[1];
        if (n > 65536) { r = -EINVAL; break; }
        std::vector<uint8_t> fds(n * 8);
        if (!s.in(a[0], fds.data(), fds.size())) { r = -EFAULT; break; }
        struct timespec ts {};
        if (a[2] && !s.in(a[2], &ts, sizeof ts)) { r = -EFAULT; break; }
        uint64_t mask = 0;
        if (a[3] && !s.in(a[3], &mask, 8)) { r = -EFAULT; break; }
        r = hs(::syscall(SYS_ppoll, fds.data(), n, a[2] ? &ts : nullptr, a[3] ? &mask : nullptr, 8));
        if (r >= 0 && !s.out(a[0], fds.data(), fds.size())) r = -EFAULT;
        if (a[2]) s.out(a[2], &ts, sizeof ts);
        break;
    }
    case SYS_pselect6: {
        const int n = int(a[0]);
        if (n < 0 || n > 1024) { r = -EINVAL; break; }
        const size_t bytes = size_t((n + 63) / 64) * 8;
        uint8_t sets[3][128] = {};
        for (int i = 0; i < 3; ++i)
            if (a[1 + i] && !s.in(a[1 + i], sets[i], bytes)) { r = -EFAULT; goto done; }
        {
            struct timespec ts {};
            if (a[4] && !s.in(a[4], &ts, sizeof ts)) { r = -EFAULT; break; }
            uint64_t sm[2] = {0, 0};
            uint64_t mask = 0;
            struct { void* p; size_t n; } smh{nullptr, 8};
            if (a[5]) {
                if (!s.in(a[5], sm, sizeof sm)) { r = -EFAULT; break; }
                if (sm[0]) {
                    if (!s.in(sm[0], &mask, 8)) { r = -EFAULT; break; }
                    smh.p = &mask;
                }
            }
            r = hs(::syscall(SYS_pselect6, n, a[1] ? sets[0] : nullptr, a[2] ? sets[1] : nullptr,
                             a[3] ? sets[2] : nullptr, a[4] ? &ts : nullptr, a[5] ? &smh : nullptr));
            if (r >= 0)
                for (int i = 0; i < 3; ++i)
                    if (a[1 + i]) s.out(a[1 + i], sets[i], bytes);
            if (a[4]) s.out(a[4], &ts, sizeof ts);
        }
        break;
    }

    // -- memory
    case SYS_mmap:
        r = sys_mmap(untag(a[0]), a[1], int(a[2]), int(a[3]), int(a[4]), a[5]);
        break;
    case SYS_munmap:
        r = mem.munmap(untag(a[0]), a[1]);
        break;
    case SYS_mprotect:
        r = mem.mprotect(untag(a[0]), a[1], int(a[2]));
        break;
    case SYS_mremap:
        r = mem.mremap(untag(a[0]), a[1], a[2], int(a[3]), untag(a[4]));
        break;
    case SYS_madvise:
        r = mem.madvise(untag(a[0]), a[1], int(a[2]));
        break;
    case SYS_msync:
        r = mem.msync(untag(a[0]), a[1], int(a[2]));
        break;
    case SYS_mincore: {
        std::vector<uint8_t> v;
        r = mem.mincore(untag(a[0]), a[1], &v);
        if (r == 0 && !s.out(a[2], v.data(), v.size())) r = -EFAULT;
        break;
    }
    case SYS_brk:
        r = mem.brk(untag(a[0]));
        break;
    case SYS_mlock:
    case SYS_munlock:
    case SYS_mlock2:
    case SYS_mlockall:
    case SYS_munlockall:
        r = 0;
        break;

    // -- process and thread
    case SYS_exit:
    case SYS_exit_group:
        exit_group(int(a[0]));
    case SYS_set_tid_address:
        clear_child_tid = a[0];
        r = ::gettid();
        break;
    case SYS_set_robust_list:
        if (a[1] != 24) { r = -EINVAL; break; }
        robust_list = a[0];
        robust_len = a[1];
        r = 0;
        break;
    case SYS_get_robust_list: {
        if (a[0] && int(a[0]) != ::getpid()) { r = -EPERM; break; }
        const uint64_t len = robust_len;
        r = s.out(a[1], &robust_list, 8) && s.out(a[2], &len, 8) ? 0 : -EFAULT;
        break;
    }
    case SYS_rseq:
    case SYS_clone3:
    case SYS_io_uring_setup:
        r = -ENOSYS;
        break;
    case SYS_clone:
        r = sys_clone(a[0], a[1], a[2], a[3], a[4]);
        break;
    case SYS_execve:
        r = sys_execve(AT_FDCWD, a[0], a[1], a[2], 0);
        break;
    case SYS_execveat:
        r = sys_execve(int(a[0]), a[1], a[2], a[3], int(a[4]));
        break;
    case SYS_wait4: {
        int status = 0;
        std::vector<uint8_t> ru(sizeof(struct rusage));
        r = hs(::syscall(SYS_wait4, int(a[0]), a[1] ? &status : nullptr, int(a[2]), a[3] ? ru.data() : nullptr));
        if (r > 0 && a[1] && !s.out(a[1], &status, 4)) r = -EFAULT;
        if (r > 0 && a[3] && !s.out(a[3], ru.data(), ru.size())) r = -EFAULT;
        break;
    }
    case SYS_waitid: {
        siginfo_t si{};
        std::vector<uint8_t> ru(sizeof(struct rusage));
        r = hs(::syscall(SYS_waitid, int(a[0]), int(a[1]), a[2] ? &si : nullptr, int(a[3]), a[4] ? ru.data() : nullptr));
        if (r >= 0 && a[2] && !s.out(a[2], &si, sizeof si)) r = -EFAULT;
        if (r >= 0 && a[4] && !s.out(a[4], ru.data(), ru.size())) r = -EFAULT;
        break;
    }
    case SYS_getpid: r = ::getpid(); break;
    case SYS_getppid: r = ::getppid(); break;
    case SYS_gettid: r = ::gettid(); break;
    case SYS_getuid: r = ::getuid(); break;
    case SYS_geteuid: r = ::geteuid(); break;
    case SYS_getgid: r = ::getgid(); break;
    case SYS_getegid: r = ::getegid(); break;
    case SYS_getpgid: r = hs(::getpgid(int(a[0]))); break;
    case SYS_getsid: r = hs(::getsid(int(a[0]))); break;
    case SYS_setpgid: r = hs(::setpgid(int(a[0]), int(a[1]))); break;
    case SYS_setsid: r = hs(::setsid()); break;
    case SYS_setuid:
    case SYS_setgid:
    case SYS_setreuid:
    case SYS_setregid:
    case SYS_setresuid:
    case SYS_setresgid:
    case SYS_setfsuid:
    case SYS_setfsgid:
        r = hs(::syscall(nr, a[0], a[1], a[2]));
        break;
    case SYS_getresuid:
    case SYS_getresgid: {
        uint32_t ids[3];
        r = hs(::syscall(nr, &ids[0], &ids[1], &ids[2]));
        for (int i = 0; r == 0 && i < 3; ++i)
            if (!s.out(a[i], &ids[i], 4)) r = -EFAULT;
        break;
    }
    case SYS_getgroups: {
        const int n = int(a[0]);
        if (n < 0 || n > 65536) { r = -EINVAL; break; }
        std::vector<uint32_t> g(size_t(n) + 1);
        r = hs(::syscall(SYS_getgroups, n, g.data()));
        if (r > 0 && n && !s.out(a[1], g.data(), size_t(r) * 4)) r = -EFAULT;
        break;
    }
    case SYS_setgroups:
        r = -EPERM;
        break;
    case SYS_capget: {
        uint32_t hdr[2];
        if (!s.in(a[0], hdr, 8)) { r = -EFAULT; break; }
        uint32_t data[6] = {};
        r = hs(::syscall(SYS_capget, hdr, a[1] ? data : nullptr));
        s.out(a[0], hdr, 8);
        if (r == 0 && a[1] && !s.out(a[1], data, sizeof data)) r = -EFAULT;
        break;
    }
    case SYS_prctl:
        r = sys_prctl(a);
        break;
    case SYS_personality:
        r = a[0] == 0xffffffffu || a[0] == 0 ? 0 : -EINVAL;
        break;
    case SYS_getrlimit:
        r = s.out_call(a[1], 16, [&](void* b) { return hs(::syscall(SYS_prlimit64, 0, int(a[0]), nullptr, b)); });
        break;
    case SYS_setrlimit: {
        uint8_t b[16];
        r = s.in(a[1], b, 16) ? hs(::syscall(SYS_prlimit64, 0, int(a[0]), b, nullptr)) : -EFAULT;
        break;
    }
    case SYS_prlimit64: {
        uint8_t nb[16], ob[16];
        if (a[2] && !s.in(a[2], nb, 16)) { r = -EFAULT; break; }
        r = hs(::syscall(SYS_prlimit64, int(a[0]), int(a[1]), a[2] ? nb : nullptr, a[3] ? ob : nullptr));
        if (r == 0 && a[3] && !s.out(a[3], ob, 16)) r = -EFAULT;
        break;
    }
    case SYS_getrusage:
        r = s.out_call(a[1], sizeof(struct rusage), [&](void* b) { return hs(::syscall(SYS_getrusage, int(a[0]), b)); });
        break;
    case SYS_times:
        r = s.out_call(a[0], sizeof(struct tms), [&](void* b) { return hs(::syscall(SYS_times, b)); });
        break;
    case SYS_getpriority:
        r = hs(::syscall(SYS_getpriority, int(a[0]), int(a[1])));
        break;
    case SYS_setpriority:
        r = hs(::syscall(SYS_setpriority, int(a[0]), int(a[1]), int(a[2])));
        break;
    case SYS_sched_yield:
        r = hs(::sched_yield());
        break;
    case SYS_sched_getaffinity: {
        const size_t n = std::min<uint64_t>(a[1], 4096);
        std::vector<uint8_t> b(n);
        r = hs(::syscall(SYS_sched_getaffinity, int(a[0]), n, b.data()));
        if (r > 0 && !s.out(a[2], b.data(), size_t(r))) r = -EFAULT;
        break;
    }
    case SYS_sched_setaffinity: {
        const size_t n = std::min<uint64_t>(a[1], 4096);
        std::vector<uint8_t> b(n);
        r = s.in(a[2], b.data(), n) ? hs(::syscall(SYS_sched_setaffinity, int(a[0]), n, b.data())) : -EFAULT;
        break;
    }
    case SYS_sched_getscheduler:
        r = hs(::syscall(SYS_sched_getscheduler, int(a[0])));
        break;
    case SYS_sched_getparam:
        r = s.out_call(a[1], 4, [&](void* b) { return hs(::syscall(SYS_sched_getparam, int(a[0]), b)); });
        break;
    case SYS_sched_setscheduler:
    case SYS_sched_setparam: {
        uint32_t prm = 0;
        const uint64_t g = nr == SYS_sched_setparam ? a[1] : a[2];
        if (!s.in(g, &prm, 4)) { r = -EFAULT; break; }
        r = nr == SYS_sched_setparam ? hs(::syscall(nr, int(a[0]), &prm)) : hs(::syscall(nr, int(a[0]), int(a[1]), &prm));
        break;
    }
    case SYS_sched_get_priority_max:
    case SYS_sched_get_priority_min:
        r = hs(::syscall(nr, int(a[0])));
        break;
    case SYS_getcpu: {
        uint32_t cpu_ = 0, node = 0;
        r = hs(::syscall(SYS_getcpu, &cpu_, &node, nullptr));
        if (r == 0 && a[0] && !s.out(a[0], &cpu_, 4)) r = -EFAULT;
        if (r == 0 && a[1] && !s.out(a[1], &node, 4)) r = -EFAULT;
        break;
    }
    case SYS_membarrier:
        r = hs(::syscall(SYS_membarrier, int(a[0]), uint32_t(a[1]), int(a[2])));
        break;
    case SYS_futex:
        r = sys_futex(a);
        break;

    // -- signals
    case SYS_rt_sigaction:
        r = sys_rt_sigaction(int(a[0]), a[1], a[2], a[3]);
        break;
    case SYS_rt_sigprocmask:
        r = sys_rt_sigprocmask(int(a[0]), a[1], a[2], a[3]);
        break;
    case SYS_rt_sigpending:
        r = sys_rt_sigpending(a[0], a[1]);
        break;
    case SYS_rt_sigsuspend:
        r = sys_rt_sigsuspend(a[0], a[1]);
        break;
    case SYS_sigaltstack:
        r = sys_sigaltstack(a[0], a[1]);
        break;
    case SYS_rt_sigreturn:
        r = sys_rt_sigreturn();
        break;
    case SYS_kill:
        r = hs(::kill(int(a[0]), int(a[1])));
        break;
    case SYS_tkill:
        r = hs(::syscall(SYS_tkill, int(a[0]), int(a[1])));
        break;
    case SYS_tgkill:
        r = hs(::syscall(SYS_tgkill, int(a[0]), int(a[1]), int(a[2])));
        break;
    case SYS_rt_sigtimedwait: {
        uint64_t set = 0;
        if (!s.in(a[0], &set, 8)) { r = -EFAULT; break; }
        struct timespec ts {};
        if (a[2] && !s.in(a[2], &ts, sizeof ts)) { r = -EFAULT; break; }
        siginfo_t si{};
        r = hs(::syscall(SYS_rt_sigtimedwait, &set, &si, a[2] ? &ts : nullptr, 8));
        if (r > 0 && a[1] && !s.out(a[1], &si, sizeof si)) r = -EFAULT;
        break;
    }
    case SYS_setitimer: {
        uint8_t nv[32], ov[32];
        if (a[1] && !s.in(a[1], nv, 32)) { r = -EFAULT; break; }
        r = hs(::syscall(SYS_setitimer, int(a[0]), a[1] ? nv : nullptr, ov));
        if (r == 0 && a[2] && !s.out(a[2], ov, 32)) r = -EFAULT;
        break;
    }
    case SYS_getitimer:
        r = s.out_call(a[1], 32, [&](void* b) { return hs(::syscall(SYS_getitimer, int(a[0]), b)); });
        break;

    // -- time and system information
    case SYS_clock_gettime:
        r = s.out_call(a[1], sizeof(struct timespec), [&](void* b) { return hs(::syscall(SYS_clock_gettime, int(a[0]), b)); });
        break;
    case SYS_clock_getres:
        r = s.out_call(a[1], sizeof(struct timespec), [&](void* b) { return hs(::syscall(SYS_clock_getres, int(a[0]), b)); });
        break;
    case SYS_gettimeofday: {
        struct timeval tv {};
        struct timezone tz {};
        r = hs(::syscall(SYS_gettimeofday, a[0] ? &tv : nullptr, a[1] ? &tz : nullptr));
        if (r == 0 && a[0] && !s.out(a[0], &tv, sizeof tv)) r = -EFAULT;
        if (r == 0 && a[1] && !s.out(a[1], &tz, sizeof tz)) r = -EFAULT;
        break;
    }
    case SYS_nanosleep: {
        struct timespec req {}, rem {};
        if (!s.in(a[0], &req, sizeof req)) { r = -EFAULT; break; }
        r = hs(::syscall(SYS_nanosleep, &req, &rem));
        if (r == -EINTR && a[1]) s.out(a[1], &rem, sizeof rem);
        break;
    }
    case SYS_clock_nanosleep: {
        struct timespec req {}, rem {};
        if (!s.in(a[2], &req, sizeof req)) { r = -EFAULT; break; }
        r = hs(::syscall(SYS_clock_nanosleep, int(a[0]), int(a[1]), &req, &rem));
        if (r == -EINTR && a[3]) s.out(a[3], &rem, sizeof rem);
        break;
    }
    case SYS_uname:
        r = s.out_call(a[0], sizeof(struct utsname), [&](void* b) { return hs(::syscall(SYS_uname, b)); });
        break;
    case SYS_sysinfo:
        r = s.out_call(a[0], sizeof(struct sysinfo), [&](void* b) { return hs(::syscall(SYS_sysinfo, b)); });
        break;
    case SYS_getrandom: {
        std::vector<iovec> v;
        if ((r = s.iov(a[0], a[1], true, &v)) != 0) break;
        int64_t total = 0;
        for (const iovec& x : v) {
            const long got = hs(::getrandom(x.iov_base, x.iov_len, uint32_t(a[2])));
            if (got < 0) {
                if (!total) total = got;
                break;
            }
            total += got;
            if (size_t(got) < x.iov_len) break;
        }
        r = total;
        break;
    }
    case SYS_syslog:
        r = -EPERM;
        break;
    case SYS_rt_sigqueueinfo:
    case SYS_rt_tgsigqueueinfo: {
        siginfo_t si;
        const uint64_t g = nr == SYS_rt_sigqueueinfo ? a[2] : a[3];
        if (!s.in(g, &si, sizeof si)) { r = -EFAULT; break; }
        r = nr == SYS_rt_sigqueueinfo ? hs(::syscall(nr, int(a[0]), int(a[1]), &si))
                                      : hs(::syscall(nr, int(a[0]), int(a[1]), int(a[2]), &si));
        break;
    }

    // -- sockets (descriptors are the host's; AF_UNIX paths go through the root)
    case SYS_socket:
        r = hs(::syscall(SYS_socket, int(a[0]), int(a[1]), int(a[2])));
        break;
    case SYS_socketpair: {
        int sv[2];
        r = hs(::syscall(SYS_socketpair, int(a[0]), int(a[1]), int(a[2]), sv));
        if (r == 0 && !s.out(a[3], sv, sizeof sv)) r = -EFAULT;
        break;
    }
    case SYS_bind:
    case SYS_connect: {
        sockaddr_storage sa{};
        const size_t len = std::min<uint64_t>(a[2], sizeof sa);
        if (!s.in(a[1], &sa, len)) { r = -EFAULT; break; }
        socklen_t hlen = socklen_t(len);
        if ((r = map_unix_addr(&sa, &hlen, nr == SYS_connect)) != 0) break;
        r = hs(::syscall(nr, fd, &sa, hlen));
        break;
    }
    case SYS_listen:
        r = hs(::syscall(SYS_listen, fd, int(a[1])));
        break;
    case SYS_shutdown:
        r = hs(::syscall(SYS_shutdown, fd, int(a[1])));
        break;
    case SYS_accept:
    case SYS_accept4:
    case SYS_getsockname:
    case SYS_getpeername: {
        sockaddr_storage sa{};
        socklen_t len = 0;
        if (a[1] && !s.in(a[2], &len, 4)) { r = -EFAULT; break; }
        socklen_t hlen = sizeof sa;
        void* sp = a[1] ? &sa : nullptr;
        socklen_t* lp = a[1] ? &hlen : nullptr;
        if (nr == SYS_accept4) r = hs(::syscall(nr, fd, sp, lp, int(a[3])));
        else r = hs(::syscall(nr, fd, sp, lp));
        if (r >= 0 && a[1]) {
            if (!s.out(a[1], &sa, std::min<socklen_t>(len, hlen)) || !s.out(a[2], &hlen, 4)) r = -EFAULT;
        }
        break;
    }
    case SYS_sendto: {
        std::vector<iovec> v;
        if ((r = s.iov(a[1], a[2], false, &v)) != 0) break;
        sockaddr_storage sa{};
        socklen_t hlen = socklen_t(std::min<uint64_t>(a[5], sizeof sa));
        if (a[4]) {
            if (!s.in(a[4], &sa, hlen)) { r = -EFAULT; break; }
            if ((r = map_unix_addr(&sa, &hlen, true)) != 0) break;
        }
        msghdr m{};
        m.msg_name = a[4] ? &sa : nullptr;
        m.msg_namelen = a[4] ? hlen : 0;
        m.msg_iov = v.data();
        m.msg_iovlen = v.size();
        r = hs(::sendmsg(fd, &m, int(a[3])));
        break;
    }
    case SYS_recvfrom: {
        std::vector<iovec> v;
        if ((r = s.iov(a[1], a[2], true, &v)) != 0) break;
        sockaddr_storage sa{};
        socklen_t len = 0;
        if (a[4] && !s.in(a[5], &len, 4)) { r = -EFAULT; break; }
        msghdr m{};
        m.msg_name = a[4] ? &sa : nullptr;
        m.msg_namelen = a[4] ? socklen_t(sizeof sa) : 0;
        m.msg_iov = v.data();
        m.msg_iovlen = v.size();
        r = hs(::recvmsg(fd, &m, int(a[3])));
        if (r >= 0 && a[4]) {
            if (!s.out(a[4], &sa, std::min<socklen_t>(len, m.msg_namelen)) || !s.out(a[5], &m.msg_namelen, 4))
                r = -EFAULT;
        }
        break;
    }
    case SYS_sendmsg:
    case SYS_recvmsg:
        r = sys_msg(nr == SYS_sendmsg, fd, a[1], int(a[2]));
        break;
    case SYS_setsockopt: {
        const size_t n = std::min<uint64_t>(a[4], 4096);
        std::vector<uint8_t> b(n);
        if (!s.in(a[3], b.data(), n)) { r = -EFAULT; break; }
        r = hs(::syscall(SYS_setsockopt, fd, int(a[1]), int(a[2]), a[3] ? b.data() : nullptr, socklen_t(n)));
        break;
    }
    case SYS_getsockopt: {
        socklen_t len = 0;
        if (!s.in(a[4], &len, 4)) { r = -EFAULT; break; }
        std::vector<uint8_t> b(std::min<socklen_t>(len, 4096));
        socklen_t hl = socklen_t(b.size());
        r = hs(::syscall(SYS_getsockopt, fd, int(a[1]), int(a[2]), b.data(), &hl));
        if (r == 0 && (!s.out(a[3], b.data(), std::min<socklen_t>(hl, len)) || !s.out(a[4], &hl, 4))) r = -EFAULT;
        break;
    }

    default:
        r = -ENOSYS;
        break;
    }
done:
    if (opt.strace) trace_syscall(nr, a, r);
    return r;
}

void Process::trace_syscall(uint64_t nr, const uint64_t a[6], int64_t r) {
    const char* name = syscall_name(nr);
    char buf[64];
    if (!name) {
        std::snprintf(buf, sizeof buf, "syscall_%" PRIu64, nr);
        name = buf;
    }
    // The path argument, when the call has one.
    int pa = -1;
    switch (nr) {
    case SYS_openat: case SYS_newfstatat: case SYS_statx: case SYS_faccessat: case SYS_faccessat2:
    case SYS_readlinkat: case SYS_mkdirat: case SYS_unlinkat: case SYS_mknodat: case SYS_fchmodat:
    case SYS_fchownat: case SYS_utimensat: case SYS_execveat: case SYS_renameat: case SYS_renameat2:
    case SYS_linkat:
        pa = 1;
        break;
    case SYS_execve: case SYS_chdir: case SYS_truncate: case SYS_statfs: case SYS_getxattr:
    case SYS_lgetxattr: case SYS_listxattr: case SYS_llistxattr:
        pa = 0;
        break;
    default:
        break;
    }
    std::string path;
    if (pa >= 0 && a[pa] && mem.read_string(untag(a[pa]), &path, 512) == 0) path = " \"" + path + "\"";
    std::fprintf(stderr, "[van-user %d] %s(0x%" PRIx64 ", 0x%" PRIx64 ", 0x%" PRIx64 ", 0x%" PRIx64
                         ", 0x%" PRIx64 ", 0x%" PRIx64 ")%s = %" PRId64 "%s%s\n",
                 ::getpid(), name, a[0], a[1], a[2], a[3], a[4], a[5], path.c_str(), r,
                 r < 0 && r > -4096 ? " " : "",
                 r < 0 && r > -4096 ? strerrorname_np(int(-r)) ? strerrorname_np(int(-r)) : "" : "");
}

namespace {

const char* syscall_name(uint64_t nr) {
    switch (nr) {
#define N(x) case SYS_##x: return #x;
    N(openat) N(close) N(close_range) N(read) N(write) N(pread64) N(pwrite64) N(readv) N(writev)
    N(preadv) N(pwritev) N(preadv2) N(pwritev2) N(lseek) N(getdents64) N(dup) N(dup3) N(fcntl)
    N(ioctl) N(pipe2) N(fstat) N(newfstatat) N(statx) N(faccessat) N(faccessat2) N(readlinkat)
    N(getcwd) N(chdir) N(fchdir) N(chroot) N(mkdirat) N(mknodat) N(unlinkat) N(symlinkat) N(linkat)
    N(renameat) N(renameat2) N(fchmodat) N(fchownat) N(utimensat) N(truncate) N(statfs) N(fstatfs)
    N(getxattr) N(lgetxattr) N(fgetxattr) N(listxattr) N(llistxattr) N(flistxattr) N(ftruncate)
    N(fallocate) N(fsync) N(fdatasync) N(sync) N(syncfs) N(fadvise64) N(flock) N(fchmod) N(fchown)
    N(umask) N(sendfile) N(copy_file_range) N(splice) N(memfd_create) N(eventfd2) N(epoll_create1)
    N(epoll_ctl) N(epoll_pwait) N(ppoll) N(pselect6) N(mmap) N(munmap) N(mprotect) N(mremap)
    N(madvise) N(msync) N(mincore) N(brk) N(mlock) N(munlock) N(mlock2) N(mlockall) N(munlockall)
    N(exit) N(exit_group) N(set_tid_address) N(set_robust_list) N(get_robust_list) N(rseq) N(clone3)
    N(clone) N(execve) N(execveat) N(wait4) N(waitid) N(getpid) N(getppid) N(gettid) N(getuid)
    N(geteuid) N(getgid) N(getegid) N(getpgid) N(getsid) N(setpgid) N(setsid) N(setuid) N(setgid)
    N(getresuid) N(getresgid) N(getgroups) N(setgroups) N(capget) N(prctl) N(personality)
    N(getrlimit) N(setrlimit) N(prlimit64) N(getrusage) N(times) N(getpriority) N(setpriority)
    N(sched_yield) N(sched_getaffinity) N(sched_setaffinity) N(sched_getscheduler) N(sched_getparam)
    N(getcpu) N(membarrier) N(futex) N(rt_sigaction) N(rt_sigprocmask) N(rt_sigpending)
    N(rt_sigsuspend) N(sigaltstack) N(rt_sigreturn) N(kill) N(tkill) N(tgkill) N(rt_sigtimedwait)
    N(setitimer) N(getitimer) N(clock_gettime) N(clock_getres) N(gettimeofday) N(nanosleep)
    N(clock_nanosleep) N(uname) N(sysinfo) N(getrandom) N(syslog) N(socket) N(connect) N(bind)
    N(io_uring_setup) N(openat2) N(rt_sigqueueinfo) N(rt_tgsigqueueinfo) N(socketpair)
    N(listen) N(shutdown) N(accept) N(accept4) N(getsockname) N(getpeername) N(sendto) N(recvfrom)
    N(sendmsg) N(recvmsg) N(setsockopt) N(getsockopt)
#undef N
    default:
        return nullptr;
    }
}

}  // namespace

}  // namespace vu

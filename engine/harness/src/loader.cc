// SPDX-License-Identifier: GPL-2.0-or-later
//
// ELF loading and the initial stack of van-user: the program's PT_LOAD
// segments (and its PT_INTERP interpreter, e.g. Android's linker64, at a base
// chosen like the kernel's mmap), then argc/argv/envp/auxv as Linux arm64
// lays them out. There is no vDSO: AT_SYSINFO_EHDR is absent, and both
// bionic and glibc then make real system calls for the clocks.
#include <elf.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/random.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <cstring>

#include "process.h"
#include "van/cpu_profile.h"

#ifndef AT_MINSIGSTKSZ
#define AT_MINSIGSTKSZ 51
#endif

namespace vu {

namespace {

constexpr int kMaxShebang = 4;

struct Fd {
    int fd = -1;
    ~Fd() {
        if (fd >= 0) ::close(fd);
    }
};

bool pread_all(int fd, void* buf, size_t n, uint64_t off) {
    auto* p = static_cast<uint8_t*>(buf);
    while (n) {
        const ssize_t r = ::pread(fd, p, n, off_t(off));
        if (r <= 0) {
            if (r < 0 && errno == EINTR) continue;
            return false;
        }
        p += r;
        n -= size_t(r);
        off += uint64_t(r);
    }
    return true;
}

int prot_of(uint32_t pflags) {
    return ((pflags & PF_R) ? PROT_READ : 0) | ((pflags & PF_W) ? PROT_WRITE : 0) |
           ((pflags & PF_X) ? PROT_EXEC : 0);
}

}  // namespace

// Loads one ELF file. is_interp selects the base of an ET_DYN image: the
// main program goes to ELF_ET_DYN_BASE, an interpreter wherever mmap would
// put it.
int load_elf(Process& p, const std::string& host, const std::string& guest, bool is_interp,
             ElfImage* out, std::string* err) {
    Fd f;
    f.fd = ::open(host.c_str(), O_RDONLY | O_CLOEXEC);
    if (f.fd < 0) {
        *err = guest + ": " + std::strerror(errno);
        return -errno;
    }
    struct stat st {};
    if (::fstat(f.fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        *err = guest + ": not a regular file";
        return -EACCES;
    }
    Elf64_Ehdr eh{};
    if (!pread_all(f.fd, &eh, sizeof eh, 0) || std::memcmp(eh.e_ident, ELFMAG, SELFMAG) != 0) {
        *err = guest + ": not an ELF file";
        return -ENOEXEC;
    }
    if (eh.e_ident[EI_CLASS] != ELFCLASS64 || eh.e_ident[EI_DATA] != ELFDATA2LSB ||
        eh.e_machine != EM_AARCH64 || (eh.e_type != ET_EXEC && eh.e_type != ET_DYN) ||
        eh.e_phentsize != sizeof(Elf64_Phdr) || eh.e_phnum == 0 || eh.e_phnum > 1024) {
        *err = guest + ": not an AArch64 ELF64 executable";
        return -ENOEXEC;
    }
    std::vector<Elf64_Phdr> ph(eh.e_phnum);
    if (!pread_all(f.fd, ph.data(), ph.size() * sizeof(Elf64_Phdr), eh.e_phoff)) {
        *err = guest + ": truncated program headers";
        return -ENOEXEC;
    }

    uint64_t lo = UINT64_MAX, hi = 0, align = kPageSize;
    for (const Elf64_Phdr& h : ph) {
        if (h.p_type == PT_INTERP && !is_interp) {
            if (h.p_filesz < 2 || h.p_filesz > 4096) {
                *err = guest + ": bad PT_INTERP";
                return -ENOEXEC;
            }
            std::string s(h.p_filesz, '\0');
            if (!pread_all(f.fd, s.data(), s.size(), h.p_offset)) {
                *err = guest + ": truncated PT_INTERP";
                return -ENOEXEC;
            }
            s.resize(std::strlen(s.c_str()));
            out->interp = s;
        }
        if (h.p_type != PT_LOAD || h.p_memsz == 0) continue;
        if (h.p_filesz > h.p_memsz || ((h.p_vaddr - h.p_offset) & (kPageSize - 1))) {
            *err = guest + ": PT_LOAD not page congruent";
            return -ENOEXEC;
        }
        lo = std::min(lo, page_down(h.p_vaddr));
        hi = std::max(hi, page_up(h.p_vaddr + h.p_memsz));
        if (h.p_align > align && (h.p_align & (h.p_align - 1)) == 0) align = h.p_align;
    }
    if (lo >= hi) {
        *err = guest + ": no loadable segment";
        return -ENOEXEC;
    }
    out->dyn = eh.e_type == ET_DYN;
    uint64_t bias = 0;
    if (out->dyn) {
        uint64_t base;
        if (!is_interp) {
            base = kDynBase & ~(align - 1);
            if (!p.mem.is_free(base, base + (hi - lo))) base = p.mem.find_free(hi - lo, align);
        } else {
            base = p.mem.find_free(hi - lo, align);
        }
        if (!base) {
            *err = guest + ": no room in the guest address space";
            return -ENOMEM;
        }
        bias = base - lo;
    } else if (hi > kVaLimit || lo < kMmapMin) {
        *err = guest + ": segments outside the guest address space";
        return -ENOMEM;
    }

    for (const Elf64_Phdr& h : ph) {
        if (h.p_type != PT_LOAD || h.p_memsz == 0) continue;
        const int prot = prot_of(h.p_flags);
        const uint64_t seg = bias + h.p_vaddr;
        const uint64_t start = page_down(seg);
        const uint64_t file_end = seg + h.p_filesz;
        uint64_t anon_start = start;
        if (h.p_filesz) {
            const int64_t r = p.mem.mmap(start, page_up(file_end) - start, prot,
                                         MAP_PRIVATE | MAP_FIXED, f.fd, page_down(h.p_offset), guest,
                                         uint64_t(st.st_dev), uint64_t(st.st_ino));
            if (r < 0) {
                *err = guest + ": mapping a segment failed: " + std::strerror(int(-r));
                return int(r);
            }
            anon_start = page_up(file_end);
            if (h.p_memsz > h.p_filesz && (file_end & (kPageSize - 1))) {
                static const uint8_t zeros[kPageSize] = {};
                p.mem.poke(file_end, zeros, page_up(file_end) - file_end);
            }
        }
        const uint64_t mem_end = page_up(seg + h.p_memsz);
        if (mem_end > anon_start) {
            const int64_t r = p.mem.mmap(anon_start, mem_end - anon_start, prot,
                                         MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
            if (r < 0) {
                *err = guest + ": mapping .bss failed";
                return int(r);
            }
        }
        out->end = std::max(out->end, bias + h.p_vaddr + h.p_memsz);
    }

    out->bias = bias;
    out->entry = bias + eh.e_entry;
    out->phnum = eh.e_phnum;
    out->phdr = 0;
    for (const Elf64_Phdr& h : ph)
        if (h.p_type == PT_PHDR) out->phdr = bias + h.p_vaddr;
    if (!out->phdr) {
        for (const Elf64_Phdr& h : ph)
            if (h.p_type == PT_LOAD && eh.e_phoff >= h.p_offset &&
                eh.e_phoff + eh.e_phnum * sizeof(Elf64_Phdr) <= h.p_offset + h.p_filesz)
                out->phdr = bias + h.p_vaddr + (eh.e_phoff - h.p_offset);
    }
    return 0;
}

namespace {

// "#!interp [arg]" line of a script; false when the file is not one.
bool read_shebang(const std::string& host, std::string* interp, std::string* arg) {
    Fd f;
    f.fd = ::open(host.c_str(), O_RDONLY | O_CLOEXEC);
    if (f.fd < 0) return false;
    char buf[256];
    const ssize_t n = ::pread(f.fd, buf, sizeof buf - 1, 0);
    if (n < 3 || buf[0] != '#' || buf[1] != '!') return false;
    buf[n] = 0;
    std::string line(buf + 2, size_t(n - 2));
    line = line.substr(0, line.find('\n'));
    auto trim = [](std::string s) {
        const size_t a = s.find_first_not_of(" \t");
        if (a == std::string::npos) return std::string();
        const size_t b = s.find_last_not_of(" \t");
        return s.substr(a, b - a + 1);
    };
    line = trim(line);
    if (line.empty()) return false;
    const size_t sp = line.find_first_of(" \t");
    *interp = line.substr(0, sp);
    *arg = sp == std::string::npos ? std::string() : trim(line.substr(sp));
    return true;
}

}  // namespace

int Process::load(const std::string& guest_path, std::string* err) {
    std::string path = guest_path;
    PathMapper::Resolved r;
    // Scripts: the interpreter runs with the script's path as an argument.
    for (int depth = 0;; ++depth) {
        if (const int e = paths.resolve(AT_FDCWD, path, true, &r)) {
            *err = path + ": " + std::strerror(-e);
            return e;
        }
        if (::faccessat(r.dirfd, r.host.c_str(), X_OK, 0) != 0) {
            const int e = errno;
            *err = path + ": " + std::strerror(e);
            return -e;
        }
        std::string interp, arg;
        if (!read_shebang(r.host, &interp, &arg)) break;
        if (depth == kMaxShebang) {
            *err = path + ": too many script interpreters";
            return -ELOOP;
        }
        std::vector<std::string> nargv{interp};
        if (!arg.empty()) nargv.push_back(arg);
        nargv.push_back(path);
        for (size_t i = 1; i < argv.size(); ++i) nargv.push_back(argv[i]);
        argv = nargv;
        path = interp;
    }
    // /proc/self/exe names the file itself, symbolic links resolved.
    exe_host = r.host;
    if (char* real = ::realpath(r.host.c_str(), nullptr)) {
        exe_host = real;
        std::free(real);
    }
    exe_guest = paths.to_guest(exe_host);
    if (exe_guest.empty()) exe_guest = r.guest.empty() ? path : r.guest;

    ElfImage exe, interp;
    if (const int e = load_elf(*this, exe_host, path, false, &exe, err)) return e;
    uint64_t entry = exe.entry;
    if (!exe.interp.empty()) {
        PathMapper::Resolved ri;
        if (const int e = paths.resolve(AT_FDCWD, exe.interp, true, &ri)) {
            *err = exe.interp + ": " + std::strerror(-e);
            return e;
        }
        if (const int e = load_elf(*this, ri.host, exe.interp, true, &interp, err)) return e;
        if (!interp.dyn) {
            *err = exe.interp + ": the interpreter is not ET_DYN";
            return -ENOEXEC;
        }
        entry = interp.entry;
    }
    mem.set_brk_start(exe.end);

    // rt_sigreturn trampoline for handlers without SA_RESTORER (glibc); the
    // arm64 kernel takes it from the vDSO, which van-user does not provide.
    sigtramp = mem.find_free(kPageSize, kPageSize);
    const uint32_t tramp[2] = {0xd2801168u /* mov x8, #139 */, 0xd4000001u /* svc #0 */};
    if (!sigtramp || mem.map_fixed_anon(sigtramp, kPageSize, PROT_READ | PROT_WRITE, "[sigtramp]") < 0 ||
        !mem.poke(sigtramp, tramp, sizeof tramp) ||
        mem.mprotect(sigtramp, kPageSize, PROT_READ | PROT_EXEC) < 0) {
        *err = "cannot map the signal trampoline";
        return -ENOMEM;
    }

    // The stack: 8 MiB (or the soft limit when smaller), as one mapping.
    uint64_t stack_size = 8ull << 20;
    struct rlimit rl {};
    if (::getrlimit(RLIMIT_STACK, &rl) == 0 && rl.rlim_cur != RLIM_INFINITY && rl.rlim_cur >= (128u << 10) &&
        rl.rlim_cur < stack_size)
        stack_size = page_up(rl.rlim_cur);
    const uint64_t stack_lo = kStackTop - stack_size;
    if (mem.map_fixed_anon(stack_lo, stack_size, PROT_READ | PROT_WRITE, "[stack]") < 0) {
        *err = "cannot map the stack";
        return -ENOMEM;
    }

    uint64_t sp = kStackTop;
    auto push_bytes = [&](const void* data, size_t n) {
        sp -= n;
        mem.poke(sp, data, n);
        return sp;
    };
    auto push_str = [&](const std::string& s) { return push_bytes(s.c_str(), s.size() + 1); };
    sp -= 8;  // a zero word at the very top, like Linux
    const uint64_t execfn = push_str(guest_path);
    std::vector<uint64_t> envp_addr, argv_addr;
    for (auto it = envp.rbegin(); it != envp.rend(); ++it) envp_addr.push_back(push_str(*it));
    std::reverse(envp_addr.begin(), envp_addr.end());
    for (auto it = argv.rbegin(); it != argv.rend(); ++it) argv_addr.push_back(push_str(*it));
    std::reverse(argv_addr.begin(), argv_addr.end());
    const uint64_t platform = push_str("aarch64");
    uint8_t rnd[16];
    if (::getrandom(rnd, sizeof rnd, 0) != ssize_t(sizeof rnd)) std::memset(rnd, 0x5a, sizeof rnd);
    sp &= ~uint64_t(15);
    const uint64_t random = push_bytes(rnd, sizeof rnd);

    // The kernel's frame size for AT_MINSIGSTKSZ: rt_sigframe (4688) plus
    // the frame record and the alignment allowance.
    const uint64_t minsigstksz = 4688 + 16 + 16;
    auxv = {
        AT_MINSIGSTKSZ, minsigstksz,
        AT_HWCAP, VAN_PROFILE_HWCAP,
        AT_PAGESZ, kPageSize,
        AT_CLKTCK, uint64_t(::sysconf(_SC_CLK_TCK)),
        AT_PHDR, exe.phdr,
        AT_PHENT, sizeof(Elf64_Phdr),
        AT_PHNUM, exe.phnum,
        AT_BASE, exe.interp.empty() ? 0 : interp.bias,
        AT_FLAGS, 0,
        AT_ENTRY, exe.entry,
        AT_UID, uint64_t(::getuid()),
        AT_EUID, uint64_t(::geteuid()),
        AT_GID, uint64_t(::getgid()),
        AT_EGID, uint64_t(::getegid()),
        AT_SECURE, 0,
        AT_RANDOM, random,
        AT_HWCAP2, VAN_PROFILE_HWCAP2,
        AT_EXECFN, execfn,
        AT_PLATFORM, platform,
        AT_NULL, 0,
    };
    const size_t words = 1 + argv_addr.size() + 1 + envp_addr.size() + 1 + auxv.size();
    sp = (sp - words * 8) & ~uint64_t(15);
    std::vector<uint64_t> v;
    v.reserve(words);
    v.push_back(argv_addr.size());
    v.insert(v.end(), argv_addr.begin(), argv_addr.end());
    v.push_back(0);
    v.insert(v.end(), envp_addr.begin(), envp_addr.end());
    v.push_back(0);
    v.insert(v.end(), auxv.begin(), auxv.end());
    mem.poke(sp, v.data(), v.size() * 8);

    van_cpu_state_init(&st);
    st.sp = sp;
    st.pc = entry;
    return 0;
}

}  // namespace vu

// SPDX-License-Identifier: GPL-2.0-or-later
//
// Unit tests of van-user: GuestMemory (the mmap family, brk, permissions,
// /proc/self/maps text, host segments), PathMapper (resolution under a root
// with absolute and relative links, loops, "..", the host's /proc), and the
// ELF loader with the initial stack and the run loop, on small programs
// generated here and run in a child process.
#include <dirent.h>
#include <elf.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <csignal>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "a64_asm.h"
#include "check.h"
#include "guest_mem.h"
#include "hotset.h"
#include "paths.h"
#include "process.h"
#include "van/cpu_profile.h"

using namespace vu;

namespace {

std::string scratch_dir() {
    const char* s = std::getenv("VAN_TEST_SCRATCH");
    std::string base = s && *s ? s : "/tmp";
    std::string tmpl = base + "/harness-unit-XXXXXX";
    std::vector<char> b(tmpl.begin(), tmpl.end());
    b.push_back(0);
    const char* d = ::mkdtemp(b.data());
    return d ? std::string(d) : base;
}

void write_file(const std::string& path, const std::string& data, mode_t mode = 0644) {
    const int fd = ::open(path.c_str(), O_CREAT | O_TRUNC | O_WRONLY, mode);
    if (fd < 0) return;
    if (::write(fd, data.data(), data.size()) != ssize_t(data.size())) std::abort();
    ::close(fd);
}

int count_lines(const std::string& s, const std::string& needle) {
    int n = 0;
    for (size_t at = 0; (at = s.find(needle, at)) != std::string::npos; at += needle.size()) ++n;
    return n;
}

}  // namespace

// ---- GuestMemory ------------------------------------------------------------------------

TEST(mem_anon_map_read_write) {
    GuestMemory m;
    const int64_t a = m.mmap(0, 3 * kPageSize, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    CHECK(a > 0);
    CHECK_EQ(uint64_t(a) & (kPageSize - 1), 0);
    CHECK(uint64_t(a) + 3 * kPageSize <= kVaLimit);
    // Guest VA is not host VA.
    CHECK(m.host_addr(uint64_t(a)) != reinterpret_cast<void*>(a));
    const char msg[] = "across a page boundary";
    CHECK(m.write(uint64_t(a) + kPageSize - 5, msg, sizeof msg));
    char back[sizeof msg] = {};
    CHECK(m.read(uint64_t(a) + kPageSize - 5, back, sizeof back));
    CHECK(std::strcmp(back, msg) == 0);
    std::string s;
    CHECK_EQ(m.read_string(uint64_t(a) + kPageSize - 5, &s, 100), 0);
    CHECK(s == msg);
    CHECK_EQ(m.read_string(uint64_t(a) + kPageSize - 5, &s, 4), -ENAMETOOLONG);
    CHECK_EQ(m.page_prot(uint64_t(a)), PROT_READ | PROT_WRITE);
    van_page pg{};
    CHECK_EQ(GuestMemory::translate_cb(&m, uint64_t(a) + kPageSize, VAN_ACCESS_READ, &pg), 0);
    CHECK(pg.host == m.host_addr(uint64_t(a) + kPageSize));
    CHECK_EQ(pg.prot, VAN_PROT_READ | VAN_PROT_WRITE);
    CHECK_EQ(m.present_pages(), 3);
    // One mmap is one host run.
    std::vector<iovec> v;
    CHECK(m.segments(uint64_t(a) + 10, 2 * kPageSize, true, &v));
    CHECK_EQ(v.size(), 1);
    CHECK_EQ(v[0].iov_len, 2 * kPageSize);
}

TEST(mem_munmap_mprotect_split) {
    GuestMemory m;
    const uint64_t a = uint64_t(m.mmap(0, 4 * kPageSize, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    CHECK_EQ(m.munmap(a + kPageSize, kPageSize), 0);
    CHECK_EQ(m.vmas().size(), 2);
    van_page pg{};
    CHECK(GuestMemory::translate_cb(&m, a + kPageSize, VAN_ACCESS_READ, &pg) != 0);
    CHECK_EQ(m.page_prot(a + kPageSize), -1);
    char c = 0;
    CHECK(!m.read(a + kPageSize, &c, 1));
    // mprotect over a hole fails without changing anything.
    CHECK_EQ(m.mprotect(a, 4 * kPageSize, PROT_READ), -ENOMEM);
    CHECK_EQ(m.page_prot(a), PROT_READ | PROT_WRITE);
    CHECK_EQ(m.mprotect(a + 2 * kPageSize, kPageSize, PROT_READ), 0);
    CHECK_EQ(m.vmas().size(), 3);
    CHECK(!m.write(a + 2 * kPageSize, &c, 1));
    CHECK(m.read(a + 2 * kPageSize, &c, 1));
    CHECK(m.poke(a + 2 * kPageSize, &c, 1));  // the loader ignores permissions
    CHECK_EQ(m.mprotect(a + 3 * kPageSize, kPageSize, PROT_NONE), 0);
    CHECK_EQ(GuestMemory::translate_cb(&m, a + 3 * kPageSize, VAN_ACCESS_READ, &pg), 0);
    CHECK_EQ(pg.prot, 0);  // present, no permission: a permission fault
    const std::string maps = m.maps_text();
    CHECK_EQ(count_lines(maps, "\n"), 3);
    CHECK_EQ(count_lines(maps, " rw-p "), 1);
    CHECK_EQ(count_lines(maps, " r--p "), 1);
    CHECK_EQ(count_lines(maps, " ---p "), 1);
    CHECK_EQ(m.munmap(a, 4 * kPageSize), 0);
    CHECK_EQ(m.vmas().size(), 0);
    CHECK_EQ(m.present_pages(), 0);
    CHECK_EQ(m.munmap(a + 1, kPageSize), -EINVAL);
}

TEST(mem_fixed_and_noreplace) {
    GuestMemory m;
    const uint64_t at = 0x10000000;
    CHECK_EQ(m.mmap(at, 4 * kPageSize, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0), int64_t(at));
    CHECK_EQ(m.mmap(at + kPageSize, kPageSize, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0),
             -EEXIST);
    const char x = 'x';
    CHECK(m.poke(at + kPageSize, &x, 1));
    CHECK_EQ(m.mmap(at + kPageSize, kPageSize, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0),
             int64_t(at + kPageSize));
    char c = 1;
    CHECK(m.read(at + kPageSize, &c, 1));
    CHECK_EQ(c, 0);  // a fresh page replaced the old one
    CHECK_EQ(m.vmas().size(), 3);
    // A free hint is honoured; mmap_min_addr and the VA limit are enforced.
    CHECK_EQ(m.mmap(0x20000000, kPageSize, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0), 0x20000000);
    CHECK_EQ(m.mmap(0x1000, kPageSize, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0), -EPERM);
    CHECK_EQ(m.mmap(kVaLimit, kPageSize, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0), -ENOMEM);
    CHECK_EQ(m.mmap(0, kPageSize, PROT_READ | 0x20 /* PROT_MTE */, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0), -EINVAL);
    // Top-down allocation below the mmap base.
    const int64_t t1 = m.mmap(0, kPageSize, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    const int64_t t2 = m.mmap(0, kPageSize, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    CHECK(t2 < t1 && t1 > 0x5000000000);
}

TEST(mem_mremap) {
    GuestMemory m;
    const uint64_t a = uint64_t(m.mmap(0, 2 * kPageSize, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    const uint32_t mark = 0xC0FFEE;
    CHECK(m.write(a + kPageSize + 8, &mark, 4));
    // Grow in place when the next pages are free (they are: allocation is top-down).
    const int64_t g = m.mremap(a, 2 * kPageSize, 3 * kPageSize, MREMAP_MAYMOVE, 0);
    CHECK(g > 0);
    uint32_t back = 0;
    CHECK(m.read(uint64_t(g) + kPageSize + 8, &back, 4));
    CHECK_EQ(back, mark);
    // Blocked: move.
    const uint64_t b = uint64_t(g);
    CHECK_EQ(m.mmap(b + 3 * kPageSize, kPageSize, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0),
             int64_t(b + 3 * kPageSize));
    CHECK_EQ(m.mremap(b, 3 * kPageSize, 8 * kPageSize, 0, 0), -ENOMEM);
    const int64_t mv = m.mremap(b, 3 * kPageSize, 8 * kPageSize, MREMAP_MAYMOVE, 0);
    CHECK(mv > 0 && uint64_t(mv) != b);
    CHECK(m.read(uint64_t(mv) + kPageSize + 8, &back, 4));
    CHECK_EQ(back, mark);
    CHECK_EQ(m.page_prot(b), -1);
    CHECK_EQ(m.page_prot(uint64_t(mv) + 7 * kPageSize), PROT_READ | PROT_WRITE);
    // Shrink.
    CHECK_EQ(m.mremap(uint64_t(mv), 8 * kPageSize, kPageSize, 0, 0), mv);
    CHECK_EQ(m.page_prot(uint64_t(mv) + kPageSize), -1);
    // Fixed destination.
    const uint64_t dst = 0x30000000;
    CHECK_EQ(m.mremap(uint64_t(mv), kPageSize, 2 * kPageSize, MREMAP_MAYMOVE | MREMAP_FIXED, dst), int64_t(dst));
    CHECK_EQ(m.mremap(dst + 5 * kPageSize, kPageSize, 2 * kPageSize, MREMAP_MAYMOVE, 0), -EFAULT);
}

TEST(mem_brk_and_names) {
    GuestMemory m;
    m.set_brk_start(0x400123);
    CHECK_EQ(m.brk(0), 0x401000);
    CHECK_EQ(m.brk(0x401000 + 3 * kPageSize + 5), 0x401000 + 3 * kPageSize + 5);
    CHECK_EQ(m.page_prot(0x401000 + 3 * kPageSize), PROT_READ | PROT_WRITE);
    CHECK(m.maps_text().find("[heap]") != std::string::npos);
    CHECK_EQ(m.brk(0x401000 + kPageSize), 0x401000 + kPageSize);
    CHECK_EQ(m.page_prot(0x401000 + 2 * kPageSize), -1);
    CHECK_EQ(m.brk(0x100), 0x401000 + kPageSize);  // below the start: unchanged
    const uint64_t a = uint64_t(m.mmap(0, 2 * kPageSize, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    CHECK_EQ(m.set_anon_name(a, kPageSize, "scudo:primary"), 0);
    CHECK(m.maps_text().find("[anon:scudo:primary]") != std::string::npos);
    CHECK_EQ(m.vmas().size(), 3);
    CHECK_EQ(m.set_anon_name(a, kPageSize, "bad$name"), -EINVAL);
    CHECK_EQ(m.madvise(a, 2 * kPageSize, MADV_DONTNEED), 0);
    CHECK_EQ(m.madvise(a, 4 * kPageSize, MADV_WILLNEED), -ENOMEM);
}

TEST(mem_file_mapping) {
    const std::string dir = scratch_dir();
    const std::string path = dir + "/data.bin";
    std::string data(6000, 'a');
    for (size_t i = 0; i < data.size(); ++i) data[i] = char('a' + i % 26);
    write_file(path, data);
    const int fd = ::open(path.c_str(), O_RDWR);
    CHECK(fd >= 0);
    GuestMemory m;
    // Three pages of a two-page file: the third has no backing.
    const int64_t a = m.mmap(0, 3 * kPageSize, PROT_READ, MAP_PRIVATE, fd, 0, "/data.bin", 1, 2);
    CHECK(a > 0);
    char c = 0;
    CHECK(m.read(uint64_t(a) + 5000, &c, 1));
    CHECK_EQ(c, data[5000]);
    CHECK(m.read(uint64_t(a) + 7000, &c, 1));
    CHECK_EQ(c, 0);  // the tail of the last file page is zero
    van_page pg{};
    CHECK(GuestMemory::translate_cb(&m, uint64_t(a) + 2 * kPageSize, VAN_ACCESS_READ, &pg) != 0);
    CHECK(m.maps_text().find("/data.bin") != std::string::npos);
    // Private writes stay private; shared writes reach the file.
    const int64_t s = m.mmap(0, kPageSize, PROT_READ | PROT_WRITE, MAP_SHARED, fd, kPageSize);
    CHECK(s > 0);
    CHECK(m.write(uint64_t(s) + 1, "XY", 2));
    char back[2] = {};
    CHECK(::pread(fd, back, 2, kPageSize + 1) == 2);
    CHECK(back[0] == 'X' && back[1] == 'Y');
    CHECK(m.maps_text().find(" rw-s ") != std::string::npos);
    CHECK_EQ(m.mremap(uint64_t(s), kPageSize, 2 * kPageSize, MREMAP_MAYMOVE, 0), -EINVAL);
    // Offsets must be page aligned.
    CHECK_EQ(m.mmap(0, kPageSize, PROT_READ, MAP_PRIVATE, fd, 100), -EINVAL);
    ::close(fd);
    const int ro = ::open(path.c_str(), O_RDONLY);
    CHECK_EQ(m.mmap(0, kPageSize, PROT_READ | PROT_WRITE, MAP_SHARED, ro, 0), -EACCES);
    const int64_t r = m.mmap(0, kPageSize, PROT_READ, MAP_SHARED, ro, 0);
    CHECK(r > 0);
    CHECK_EQ(m.mprotect(uint64_t(r), kPageSize, PROT_READ | PROT_WRITE), -EACCES);
    ::close(ro);
}

// ---- PathMapper ----------------------------------------------------------------------------

TEST(paths_rooted_resolution) {
    const std::string root = scratch_dir();
    ::mkdir((root + "/system").c_str(), 0755);
    ::mkdir((root + "/system/bin").c_str(), 0755);
    ::mkdir((root + "/apex").c_str(), 0755);
    ::mkdir((root + "/apex/rt").c_str(), 0755);
    ::mkdir((root + "/apex/rt/lib64").c_str(), 0755);
    write_file(root + "/apex/rt/lib64/libc.so", "libc");
    write_file(root + "/system/bin/tool", "tool", 0755);
    CHECK_EQ(::symlink("/apex/rt/lib64", (root + "/system/lib64").c_str()), 0);
    CHECK_EQ(::symlink("../../system/bin/tool", (root + "/apex/rt/tool").c_str()), 0);
    CHECK_EQ(::symlink("/system/bin", (root + "/bin").c_str()), 0);
    CHECK_EQ(::symlink("loop2", (root + "/loop1").c_str()), 0);
    CHECK_EQ(::symlink("loop1", (root + "/loop2").c_str()), 0);
    CHECK_EQ(::symlink("../../../../..", (root + "/system/up").c_str()), 0);

    PathMapper p;
    CHECK_EQ(p.set_root(root), 0);
    CHECK(p.rooted());
    PathMapper::Resolved r;
    // An absolute link target restarts at the root, not at the host's /.
    CHECK_EQ(p.resolve(AT_FDCWD, "/system/lib64/libc.so", true, &r), 0);
    CHECK(r.guest == "/apex/rt/lib64/libc.so");
    CHECK(r.host == p.root() + "/apex/rt/lib64/libc.so");
    CHECK_EQ(::access(r.host.c_str(), R_OK), 0);
    CHECK_EQ(p.resolve(AT_FDCWD, "/apex/rt/tool", true, &r), 0);
    CHECK(r.guest == "/system/bin/tool");
    // The final link is kept when not following.
    CHECK_EQ(p.resolve(AT_FDCWD, "/system/lib64", false, &r), 0);
    CHECK(r.guest == "/system/lib64");
    CHECK_EQ(p.resolve(AT_FDCWD, "/system/lib64/", false, &r), 0);  // a trailing '/' follows
    CHECK(r.host == p.root() + "/apex/rt/lib64/");
    // ".." stops at the root, also through a link.
    CHECK_EQ(p.resolve(AT_FDCWD, "/../../system/up/system/bin/./tool", true, &r), 0);
    CHECK(r.guest == "/system/bin/tool");
    CHECK_EQ(p.resolve(AT_FDCWD, "/loop1", true, &r), -ELOOP);
    // Missing components are passed on for the host call to report.
    CHECK_EQ(p.resolve(AT_FDCWD, "/bin/missing/x", true, &r), 0);
    CHECK(r.guest == "/system/bin/missing/x");
    // The host's /proc, /dev and /sys.
    CHECK_EQ(p.resolve(AT_FDCWD, "/proc/self/maps", true, &r), 0);
    CHECK(r.host == "/proc/self/maps" && r.guest == "/proc/self/maps");
    CHECK_EQ(p.resolve(AT_FDCWD, "/dev/null", true, &r), 0);
    CHECK(r.host == "/dev/null");
    // Relative paths and the working directory.
    CHECK_EQ(p.chdir("/bin"), 0);
    CHECK(p.cwd() == "/system/bin");
    CHECK(p.getcwd() == "/system/bin");
    CHECK_EQ(p.resolve(AT_FDCWD, "tool", true, &r), 0);
    CHECK(r.guest == "/system/bin/tool");
    CHECK_EQ(p.chdir("/system/bin/tool"), -ENOTDIR);
    // Relative to a descriptor.
    const int dfd = ::open((root + "/apex").c_str(), O_RDONLY | O_DIRECTORY);
    CHECK_EQ(p.resolve(dfd, "rt/tool", true, &r), 0);
    CHECK(r.guest == "/system/bin/tool");
    CHECK_EQ(p.fchdir(dfd), 0);
    CHECK(p.cwd() == "/apex");
    ::close(dfd);
    // The reverse mapping.
    CHECK(p.to_guest(p.root()) == "/");
    CHECK(p.to_guest(p.root() + "/system/bin/tool") == "/system/bin/tool");
    CHECK(p.to_guest("/proc/self/fd/1") == "/proc/self/fd/1");
    CHECK(p.to_guest("/usr/bin/env").empty());
    CHECK(p.to_host("/") == p.root());
}

TEST(paths_identity) {
    PathMapper p;
    CHECK_EQ(p.set_root(""), 0);
    CHECK(!p.rooted());
    PathMapper::Resolved r;
    CHECK_EQ(p.resolve(5, "rel/x", false, &r), 0);
    CHECK(r.dirfd == 5 && r.host == "rel/x");
    CHECK_EQ(p.resolve(AT_FDCWD, "/a/./b/../c", true, &r), 0);
    CHECK(r.host == "/a/./b/../c" && r.guest == "/a/c");
    CHECK(PathMapper::normalize("//x/../../y/./z/") == "/y/z");
    CHECK(p.to_guest("/usr/bin") == "/usr/bin");
}

// ---- loader and run loop -------------------------------------------------------------------

namespace {

// A one-segment ELF image: code at the start of the segment, entry = start.
std::string make_elf(const std::vector<uint32_t>& code, const std::string& data, bool dyn) {
    const uint64_t vaddr = dyn ? 0 : 0x400000;
    const size_t hdr = sizeof(Elf64_Ehdr) + sizeof(Elf64_Phdr);
    const size_t code_off = 0x100;
    std::string body(code_off, '\0');
    body.append(reinterpret_cast<const char*>(code.data()), code.size() * 4);
    body += data;
    Elf64_Ehdr eh{};
    std::memcpy(eh.e_ident, ELFMAG, SELFMAG);
    eh.e_ident[EI_CLASS] = ELFCLASS64;
    eh.e_ident[EI_DATA] = ELFDATA2LSB;
    eh.e_ident[EI_VERSION] = EV_CURRENT;
    eh.e_type = dyn ? ET_DYN : ET_EXEC;
    eh.e_machine = EM_AARCH64;
    eh.e_version = EV_CURRENT;
    eh.e_entry = vaddr + code_off;
    eh.e_phoff = sizeof(Elf64_Ehdr);
    eh.e_ehsize = sizeof(Elf64_Ehdr);
    eh.e_phentsize = sizeof(Elf64_Phdr);
    eh.e_phnum = 1;
    Elf64_Phdr ph{};
    ph.p_type = PT_LOAD;
    ph.p_flags = PF_R | PF_X;
    ph.p_offset = 0;
    ph.p_vaddr = ph.p_paddr = vaddr;
    ph.p_filesz = body.size();
    ph.p_memsz = body.size() + 8192;  // and some .bss
    ph.p_align = 0x10000;
    std::memcpy(body.data(), &eh, sizeof eh);
    std::memcpy(body.data() + sizeof eh, &ph, sizeof ph);
    (void)hdr;
    return body;
}

struct ChildResult {
    int status = -1;
    std::string out;
};

// Loads and runs the program in a child process (run() ends in _exit).
ChildResult run_program(const std::string& path, const std::vector<std::string>& argv) {
    int pfd[2];
    ChildResult res;
    if (::pipe(pfd) != 0) return res;
    const pid_t pid = ::fork();
    if (pid == 0) {
        ::dup2(pfd[1], 1);
        const int devnull = ::open("/dev/null", O_WRONLY);
        ::dup2(devnull, 2);
        ::close(pfd[0]);
        Process p;
        p.argv = argv;
        p.envp = {"VAN=1"};
        if (p.paths.set_root("") != 0 || p.init_engine() != 0) ::_exit(120);
        std::string err;
        if (p.load(path, &err) != 0) ::_exit(121);
        ::_exit(p.run());
    }
    ::close(pfd[1]);
    char buf[256];
    ssize_t n;
    while ((n = ::read(pfd[0], buf, sizeof buf)) > 0) res.out.append(buf, size_t(n));
    ::close(pfd[0]);
    ::waitpid(pid, &res.status, 0);
    return res;
}

}  // namespace

TEST(load_static_and_dynamic) {
    using namespace a64;
    const std::string dir = scratch_dir();
    // write(1, msg, 3); exit_group(argc + 40)
    std::vector<uint32_t> code = {
        ldr_u(3, 9, 31, 0),     // x9 = argc ([sp])
        adr(1, 7 * 4),          // x1 = msg
        movz(0, 1), movz(2, 3), movz(8, 64), svc(0),
        addi(0, 9, 40),
        movz(8, 94),
    };
    code.push_back(svc(0));
    // adr is at index 1; msg follows the 9 instructions: offset (9 - 1) * 4.
    code[1] = adr(1, 8 * 4);
    for (const bool dyn : {false, true}) {
        const std::string path = dir + (dyn ? "/dyn" : "/exec");
        write_file(path, make_elf(code, "ok\n", dyn), 0755);
        const ChildResult r = run_program(path, {"prog", "a", "b"});
        CHECK(WIFEXITED(r.status));
        CHECK_EQ(WEXITSTATUS(r.status), 43);
        CHECK(r.out == "ok\n");
    }
    // The loader's view: bias, auxv and the initial stack.
    Process p;
    CHECK_EQ(p.paths.set_root(""), 0);
    CHECK_EQ(p.init_engine(), 0);
    p.argv = {"x", "yy"};
    p.envp = {"A=1"};
    std::string err;
    CHECK_EQ(p.load(dir + "/dyn", &err), 0);
    const uint64_t base = kDynBase & ~uint64_t(0xffff);  // aligned to p_align
    CHECK_EQ(p.st.pc, base + 0x100);
    uint64_t words[4] = {};
    CHECK(p.mem.read(p.st.sp, words, sizeof words));
    CHECK_EQ(words[0], 2);  // argc
    CHECK_EQ(p.st.sp & 15, 0);
    std::string s;
    CHECK_EQ(p.mem.read_string(words[2], &s, 16), 0);
    CHECK(s == "yy");
    auto aux = [&](uint64_t key) -> uint64_t {
        for (size_t i = 0; i + 1 < p.auxv.size(); i += 2)
            if (p.auxv[i] == key) return p.auxv[i + 1];
        return ~uint64_t(0);
    };
    CHECK_EQ(aux(AT_PAGESZ), 4096);
    CHECK_EQ(aux(AT_HWCAP), VAN_PROFILE_HWCAP);
    CHECK_EQ(aux(AT_HWCAP2), VAN_PROFILE_HWCAP2);
    CHECK_EQ(aux(AT_ENTRY), base + 0x100);
    CHECK_EQ(aux(AT_PHDR), base + sizeof(Elf64_Ehdr));
    CHECK_EQ(aux(AT_PHNUM), 1);
    CHECK_EQ(aux(AT_BASE), 0);
    CHECK_EQ(aux(AT_SECURE), 0);
    CHECK_EQ(aux(AT_SYSINFO_EHDR), ~uint64_t(0));  // no vDSO
    CHECK_EQ(p.auxv[p.auxv.size() - 2], AT_NULL);
    CHECK_EQ(p.mem.read_string(aux(AT_PLATFORM), &s, 16), 0);
    CHECK(s == "aarch64");
    // .bss follows the file contents; brk starts after it.
    CHECK_EQ(p.mem.page_prot(base + 0x2000), PROT_READ | PROT_EXEC);
    CHECK_EQ(p.mem.brk(0), int64_t(page_up(base + 0x100 + 9 * 4 + 3 + 8192)));
    CHECK(p.mem.maps_text().find("[stack]") != std::string::npos);
}

TEST(run_fault_and_signal) {
    using namespace a64;
    const std::string dir = scratch_dir();
    // A load from address 8: SIGSEGV with the default action ends the child.
    write_file(dir + "/segv", make_elf({movz(1, 8), ldr_u(3, 0, 1, 0), movz(8, 94), svc(0)}, "", false), 0755);
    ChildResult r = run_program(dir + "/segv", {"segv"});
    CHECK(WIFSIGNALED(r.status) && WTERMSIG(r.status) == SIGSEGV);
    // UDF: SIGILL.
    write_file(dir + "/ill", make_elf({udf(7), movz(8, 94), svc(0)}, "", false), 0755);
    r = run_program(dir + "/ill", {"ill"});
    CHECK(WIFSIGNALED(r.status) && WTERMSIG(r.status) == SIGILL);
    // A handler for SIGUSR1 without SA_RESTORER (it returns through the
    // trampoline), raised with kill(getpid()); it adds 5 to a counter on the
    // stack below where the frame goes, and the program exits with it.
    std::vector<uint32_t> c = {
        subi(1, 31, 64),            //  0: x1 = &act (sp - 64)
        0,                          //  1: adr x2, handler
        str_u(3, 2, 1, 0),          //  2: act.sa_handler = x2
        movz(0, 10),                //  3: SIGUSR1
        movz(2, 0), movz(3, 8),     //  4, 5: oact NULL, sigsetsize 8
        movz(8, 134), svc(0),       //  6, 7: rt_sigaction
        subi(20, 31, 2) | (1u << 22),  // 8: x20 = sp - 0x2000 (the counter)
        movz(8, 172), svc(0),       //  9, 10: getpid
        movz(1, 10), movz(8, 129), svc(0),  // 11-13: kill(pid, SIGUSR1)
        ldr_u(3, 0, 20, 0),         // 14: exit(counter)
        movz(8, 94), svc(0),        // 15, 16
        ldr_u(3, 2, 20, 0),         // 17: handler
        addi(2, 2, 5),
        str_u(3, 2, 20, 0),
        ret(),
    };
    c[1] = adr(2, (17 - 1) * 4);
    write_file(dir + "/sig", make_elf(c, "", false), 0755);
    r = run_program(dir + "/sig", {"sig"});
    CHECK(WIFEXITED(r.status));
    CHECK_EQ(WEXITSTATUS(r.status), 5);
}

// Names in dir ending in suffix.
int count_suffix(const std::string& dir, const std::string& suffix) {
    int n = 0;
    if (DIR* d = ::opendir(dir.c_str())) {
        while (const dirent* e = ::readdir(d)) {
            const std::string name = e->d_name;
            n += name.size() > suffix.size() && name.compare(name.size() - suffix.size(), suffix.size(), suffix) == 0;
        }
        ::closedir(d);
    }
    return n;
}

TEST(profile_file_identity) {
    using namespace a64;
    const std::string dir = scratch_dir();
    int written = 0;
    // exit_group(7): one block, at file offset 0x100 of the program.
    const std::vector<uint32_t> code = {movz(0, 7), movz(8, 94), svc(0)};
    for (const bool dyn : {false, true}) {
        const std::string path = dir + (dyn ? "/prof_dyn" : "/prof_exec");
        write_file(path, make_elf(code, "", dyn), 0755);
        Process p;
        p.opt.profile_dir = dir;
        CHECK_EQ(p.paths.set_root(""), 0);
        CHECK_EQ(p.init_engine(), 0);
        p.argv = {"prof"};
        std::string err;
        CHECK_EQ(p.load(path, &err), 0);
        CHECK_EQ(p.mem.file_names().size(), 1);  // the program, by its guest path
        const uint64_t id = p.mem.file_names().empty() ? 0 : p.mem.file_names().begin()->first;
        CHECK(p.mem.file_names().count(id) && p.mem.file_names().at(id) == path);
        CHECK_EQ(id, van::hotset::path_id(path));
        van_exit ex{};
        CHECK_EQ(van_run(p.cpu, &p.st, 0, &ex), VAN_EXIT_SYSCALL);
        van_profile_entry e{};
        CHECK_EQ(van_engine_profile_read(p.engine, 0, &e, 1), 1);
        CHECK_EQ(van_engine_profile_size(p.engine), 1);
        CHECK_EQ(e.file_id, id);
        CHECK_EQ(e.file_offset, 0x100);
        CHECK_EQ(e.count, 1);
        CHECK_EQ(e.nwords, 3);
        CHECK_EQ(e.hash, van_code_hash(code.data(), code.size()));
        // The hot-set file of this image.
        const std::string out = p.write_profile();
        CHECK(!out.empty());
        std::string text;
        if (const int fd = ::open(out.c_str(), O_RDONLY); fd >= 0) {
            char buf[512];
            ssize_t n;
            while ((n = ::read(fd, buf, sizeof buf)) > 0) text.append(buf, size_t(n));
            ::close(fd);
        }
        char line[160];
        std::snprintf(line, sizeof line, "block 1 %016llx %016llx 100 d28000e0,d2800bc8,d4000001\n",
                      static_cast<unsigned long long>(e.hash), static_cast<unsigned long long>(id));
        CHECK(text.rfind("van-hotset 1\nruns 1\nfile ", 0) == 0);
        CHECK(text.find(line) != std::string::npos);
        // The next image of the same process gets the next number.
        const std::string out2 = p.write_profile();
        CHECK(!out2.empty() && out2 != out);
        written += 2;
        // A write that fails partway (the file size limit stands in for a
        // full disk) leaves nothing: no partial hot set, no temporary file.
        {
            rlimit old{};
            CHECK_EQ(::getrlimit(RLIMIT_FSIZE, &old), 0);
            rlimit lim = old;
            lim.rlim_cur = 64;  // less than the header and the file line
            struct sigaction ign{}, prev{};
            ign.sa_handler = SIG_IGN;
            ::sigaction(SIGXFSZ, &ign, &prev);
            CHECK_EQ(::setrlimit(RLIMIT_FSIZE, &lim), 0);
            const std::string failed = p.write_profile();
            CHECK_EQ(::setrlimit(RLIMIT_FSIZE, &old), 0);
            ::sigaction(SIGXFSZ, &prev, nullptr);
            CHECK(failed.empty());
            CHECK_EQ(count_suffix(dir, ".hotset"), written);
            CHECK_EQ(count_suffix(dir, ".tmp"), 0);
            CHECK(text.size() > 64);
        }
        // Unmapping the program removes its identity: the same code in
        // anonymous memory there is another entry.
        const uint64_t page = (p.st.pc - 8) & ~uint64_t(0xfff);
        CHECK_EQ(p.mem.munmap(page, kPageSize), 0);
        CHECK_EQ(p.mem.mmap(page, kPageSize, PROT_READ | PROT_WRITE | PROT_EXEC,
                            MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0),
                 int64_t(page));
        CHECK(p.mem.poke(page + 0x100, code.data(), 4 * code.size()));
        p.st.pc = page + 0x100;
        CHECK_EQ(van_run(p.cpu, &p.st, 0, &ex), VAN_EXIT_SYSCALL);
        van_profile_entry two[2] = {};
        CHECK_EQ(van_engine_profile_read(p.engine, 0, two, 2), 2);
        CHECK_EQ(two[1].file_id, 0);
        CHECK_EQ(two[1].hash, e.hash);
        CHECK_EQ(two[1].count, 1);
    }
}

int main(int argc, char** argv) { return check::run_all(argc, argv); }

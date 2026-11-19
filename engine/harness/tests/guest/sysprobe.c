/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Guest program: system calls and signals through the harness. Prints only
   results that are the same natively: file I/O in the directory argv[1],
   directory listing, shared file mappings, mprotect/mremap/brk, /proc/self,
   pipes, fork/wait, execve, signal handlers (on the alternate stack too),
   and the synchronous faults an engine raises (SIGSEGV, SIGBUS on a
   misaligned exclusive, SIGTRAP on BRK, SIGILL on UDF).
   "sysprobe abort" ends with abort(); "sysprobe child" is the exec target. */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <setjmp.h>
#include <spawn.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static sigjmp_buf jb;
static volatile sig_atomic_t got_sig, got_code;
static volatile uintptr_t got_addr, alt_lo, alt_hi, handler_sp;

static void on_fault(int sig, siginfo_t* si, void* uc) {
    (void)uc;
    got_sig = sig;
    got_code = si->si_code;
    got_addr = (uintptr_t)si->si_addr;
    siglongjmp(jb, 1);
}

static void on_usr1(int sig, siginfo_t* si, void* uc) {
    (void)si;
    (void)uc;
    volatile int local = 0;
    handler_sp = (uintptr_t)&local;
    got_sig = sig;
}

static int cmp(const void* a, const void* b) { return strcmp(*(char* const*)a, *(char* const*)b); }

static void check(const char* what, int ok) { printf("%-28s %s\n", what, ok ? "ok" : "FAIL"); }

static void fault_case(const char* name, void (*fn)(void* p), void* arg, int want_sig, int want_code,
                       uintptr_t want_addr) {
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = on_fault;
    sa.sa_flags = SA_SIGINFO | SA_NODEFER;
    sigaction(want_sig, &sa, NULL);
    got_sig = got_code = 0;
    got_addr = 0;
    if (sigsetjmp(jb, 1) == 0) fn(arg);
    printf("%-28s sig=%d code=%d addr=%s\n", name, (int)got_sig, (int)got_code,
           want_addr == 0 ? "-" : got_addr == want_addr ? "match" : "MISMATCH");
    (void)want_code;
    signal(want_sig, SIG_DFL);
}

static void do_read(void* p) { (void)*(volatile int*)p; }
static void do_write(void* p) { *(volatile int*)p = 1; }
static void do_brk(void* p) {
    (void)p;
    __builtin_trap();
}
static void do_udf(void* p) {
    (void)p;
    __asm__ volatile(".inst 0x00000000");
}
static void do_misaligned_excl(void* p) {
    uint64_t v;
    __asm__ volatile("ldaxr %0, [%1]" : "=r"(v) : "r"(p) : "memory");
}

int main(int argc, char** argv) {
    if (argc > 1 && strcmp(argv[1], "abort") == 0) {
        printf("aborting\n");
        fflush(stdout);
        abort();
    }
    if (argc > 1 && strcmp(argv[1], "writer") == 0) {
        static char block[4096];
        memset(block, 'w', sizeof block);
        for (int i = 0; i < 256; ++i)
            if (write(1, block, sizeof block) != (ssize_t)sizeof block) return 3;
        return 0;
    }
    if (argc > 1 && strcmp(argv[1], "child") == 0) {
        printf("exec child argc=%d arg2=%s env=%s\n", argc, argc > 2 ? argv[2] : "-", getenv("VAN_PROBE"));
        return 5;
    }
    const char* dir = argc > 1 ? argv[1] : ".";
    if (chdir(dir) != 0) {
        perror("chdir");
        return 1;
    }
    setvbuf(stdout, NULL, _IONBF, 0);

    /* files */
    int fd = open("probe.txt", O_CREAT | O_TRUNC | O_RDWR, 0644);
    check("open", fd >= 0);
    const char msg[] = "hello from the guest\n";
    check("write", write(fd, msg, sizeof msg - 1) == (ssize_t)(sizeof msg - 1));
    check("pwrite", pwrite(fd, "HELLO", 5, 0) == 5);
    char rb[64] = {0};
    check("lseek", lseek(fd, 6, SEEK_SET) == 6);
    check("read", read(fd, rb, 4) == 4 && memcmp(rb, "from", 4) == 0);
    check("pread", pread(fd, rb, 5, 0) == 5 && memcmp(rb, "HELLO", 5) == 0);
    struct stat st;
    check("fstat", fstat(fd, &st) == 0 && st.st_size == (off_t)(sizeof msg - 1) && S_ISREG(st.st_mode));
    check("stat", stat("probe.txt", &st) == 0 && st.st_size == (off_t)(sizeof msg - 1));
    check("ftruncate", ftruncate(fd, 8192) == 0 && fstat(fd, &st) == 0 && st.st_size == 8192);

    /* shared file mapping */
    char* m = mmap(NULL, 8192, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    check("mmap shared", m != MAP_FAILED && memcmp(m, "HELLO", 5) == 0);
    memcpy(m + 4096, "mapped", 6);
    check("msync", msync(m, 8192, MS_SYNC) == 0);
    check("read after map", pread(fd, rb, 6, 4096) == 6 && memcmp(rb, "mapped", 6) == 0);
    check("munmap", munmap(m, 8192) == 0);
    close(fd);
    check("rename", rename("probe.txt", "probe2.txt") == 0 && access("probe2.txt", R_OK) == 0);
    check("symlink", symlink("probe2.txt", "probe.lnk") == 0);
    char lb[64] = {0};
    check("readlink", readlink("probe.lnk", lb, sizeof lb) == 10 && strcmp(lb, "probe2.txt") == 0);
    check("mkdir", mkdir("sub", 0755) == 0);

    /* directory listing */
    DIR* d = opendir(".");
    char* names[16];
    int n = 0;
    struct dirent* de;
    while (d && (de = readdir(d)) && n < 16)
        if (de->d_name[0] != '.') names[n++] = strdup(de->d_name);
    if (d) closedir(d);
    qsort(names, (size_t)n, sizeof names[0], cmp);
    printf("listing:");
    for (int i = 0; i < n; ++i) printf(" %s", names[i]);
    printf("\n");
    unlink("probe.lnk");
    unlink("probe2.txt");
    rmdir("sub");

    /* anonymous memory */
    const long pg = sysconf(_SC_PAGESIZE);
    char* a = mmap(NULL, 4 * (size_t)pg, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    check("mmap anon", a != MAP_FAILED && a[0] == 0 && a[4 * pg - 1] == 0);
    for (int i = 0; i < 4 * pg; ++i) a[i] = (char)i;
    char* b = mremap(a, 4 * (size_t)pg, 64 * (size_t)pg, MREMAP_MAYMOVE);
    check("mremap grow", b != MAP_FAILED && b[3 * pg + 5] == (char)(3 * pg + 5) && b[40 * pg] == 0);
    check("mprotect ro", mprotect(b, (size_t)pg, PROT_READ) == 0);
    fault_case("write to read-only page", do_write, b, SIGSEGV, SEGV_ACCERR, (uintptr_t)b);
    check("mprotect none", mprotect(b + pg, (size_t)pg, PROT_NONE) == 0);
    fault_case("read of PROT_NONE page", do_read, b + pg, SIGSEGV, SEGV_ACCERR, (uintptr_t)(b + pg));
    check("munmap middle", munmap(b + 2 * pg, (size_t)pg) == 0);
    fault_case("read of unmapped page", do_read, b + 2 * pg + 8, SIGSEGV, SEGV_MAPERR, (uintptr_t)(b + 2 * pg + 8));
    munmap(b, 64 * (size_t)pg);
    char* s0 = sbrk(0);
    check("sbrk grow", sbrk(1 << 20) == s0 && ((char*)sbrk(0) - s0) == (1 << 20));
    memset(s0, 7, 1 << 20);
    check("sbrk shrink", sbrk(-(1 << 20)) != (void*)-1 && sbrk(0) == s0);
    void* big = malloc(64 << 20);
    check("malloc 64 MiB", big != NULL);
    memset(big, 1, 64 << 20);
    free(big);

    /* faults from the engine */
    static uint64_t words[4] __attribute__((aligned(16)));
    fault_case("brk (__builtin_trap)", do_brk, NULL, SIGTRAP, TRAP_BRKPT, 0);
    fault_case("udf", do_udf, NULL, SIGILL, ILL_ILLOPC, 0);
    /* Crossing a 16-byte granule: an alignment fault with or without
       FEAT_LSE2 (the profile has none; hosts with it allow less). */
    fault_case("misaligned ldaxr", do_misaligned_excl, (char*)words + 12, SIGBUS, BUS_ADRALN,
               (uintptr_t)((char*)words + 12));

    /* signals: raise, handler return through the restorer, the alternate stack */
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = on_usr1;
    sa.sa_flags = SA_SIGINFO;
    sigaction(SIGUSR1, &sa, NULL);
    got_sig = 0;
    raise(SIGUSR1);
    check("raise SIGUSR1", got_sig == SIGUSR1);
    stack_t ss;
    ss.ss_sp = malloc(65536);
    ss.ss_size = 65536;
    ss.ss_flags = 0;
    alt_lo = (uintptr_t)ss.ss_sp;
    alt_hi = alt_lo + 65536;
    check("sigaltstack", sigaltstack(&ss, NULL) == 0);
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigaction(SIGUSR2, &sa, NULL);
    got_sig = 0;
    kill(getpid(), SIGUSR2);
    check("handler on altstack", got_sig == SIGUSR2 && handler_sp > alt_lo && handler_sp < alt_hi);
    sigset_t set, old;
    sigemptyset(&set);
    sigaddset(&set, SIGUSR1);
    sigprocmask(SIG_BLOCK, &set, &old);
    got_sig = 0;
    raise(SIGUSR1);
    sigset_t pend;
    sigpending(&pend);
    check("blocked signal pending", got_sig == 0 && sigismember(&pend, SIGUSR1));
    sigprocmask(SIG_SETMASK, &old, NULL);
    check("delivered on unblock", got_sig == SIGUSR1);

    /* /proc/self */
    char exe[512] = {0};
    const ssize_t el = readlink("/proc/self/exe", exe, sizeof exe - 1);
    const char* base = el > 0 ? strrchr(exe, '/') : NULL;
    check("/proc/self/exe", base && strcmp(base + 1, "harness_guest_sysprobe") == 0);
    FILE* maps = fopen("/proc/self/maps", "r");
    int stack_line = 0;
    char line[512];
    while (maps && fgets(line, sizeof line, maps))
        if (strstr(line, "[stack]")) stack_line = 1;
    if (maps) fclose(maps);
    check("/proc/self/maps [stack]", stack_line);

    /* system information */
    struct utsname u;
    check("uname", uname(&u) == 0 && strcmp(u.sysname, "Linux") == 0 && strcmp(u.machine, "aarch64") == 0);
    unsigned char rnd[64];
    check("getrandom", getrandom(rnd, sizeof rnd, 0) == (ssize_t)sizeof rnd);
    struct timespec t0, t1, nap = {0, 2000000};
    clock_gettime(CLOCK_MONOTONIC, &t0);
    nanosleep(&nap, NULL);
    clock_gettime(CLOCK_MONOTONIC, &t1);
    check("nanosleep 2 ms", (t1.tv_sec - t0.tv_sec) * 1000000000L + (t1.tv_nsec - t0.tv_nsec) >= 2000000);
    char cwd[512];
    check("getcwd", getcwd(cwd, sizeof cwd) != NULL && strlen(cwd) > 0);
    check("getpid/gettid", getpid() == gettid());

    /* pipes, fork, exec */
    int p[2];
    check("pipe", pipe(p) == 0);
    const pid_t pid = fork();
    if (pid == 0) {
        close(p[0]);
        const char cm[] = "child says hi";
        _exit(write(p[1], cm, sizeof cm) == (ssize_t)sizeof cm ? 7 : 8);
    }
    close(p[1]);
    char cb[32] = {0};
    check("read from child", read(p[0], cb, sizeof cb) > 0 && strcmp(cb, "child says hi") == 0);
    int status = 0;
    check("waitpid", waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 7);
    const pid_t pid2 = fork();
    if (pid2 == 0) {
        char* const av[] = {argv[0], "child", "x", NULL};
        char* const ev[] = {"VAN_PROBE=yes", NULL};
        execve("/proc/self/exe", av, ev);
        _exit(99);
    }
    waitpid(pid2, &status, 0);
    check("execve child status", WIFEXITED(status) && WEXITSTATUS(status) == 5);
    const pid_t pid3 = fork();
    if (pid3 == 0) abort();
    waitpid(pid3, &status, 0);
    check("child killed by SIGABRT", WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT);
    /* posix_spawn (glibc: clone with CLONE_VM | CLONE_VFORK): the parent
       must resume at the child's exec, or this 1 MiB pipe write deadlocks. */
    int sp[2];
    check("pipe for spawn", pipe(sp) == 0);
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_adddup2(&fa, sp[1], 1);
    posix_spawn_file_actions_addclose(&fa, sp[0]);
    char* const wav[] = {argv[0], "writer", NULL};
    pid_t wpid = -1;
    const int sr = posix_spawn(&wpid, "/proc/self/exe", &fa, NULL, wav, environ);
    close(sp[1]);
    size_t total = 0;
    char rbuf[8192];
    ssize_t got;
    while ((got = read(sp[0], rbuf, sizeof rbuf)) > 0) total += (size_t)got;
    close(sp[0]);
    check("posix_spawn", sr == 0 && waitpid(wpid, &status, 0) == wpid && WIFEXITED(status) &&
                             WEXITSTATUS(status) == 0 && total == 1u << 20);
    posix_spawn_file_actions_destroy(&fa);
    printf("errno ENOENT %d\n", open("/nonexistent/file", O_RDONLY) < 0 ? errno : 0);
    return 0;
}

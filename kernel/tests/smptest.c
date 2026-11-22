// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * smptest: the threads of one process on several CPUs at once. Every case
 * keeps to what the arm64 Linux user ABI guarantees, so the program passes
 * unchanged on a native arm64 Linux host; on one CPU the threads take
 * turns. Prints "SMPTEST <case> ok" per case, or "SMPTEST <case> FAIL:
 * <why>", and "SMPTEST all ok" when every case passed (exit status 0).
 *
 *   smptest [--expect-cpus N]
 *
 * Cases:
 *   cpus          N online and usable CPUs (--expect-cpus) and that many
 *                 threads that spin without system calls seen on N
 *                 different CPUs (without --expect-cpus: on as many as
 *                 the process may use, at most 4)
 *   atomics       counters of LSE atomics, LDAXR/STLXR loops and a mutex
 *                 from every thread come out exact
 *   futex         pairs of threads hand a word back and forth with
 *                 FUTEX_WAIT/FUTEX_WAKE
 *   signals       threads send signals to threads that spin in user code
 *                 (on other CPUs: an interrupt between CPUs), every one
 *                 handled
 *   tlb-remap     a page moved over the one readers load from (mremap):
 *                 a reader that saw the new generation never reads the
 *                 old page
 *   tlb-protect   a page made inaccessible (mprotect): a reader that saw
 *                 that generation faults on it
 *   code-remap    the same with a code page the readers call
 *   code-inplace  code rewritten in place with DC CVAU, DSB, IC IVAU, DSB,
 *                 ISB, then a generation published; callers that saw it
 *                 and executed ISB run that version or a newer one
 *                 (Arm ARM B2.2.5), also with W^X toggling (mprotect)
 *   mm-churn      threads map, write, protect, check and unmap memory of
 *                 one address space at once, regions that span page tables
 *   fork-cow      a process forks while its threads write: the child's
 *                 copy never changes, and every write reads back
 */
#define _GNU_SOURCE
#include <errno.h>
#include <linux/futex.h>
#include <pthread.h>
#include <sched.h>
#include <setjmp.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define MAX_THREADS 16
#define PAGE 4096ul

static int failures;
static int online, ncpus;
static int nthreads;

static uint64_t now_ns(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static void report(const char *name, int ok, const char *why)
{
	if (ok) {
		printf("SMPTEST %s ok\n", name);
	} else {
		printf("SMPTEST %s FAIL: %s\n", name, why);
		failures++;
	}
	fflush(stdout);
}

static void die(const char *what)
{
	printf("SMPTEST FAIL: %s: %s\n", what, strerror(errno));
	fflush(stdout);
	_exit(1);
}

static void start(pthread_t *t, void *(*fn)(void *), void *arg)
{
	int err = pthread_create(t, NULL, fn, arg);

	if (err) {
		errno = err;
		die("pthread_create");
	}
}

/* ---- faults the readers expect (a page moved or protected meanwhile) ---- */

static __thread sigjmp_buf fault_jmp;
static __thread volatile int fault_armed;

static void on_fault(int sig, siginfo_t *si, void *ctx)
{
	(void)ctx;
	if (fault_armed) {
		fault_armed = 0;
		siglongjmp(fault_jmp, 1);
	}
	printf("SMPTEST FAIL: unexpected signal %d at %p\n", sig, si->si_addr);
	fflush(stdout);
	_exit(1);
}

/* Loads *p: 0 and *out, or 1 when the load faulted */
static int try_load(volatile uint64_t *p, uint64_t *out)
{
	if (sigsetjmp(fault_jmp, 0)) {
		fault_armed = 0;
		return 1;
	}
	fault_armed = 1;
	*out = *p;
	fault_armed = 0;
	return 0;
}

typedef uint32_t (*code_fn)(void);

/* Calls fn: 0 and its result in *out, or 1 when the call faulted */
static int try_call(code_fn fn, uint32_t *out)
{
	if (sigsetjmp(fault_jmp, 0)) {
		fault_armed = 0;
		return 1;
	}
	fault_armed = 1;
	*out = fn();
	fault_armed = 0;
	return 0;
}

static inline void isb(void)
{
	__asm__ volatile("isb" ::: "memory");
}

/* The cache maintenance of new code at p (the architecture's sequence) */
static void sync_code(void *p, size_t len)
{
	uint64_t ctr;
	uintptr_t a, end = (uintptr_t)p + len, dline, iline;

	__asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
	dline = 4ul << ((ctr >> 16) & 15);
	iline = 4ul << (ctr & 15);
	for (a = (uintptr_t)p & ~(dline - 1); a < end; a += dline)
		__asm__ volatile("dc cvau, %0" ::"r"(a) : "memory");
	__asm__ volatile("dsb ish" ::: "memory");
	for (a = (uintptr_t)p & ~(iline - 1); a < end; a += iline)
		__asm__ volatile("ic ivau, %0" ::"r"(a) : "memory");
	__asm__ volatile("dsb ish\n\tisb" ::: "memory");
}

/* movz w0, #k; ret */
static void write_code(volatile uint32_t *p, uint32_t k)
{
	p[0] = 0x52800000u | ((k & 0xffffu) << 5);
	p[1] = 0xd65f03c0u;
}

static int futex(volatile uint32_t *uaddr, int op, uint32_t val, const struct timespec *ts)
{
	return (int)syscall(SYS_futex, uaddr, op, val, ts, NULL, 0);
}

/* ---- cpus ---- */

static volatile int cpus_stop;
static volatile uint64_t cpus_seen[MAX_THREADS];

static void *cpus_thread(void *arg)
{
	volatile uint64_t *seen = arg;
	unsigned int i = 0;

	while (!cpus_stop) {
		/* sched_getcpu() is a system call here only once in a while */
		if ((++i & 0xfff) == 0) {
			int cpu = sched_getcpu();

			if (cpu >= 0 && cpu < 64)
				*seen |= 1ull << cpu;
		}
	}
	return NULL;
}

static void case_cpus(int expect)
{
	pthread_t t[MAX_THREADS];
	/* without an expected count: at most 4 (a shared host may be busy) */
	int n = expect > 0 ? expect : (ncpus < 4 ? ncpus : 4), i, bits = 0;
	uint64_t all = 0, t0 = now_ns();
	char why[160];

	if (n > MAX_THREADS)
		n = MAX_THREADS;
	if (expect > 0 && (online != expect || ncpus != expect)) {
		snprintf(why, sizeof(why), "%d CPUs online, %d usable, expected %d", online, ncpus, expect);
		report("cpus", 0, why);
		return;
	}
	for (i = 0; i < n; i++)
		start(&t[i], cpus_thread, (void *)&cpus_seen[i]);
	/* the threads spread over the CPUs (the scheduler balances them) */
	while (now_ns() - t0 < 20000000000ull) {
		all = 0;
		for (i = 0; i < n; i++)
			all |= cpus_seen[i];
		bits = __builtin_popcountll(all);
		if (bits >= n)
			break;
		usleep(10000);
	}
	cpus_stop = 1;
	for (i = 0; i < n; i++)
		pthread_join(t[i], NULL);
	snprintf(why, sizeof(why), "%d spinning threads ran on %d CPUs (mask 0x%llx)", n, bits,
		 (unsigned long long)all);
	report("cpus", bits >= n, why);
}

/* ---- atomics ---- */

#define ATOMIC_ITERS 200000

static uint64_t lse_counter, llsc_counter, mutex_counter;
static pthread_mutex_t counter_mutex = PTHREAD_MUTEX_INITIALIZER;

static void llsc_add(uint64_t *p)
{
	uint64_t v;
	uint32_t fail;

	__asm__ volatile("1: ldaxr %0, [%2]\n\t"
			 "add %0, %0, #1\n\t"
			 "stlxr %w1, %0, [%2]\n\t"
			 "cbnz %w1, 1b"
			 : "=&r"(v), "=&r"(fail)
			 : "r"(p)
			 : "memory");
}

static void *atomics_thread(void *arg)
{
	int i;

	(void)arg;
	for (i = 0; i < ATOMIC_ITERS; i++) {
		__atomic_fetch_add(&lse_counter, 1, __ATOMIC_SEQ_CST);
		llsc_add(&llsc_counter);
		if ((i & 63) == 0) {
			pthread_mutex_lock(&counter_mutex);
			mutex_counter++;
			pthread_mutex_unlock(&counter_mutex);
		}
	}
	return NULL;
}

static void case_atomics(void)
{
	pthread_t t[MAX_THREADS];
	uint64_t want = (uint64_t)nthreads * ATOMIC_ITERS;
	uint64_t want_mutex = (uint64_t)nthreads * ((ATOMIC_ITERS + 63) / 64);
	char why[160];
	int i;

	for (i = 0; i < nthreads; i++)
		start(&t[i], atomics_thread, NULL);
	for (i = 0; i < nthreads; i++)
		pthread_join(t[i], NULL);
	snprintf(why, sizeof(why), "LSE %llu, LL/SC %llu (want %llu), mutex %llu (want %llu)",
		 (unsigned long long)lse_counter, (unsigned long long)llsc_counter,
		 (unsigned long long)want, (unsigned long long)mutex_counter,
		 (unsigned long long)want_mutex);
	report("atomics", lse_counter == want && llsc_counter == want && mutex_counter == want_mutex, why);
}

/* ---- futex ---- */

#define FUTEX_ROUNDS 4000

struct futex_pair {
	volatile uint32_t word;
	int rounds_a, rounds_b;
	int timeouts;
};

static const struct timespec futex_wait_max = { 5, 0 };

/* Waits until *w != val, at most deadline (counts its 5 s waits that ran out) */
static int futex_wait_change(volatile uint32_t *w, uint32_t val, int *timeouts, uint64_t deadline)
{
	while (__atomic_load_n(w, __ATOMIC_ACQUIRE) == val) {
		if (now_ns() > deadline)
			return -1;
		if (futex(w, FUTEX_WAIT_PRIVATE, val, &futex_wait_max) && errno == ETIMEDOUT)
			(*timeouts)++;
	}
	return 0;
}

static void *futex_a(void *arg)
{
	struct futex_pair *p = arg;
	uint64_t deadline = now_ns() + 60000000000ull;
	int i;

	for (i = 0; i < FUTEX_ROUNDS; i++) {
		__atomic_store_n(&p->word, 1, __ATOMIC_RELEASE);
		futex(&p->word, FUTEX_WAKE_PRIVATE, 1, NULL);
		if (futex_wait_change(&p->word, 1, &p->timeouts, deadline))
			break;
		p->rounds_a++;
	}
	return NULL;
}

static void *futex_b(void *arg)
{
	struct futex_pair *p = arg;
	uint64_t deadline = now_ns() + 60000000000ull;
	int i;

	for (i = 0; i < FUTEX_ROUNDS; i++) {
		if (futex_wait_change(&p->word, 0, &p->timeouts, deadline))
			break;
		p->rounds_b++;
		__atomic_store_n(&p->word, 0, __ATOMIC_RELEASE);
		futex(&p->word, FUTEX_WAKE_PRIVATE, 1, NULL);
	}
	return NULL;
}

static void case_futex(void)
{
	struct futex_pair pairs[MAX_THREADS / 2];
	pthread_t t[MAX_THREADS];
	int npairs = nthreads / 2, i, ok = 1, timeouts = 0;
	char why[160];

	memset(pairs, 0, sizeof(pairs));
	for (i = 0; i < npairs; i++) {
		start(&t[2 * i], futex_a, &pairs[i]);
		start(&t[2 * i + 1], futex_b, &pairs[i]);
	}
	for (i = 0; i < 2 * npairs; i++)
		pthread_join(t[i], NULL);
	for (i = 0; i < npairs; i++) {
		ok &= pairs[i].rounds_a == FUTEX_ROUNDS && pairs[i].rounds_b == FUTEX_ROUNDS;
		timeouts += pairs[i].timeouts;
	}
	snprintf(why, sizeof(why), "%d pairs, pair 0: %d and %d of %d rounds, %d waits ran out of their 5 s",
		 npairs, pairs[0].rounds_a, pairs[0].rounds_b, FUTEX_ROUNDS, timeouts);
	/* a wake-up is never lost: no wait needs its timeout */
	report("futex", ok && timeouts == 0, why);
}

/* ---- signals ---- */

#define SIGNALS_EACH 300

static __thread volatile uint64_t *handled_slot;
static volatile uint64_t handled[MAX_THREADS];
static volatile int spinners_stop;
static pid_t spinner_tid[MAX_THREADS];
static volatile int spinners_ready;

static void on_usr1(int sig)
{
	(void)sig;
	if (handled_slot)
		__atomic_fetch_add(handled_slot, 1, __ATOMIC_RELEASE);
}

static void *spinner(void *arg)
{
	int i = (int)(intptr_t)arg;
	volatile uint64_t n = 0;

	handled_slot = &handled[i];
	spinner_tid[i] = (pid_t)syscall(SYS_gettid);
	__atomic_fetch_add(&spinners_ready, 1, __ATOMIC_RELEASE);
	/* user code only: the signal must interrupt it */
	while (!spinners_stop)
		n = n + 1;
	return NULL;
}

struct sender {
	int first, count, lost;
};

static void *sender(void *arg)
{
	struct sender *s = arg;
	int k, j;

	for (k = 0; k < SIGNALS_EACH; k++) {
		for (j = s->first; j < s->first + s->count; j++) {
			uint64_t before = __atomic_load_n(&handled[j], __ATOMIC_ACQUIRE);
			uint64_t t0 = now_ns();

			if (syscall(SYS_tgkill, getpid(), spinner_tid[j], SIGUSR1))
				die("tgkill");
			while (__atomic_load_n(&handled[j], __ATOMIC_ACQUIRE) == before) {
				if (now_ns() - t0 > 5000000000ull) {
					s->lost++;
					break;
				}
				sched_yield();
			}
		}
	}
	return NULL;
}

static void case_signals(void)
{
	pthread_t spin[MAX_THREADS], send[MAX_THREADS];
	struct sender senders[MAX_THREADS];
	int nspin = nthreads / 2, nsend = nthreads - nspin, i, lost = 0, ok = 1;
	struct sigaction sa;
	char why[160];

	if (nspin < 1)
		nspin = 1;
	if (nsend > nspin)
		nsend = nspin;
	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = on_usr1;
	sa.sa_flags = SA_RESTART;
	sigaction(SIGUSR1, &sa, NULL);
	for (i = 0; i < nspin; i++)
		start(&spin[i], spinner, (void *)(intptr_t)i);
	while (__atomic_load_n(&spinners_ready, __ATOMIC_ACQUIRE) < nspin)
		sched_yield();
	/* each sender signals its own spinners, one after the other */
	for (i = 0; i < nsend; i++) {
		senders[i].first = i * nspin / nsend;
		senders[i].count = (i + 1) * nspin / nsend - senders[i].first;
		senders[i].lost = 0;
		start(&send[i], sender, &senders[i]);
	}
	for (i = 0; i < nsend; i++) {
		pthread_join(send[i], NULL);
		lost += senders[i].lost;
	}
	spinners_stop = 1;
	for (i = 0; i < nspin; i++)
		pthread_join(spin[i], NULL);
	for (i = 0; i < nspin; i++)
		ok &= handled[i] == SIGNALS_EACH;
	snprintf(why, sizeof(why), "%d spinners, %d senders: spinner 0 handled %llu of %d, %d not handled in 5 s",
		 nspin, nsend, (unsigned long long)handled[0], SIGNALS_EACH, lost);
	report("signals", ok && !lost, why);
}

/* ---- tlb-remap, tlb-protect, code-remap ---- */

#define REMAPS 400
#define PROTECTS 400

static volatile uint64_t *shared_page;
static volatile uint64_t gen;
static volatile int readers_stop;
static volatile int reader_errors;
static volatile uint64_t reader_reads, reader_faults;

/* readers of tlb-remap: what they load is never older than the generation */
static void *remap_reader(void *arg)
{
	unsigned int i = 0;

	(void)arg;
	while (!readers_stop) {
		uint64_t g = __atomic_load_n(&gen, __ATOMIC_ACQUIRE), v;

		if (try_load(shared_page, &v)) {
			__atomic_fetch_add(&reader_faults, 1, __ATOMIC_RELAXED);
		} else {
			__atomic_fetch_add(&reader_reads, 1, __ATOMIC_RELAXED);
			if (v < g || v > REMAPS)
				__atomic_fetch_add(&reader_errors, 1, __ATOMIC_RELAXED);
		}
		if ((++i & 63) == 0)
			sched_yield();
	}
	return NULL;
}

/* A page at a scratch address holding value (data) or code returning it */
static void *new_page(uint64_t value, int code)
{
	void *p = mmap(NULL, PAGE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);

	if (p == MAP_FAILED)
		die("mmap");
	if (code) {
		write_code(p, (uint32_t)value);
		sync_code(p, 8);
		if (mprotect(p, PAGE, PROT_READ | PROT_EXEC))
			die("mprotect");
	} else {
		*(volatile uint64_t *)p = value;
	}
	return p;
}

static void run_readers(void *(*fn)(void *), pthread_t *t, int n)
{
	int i;

	readers_stop = 0;
	reader_errors = 0;
	reader_reads = 0;
	reader_faults = 0;
	for (i = 0; i < n; i++)
		start(&t[i], fn, NULL);
}

static void stop_readers(pthread_t *t, int n)
{
	int i;

	readers_stop = 1;
	for (i = 0; i < n; i++)
		pthread_join(t[i], NULL);
}

static void case_tlb_remap(void)
{
	pthread_t t[MAX_THREADS];
	int n = nthreads - 1, k;
	char why[200];

	shared_page = new_page(1, 0);
	gen = 1;
	run_readers(remap_reader, t, n);
	for (k = 2; k <= REMAPS; k++) {
		void *p = new_page((uint64_t)k, 0);

		/* replaces the readers' page; the old one is freed */
		if (mremap(p, PAGE, PAGE, MREMAP_MAYMOVE | MREMAP_FIXED, (void *)shared_page) == MAP_FAILED)
			die("mremap");
		__atomic_store_n(&gen, (uint64_t)k, __ATOMIC_RELEASE);
		if ((k & 7) == 0)
			usleep(100);
	}
	usleep(20000);
	stop_readers(t, n);
	snprintf(why, sizeof(why), "%d readers: %llu loads, %llu faults, %d loads older than the generation they saw",
		 n, (unsigned long long)reader_reads, (unsigned long long)reader_faults, reader_errors);
	report("tlb-remap", !reader_errors && reader_reads, why);
	munmap((void *)shared_page, PAGE);
}

/* readers of tlb-protect: a load that the generation says is protected faults */
static void *protect_reader(void *arg)
{
	unsigned int i = 0;

	(void)arg;
	while (!readers_stop) {
		uint64_t g = __atomic_load_n(&gen, __ATOMIC_ACQUIRE), v;
		int faulted = try_load(shared_page, &v);

		if (faulted)
			__atomic_fetch_add(&reader_faults, 1, __ATOMIC_RELAXED);
		else
			__atomic_fetch_add(&reader_reads, 1, __ATOMIC_RELAXED);
		if (!faulted && (g & 1) && __atomic_load_n(&gen, __ATOMIC_ACQUIRE) == g)
			__atomic_fetch_add(&reader_errors, 1, __ATOMIC_RELAXED);
		if ((++i & 63) == 0)
			sched_yield();
	}
	return NULL;
}

static void case_tlb_protect(void)
{
	pthread_t t[MAX_THREADS];
	int n = nthreads - 1, k;
	char why[200];

	shared_page = new_page(1, 0);
	gen = 0;
	run_readers(protect_reader, t, n);
	for (k = 0; k < PROTECTS; k++) {
		if (mprotect((void *)shared_page, PAGE, PROT_NONE))
			die("mprotect");
		__atomic_store_n(&gen, 2ull * k + 1, __ATOMIC_RELEASE);
		usleep(200);
		__atomic_store_n(&gen, 2ull * k + 2, __ATOMIC_RELEASE);
		if (mprotect((void *)shared_page, PAGE, PROT_READ | PROT_WRITE))
			die("mprotect");
		usleep(100);
	}
	stop_readers(t, n);
	snprintf(why, sizeof(why), "%d readers: %llu loads, %llu faults, %d loads of a protected page", n,
		 (unsigned long long)reader_reads, (unsigned long long)reader_faults, reader_errors);
	report("tlb-protect", !reader_errors && reader_faults && reader_reads, why);
	munmap((void *)shared_page, PAGE);
}

static void *code_reader(void *arg)
{
	unsigned int i = 0;

	(void)arg;
	while (!readers_stop) {
		uint64_t g = __atomic_load_n(&gen, __ATOMIC_ACQUIRE);
		uint32_t r;

		isb();
		if (try_call((code_fn)(uintptr_t)shared_page, &r)) {
			__atomic_fetch_add(&reader_faults, 1, __ATOMIC_RELAXED);
		} else {
			__atomic_fetch_add(&reader_reads, 1, __ATOMIC_RELAXED);
			if (r < g || r > REMAPS)
				__atomic_fetch_add(&reader_errors, 1, __ATOMIC_RELAXED);
		}
		if ((++i & 63) == 0)
			sched_yield();
	}
	return NULL;
}

static void case_code_remap(void)
{
	pthread_t t[MAX_THREADS];
	int n = nthreads - 1, k;
	char why[200];

	shared_page = new_page(1, 1);
	gen = 1;
	run_readers(code_reader, t, n);
	for (k = 2; k <= REMAPS; k++) {
		void *p = new_page((uint64_t)k, 1);

		if (mremap(p, PAGE, PAGE, MREMAP_MAYMOVE | MREMAP_FIXED, (void *)shared_page) == MAP_FAILED)
			die("mremap");
		__atomic_store_n(&gen, (uint64_t)k, __ATOMIC_RELEASE);
		if ((k & 7) == 0)
			usleep(100);
	}
	usleep(20000);
	stop_readers(t, n);
	snprintf(why, sizeof(why), "%d callers: %llu calls, %llu faults, %d results older than the generation they saw",
		 n, (unsigned long long)reader_reads, (unsigned long long)reader_faults, reader_errors);
	report("code-remap", !reader_errors && reader_reads, why);
	munmap((void *)shared_page, PAGE);
}

/* ---- code-inplace ---- */

#define REWRITES 2000

static volatile int toggling;

static void code_inplace_once(const char *name, int toggle)
{
	pthread_t t[MAX_THREADS];
	int n = nthreads - 1, k;
	char why[200];
	void *p = mmap(NULL, PAGE, PROT_READ | PROT_WRITE | (toggle ? 0 : PROT_EXEC),
		       MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);

	if (p == MAP_FAILED)
		die("mmap");
	shared_page = p;
	write_code(p, 1);
	sync_code(p, 8);
	if (toggle && mprotect(p, PAGE, PROT_READ | PROT_EXEC))
		die("mprotect");
	gen = 1;
	toggling = toggle;
	run_readers(code_reader, t, n);
	for (k = 2; k <= REWRITES; k++) {
		if (toggle && mprotect(p, PAGE, PROT_READ | PROT_WRITE))
			die("mprotect");
		write_code(p, (uint32_t)(k > REMAPS ? REMAPS : k));
		sync_code(p, 8);
		if (toggle && mprotect(p, PAGE, PROT_READ | PROT_EXEC))
			die("mprotect");
		__atomic_store_n(&gen, (uint64_t)(k > REMAPS ? REMAPS : k), __ATOMIC_RELEASE);
		if ((k & 15) == 0)
			sched_yield();
	}
	usleep(20000);
	stop_readers(t, n);
	snprintf(why, sizeof(why), "%d callers: %llu calls, %llu faults, %d results older than the generation they saw",
		 n, (unsigned long long)reader_reads, (unsigned long long)reader_faults, reader_errors);
	report(name, !reader_errors && reader_reads && (toggle || !reader_faults), why);
	munmap(p, PAGE);
}

static void case_code_inplace(void)
{
	code_inplace_once("code-inplace", 0);
	code_inplace_once("code-inplace-wx", 1);
}

/* ---- mm-churn ---- */

#define CHURN_ROUNDS 150

static volatile int churn_errors;

static void *churn_thread(void *arg)
{
	uintptr_t seed = (uintptr_t)arg * 2654435761u + 1;
	int r;

	for (r = 0; r < CHURN_ROUNDS; r++) {
		/* 1 to 4 pages, or 3 MiB touched sparsely (its page tables) */
		size_t len = (r % 10 == 9) ? (3ul << 20) : PAGE * (1 + (seed >> 7) % 4);
		size_t step = len > 4 * PAGE ? 64 * PAGE : PAGE, off;
		volatile uint64_t *p = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
		uint64_t tag = seed ^ ((uint64_t)r << 32);

		seed = seed * 6364136223846793005ull + 1442695040888963407ull;
		if (p == MAP_FAILED)
			die("mmap");
		for (off = 0; off < len; off += step)
			p[off / 8] = tag + off;
		if (mprotect((void *)p, len, PROT_READ))
			die("mprotect");
		for (off = 0; off < len; off += step)
			if (p[off / 8] != tag + off)
				__atomic_fetch_add(&churn_errors, 1, __ATOMIC_RELAXED);
		if (mprotect((void *)p, len, PROT_READ | PROT_WRITE))
			die("mprotect");
		for (off = 0; off < len; off += step)
			p[off / 8] = ~(tag + off);
		if (madvise((void *)p, len, MADV_DONTNEED))
			die("madvise");
		for (off = 0; off < len; off += step)
			if (p[off / 8] != 0)
				__atomic_fetch_add(&churn_errors, 1, __ATOMIC_RELAXED);
		if (munmap((void *)p, len))
			die("munmap");
	}
	return NULL;
}

static void case_mm_churn(void)
{
	pthread_t t[MAX_THREADS];
	char why[120];
	int i;

	for (i = 0; i < nthreads; i++)
		start(&t[i], churn_thread, (void *)(uintptr_t)i);
	for (i = 0; i < nthreads; i++)
		pthread_join(t[i], NULL);
	snprintf(why, sizeof(why), "%d threads, %d rounds each: %d wrong values", nthreads, CHURN_ROUNDS,
		 churn_errors);
	report("mm-churn", !churn_errors, why);
}

/* ---- fork-cow ---- */

#define FORKS 40

/* one slot per writer, a cache line apart, all in one page */
static volatile uint64_t *cow_page;
static volatile int writers_stop;
static volatile int writer_errors;

static void *cow_writer(void *arg)
{
	volatile uint64_t *slot = cow_page + (uintptr_t)arg * 8;
	uint64_t v = 0;

	while (!writers_stop) {
		*slot = ++v;
		if (*slot != v)
			__atomic_fetch_add(&writer_errors, 1, __ATOMIC_RELAXED);
		if ((v & 255) == 0)
			sched_yield();
	}
	return NULL;
}

static void case_fork_cow(void)
{
	pthread_t t[MAX_THREADS];
	int n = nthreads - 1, i, f, child_errors = 0;
	char why[200];

	cow_page = mmap(NULL, PAGE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (cow_page == MAP_FAILED)
		die("mmap");
	writers_stop = 0;
	for (i = 0; i < n; i++)
		start(&t[i], cow_writer, (void *)(uintptr_t)i);
	for (f = 0; f < FORKS; f++) {
		int status;
		pid_t pid;

		usleep(2000);
		pid = fork();
		if (pid < 0)
			die("fork");
		if (pid == 0) {
			uint64_t a[MAX_THREADS], b, t0 = now_ns();
			int j, bad = 0;

			/* the copy is the parent's memory at the fork, and stays so */
			for (j = 0; j < n; j++)
				a[j] = cow_page[j * 8];
			while (now_ns() - t0 < 20000000ull)
				;
			for (j = 0; j < n; j++) {
				b = cow_page[j * 8];
				bad |= b != a[j];
			}
			_exit(bad ? 2 : 0);
		}
		if (waitpid(pid, &status, 0) != pid)
			die("waitpid");
		if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
			child_errors++;
	}
	writers_stop = 1;
	for (i = 0; i < n; i++)
		pthread_join(t[i], NULL);
	snprintf(why, sizeof(why), "%d writers, %d forks: %d children saw their copy change, %d writes did not read back",
		 n, FORKS, child_errors, writer_errors);
	report("fork-cow", !child_errors && !writer_errors, why);
	munmap((void *)cow_page, PAGE);
}

static void on_alarm(int sig)
{
	(void)sig;
	static const char msg[] = "SMPTEST FAIL: timeout\n";
	if (write(1, msg, sizeof(msg) - 1) < 0) {
	}
	_exit(1);
}

int main(int argc, char **argv)
{
	struct sigaction sa;
	int expect = 0, i;

	for (i = 1; i < argc; i++) {
		if (strcmp(argv[i], "--expect-cpus") == 0 && i + 1 < argc) {
			expect = atoi(argv[++i]);
		} else {
			fprintf(stderr, "usage: smptest [--expect-cpus N]\n");
			return 2;
		}
	}
	/* the CPUs this process may run on (a native host may limit them) */
	{
		cpu_set_t set;

		online = (int)sysconf(_SC_NPROCESSORS_ONLN);
		ncpus = sched_getaffinity(0, sizeof(set), &set) == 0 ? CPU_COUNT(&set) : online;
	}
	/* twice the CPUs, at least 4: more threads than CPUs, and pairs */
	nthreads = ncpus * 2;
	if (nthreads < 4)
		nthreads = 4;
	if (nthreads > MAX_THREADS)
		nthreads = MAX_THREADS;
	printf("SMPTEST %d CPUs online, %d usable, %d threads\n", online, ncpus, nthreads);
	fflush(stdout);

	signal(SIGALRM, on_alarm);
	alarm(240);
	memset(&sa, 0, sizeof(sa));
	sa.sa_sigaction = on_fault;
	sa.sa_flags = SA_SIGINFO | SA_NODEFER;
	sigaction(SIGSEGV, &sa, NULL);
	sigaction(SIGBUS, &sa, NULL);

	case_cpus(expect);
	case_atomics();
	case_futex();
	case_signals();
	case_tlb_remap();
	case_tlb_protect();
	case_code_remap();
	case_code_inplace();
	case_mm_churn();
	case_fork_cow();
	if (failures) {
		printf("SMPTEST %d cases failed\n", failures);
		return 1;
	}
	printf("SMPTEST all ok\n");
	return 0;
}

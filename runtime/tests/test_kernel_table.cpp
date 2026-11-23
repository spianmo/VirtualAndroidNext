// SPDX-License-Identifier: GPL-2.0-or-later
//
// van-kernel-table-test: the freestanding kernel refuses a bridge table it
// cannot use (kernel/README.md, "The freestanding image"): its entry point
// returns -EPROTO and calls none of the table's slots. The real image is
// loaded three times, as the loader would (src/kernel_image.h): with a
// window at 2^41, with one at 0x70_0000_0000 (below 2^39, where an
// iPhone's host places it), both usable, and with one below 2^38 (where
// the kernel's user address space would be too small); each case calls the
// entry in a child process with a table that differs from a usable one in
// one field. Run by kernel/tests/run-boot-test.sh --freestanding.
//
//   van-kernel-table-test <image>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <type_traits>
#include <vector>

#include "kernel_image.h"
#include "van/kernel_bridge.h"

namespace {

using van::runtime::kernel::Image;

constexpr uint64_t kPage = 16384;
constexpr uint64_t kHigh = 1ull << 41;          // a usable window base
constexpr uint64_t kPhone = 0x7000000000ull;     // usable, below 2^39 (an iPhone's)
constexpr uint64_t kLow = 1ull << 36;            // below VAN_BRIDGE_USER_TOP_MIN (2^38)
constexpr uint64_t kVmalloc = 1ull << 30;

// Slots the kernel called (it must call none when it refuses the table)
volatile int g_calls = 0;

template <typename R, typename... A>
R stub(A...)
{
    g_calls = g_calls + 1;
    if constexpr (std::is_void_v<R>)
        return;
    else
        return R{};
}

template <typename R, typename... A>
void set_stub(R (*&slot)(A...))
{
    slot = stub<R, A...>;
}

void fatal_stub(const char* reason, uint64_t len)
{
    std::fprintf(stderr, "  the kernel called fatal: %.*s\n", static_cast<int>(len), reason);
    _exit(3);
}

void log_stub(const char* text, uint64_t len)
{
    g_calls = g_calls + 1;
    std::fprintf(stderr, "  kernel log: %.*s", static_cast<int>(len), text);
}

struct Loaded {
    uint8_t* base = nullptr;
    Image image;
};

// Maps the image at hint: the read-only part copied and made R-X, the
// writable part placed and relocated (anonymous memory reads as zero)
bool load(const std::vector<uint8_t>& file, uint64_t hint, Loaded& out)
{
    std::string why;
    if (!van::runtime::kernel::parse_image(file.data(), file.size(), kPage, out.image, &why)) {
        std::fprintf(stderr, "van-kernel-table-test: %s\n", why.c_str());
        return false;
    }
    void* p = mmap(reinterpret_cast<void*>(hint), out.image.image_end, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    if (p == MAP_FAILED || reinterpret_cast<uint64_t>(p) != hint) {
        std::fprintf(stderr, "van-kernel-table-test: cannot map the image at 0x%llx: %s\n",
                     static_cast<unsigned long long>(hint), std::strerror(errno));
        return false;
    }
    out.base = static_cast<uint8_t*>(p);
    std::memcpy(out.base, file.data(), out.image.text_end);
    van::runtime::kernel::place_writable(out.image, file.data(), out.base);
    if (mprotect(out.base, out.image.text_end, PROT_READ | PROT_EXEC) != 0) {
        std::fprintf(stderr, "van-kernel-table-test: mprotect: %s\n", std::strerror(errno));
        return false;
    }
    __builtin___clear_cache(reinterpret_cast<char*>(out.base),
                            reinterpret_cast<char*>(out.base + out.image.text_end));
    return true;
}

uint64_t g_pending = 0;

// A table the kernel would accept for an image at base (it would boot)
van_bridge usable(const Loaded& l)
{
    van_bridge b{};
    b.magic = VAN_BRIDGE_MAGIC;
    b.abi_version = VAN_BRIDGE_ABI_VERSION;
    b.size = sizeof(b);
    b.host_page_size = kPage;
    b.window_base = reinterpret_cast<uint64_t>(l.base);
    b.mem_start = l.image.mem_start;
    b.ram_end = l.image.image_end + (64ull << 20);
    b.files_end = b.ram_end + 4 * kPage;
    b.window_size = b.files_end + kVmalloc;
    b.cmdline = "";
    b.pending = &g_pending;
    set_stub(b.mem_map);
    set_stub(b.mem_unmap);
    set_stub(b.mem_protect);
    set_stub(b.mem_discard);
    set_stub(b.time_monotonic);
    set_stub(b.time_realtime);
    set_stub(b.timer_set);
    set_stub(b.idle_wait);
    set_stub(b.time_suspended);
    b.log = log_stub;
    set_stub(b.random);
    set_stub(b.engine_init);
    set_stub(b.engine_aspace_create);
    set_stub(b.engine_aspace_destroy);
    set_stub(b.engine_flush_tlb);
    set_stub(b.engine_invalidate_code);
    set_stub(b.engine_flush_cpu_tlb);
    set_stub(b.engine_run);
    set_stub(b.dev_init);
    set_stub(b.dev_dtb);
    set_stub(b.dev_start);
    set_stub(b.dev_stop);
    set_stub(b.dev_region_count);
    set_stub(b.dev_region);
    set_stub(b.dev_mmio_map);
    set_stub(b.dev_mmio_read);
    set_stub(b.dev_mmio_write);
    set_stub(b.dev_irq_count);
    set_stub(b.dev_irq_drain);
    set_stub(b.dev_irq_next);
    set_stub(b.dev_irq_mask);
    set_stub(b.dev_irq_unmask);
    set_stub(b.dev_irq_ack);
    set_stub(b.dev_irq_retrigger);
    set_stub(b.dev_irq_set_trigger);
    set_stub(b.dev_devmem_lookup);
    set_stub(b.dev_devmem_generation);
    set_stub(b.dev_devmem_enter);
    set_stub(b.dev_devmem_leave);
    b.ncpus = 1;
    set_stub(b.vcpu_start);
    set_stub(b.vcpu_kick);
    set_stub(b.vcpu_hint);
    set_stub(b.set_fault_hook);
    b.fatal = fatal_stub;
    return b;
}

// Calls the entry with b in a child (bounded): true when it returned
// -EPROTO without calling a slot
bool refused(const std::string& what, const Loaded& l, const van_bridge& b)
{
    std::fflush(nullptr);
    const pid_t pid = fork();
    if (pid == 0) {
        alarm(20);
        const auto entry = reinterpret_cast<van_kernel_entry_fn>(reinterpret_cast<uint64_t>(l.base) + l.image.entry);
        const int64_t r = entry(&b);
        if (r != -EPROTO || g_calls) {
            std::fprintf(stderr, "  returned %lld after %d slot calls, expected %d and none\n",
                         static_cast<long long>(r), g_calls, -EPROTO);
            _exit(1);
        }
        _exit(0);
    }
    int status = 0;
    if (pid < 0 || waitpid(pid, &status, 0) != pid) {
        std::fprintf(stderr, "FAIL: %s: cannot run the case\n", what.c_str());
        return false;
    }
    const bool ok = WIFEXITED(status) && WEXITSTATUS(status) == 0;
    if (ok)
        std::fprintf(stderr, "ok: %s: refused\n", what.c_str());
    else if (WIFSIGNALED(status))
        std::fprintf(stderr, "FAIL: %s: the kernel died of signal %d\n", what.c_str(), WTERMSIG(status));
    else
        std::fprintf(stderr, "FAIL: %s: not refused (exit %d)\n", what.c_str(),
                     WIFEXITED(status) ? WEXITSTATUS(status) : -1);
    return ok;
}

bool read_file(const char* path, std::vector<uint8_t>& out)
{
    FILE* f = std::fopen(path, "rb");
    if (!f) return false;
    uint8_t buf[1 << 16];
    size_t n;
    while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0) out.insert(out.end(), buf, buf + n);
    const bool ok = !std::ferror(f);
    std::fclose(f);
    return ok;
}

}  // namespace

int main(int argc, char** argv)
{
    if (argc != 2) {
        std::fprintf(stderr, "usage: van-kernel-table-test <image>\n");
        return 2;
    }
    std::vector<uint8_t> file;
    if (!read_file(argv[1], file)) {
        std::fprintf(stderr, "van-kernel-table-test: cannot read %s\n", argv[1]);
        return 2;
    }
    Loaded high, phone, low;
    if (!load(file, kHigh, high) || !load(file, kPhone, phone) || !load(file, kLow, low)) return 2;
    if (high.image.bridge_abi != VAN_BRIDGE_ABI_VERSION) {
        std::fprintf(stderr, "van-kernel-table-test: the image's bridge ABI is %llu, not %llu\n",
                     static_cast<unsigned long long>(high.image.bridge_abi),
                     static_cast<unsigned long long>(VAN_BRIDGE_ABI_VERSION));
        return 2;
    }

    int failed = 0, cases = 0;
    auto check = [&](const std::string& what, const Loaded& l, auto change) {
        van_bridge b = usable(l);
        change(b);
        cases++;
        if (!refused(what, l, b)) failed++;
    };
    for (const Loaded* at : {&high, &phone}) {
        const Loaded& l = *at;
        const std::string w = at == &high ? " (window at 2^41)" : " (window at 0x7000000000)";
        check(std::string("another magic") + w, l, [](van_bridge& b) { b.magic ^= 1; });
        check(std::string("another ABI version") + w, l,
              [](van_bridge& b) { b.abi_version = VAN_BRIDGE_ABI_VERSION + 1; });
        check(std::string("a smaller table") + w, l, [](van_bridge& b) { b.size = sizeof(b) - 8; });
        check(std::string("no pending word") + w, l, [](van_bridge& b) { b.pending = nullptr; });
        check(std::string("no vCPU") + w, l, [](van_bridge& b) { b.ncpus = 0; });
        check(std::string("more vCPUs than the bridge allows") + w, l,
              [](van_bridge& b) { b.ncpus = VAN_BRIDGE_MAX_CPUS + 1; });
        check(std::string("a host page that is not a power of two") + w, l,
              [](van_bridge& b) { b.host_page_size = 0x3000; });
        check(std::string("a host page larger than 16 KiB") + w, l, [](van_bridge& b) {
            b.host_page_size = 0x8000;
            b.mem_start = (b.mem_start + 0x7fff) & ~0x7fffull;
            b.ram_end = (b.ram_end + 0x7fff) & ~0x7fffull;
            b.files_end = b.ram_end;
        });
        check(std::string("RAM's start off a host page") + w, l, [](van_bridge& b) { b.mem_start += 0x1000; });
        check(std::string("RAM's end at its start") + w, l, [](van_bridge& b) { b.ram_end = b.mem_start; });
        check(std::string("a files area that ends before RAM") + w, l,
              [](van_bridge& b) { b.files_end = b.ram_end - kPage; });
        check(std::string("a files area off host pages") + w, l, [](van_bridge& b) { b.files_end += 0x1000; });
        check(std::string("a window without a virtual area") + w, l,
              [](van_bridge& b) { b.window_size = b.files_end; });
        check(std::string("a window that is not the image's") + w, l, [](van_bridge& b) { b.window_base += kPage; });
        check(std::string("a window beyond the kernel's page tables (2^48)") + w, l,
              [](van_bridge& b) { b.window_size = (1ull << 48) - b.window_base + kPage; });
    }
    check("a window below 2^38 (VAN_BRIDGE_USER_TOP_MIN)", low, [](van_bridge&) {});
    if (failed) {
        std::fprintf(stderr, "van-kernel-table-test: FAIL: %d of %d tables were not refused\n", failed, cases);
        return 1;
    }
    std::fprintf(stderr, "van-kernel-table-test: all %d tables refused\n", cases);
    return 0;
}

// SPDX-License-Identifier: GPL-2.0-or-later
//
// The C ABI of van/um_host.h over one process-wide Runtime.
#include "van/um_host.h"

#include <cstdio>
#include <cstring>
#include <string>

#include "van/runtime/runtime.h"

namespace van::runtime {
namespace {

// Never destroyed by a static destructor: stop() releases everything, and
// the process exits after the kernel does, or the freestanding kernel's
// host destroys it before the next run (destroy_current()).
Runtime* g_runtime = nullptr;

void set_error(char* error, size_t size, const std::string& what)
{
    if (!error || size == 0) return;
    std::snprintf(error, size, "%s", what.c_str());
}

devices::MmioHandle unpack(uint64_t handle)
{
    return devices::MmioHandle{static_cast<uint32_t>(handle >> 32), handle & 0xffffffffu};
}

}  // namespace

Runtime* current() { return g_runtime; }

std::shared_mutex& current_lock()
{
    static auto* lock = new std::shared_mutex;  // never destroyed
    return *lock;
}

void destroy_current()
{
    std::unique_lock lock(current_lock());
    if (!g_runtime) return;
    g_runtime->stop();
    delete g_runtime;
    g_runtime = nullptr;
}

}  // namespace van::runtime

using van::runtime::g_runtime;
using van::runtime::set_error;

extern "C" {

uint32_t van_um_host_abi_version(void) { return VAN_UM_HOST_ABI_VERSION; }

int van_um_host_init(const struct van_um_host_init_args* args, char* error, size_t error_size)
{
    using namespace van::runtime;
    if (!args || args->abi_version != VAN_UM_HOST_ABI_VERSION || args->size < sizeof(*args)) {
        set_error(error, error_size, "the kernel's host bridge ABI is not this runtime's (version " +
                                         std::to_string(VAN_UM_HOST_ABI_VERSION) + ")");
        return -1;
    }
    if (g_runtime) {
        set_error(error, error_size, "the runtime is initialized already");
        return -1;
    }
    if (args->page_size != 4096) {
        set_error(error, error_size, "the guest page size must be 4096");
        return -1;
    }
    Config config;
    std::string why;
    if (!args->options || !load_config(args->options, config, &why)) {
        set_error(error, error_size, why.empty() ? std::string("no option file") : why);
        return -1;
    }
    const UserMode mode = args->mode == VAN_UM_MODE_PTRACE    ? UserMode::Ptrace
                          : args->mode == VAN_UM_MODE_SECCOMP ? UserMode::Seccomp
                                                              : UserMode::Engine;
    auto rt = Runtime::create(std::move(config), RamInfo{args->ram_host, args->ram_size}, mode, &why);
    if (!rt) {
        set_error(error, error_size, why);
        return -1;
    }
    std::unique_lock lock(current_lock());
    g_runtime = rt.release();
    return 0;
}

const void* van_um_host_dtb(size_t* size)
{
    if (!g_runtime) {
        if (size) *size = 0;
        return nullptr;
    }
    if (size) *size = g_runtime->dtb().size();
    return g_runtime->dtb().data();
}

int van_um_host_start(char* error, size_t error_size)
{
    if (!g_runtime) {
        set_error(error, error_size, "the runtime is not initialized");
        return -1;
    }
    std::string why;
    if (!g_runtime->start(&why)) {
        set_error(error, error_size, why);
        return -1;
    }
    return 0;
}

void van_um_host_stop(void)
{
    std::unique_lock lock(van::runtime::current_lock());
    if (g_runtime) g_runtime->stop();
}

uint32_t van_um_host_mmio_region_count(void)
{
    return g_runtime ? static_cast<uint32_t>(g_runtime->board().bus().regions().size()) : 0;
}

int van_um_host_mmio_region(uint32_t index, struct van_um_host_region* out)
{
    if (!g_runtime || !out) return -1;
    auto regions = g_runtime->board().bus().regions();
    if (index >= regions.size()) return -1;
    out->base = regions[index].base;
    out->size = regions[index].size;
    out->name = regions[index].name.c_str();
    return 0;
}

int van_um_host_mmio_map(uint64_t phys, uint64_t size, uint64_t* handle)
{
    if (!g_runtime || !handle) return -1;
    auto h = g_runtime->board().bus().map(phys, size);
    if (!h || h->offset > 0xffffffffu) return -1;
    *handle = static_cast<uint64_t>(h->region) << 32 | h->offset;
    return 0;
}

uint64_t van_um_host_mmio_read(uint64_t handle, uint64_t offset, uint32_t size)
{
    if (!g_runtime) return ~uint64_t{0};
    return g_runtime->board().bus().read(van::runtime::unpack(handle), offset, size);
}

void van_um_host_mmio_write(uint64_t handle, uint64_t offset, uint32_t size, uint64_t value)
{
    if (!g_runtime) return;
    g_runtime->board().bus().write(van::runtime::unpack(handle), offset, size, value);
}

uint32_t van_um_host_irq_count(void) { return g_runtime ? g_runtime->irqs().size() : 0; }

int van_um_host_irq_fd(void) { return g_runtime ? g_runtime->irq_fd() : -1; }

void van_um_host_irq_drain(void)
{
    if (g_runtime) g_runtime->irq_drain();
}

int32_t van_um_host_irq_next(uint32_t from)
{
    return g_runtime ? g_runtime->irqs().next_pending(from) : -1;
}

void van_um_host_irq_mask(uint32_t line)
{
    if (g_runtime) g_runtime->irqs().mask(line);
}

void van_um_host_irq_unmask(uint32_t line)
{
    if (g_runtime) g_runtime->irq_unmask(line);
}

void van_um_host_irq_ack(uint32_t line)
{
    if (g_runtime) g_runtime->irqs().ack(line);
}

int van_um_host_irq_retrigger(uint32_t line)
{
    if (!g_runtime || line >= g_runtime->irqs().size()) return -1;
    g_runtime->irqs().pulse(line);
    return 0;
}

int van_um_host_irq_set_trigger(uint32_t line, uint32_t trigger)
{
    if (!g_runtime || line >= g_runtime->irqs().size()) return -1;
    if (trigger == VAN_UM_IRQ_LEVEL) {
        g_runtime->irqs().configure(line, van::devices::IrqTrigger::Level);
    } else if (trigger == VAN_UM_IRQ_EDGE) {
        g_runtime->irqs().configure(line, van::devices::IrqTrigger::Edge);
    } else {
        return -1;
    }
    return 0;
}

int van_um_host_devmem_lookup(uint64_t phys, struct van_um_host_devmem* out)
{
    if (!g_runtime || !out) return -1;
    van::runtime::DeviceMemory::Info info;
    if (!g_runtime->device_memory().lookup(phys, info)) return -1;
    out->host = info.host;
    out->size = info.size;
    out->fd = info.fd;
    out->prot = info.prot;
    out->fd_offset = info.fd_offset;
    return 0;
}

uint64_t van_um_host_devmem_generation(void) { return g_runtime ? g_runtime->device_memory().generation() : 0; }

uint64_t van_um_host_devmem_enter(void) { return g_runtime ? g_runtime->device_memory().enter_run() : 0; }

void van_um_host_devmem_leave(void)
{
    if (g_runtime) g_runtime->device_memory().leave_run();
}

uint32_t van_um_host_devmem_fds(int32_t* fds, uint32_t max)
{
    if (!g_runtime) return 0;
    const int all[] = {g_runtime->device_memory().arena_fd(), g_runtime->device_memory().fault_fd()};
    uint32_t n = 0;
    for (int fd : all) {
        if (fd < 0) continue;
        if (fds && n < max) fds[n] = fd;
        n++;
    }
    return n;
}

}  // extern "C"

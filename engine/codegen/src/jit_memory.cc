// SPDX-License-Identifier: GPL-2.0-or-later
//
// Executable memory for native units on the Mac and Linux (abi.md §18):
// development and measurement only. macOS: one MAP_JIT arena, written between
// pthread_jit_write_protect_np(0) and (1) on the writing thread, then
// sys_icache_invalidate. Linux: a read-write mapping; seal() makes the pages
// written so far read-execute and cleans the caches. Code is written once
// and never changed.
#if defined(__APPLE__)
#include <TargetConditionals.h>
#if TARGET_OS_IPHONE
#error "jit_memory.cc is never built for iOS"
#endif
#include <libkern/OSCacheControl.h>
#include <pthread.h>
#endif

#include <sys/mman.h>
#include <unistd.h>

#include <cstdint>
#include <cstring>
#include <new>

#include "van/codegen.h"

struct van_jit_arena {
    uint8_t* base = nullptr;
    size_t size = 0;
    size_t used = 0;    // bytes placed
    size_t sealed = 0;  // bytes executable (page aligned on Linux)
};

namespace {
size_t page_size() { return size_t(sysconf(_SC_PAGESIZE)); }
}  // namespace

extern "C" {

van_jit_arena* van_jit_arena_create(size_t bytes) {
    const size_t ps = page_size();
    bytes = (bytes + ps - 1) & ~(ps - 1);
#if defined(__APPLE__)
    void* m = mmap(nullptr, bytes, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANON | MAP_JIT, -1, 0);
#else
    void* m = mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
#endif
    if (m == MAP_FAILED) return nullptr;
    auto* a = new (std::nothrow) van_jit_arena;
    if (!a) {
        munmap(m, bytes);
        return nullptr;
    }
    a->base = static_cast<uint8_t*>(m);
    a->size = bytes;
    return a;
}

void* van_jit_arena_place(van_jit_arena* a, const void* code, size_t bytes) {
    size_t at = (a->used + 15) & ~size_t(15);
    if (at < a->sealed) at = a->sealed;  // never write a sealed page again
    if (at + bytes > a->size) return nullptr;
#if defined(__APPLE__)
    pthread_jit_write_protect_np(0);
    std::memcpy(a->base + at, code, bytes);
    pthread_jit_write_protect_np(1);
#else
    std::memcpy(a->base + at, code, bytes);
#endif
    a->used = at + bytes;
    return a->base + at;
}

void* van_jit_arena_reserve(van_jit_arena* a, size_t bytes) {
    size_t at = (a->used + 15) & ~size_t(15);
    if (at < a->sealed) at = a->sealed;
    if (at + bytes > a->size) return nullptr;
    a->used = at + bytes;
    return a->base + at;
}

int van_jit_arena_write(van_jit_arena* a, void* at, const void* src, size_t bytes) {
    uint8_t* p = static_cast<uint8_t*>(at);
    if (p < a->base + a->sealed || p > a->base + a->used || bytes > size_t(a->base + a->used - p)) return -1;
#if defined(__APPLE__)
    pthread_jit_write_protect_np(0);
    std::memcpy(p, src, bytes);
    pthread_jit_write_protect_np(1);
#else
    std::memcpy(p, src, bytes);
#endif
    return 0;
}

int van_jit_arena_seal(van_jit_arena* a) {
    if (a->used <= a->sealed) return 0;
#if defined(__APPLE__)
    sys_icache_invalidate(a->base + a->sealed, a->used - a->sealed);
    a->sealed = a->used;
#else
    const size_t ps = page_size();
    const size_t end = (a->used + ps - 1) & ~(ps - 1);
    __builtin___clear_cache(reinterpret_cast<char*>(a->base + a->sealed), reinterpret_cast<char*>(a->base + a->used));
    if (mprotect(a->base + a->sealed, end - a->sealed, PROT_READ | PROT_EXEC) != 0) return -1;
    a->sealed = end;
#endif
    return 0;
}

size_t van_jit_arena_used(const van_jit_arena* a) { return a->used; }

void van_jit_arena_destroy(van_jit_arena* a) {
    if (!a) return;
    munmap(a->base, a->size);
    delete a;
}

}  // extern "C"

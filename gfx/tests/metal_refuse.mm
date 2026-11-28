// SPDX-License-Identifier: GPL-2.0-or-later
//
// Metal refuses command buffers as iOS refuses those of a background
// application (metal_refuse.h): the concrete command buffer classes of the
// system's devices get enqueue, commit, addCompletedHandler:, status, error,
// waitUntilCompleted and waitUntilScheduled of this file. A refused buffer
// keeps its code as an associated object; its completed handlers run on the
// library's serial queue, which a wait for it drains.
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <objc/runtime.h>

#include <fcntl.h>
#include <unistd.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>

#include "metal_refuse.h"

namespace {

char kRefused, kHandlers, kDone;

struct Originals {
    IMP enqueue, commit, add_completed, status, error, wait_completed, wait_scheduled;
};

std::mutex g_install_mu;
bool g_installed = false;
// one set of originals per swizzled class (at most a few devices)
constexpr int kMaxClasses = 8;
Class g_classes[kMaxClasses];
Originals g_originals[kMaxClasses];
int g_class_count = 0;

dispatch_queue_t g_queue;
const char* g_control = nullptr;  // VAN_MTL_REFUSE's control file
std::atomic<long> g_code{0};      // van_mtl_refuse_set()'s
std::atomic<bool> g_once{false};
std::atomic<uint64_t> g_refused{0};
std::atomic<uint64_t> g_failed{0};

const Originals& originals(id self)
{
    Class c = object_getClass(self);
    for (int i = 0; i < g_class_count; i++)
        if (g_classes[i] == c) return g_originals[i];
    // a subclass of a swizzled one
    for (int i = 0; i < g_class_count; i++)
        if ([self isKindOfClass:g_classes[i]]) return g_originals[i];
    std::fprintf(stderr, "mtl-refuse: %s is not a swizzled class\n", class_getName(c));
    std::abort();
}

// The refusal for the buffer being enqueued now: its code, or 0
long take_refusal()
{
    if (g_control) {
        const int fd = open(g_control, O_RDONLY);
        if (fd < 0) return 0;
        char buf[32] = {};
        const ssize_t n = read(fd, buf, sizeof(buf) - 1);
        close(fd);
        if (n < 0) return 0;
        long code = std::atol(buf);
        if (!code) code = MTLCommandBufferErrorNotPermitted;
        // another thread took the one refusal
        if (std::strstr(buf, "once") && unlink(g_control) != 0) return 0;
        return code;
    }
    long code = g_code.load();
    if (code && g_once.load()) {
        // only one buffer takes it
        if (!g_code.compare_exchange_strong(code, 0)) return 0;
    }
    return code;
}

long refused_code(id self)
{
    NSNumber* n = objc_getAssociatedObject(self, &kRefused);
    return n ? n.longValue : 0;
}

void x_enqueue(id self, SEL sel)
{
    const long code = take_refusal();
    if (code) {
        objc_setAssociatedObject(self, &kRefused, @(code), OBJC_ASSOCIATION_RETAIN);
        const uint64_t n = g_refused.fetch_add(1) + 1;
        std::fprintf(stderr, "mtl-refuse: refused a command buffer with code %ld (%llu refused, %llu failed)\n", code,
                     static_cast<unsigned long long>(n), static_cast<unsigned long long>(g_failed.load()));
        return;
    }
    reinterpret_cast<void (*)(id, SEL)>(originals(self).enqueue)(self, sel);
}

void x_commit(id self, SEL sel)
{
    if (!refused_code(self)) {
        reinterpret_cast<void (*)(id, SEL)>(originals(self).commit)(self, sel);
        return;
    }
    NSArray* handlers = [objc_getAssociatedObject(self, &kHandlers) copy];
    id buffer = self;
    dispatch_async(g_queue, ^{
      objc_setAssociatedObject(buffer, &kDone, @YES, OBJC_ASSOCIATION_RETAIN);
      for (MTLCommandBufferHandler h in handlers) h(buffer);
    });
}

void x_add_completed(id self, SEL sel, MTLCommandBufferHandler h)
{
    MTLCommandBufferHandler kept = [h copy];
    @synchronized(self) {
        NSMutableArray* list = objc_getAssociatedObject(self, &kHandlers);
        if (!list) {
            list = [NSMutableArray array];
            objc_setAssociatedObject(self, &kHandlers, list, OBJC_ASSOCIATION_RETAIN);
        }
        [list addObject:kept];
    }
    MTLCommandBufferHandler counted = ^(id<MTLCommandBuffer> b) {
      if (!refused_code(b) && b.status == MTLCommandBufferStatusError) {
          const uint64_t n = g_failed.fetch_add(1) + 1;
          NSError* e = b.error;
          std::fprintf(stderr, "mtl-refuse: a command buffer failed on the GPU: code %ld (%s) (%llu refused, %llu failed)\n",
                       static_cast<long>(e.code), e ? e.localizedDescription.UTF8String : "no error",
                       static_cast<unsigned long long>(g_refused.load()), static_cast<unsigned long long>(n));
      }
      kept(b);
    };
    reinterpret_cast<void (*)(id, SEL, MTLCommandBufferHandler)>(originals(self).add_completed)(self, sel, counted);
}

MTLCommandBufferStatus x_status(id self, SEL sel)
{
    if (refused_code(self))
        return objc_getAssociatedObject(self, &kDone) ? MTLCommandBufferStatusError : MTLCommandBufferStatusCommitted;
    return reinterpret_cast<MTLCommandBufferStatus (*)(id, SEL)>(originals(self).status)(self, sel);
}

NSError* x_error(id self, SEL sel)
{
    const long code = refused_code(self);
    if (code)
        return [NSError errorWithDomain:MTLCommandBufferErrorDomain
                                   code:code
                               userInfo:@{NSLocalizedDescriptionKey : @"refused by mtl-refuse"}];
    return reinterpret_cast<NSError* (*)(id, SEL)>(originals(self).error)(self, sel);
}

void x_wait_completed(id self, SEL sel)
{
    if (refused_code(self)) {
        dispatch_sync(g_queue, ^{
                      });  // its handlers ran
        return;
    }
    reinterpret_cast<void (*)(id, SEL)>(originals(self).wait_completed)(self, sel);
}

void x_wait_scheduled(id self, SEL sel)
{
    if (refused_code(self)) return;
    reinterpret_cast<void (*)(id, SEL)>(originals(self).wait_scheduled)(self, sel);
}

IMP swap(Class c, SEL sel, IMP imp)
{
    Method m = class_getInstanceMethod(c, sel);
    if (!m) {
        std::fprintf(stderr, "mtl-refuse: %s has no %s\n", class_getName(c), sel_getName(sel));
        std::abort();
    }
    // an inherited method is added to the class itself
    if (!class_addMethod(c, sel, imp, method_getTypeEncoding(m))) return method_setImplementation(m, imp);
    return method_getImplementation(m);
}

bool related(Class a, Class b)
{
    for (Class k = a; k; k = class_getSuperclass(k))
        if (k == b) return true;
    for (Class k = b; k; k = class_getSuperclass(k))
        if (k == a) return true;
    return false;
}

void swizzle(Class c)
{
    // a class, its subclass or superclass once: an inherited method's
    // "original" would be this file's own
    for (int i = 0; i < g_class_count; i++)
        if (related(g_classes[i], c)) return;
    if (g_class_count == kMaxClasses) return;
    Originals& o = g_originals[g_class_count];
    o.enqueue = swap(c, @selector(enqueue), reinterpret_cast<IMP>(x_enqueue));
    o.commit = swap(c, @selector(commit), reinterpret_cast<IMP>(x_commit));
    o.add_completed = swap(c, @selector(addCompletedHandler:), reinterpret_cast<IMP>(x_add_completed));
    o.status = swap(c, @selector(status), reinterpret_cast<IMP>(x_status));
    o.error = swap(c, @selector(error), reinterpret_cast<IMP>(x_error));
    o.wait_completed = swap(c, @selector(waitUntilCompleted), reinterpret_cast<IMP>(x_wait_completed));
    o.wait_scheduled = swap(c, @selector(waitUntilScheduled), reinterpret_cast<IMP>(x_wait_scheduled));
    g_classes[g_class_count++] = c;
    std::fprintf(stderr, "mtl-refuse: command buffers of %s swizzled\n", class_getName(c));
}

}  // namespace

extern "C" int van_mtl_refuse_install(void)
{
    std::lock_guard lock(g_install_mu);
    if (g_installed) return 1;
    g_queue = dispatch_queue_create("mtl-refuse", DISPATCH_QUEUE_SERIAL);
    @autoreleasepool {
        NSArray<id<MTLDevice>>* devices = MTLCopyAllDevices();
        for (id<MTLDevice> device in devices) {
            id<MTLCommandQueue> queue = [device newCommandQueue];
            // both kinds ANGLE may make
            swizzle(object_getClass([queue commandBuffer]));
            swizzle(object_getClass([queue commandBufferWithUnretainedReferences]));
        }
    }
    g_installed = g_class_count > 0;
    return g_installed ? 1 : 0;
}

extern "C" void van_mtl_refuse_set(long code, int once)
{
    g_once.store(once != 0);
    g_code.store(code);
}

extern "C" void van_mtl_refuse_counts(uint64_t* refused, uint64_t* failed)
{
    if (refused) *refused = g_refused.load();
    if (failed) *failed = g_failed.load();
}

__attribute__((constructor)) static void van_mtl_refuse_load()
{
    const char* control = std::getenv("VAN_MTL_REFUSE");
    if (!control || !*control) return;
    g_control = strdup(control);
    if (van_mtl_refuse_install())
        std::fprintf(stderr, "mtl-refuse: command buffers refused while %s exists\n", g_control);
}

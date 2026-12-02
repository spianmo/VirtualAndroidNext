// SPDX-License-Identifier: GPL-2.0-or-later
//
// Sanitized builds: ASan's fake stack (its use-after-return check) gets back
// the frame of every function that returns, so a function's frame comes from
// the same stack after many calls as on the first. A compiler that never
// releases those frames (GCC before 15, see cmake/VanCompiler.cmake) uses up
// each size class after some thousand calls: from then on the frames come
// from the real stack and every instrumented call first scans the whole
// class, which slows long tests down by orders of magnitude.
#include <sanitizer/asan_interface.h>

#include <cstdio>

namespace {

// A small frame with an addressable local: the fake stack's smallest classes.
[[gnu::noinline]] bool frame_in_fake_stack()
{
    volatile char local[16];
    local[0] = 1;
    void* fake = __asan_get_current_fake_stack();
    return fake && __asan_addr_is_in_fake_stack(fake, const_cast<char*>(local), nullptr, nullptr);
}

}  // namespace

int main()
{
    // more calls than a size class has frames (at most 2^14)
    constexpr int kCalls = 1 << 16;
    const bool first = frame_in_fake_stack();
    int in_fake = 0;
    for (int i = 0; i < kCalls; i++) in_fake += frame_in_fake_stack() ? 1 : 0;
    const bool last = frame_in_fake_stack();
    std::printf("frame in the fake stack: first call %s, %d of the next %d calls, last call %s\n",
                first ? "yes" : "no", in_fake, kCalls, last ? "yes" : "no");
    if (last != first || in_fake != (first ? kCalls : 0)) {
        std::fprintf(stderr, "FAILED: the fake stack did not get its frames back\n");
        return 1;
    }
    return 0;
}

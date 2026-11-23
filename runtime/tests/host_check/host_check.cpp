// SPDX-License-Identifier: GPL-2.0-or-later
//
// VanHostCheck.framework (van_host_check.h): the macOS tests of the kernel
// host as functions an iOS application calls (tools/spikes/ios-host-check).
#include "van_host_check.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>

#include "van/kernel_host.h"

int van_host_check_darwin_main(int argc, char** argv);  // tests/test_kernel_host_darwin.cpp
int van_host_check_image_main(int argc, char** argv);   // tests/test_kernel_host.cpp

extern "C" int van_host_check_darwin(const char* text_package)
{
    std::string a0 = "van-runtime-test-kernel-host-darwin", a1 = text_package;
    char* argv[] = {a0.data(), a1.data(), nullptr};
    return van_host_check_darwin_main(2, argv);
}

extern "C" int van_host_check_image(const char* image_package, uint64_t host_page, const char* mode)
{
    std::string a0 = "van-runtime-test-kernel-host", a1 = image_package, a2 = std::to_string(host_page),
                a3 = mode ? mode : "";
    char* argv[] = {a0.data(), a1.data(), a2.data(), a3.data(), nullptr};
    return van_host_check_image_main(a3.empty() ? 3 : 4, argv);
}

extern "C" int64_t van_host_check_kernel(const char* package, const char* cmdline, uint64_t vcpus,
                                         uint64_t seconds)
{
    van_kernel_host_options o{};
    o.size = sizeof(o);
    o.image = package;
    o.cmdline = cmdline;
    o.vcpus = vcpus;
    std::atomic<bool> done{false};
    // the stop request, if the kernel still runs after the bound
    std::thread bound([&] {
        const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
        while (!done.load() && std::chrono::steady_clock::now() < end)
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        if (!done.load()) {
            std::fprintf(stderr, "host-check: asking the kernel to stop after %llu s\n",
                         static_cast<unsigned long long>(seconds));
            van_kernel_host_request_stop();
        }
    });
    char error[512] = {};
    const int64_t rc = van_kernel_host_run(&o, error, sizeof(error));
    done.store(true);
    bound.join();
    van_kernel_host_stats st{};
    st.size = sizeof(st);
    van_kernel_host_get_stats(&st);
    std::fprintf(stderr,
                 "host-check: kernel result %lld%s%s; %llu of %llu vCPUs started; window calls: %llu map, %llu "
                 "unmap, %llu protect, %llu discard; %llu refused; %llu stalls\n",
                 static_cast<long long>(rc), rc < 0 ? ": " : "", rc < 0 ? error : "",
                 static_cast<unsigned long long>(st.vcpus_started), static_cast<unsigned long long>(st.vcpus),
                 static_cast<unsigned long long>(st.maps), static_cast<unsigned long long>(st.unmaps),
                 static_cast<unsigned long long>(st.protects), static_cast<unsigned long long>(st.discards),
                 static_cast<unsigned long long>(st.refused), static_cast<unsigned long long>(st.stalls));
    return rc;
}

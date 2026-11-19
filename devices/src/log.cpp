// SPDX-License-Identifier: GPL-2.0-or-later
#include "van/devices/log.h"

#include <atomic>
#include <cstdarg>
#include <cstdio>

namespace van::devices {
namespace {

void default_sink(LogLevel level, const char* device, const char* message)
{
    if (level != LogLevel::Warning && level != LogLevel::Error) {
        return;
    }
    std::fprintf(stderr, "%s: %s: %s\n", device, level == LogLevel::Error ? "error" : "warning",
                 message);
}

std::atomic<LogSink> g_sink{default_sink};

}  // namespace

void set_log_sink(LogSink sink)
{
    g_sink.store(sink ? sink : default_sink, std::memory_order_release);
}

void log(LogLevel level, const char* device, const char* format, ...)
{
    char message[512];
    va_list args;
    va_start(args, format);
    std::vsnprintf(message, sizeof(message), format, args);
    va_end(args);
    g_sink.load(std::memory_order_acquire)(level, device ? device : "devices", message);
}

}  // namespace van::devices

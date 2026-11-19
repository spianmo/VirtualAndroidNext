// SPDX-License-Identifier: GPL-2.0-or-later
//
// Diagnostics of the device models. Models never print directly; they call
// log(), and the embedder decides where messages go. The default sink writes
// warnings and errors to stderr and drops guest errors and debug output.
#pragma once

namespace van::devices {

enum class LogLevel {
    Debug,
    Info,
    GuestError,  // the guest driver did something the device rejects
    Warning,
    Error,
};

// Called from any thread, possibly with a device lock held: must not block
// and must not call back into a device.
using LogSink = void (*)(LogLevel level, const char* device, const char* message);

// Installs the sink (nullptr restores the default). Thread-safe.
void set_log_sink(LogSink sink);

void log(LogLevel level, const char* device, const char* format, ...)
    __attribute__((format(printf, 3, 4)));

}  // namespace van::devices

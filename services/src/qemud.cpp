// SPDX-License-Identifier: GPL-2.0-or-later
//
// The "qemud" pipe service, ported from the previous VirtualAndroid project's
// qemud.c: guest clients open "pipe:qemud:<service>[:<param>]" (libqemud's
// qemud_channel_open() = qemu_pipe_open_ns("qemud", <service>)), the pipe
// core hands "<service>[:<param>]" to this service as its args, and each
// connection talks to one qemud service, with the "%04x" framing of
// protocol.h for framed services or raw bytes otherwise.
#include <cstring>

#include "internal.h"

namespace van::services {

QemudClient::QemudClient(Context& ctx, void* hwpipe, QemudService& service)
    : PipeInstance(ctx, hwpipe, service.max_pending()), service_(service)
{
}

QemudClient::~QemudClient()
{
    handler_.reset();  // before the pipe goes: it may still look at it
}

bool QemudClient::attach(const char* param)
{
    handler_ = service_.connect(*this, param);
    return handler_ != nullptr;
}

void QemudClient::send_message(std::string_view message)
{
    if (!service_.framed()) {
        queue(message);
        return;
    }
    if (message.size() > protocol::kQemudMaxHostFrame) {
        log(LogLevel::Error, "qemud", "%s: a %zu-byte message does not fit a frame", service_.name(),
            message.size());
        return;
    }
    queue(protocol::qemud_frame(message));
}

void QemudClient::on_data(const uint8_t* data, size_t len)
{
    if (!handler_) return;
    if (!service_.framed()) {
        handler_->on_message(std::string_view(reinterpret_cast<const char*>(data), len));
        return;
    }
    const unsigned corrupt = parser_.feed(data, len, [this](std::string_view frame) {
        handler_->on_message(frame);
        return !host_closed();
    });
    if (corrupt) {
        log(LogLevel::GuestError, "qemud", "%s: %u corrupt frame header(s) skipped", service_.name(), corrupt);
    }
}

Qemud::Qemud(Context& ctx) : PipeService(ctx, "qemud", kTransportVsock | kTransportGoldfishPipe) {}

void Qemud::add(std::unique_ptr<QemudService> service) { services_.push_back(std::move(service)); }

PipeInstance* Qemud::open(void* hwpipe, const char* args)
{
    if (!args || !*args) {
        log(LogLevel::GuestError, "qemud", "a connection without a service name");
        return nullptr;
    }
    const std::string_view spec(args);
    const size_t colon = spec.find(':');
    const std::string_view name = spec.substr(0, colon);
    const char* param = nullptr;
    if (colon != std::string_view::npos && colon + 1 < spec.size()) param = args + colon + 1;
    for (const auto& service : services_) {
        if (name != service->name()) continue;
        auto client = std::make_unique<QemudClient>(ctx_, hwpipe, *service);
        if (!client->attach(param)) {
            log(LogLevel::Info, "qemud", "%s refused '%s'", service->name(), param ? param : "");
            return nullptr;
        }
        log(LogLevel::Debug, "qemud", "client of %s%s%s", service->name(), param ? " " : "", param ? param : "");
        return client.release();
    }
    log(LogLevel::Info, "qemud", "unknown service '%.*s'", static_cast<int>(name.size()), name.data());
    return nullptr;
}

}  // namespace van::services

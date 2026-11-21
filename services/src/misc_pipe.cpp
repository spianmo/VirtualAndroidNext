// SPDX-License-Identifier: GPL-2.0-or-later
//
// "QemuMiscPipe", ported from the previous VirtualAndroid project's
// misc_pipe.c. The guest's qemu-props sends "heartbeat" after the boot
// properties (every 5 s until vendor.qemu.dev.bootcomplete=1, then every
// 30 s, on one pipe) and qemu-props-bootcomplete sends "bootcomplete" on a
// pipe of its own. Both directions are le32 messages (protocol.h); the
// guest's strings include their NUL, and it reads a reply to each message
// (a negative length or a read error closes its pipe). Replies: "OK\0",
// "KO\0" for anything else, or <n> random bytes for "get_random=<n>".
#include <cstdio>
#include <cstdlib>
#include <random>

#include "internal.h"

namespace van::services {

namespace {

constexpr size_t kMaxMessage = 1u << 20;
constexpr int kMaxRandom = 4096;

void random_bytes(Context& ctx, uint8_t* buf, size_t len)
{
    if (ctx.host.random_bytes) {
        ctx.host.random_bytes(ctx.host.opaque, buf, len);
        return;
    }
    std::random_device rd;
    for (size_t i = 0; i < len; i++) buf[i] = static_cast<uint8_t>(rd());
}

class MiscPipe final : public PipeInstance {
public:
    MiscPipe(Context& ctx, void* hwpipe) : PipeInstance(ctx, hwpipe), parser_(kMaxMessage) {}

private:
    void on_data(const uint8_t* data, size_t len) override
    {
        parser_.feed(data, len, [this](std::string_view m) { handle(m); });
    }

    void handle(std::string_view m)
    {
        static constexpr std::string_view kOk("OK", 3);  // with the NUL
        static constexpr std::string_view kKo("KO", 3);
        if (m.starts_with("heartbeat")) {
            if (ctx_.status.heartbeats == 0) log(LogLevel::Info, "QemuMiscPipe", "first guest heartbeat");
            ctx_.guest_event(VAN_GUEST_EVENT_HEARTBEAT);
            queue(protocol::le32_message(kOk));
            return;
        }
        if (m.starts_with("bootcomplete")) {
            queue(protocol::le32_message(kOk));
            if (!ctx_.status.boot_completed) log(LogLevel::Info, "QemuMiscPipe", "guest boot completed");
            ctx_.guest_event(VAN_GUEST_EVENT_BOOT_COMPLETED);
            return;
        }
        if (m.starts_with("get_random=")) {
            const int n = std::atoi(std::string(m.substr(11)).c_str());
            if (n > 0 && n <= kMaxRandom) {
                std::string bytes(static_cast<size_t>(n), '\0');
                random_bytes(ctx_, reinterpret_cast<uint8_t*>(bytes.data()), bytes.size());
                queue(protocol::le32_message(bytes));
                return;
            }
        }
        log(LogLevel::Debug, "QemuMiscPipe", "unsupported request '%.*s'", static_cast<int>(m.size()), m.data());
        queue(protocol::le32_message(kKo));
    }

    protocol::Le32MessageParser parser_;
};

}  // namespace

PipeInstance* MiscPipeService::open(void* hwpipe, const char*) { return new MiscPipe(ctx_, hwpipe); }

}  // namespace van::services

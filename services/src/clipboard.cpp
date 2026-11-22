// SPDX-License-Identifier: GPL-2.0-or-later
//
// "clipboard", ported from the previous VirtualAndroid project's
// clipboard.c. The guest's ClipboardService (EmulatorClipboardMonitor)
// connects to vsock CID 2 port 5000 on API 31+ (/dev/qemu_pipe, the
// goldfish pipe, on API 29-30), retrying every 100 ms, writes
// "pipe:clipboard\0", and both sides then exchange le32 messages of UTF-8
// text without a NUL:
//   host -> guest: the host clipboard changed; the guest sets its clip
//                  (and sends it back, which is not echoed to the host)
//   guest -> host: the guest clipboard changed ("" when cleared)
// A new connection gets the current host text, as the stock emulator does.
// The guest accepts up to 128 MiB; longer guest messages are dropped here.
#include "internal.h"

namespace van::services {

namespace {

constexpr size_t kMaxText = 16u << 20;
constexpr size_t kMaxPipes = 4;

}  // namespace

class ClipboardService::Pipe final : public PipeInstance {
public:
    Pipe(ClipboardService& service, Context& ctx, void* hwpipe)
        : PipeInstance(ctx, hwpipe, kMaxText + 4 * 1024 * 1024), service_(service), parser_(kMaxText)
    {
        service_.pipes_.push_back(this);
    }
    ~Pipe() override { std::erase(service_.pipes_, this); }

    void send_text(std::string_view text) { queue(protocol::le32_message(text)); }

private:
    void on_data(const uint8_t* data, size_t len) override
    {
        parser_.feed(data, len, [this](std::string_view text) { service_.from_guest(text); });
        if (parser_.dropped() != dropped_) {
            dropped_ = parser_.dropped();
            log(LogLevel::Warning, "clipboard", "guest text above %zu bytes dropped", kMaxText);
        }
    }

    ClipboardService& service_;
    protocol::Le32MessageParser parser_;
    unsigned dropped_ = 0;
};

PipeInstance* ClipboardService::open(void* hwpipe, const char*)
{
    if (pipes_.size() >= kMaxPipes) return nullptr;
    auto* p = new Pipe(*this, ctx_, hwpipe);
    log(LogLevel::Info, "clipboard", "guest connected");
    if (host_valid_) p->send_text(host_text_);
    return p;
}

void ClipboardService::from_guest(std::string_view text)
{
    if (guest_valid_ && text == guest_text_) return;
    guest_text_ = text;
    guest_valid_ = true;
    if (host_valid_ && text == host_text_) return;  // the guest took the host's text
    log(LogLevel::Debug, "clipboard", "guest copied %zu bytes", text.size());
    if (ctx_.host.clipboard_from_guest) ctx_.host.clipboard_from_guest(ctx_.host.opaque, text.data(), text.size());
}

void ClipboardService::from_host(std::string_view text)
{
    if (text.size() > kMaxText) text = text.substr(0, kMaxText);
    const bool unchanged = host_valid_ && text == host_text_;
    host_text_ = text;
    host_valid_ = true;
    if (guest_valid_ && text == guest_text_) return;  // the guest has it (or the host took the guest's)
    // the same text again: sent already, unless the guest copied another since
    if (unchanged && !guest_valid_) return;
    for (Pipe* p : pipes_) p->send_text(host_text_);
}

bool ClipboardService::delivered() const
{
    if (pipes_.empty()) return false;
    for (const Pipe* p : pipes_)
        if (p->pending()) return false;
    return true;
}

}  // namespace van::services

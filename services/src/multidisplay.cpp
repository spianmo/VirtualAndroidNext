// SPDX-License-Identifier: GPL-2.0-or-later
//
// "multidisplay". The guest's MultiDisplayProvider (device/generic/goldfish,
// libemulator_multidisplay_jni) opens it at boot, writes QUERY and then
// blocks reading host messages; it crashes on a failed read (the stock
// service missing makes it restart forever). The stock host answers QUERY
// with ADD for display 0 (the guest ignores ids below 1) and for every
// secondary display; ADD and DEL of displays 1..10 create and remove the
// guest's virtual displays later. The guest sends BIND (display id, host
// color buffer) when a display's buffer changes; the host renderer gets it
// through multidisplay_bind().
#include "internal.h"

namespace van::services {

namespace {

constexpr size_t kMaxMessage = 4096;
constexpr size_t kMaxPipes = 16;

}  // namespace

class MultidisplayService::Pipe final : public PipeInstance {
public:
    Pipe(MultidisplayService& service, Context& ctx, void* hwpipe)
        : PipeInstance(ctx, hwpipe), service_(service), parser_(kMaxMessage)
    {
        service_.pipes_.push_back(this);
    }
    ~Pipe() override { std::erase(service_.pipes_, this); }

    void send_add(uint32_t id, const DisplayConfig& d)
    {
        queue(protocol::display_add_message(id, d.width, d.height, d.dpi, d.flags));
    }

private:
    void on_data(const uint8_t* data, size_t len) override
    {
        parser_.feed(data, len, [this](std::string_view m) { handle(m); });
    }

    void handle(std::string_view m)
    {
        if (m.empty()) return;
        const auto* p = reinterpret_cast<const uint8_t*>(m.data());
        switch (p[0]) {
        case protocol::kDisplayQuery:
            send_add(0, ctx_.config.primary_display);
            for (uint32_t id = 1; id <= kMaxDisplays; id++) {
                if (service_.displays_[id].width) send_add(id, service_.displays_[id]);
            }
            return;
        case protocol::kDisplayBind:
            if (m.size() >= 9) {
                const uint32_t id = protocol::get_le32(p + 1);
                const uint32_t cb = protocol::get_le32(p + 5);
                if (ctx_.host.multidisplay_bind) ctx_.host.multidisplay_bind(ctx_.host.opaque, id, cb);
            }
            return;
        default:
            log(LogLevel::GuestError, "multidisplay", "unknown command %u", p[0]);
            return;
        }
    }

    MultidisplayService& service_;
    protocol::Le32MessageParser parser_;
};

PipeInstance* MultidisplayService::open(void* hwpipe, const char*)
{
    if (pipes_.size() >= kMaxPipes) return nullptr;
    return new Pipe(*this, ctx_, hwpipe);
}

bool MultidisplayService::set_display(uint32_t id, const DisplayConfig& display)
{
    if (id < 1 || id > kMaxDisplays) return false;
    if (display.width && (!display.height || !display.dpi || display.width > 0x7fffffff ||
                          display.height > 0x7fffffff || display.dpi > 0x7fffffff || display.flags > 0x7fffffff)) {
        return false;
    }
    const bool existed = displays_[id].width != 0;
    displays_[id] = display;
    for (Pipe* p : pipes_) {
        if (display.width) {
            p->send_add(id, display);
        } else if (existed) {
            p->queue(protocol::display_del_message(id));
        }
    }
    return true;
}

}  // namespace van::services

// SPDX-License-Identifier: GPL-2.0-or-later
//
// qemud:hw-control (the lights HAL protocol of older images), ported from
// the previous VirtualAndroid project's hw_control.c. Framed queries:
//   "power:light:brightness:<light>:<0..255>"   set, no reply
//   "power:light:get-brightness:<light>"        reply "%03u" with its NUL
// for <light> lcd_backlight, keyboard_backlight or button_backlight. The
// API 33+ images do not use it.
#include <cstdio>
#include <cstdlib>

#include "internal.h"

namespace van::services {

namespace {

constexpr const char* kLights[3] = {"lcd_backlight", "keyboard_backlight", "button_backlight"};

int light_index(std::string_view name)
{
    for (int i = 0; i < 3; i++) {
        if (name == kLights[i]) return i;
    }
    return -1;
}

class HwControlClient final : public QemudHandler {
public:
    HwControlClient(HwControlService& service, QemudClient& client, Context& ctx)
        : service_(service), client_(client), ctx_(ctx)
    {
    }

    void on_message(std::string_view m) override
    {
        static constexpr std::string_view kSet = "power:light:brightness:";
        static constexpr std::string_view kGet = "power:light:get-brightness:";
        if (m.starts_with(kSet)) {
            const std::string_view rest = m.substr(kSet.size());
            const size_t colon = rest.find(':');
            if (colon == std::string_view::npos) return;
            const int i = light_index(rest.substr(0, colon));
            if (i < 0) return;
            const long v = std::strtol(std::string(rest.substr(colon + 1)).c_str(), nullptr, 10);
            service_.brightness[static_cast<size_t>(i)] = v < 0 ? 0u : v > 255 ? 255u : static_cast<unsigned>(v);
            const VanServicesHost& h = ctx_.host;
            if (h.lights_set_brightness) h.lights_set_brightness(h.opaque, kLights[i], service_.brightness[static_cast<size_t>(i)]);
            return;
        }
        if (m.starts_with(kGet)) {
            std::string_view name = m.substr(kGet.size());
            name = name.substr(0, name.find(':'));
            const int i = light_index(name);
            char out[8];
            const int n = std::snprintf(out, sizeof(out), "%03u", i >= 0 ? service_.brightness[static_cast<size_t>(i)] : 0u);
            client_.send_message(std::string_view(out, static_cast<size_t>(n) + 1));
            return;
        }
        log(LogLevel::GuestError, "qemud:hw-control", "unknown query '%.*s'", static_cast<int>(m.size()), m.data());
    }

private:
    HwControlService& service_;
    QemudClient& client_;
    Context& ctx_;
};

}  // namespace

std::unique_ptr<QemudHandler> HwControlService::connect(QemudClient& client, const char*)
{
    return std::make_unique<HwControlClient>(*this, client, ctx_);
}

}  // namespace van::services

// SPDX-License-Identifier: GPL-2.0-or-later
//
// qemud:boot-properties, ported from the previous VirtualAndroid project's
// boot_properties.c. The guest's /vendor/bin/qemu-props connects early in
// boot (5 tries, 1 s apart), sends "list" and reads framed "name=value"
// messages until a frame holding a single NUL byte; it then sets each
// property, prefixed with "vendor." except qemu.sf.lcd_density and
// qemu.hw.mainkeys, and ignores dalvik.vm.heapsize, ro.opengles.version and
// qemu.adb.secure. Its receive buffer holds 125 bytes: a longer frame ends
// the list early.
#include <unistd.h>

#include <climits>
#include <cstdlib>
#include <cstring>

#include "internal.h"

namespace van::services {

namespace {

constexpr size_t kPropValueMax = 91;   // PROP_VALUE_MAX - 1
constexpr size_t kQemuPropsFrame = 125;  // PROPERTY_KEY_MAX + PROPERTY_VALUE_MAX + 1
constexpr char kFakeCamera[] = "qemu.sf.fake_camera";
constexpr char kTimezone[] = "qemu.timezone";

void upsert(std::vector<BootProperty>& list, std::string_view name, const char* value)
{
    for (auto it = list.begin(); it != list.end(); ++it) {
        if (it->name != name) continue;
        if (value) {
            it->value = value;
        } else {
            list.erase(it);
        }
        return;
    }
    if (value) list.push_back(BootProperty{std::string(name), value});
}

// "Region/City" of the host clock, from the /etc/localtime link.
std::string host_timezone()
{
    char link[PATH_MAX];
    const ssize_t n = readlink("/etc/localtime", link, sizeof(link) - 1);
    if (n <= 0) return {};
    link[n] = 0;
    const char* zone = std::strstr(link, "zoneinfo/");
    return zone && zone[9] ? std::string(zone + 9) : std::string();
}

class BootPropertiesHandler final : public QemudHandler {
public:
    BootPropertiesHandler(BootPropertiesService& service, QemudClient& client, Context& ctx)
        : service_(service), client_(client), ctx_(ctx)
    {
    }

    void on_message(std::string_view message) override
    {
        if (message != "list") {
            log(LogLevel::GuestError, "qemud:boot-properties", "unknown request '%.*s'",
                static_cast<int>(message.size()), message.data());
            return;
        }
        for (const BootProperty& p : service_.current_list()) {
            client_.send_message(p.name + "=" + p.value);
            log(LogLevel::Debug, "qemud:boot-properties", "%s=%s", p.name.c_str(), p.value.c_str());
        }
        client_.send_message(std::string_view("", 1));  // a lone NUL ends the list
        ctx_.guest_event(VAN_GUEST_EVENT_BOOT_PROPERTIES);
    }

private:
    BootPropertiesService& service_;
    QemudClient& client_;
    Context& ctx_;
};

}  // namespace

std::vector<BootProperty> default_boot_properties()
{
    return {
        {kFakeCamera, "back"},
        {"qemu.hw.mainkeys", "0"},
        {"qemu.sf.lcd_density", "440"},
        {"net.wifi_mac_prefix", "5554"},
    };
}

bool valid_boot_property(std::string_view name, std::string_view value)
{
    if (name.empty() || value.size() > kPropValueMax || name.size() + 1 + value.size() > kQemuPropsFrame) {
        return false;
    }
    for (char c : name) {
        if (c == '=' || static_cast<unsigned char>(c) <= ' ' || c == 0x7f) return false;
    }
    for (char c : value) {
        if (c == 0) return false;
    }
    return true;
}

std::unique_ptr<QemudHandler> BootPropertiesService::connect(QemudClient& client, const char*)
{
    return std::make_unique<BootPropertiesHandler>(*this, client, ctx_);
}

std::vector<BootProperty> BootPropertiesService::current_list()
{
    std::vector<BootProperty> list = ctx_.boot_properties;
    if (ctx_.config.auto_fake_camera) {
        bool listed = false;
        for (const BootProperty& p : list) listed |= p.name == kFakeCamera;
        // "none" only when qemud:camera lists a host camera: protocol 1
        // without address_space_write, or no usable size, lists none.
        if (listed) upsert(list, kFakeCamera, camera_.list_lines().empty() ? "back" : "none");
    }
    bool has_timezone = false;
    for (const BootProperty& p : list) has_timezone |= p.name == kTimezone;
    if (!has_timezone) {
        const std::string tz = ctx_.config.timezone.empty() ? host_timezone() : ctx_.config.timezone;
        if (!tz.empty() && valid_boot_property(kTimezone, tz)) upsert(list, kTimezone, tz.c_str());
    }
    const VanServicesHost& h = ctx_.host;
    if (h.boot_properties) {
        struct Adder {
            std::vector<BootProperty>* list;
            static void add(void* ctx, const char* name, const char* value)
            {
                auto* a = static_cast<Adder*>(ctx);
                if (!name || (value && !valid_boot_property(name, value))) {
                    log(LogLevel::Warning, "qemud:boot-properties", "host property '%s' dropped",
                        name ? name : "(null)");
                    return;
                }
                upsert(*a->list, name, value);
            }
        } adder{&list};
        h.boot_properties(h.opaque, &Adder::add, &adder);
    }
    return list;
}

}  // namespace van::services

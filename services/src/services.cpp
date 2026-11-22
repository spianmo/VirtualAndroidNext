// SPDX-License-Identifier: GPL-2.0-or-later
//
// The service registry (the previous VirtualAndroid project's
// android_services.c) and the host pushes of host.h.
#include <cstdlib>
#include <mutex>

#include "internal.h"

struct VanServices {
    van::services::Services* self;
};

namespace van::services {

namespace {

constexpr ServiceInfo kPipeServices[] = {
    {"qemud", kTransportVsock | kTransportGoldfishPipe},
    {"QemuMiscPipe", kTransportVsock | kTransportGoldfishPipe},
    {"clipboard", kTransportVsock | kTransportGoldfishPipe},
    {"multidisplay", kTransportVsock | kTransportGoldfishPipe},
};

constexpr std::string_view kQemudServices[] = {
    "boot-properties", "sensors", "gps", "camera", "fingerprintlisten", "hw-control",
};

VanServicesHost make_null_host()
{
    VanServicesHost h{};
    h.abi_version = VAN_SERVICES_HOST_ABI_VERSION;
    return h;
}

const VanServicesHost kNullHost = make_null_host();

}  // namespace

std::span<const ServiceInfo> pipe_services() { return kPipeServices; }
std::span<const std::string_view> qemud_services() { return kQemudServices; }
const VanServicesHost* null_host() { return &kNullHost; }

struct Services::State {
    State(Services& self, dev::goldfish::PipeCore& core, const VanServicesHost* host, Config config,
          dev::Scheduler* scheduler)
        : ctx(core, host, std::move(config), scheduler), handle{&self}
    {
    }

    Context ctx;
    VanServices handle;
    // Owned by qemud; the pushes reach them directly.
    BootPropertiesService* boot_properties = nullptr;
    SensorsService* sensors = nullptr;
    GpsService* gps = nullptr;
    FingerprintService* fingerprint = nullptr;
    std::vector<std::unique_ptr<PipeService>> services;
    ClipboardService* clipboard = nullptr;
    MultidisplayService* multidisplay = nullptr;
    std::vector<std::string> installed;
    bool install_called = false;
};

Services::Services(dev::goldfish::PipeCore& core, const VanServicesHost* host, Config config,
                   dev::Scheduler* scheduler)
    : state_(std::make_unique<State>(*this, core, host, std::move(config), scheduler))
{
    State& s = *state_;
    Context& ctx = s.ctx;
    if (ctx.config.use_default_boot_properties) ctx.boot_properties = default_boot_properties();
    for (const BootProperty& p : ctx.config.boot_properties) {
        if (!valid_boot_property(p.name, p.value)) {
            log(LogLevel::Warning, "services", "boot property '%s' dropped", p.name.c_str());
            continue;
        }
        bool replaced = false;
        for (BootProperty& q : ctx.boot_properties) {
            if (q.name == p.name) {
                q.value = p.value;
                replaced = true;
            }
        }
        if (!replaced) ctx.boot_properties.push_back(p);
    }

    auto qemud = std::make_unique<Qemud>(ctx);
    auto camera = std::make_unique<CameraService>(ctx);
    auto boot_properties = std::make_unique<BootPropertiesService>(ctx, *camera);
    auto sensors = std::make_unique<SensorsService>(ctx);
    auto gps = std::make_unique<GpsService>(ctx);
    auto fingerprint = std::make_unique<FingerprintService>(ctx);
    s.boot_properties = boot_properties.get();
    s.sensors = sensors.get();
    s.gps = gps.get();
    s.fingerprint = fingerprint.get();
    qemud->add(std::move(boot_properties));
    qemud->add(std::move(sensors));
    qemud->add(std::move(gps));
    qemud->add(std::move(camera));
    qemud->add(std::move(fingerprint));
    qemud->add(std::make_unique<HwControlService>(ctx));
    s.services.push_back(std::move(qemud));
    s.services.push_back(std::make_unique<MiscPipeService>(ctx));
    auto clipboard = std::make_unique<ClipboardService>(ctx);
    s.clipboard = clipboard.get();
    s.services.push_back(std::move(clipboard));
    auto multidisplay = std::make_unique<MultidisplayService>(ctx);
    s.multidisplay = multidisplay.get();
    s.services.push_back(std::move(multidisplay));
}

Services::~Services()
{
    State& s = *state_;
    {
        dev::goldfish::PipeLockGuard guard(s.ctx.core);
        if (s.ctx.live) {
            log(LogLevel::Error, "services", "destroyed with %zu guest pipes open", s.ctx.live);
            std::abort();
        }
        // Later connections are refused instead of reaching freed services.
        for (const std::string& name : s.installed) s.ctx.core.add_type(name.c_str(), nullptr, &kPipeFuncs);
    }
    // The services' timers wait for running callbacks, which take the pipe
    // lock: destroy them without it.
    s.services.clear();
}

bool Services::install(unsigned transports)
{
    State& s = *state_;
    dev::goldfish::PipeLockGuard guard(s.ctx.core);
    if (s.install_called) return false;
    s.install_called = true;
    bool ok = true;
    for (const auto& service : s.services) {
        if (!(service->transports() & transports)) continue;
        if (s.ctx.core.add_type(service->name(), service.get(), &kPipeFuncs)) {
            s.installed.emplace_back(service->name());
        } else {
            ok = false;
        }
    }
    return ok;
}

std::vector<std::string> Services::installed() const
{
    dev::goldfish::PipeLockGuard guard(state_->ctx.core);
    return state_->installed;
}

void Services::sensor_event(int sensor, const float* values, int count)
{
    if (sensor < 0 || sensor >= VAN_SENSOR_COUNT || !values || count <= 0) return;
    dev::goldfish::PipeLockGuard guard(state_->ctx.core);
    state_->sensors->set_values(static_cast<VanSensor>(sensor), values, count);
}

void Services::location_update(const VanLocation& location)
{
    dev::goldfish::PipeLockGuard guard(state_->ctx.core);
    state_->gps->update(location);
}

void Services::clipboard_from_host(std::string_view utf8)
{
    dev::goldfish::PipeLockGuard guard(state_->ctx.core);
    state_->clipboard->from_host(utf8);
}

bool Services::clipboard_delivered() const
{
    dev::goldfish::PipeLockGuard guard(state_->ctx.core);
    return state_->clipboard->delivered();
}

void Services::fingerprint_touch(int finger_id)
{
    dev::goldfish::PipeLockGuard guard(state_->ctx.core);
    state_->fingerprint->touch(finger_id);
}

bool Services::set_boot_property(std::string_view name, const char* value)
{
    if (value ? !valid_boot_property(name, value) : name.empty()) return false;
    dev::goldfish::PipeLockGuard guard(state_->ctx.core);
    std::vector<BootProperty>& list = state_->ctx.boot_properties;
    for (auto it = list.begin(); it != list.end(); ++it) {
        if (it->name != name) continue;
        if (value) {
            it->value = value;
        } else {
            list.erase(it);
        }
        return true;
    }
    if (value) list.push_back(BootProperty{std::string(name), value});
    return true;
}

bool Services::set_display(uint32_t id, const DisplayConfig& display)
{
    dev::goldfish::PipeLockGuard guard(state_->ctx.core);
    return state_->multidisplay->set_display(id, display);
}

GuestStatus Services::guest_status() const
{
    dev::goldfish::PipeLockGuard guard(state_->ctx.core);
    return state_->ctx.status;
}

size_t Services::live_connections() const
{
    dev::goldfish::PipeLockGuard guard(state_->ctx.core);
    return state_->ctx.live;
}

VanServices* Services::handle() { return &state_->handle; }

}  // namespace van::services

// ---- C API (host.h) ----

using van::services::Services;

extern "C" {

void van_services_sensor_event(VanServices* services, int sensor, const float* values, int count)
{
    if (services) services->self->sensor_event(sensor, values, count);
}

void van_services_location_update(VanServices* services, const VanLocation* location)
{
    if (services && location) services->self->location_update(*location);
}

void van_services_clipboard_from_host(VanServices* services, const char* utf8, size_t len)
{
    if (services) services->self->clipboard_from_host(utf8 ? std::string_view(utf8, len) : std::string_view());
}

void van_services_fingerprint_touch(VanServices* services, int finger_id)
{
    if (services) services->self->fingerprint_touch(finger_id);
}

int van_services_boot_property_set(VanServices* services, const char* name, const char* value)
{
    return services && name && services->self->set_boot_property(name, value) ? 0 : -1;
}

int van_services_display_set(VanServices* services, uint32_t id, uint32_t width, uint32_t height, uint32_t dpi,
                             uint32_t flags)
{
    return services && services->self->set_display(id, van::services::DisplayConfig{width, height, dpi, flags}) ? 0
                                                                                                                  : -1;
}

}  // extern "C"

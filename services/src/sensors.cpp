// SPDX-License-Identifier: GPL-2.0-or-later
//
// qemud:sensors, ported from the previous VirtualAndroid project's sensors.c.
// Protocol (framed) as the guest's sensors multihal (device/generic/goldfish
// hals/sensors) speaks it:
//   guest -> host
//     "list-sensors"            host replies "<decimal mask>"; the HAL then
//                               closes and reconnects
//     "time:<elapsedRealtime ns>"
//     "set-delay:<ms>"          report period
//     "set:<name>:<0|1>"        enable or disable one sensor
//     "wake"                    echoed
//   host -> guest, at once after "set:" and then every period while a sensor
//   of the client is enabled:
//     "<event>:<values>:<measurement id>" per enabled sensor, in id order,
//     "guest-sync:<guest time>" and "sync:<host us>"
// as the stock emulator does (the R1 oracle trace): the guest multiplies
// guest-sync by 1000 and keeps the bias at or below 0, so its timestamps are
// its own receive times.
#include <algorithm>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "internal.h"

namespace van::services {

namespace {

constexpr uint32_t kMaxPeriodMs = 3600 * 1000;
constexpr uint32_t kDefaultDelayMs = 800;
// A client whose guest has this much unread output skips a report: sensor
// values are "latest wins", and a stalled HAL must not grow the queue.
constexpr size_t kBacklogBytes = 8 * 1024;

}  // namespace

struct SensorsService::Client final : QemudHandler {
    Client(SensorsService& s, QemudClient& c) : service(s), client(c) { service.clients_.push_back(this); }
    ~Client() override
    {
        std::erase(service.clients_, this);
        service.update_host();
        service.reschedule();
    }

    void on_message(std::string_view m) override
    {
        const std::string msg(m);  // NUL-terminated for the number parsers
        if (msg == "list-sensors") {
            const uint32_t mask = service.available_mask();
            log(LogLevel::Info, "qemud:sensors", "guest asks for sensors: mask 0x%x", mask);
            client.send_message(std::to_string(mask));
            return;
        }
        if (msg == "wake") {
            client.send_message("wake");
            return;
        }
        if (msg.starts_with("set-delay:")) {
            const long ms = std::strtol(msg.c_str() + 10, nullptr, 10);
            delay_ms = static_cast<uint32_t>(ms < 0 ? 0 : ms > long{kMaxPeriodMs} ? kMaxPeriodMs : ms);
            service.update_host();
            if (enabled) service.tick(*this);
            service.reschedule();
            return;
        }
        if (msg.starts_with("set:")) {
            const size_t colon = msg.find(':', 4);
            const int id = colon == std::string::npos ? -1 : protocol::sensor_from_name(std::string_view(msg).substr(4, colon - 4));
            if (id < 0 || !(service.available_mask() & (1u << id))) {
                log(LogLevel::GuestError, "qemud:sensors", "set of an unavailable sensor: '%s'", msg.c_str());
                return;
            }
            if (msg[colon + 1] == '1') {
                enabled |= 1u << id;
            } else {
                enabled &= ~(1u << id);
            }
            service.update_host();
            service.tick(*this);
            service.reschedule();
            return;
        }
        if (msg.starts_with("time:")) {
            char* end = nullptr;
            const long long guest_ns = std::strtoll(msg.c_str() + 5, &end, 10);
            if (end != msg.c_str() + 5) {
                service.ctx_.guest_time_offset_ns =
                    static_cast<int64_t>(guest_ns) - static_cast<int64_t>(service.ctx_.now_ns());
            }
            return;
        }
        log(LogLevel::GuestError, "qemud:sensors", "unknown request '%s'", msg.c_str());
    }

    SensorsService& service;
    QemudClient& client;
    uint32_t enabled = 0;
    uint32_t delay_ms = kDefaultDelayMs;
    uint64_t next_ns = 0;  // next report, 0: none
};

SensorsService::SensorsService(Context& ctx)
    : QemudService(ctx, "sensors", true), timer_(ctx.scheduler, [this] { on_timer(); })
{
    // At rest, upright, as the previous project's defaults; pressure and
    // proximity ("far") as the stock emulator reports them.
    values_[VAN_SENSOR_ACCELERATION].v[1] = 9.81f;
    values_[VAN_SENSOR_ACCELERATION_UNCALIBRATED].v[1] = 9.81f;
    values_[VAN_SENSOR_MAGNETIC_FIELD].v[1] = 5.9f;
    values_[VAN_SENSOR_MAGNETIC_FIELD].v[2] = -48.4f;
    values_[VAN_SENSOR_MAGNETIC_FIELD_UNCALIBRATED].v[1] = 5.9f;
    values_[VAN_SENSOR_MAGNETIC_FIELD_UNCALIBRATED].v[2] = -48.4f;
    values_[VAN_SENSOR_PROXIMITY].v[0] = 1.0f;
    values_[VAN_SENSOR_PRESSURE].v[0] = 1013.25f;
}

SensorsService::~SensorsService() = default;

std::unique_ptr<QemudHandler> SensorsService::connect(QemudClient& client, const char*)
{
    return std::make_unique<Client>(*this, client);
}

uint32_t SensorsService::available_mask() const
{
    uint32_t mask = kDefaultSensorsMask;
    if (ctx_.config.sensors_mask) {
        mask = *ctx_.config.sensors_mask;
    } else if (ctx_.host.sensor_available_mask) {
        mask = ctx_.host.sensor_available_mask(ctx_.host.opaque);
    }
    return mask & ((1u << VAN_SENSOR_COUNT) - 1);
}

void SensorsService::set_values(VanSensor sensor, const float* values, int count)
{
    const auto set = [&](int id) {
        Value& v = values_[static_cast<size_t>(id)];
        const int n = std::min(count, protocol::sensor_desc(static_cast<VanSensor>(id)).values);
        for (int i = 0; i < n; i++) v.v[i] = values[i];
        v.measurement_id++;
    };
    set(sensor);
    const int twin = protocol::sensor_desc(sensor).twin;
    if (twin >= 0) set(twin);
}

uint64_t SensorsService::period_ns(const Client& c) const
{
    const uint32_t ms = std::clamp(c.delay_ms, std::max<uint32_t>(ctx_.config.sensors_min_period_ms, 1), kMaxPeriodMs);
    return uint64_t{ms} * dev::kNsPerMs;
}

void SensorsService::tick(Client& c)
{
    const uint64_t now = ctx_.now_ns();
    if (c.client.pending() < kBacklogBytes) {
        for (int id = 0; id < VAN_SENSOR_COUNT; id++) {
            if (!(c.enabled & (1u << id))) continue;
            const Value& v = values_[static_cast<size_t>(id)];
            c.client.send_message(protocol::sensor_report(static_cast<VanSensor>(id), v.v, v.measurement_id));
        }
        char buf[64];
        std::snprintf(buf, sizeof(buf), "guest-sync:%" PRId64, static_cast<int64_t>(now) + ctx_.guest_time_offset_ns);
        c.client.send_message(buf);
        std::snprintf(buf, sizeof(buf), "sync:%" PRIu64, now / 1000);
        c.client.send_message(buf);
    }
    c.next_ns = c.enabled ? now + period_ns(c) : 0;
}

void SensorsService::reschedule()
{
    uint64_t next = 0;
    for (const Client* c : clients_) {
        if (c->next_ns && (!next || c->next_ns < next)) next = c->next_ns;
    }
    if (next) {
        timer_.arm_at(next);
    } else {
        timer_.disarm();
    }
}

void SensorsService::on_timer()
{
    dev::goldfish::PipeLockGuard guard(ctx_.core);
    const uint64_t now = ctx_.now_ns();
    // A tick may not close a client, so the list is stable here.
    for (Client* c : clients_) {
        if (c->next_ns && c->next_ns <= now) tick(*c);
    }
    reschedule();
}

// The union of what the clients want, told to the host when it changes.
void SensorsService::update_host()
{
    uint32_t want = 0;
    std::array<uint32_t, VAN_SENSOR_COUNT> period{};
    for (const Client* c : clients_) {
        for (int id = 0; id < VAN_SENSOR_COUNT; id++) {
            if (!(c->enabled & (1u << id))) continue;
            const uint32_t ms = std::max(c->delay_ms, ctx_.config.sensors_min_period_ms);
            auto& p = period[static_cast<size_t>(id)];
            p = (want & (1u << id)) ? std::min(p, ms) : ms;
            want |= 1u << id;
        }
    }
    const VanServicesHost& h = ctx_.host;
    for (int id = 0; id < VAN_SENSOR_COUNT; id++) {
        const bool on = want & (1u << id);
        const bool was = host_enabled_ & (1u << id);
        const uint32_t ms = on ? period[static_cast<size_t>(id)] : 0;
        if (on != was || (on && ms != host_period_ms_[static_cast<size_t>(id)])) {
            log(LogLevel::Debug, "qemud:sensors", "%s %s (%u ms)", protocol::sensor_desc(static_cast<VanSensor>(id)).name,
                on ? "on" : "off", ms);
            if (h.sensor_set_enabled) h.sensor_set_enabled(h.opaque, static_cast<VanSensor>(id), on, ms);
        }
        host_period_ms_[static_cast<size_t>(id)] = ms;
    }
    host_enabled_ = want;
}

}  // namespace van::services

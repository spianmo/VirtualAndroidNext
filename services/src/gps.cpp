// SPDX-License-Identifier: GPL-2.0-or-later
//
// qemud:gps, ported from the previous VirtualAndroid project's gps.c. The
// guest's GNSS HAL (device/generic/goldfish hals/gnss GnssHwConn) opens
// "pipe:qemud:gps" (unframed) when location is started and parses NMEA
// sentences: $GPGGA (altitude, satellites) then $GPRMC (position, speed,
// course). Each host fix is sent at once and repeated every second until the
// next, so the guest keeps a 1 Hz fix; without a fix the guest gets nothing.
#include <chrono>

#include "internal.h"

namespace van::services {

namespace {

constexpr uint64_t kRepeatNs = 1000 * dev::kNsPerMs;
// After a host fix, repeat only if the next one is late.
constexpr uint64_t kHostGraceNs = 1500 * dev::kNsPerMs;

int64_t unix_ms_now()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

}  // namespace

struct GpsService::Client final : QemudHandler {
    Client(GpsService& s, QemudClient& c) : service(s), client(c)
    {
        service.clients_.push_back(this);
        if (service.clients_.size() == 1) service.set_host_enabled(true);
    }
    ~Client() override
    {
        std::erase(service.clients_, this);
        if (service.clients_.empty()) {
            service.timer_.disarm();
            service.set_host_enabled(false);
        }
    }
    void on_message(std::string_view message) override
    {
        log(LogLevel::Debug, "qemud:gps", "%zu bytes from the guest ignored", message.size());
    }

    GpsService& service;
    QemudClient& client;
};

GpsService::GpsService(Context& ctx) : QemudService(ctx, "gps", false), timer_(ctx.scheduler, [this] { on_timer(); })
{
}

GpsService::~GpsService() = default;

std::unique_ptr<QemudHandler> GpsService::connect(QemudClient& client, const char*)
{
    auto c = std::make_unique<Client>(*this, client);
    log(LogLevel::Info, "qemud:gps", "the guest GNSS HAL connected");
    if (have_fix_) {
        std::string gga, rmc;
        if (protocol::format_nmea(fix_, unix_ms_now(), gga, rmc)) {
            client.send_message(gga);
            client.send_message(rmc);
        }
        timer_.arm_after(kRepeatNs);
    }
    return c;
}

void GpsService::set_host_enabled(bool on)
{
    if (on == host_enabled_) return;
    host_enabled_ = on;
    if (ctx_.host.location_set_enabled) ctx_.host.location_set_enabled(ctx_.host.opaque, on);
}

void GpsService::send_fix()
{
    if (!have_fix_ || clients_.empty()) return;
    std::string gga, rmc;
    if (!protocol::format_nmea(fix_, unix_ms_now(), gga, rmc)) return;
    for (Client* c : clients_) {
        c->client.send_message(gga);
        c->client.send_message(rmc);
    }
}

void GpsService::update(const VanLocation& location)
{
    std::string gga, rmc;
    if (!protocol::format_nmea(location, 0, gga, rmc)) {
        log(LogLevel::Warning, "qemud:gps", "invalid fix dropped");
        return;
    }
    fix_ = location;
    have_fix_ = true;
    send_fix();
    if (!clients_.empty()) timer_.arm_after(kHostGraceNs);
}

void GpsService::on_timer()
{
    dev::goldfish::PipeLockGuard guard(ctx_.core);
    if (clients_.empty() || !have_fix_) return;
    send_fix();
    timer_.arm_after(kRepeatNs);
}

}  // namespace van::services

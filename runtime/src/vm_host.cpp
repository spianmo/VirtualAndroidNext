// SPDX-License-Identifier: GPL-2.0-or-later
//
// The in-process guest's host peripherals (vm_host.h).
#include "vm_host.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace van::runtime::vm {

namespace dev = van::devices;

static_assert(VAN_VM_SENSOR_COUNT == 20, "the sensor ids are the services' (van/services/host.h, VanSensor)");

namespace {

bool fail(std::string* why, const std::string& what)
{
    if (why) *why = what;
    return false;
}

bool check_camera(const van_vm_camera& c, uint32_t index, std::string* why)
{
    const std::string name = "camera " + std::to_string(index);
    if (c.facing != 0 && c.facing != 1) return fail(why, name + ": facing is 0 (back) or 1 (front)");
    if (c.orientation_deg != 0 && c.orientation_deg != 90 && c.orientation_deg != 180 && c.orientation_deg != 270)
        return fail(why, name + ": orientation is 0, 90, 180 or 270");
    size_t n = 0;
    for (const auto& s : c.sizes) {
        if (s.width == 0 && s.height == 0) break;
        if (s.width < 2 || s.height < 2 || s.width > VAN_VM_CAMERA_MAX_DIM || s.height > VAN_VM_CAMERA_MAX_DIM ||
            (s.width & 1) || (s.height & 1)) {
            return fail(why, name + ": size " + std::to_string(s.width) + "x" + std::to_string(s.height) +
                                 " is not even and 2.." + std::to_string(VAN_VM_CAMERA_MAX_DIM) + " on each side");
        }
        n++;
    }
    if (!n) return fail(why, name + " has no size");
    return true;
}

}  // namespace

bool copy_host(const van_vm_host& host, van_vm_host* out, std::string* why)
{
    if (host.version < 1 || host.version > VAN_VM_HOST_VERSION) {
        return fail(why, "van_vm_host version " + std::to_string(host.version) + ", this runtime takes 1.." +
                             std::to_string(VAN_VM_HOST_VERSION));
    }
    if (host.size < kHostSizes[host.version]) {
        return fail(why, "van_vm_host is smaller than version " + std::to_string(host.version) + "'s");
    }
    van_vm_host h;
    std::memset(&h, 0, sizeof(h));
    std::memcpy(&h, &host, std::min<uint64_t>(host.size, sizeof(h)));
    if (h.sensors >> VAN_VM_SENSOR_COUNT) return fail(why, "a sensor bit past the last sensor");
    if (h.sensors & ~kHostSensors) {
        return fail(why, "sensor 15 (rgbc light), 18 (heading) or 19 (off-body detect): the guest's sensor HAL "
                         "has none of them");
    }
    if (h.location > 1) return fail(why, "location is 0 or 1");
    if (h.camera_count > VAN_VM_MAX_CAMERAS) {
        return fail(why, "at most " + std::to_string(VAN_VM_MAX_CAMERAS) + " cameras");
    }
    for (uint32_t i = 0; i < h.camera_count; i++) {
        if (!check_camera(h.cameras[i], i, why)) return false;
    }
    if (h.audio >> 2) return fail(why, "audio bits past the microphone's");
    if (h.network > 1) return fail(why, "network is 0 or 1");
    if (h.cellular > 1) return fail(why, "cellular is 0 or 1");
    if (!h.native_certificate != !h.native_sign) return fail(why, "native_certificate and native_sign: both or neither");
    if (h.outgoing_calls > VAN_VM_OUTGOING_HOST) {
        return fail(why, "outgoing_calls is VAN_VM_OUTGOING_SIMULATED (0) or _HOST (1)");
    }
    if (h.outgoing_calls == VAN_VM_OUTGOING_HOST && !h.call_handoff) {
        return fail(why, "outgoing_calls VAN_VM_OUTGOING_HOST needs call_handoff");
    }
    if (h.keyboard > VAN_VM_KEYBOARD_GUEST) {
        return fail(why, "keyboard is VAN_VM_KEYBOARD_DEFAULT (0), _HOST (1) or _GUEST (2)");
    }
    if (h.bluetooth > 1) return fail(why, "bluetooth is 0 or 1");
    if (h.bluetooth && (!h.bluetooth_scan || !h.bluetooth_connect || !h.bluetooth_gatt)) {
        return fail(why, "bluetooth 1 needs bluetooth_scan, bluetooth_connect and bluetooth_gatt");
    }
    if (h.notifications > VAN_VM_NOTIFICATIONS_ON) {
        return fail(why, "notifications is VAN_VM_NOTIFICATIONS_DEFAULT (0), _OFF (1) or _ON (2)");
    }
    if (h.notifications == VAN_VM_NOTIFICATIONS_ON && !h.notification) {
        return fail(why, "notifications VAN_VM_NOTIFICATIONS_ON without notification");
    }
    h.size = sizeof(h);
    *out = h;
    return true;
}

namespace {

bool to_uuid(const van_vm_bt_uuid& in, devices::bluetooth::Uuid* out)
{
    if (in.size != 2 && in.size != 4 && in.size != 16) return false;
    *out = devices::bluetooth::Uuid::of(in.bytes, in.size);
    return true;
}

bool to_uuids(const van_vm_bt_uuid* in, uint32_t n, std::vector<devices::bluetooth::Uuid>* out)
{
    if (n && !in) return false;
    out->clear();
    for (uint32_t i = 0; i < n; i++) {
        devices::bluetooth::Uuid u;
        if (!to_uuid(in[i], &u)) return false;
        out->push_back(u);
    }
    return true;
}

}  // namespace

bool to_advertisement(const van_vm_bt_advertisement& in, devices::bluetooth::Advertisement* out)
{
    if (in.size < kBtAdvertisementSizeV1 || in.peripheral == 0) return false;
    if (in.rssi < -128 || in.rssi > 127 || in.tx_power < -128 || in.tx_power > 127) return false;
    if ((in.name_len && !in.name) || (in.service_data_count && !in.service_data)) return false;
    devices::bluetooth::Advertisement a;
    a.peripheral = in.peripheral;
    a.rssi = static_cast<int8_t>(in.rssi);
    a.connectable = in.connectable != 0;
    if (in.name) a.name.assign(in.name, std::min<uint32_t>(in.name_len, 248));
    if (in.tx_power != 127) a.tx_power = static_cast<int8_t>(in.tx_power);
    if (!to_uuids(in.services, in.service_count, &a.services)) return false;
    if (!to_uuids(in.solicited, in.solicited_count, &a.solicited)) return false;
    if (in.manufacturer) a.manufacturer = std::vector<uint8_t>(in.manufacturer, in.manufacturer + in.manufacturer_len);
    for (uint32_t i = 0; i < in.service_data_count; i++) {
        const van_vm_bt_service_data& sd = in.service_data[i];
        devices::bluetooth::ServiceData d;
        if (!to_uuid(sd.uuid, &d.uuid) || (sd.len && !sd.data)) return false;
        if (sd.len) d.data.assign(sd.data, sd.data + sd.len);
        a.service_data.push_back(std::move(d));
    }
    *out = std::move(a);
    return true;
}

bool to_database(const van_vm_bt_attribute* attributes, uint32_t count,
                 std::vector<devices::bluetooth::GattAttribute>* out)
{
    if (count > kMaxBtAttributes || (count && !attributes)) return false;
    std::vector<devices::bluetooth::GattAttribute> db;
    db.reserve(count);
    for (uint32_t i = 0; i < count; i++) {
        const van_vm_bt_attribute& a = attributes[i];
        if (a.kind > VAN_VM_BT_DESCRIPTOR) return false;
        devices::bluetooth::GattAttribute g;
        g.kind = static_cast<devices::bluetooth::GattKind>(a.kind);
        g.id = a.id;
        g.properties = a.properties;
        g.include = a.include;
        if (a.kind != VAN_VM_BT_INCLUDE && !to_uuid(a.uuid, &g.uuid)) return false;
        db.push_back(g);
    }
    *out = std::move(db);
    return true;
}

bool to_reason(int32_t reason, devices::bluetooth::LeReason* out)
{
    if (reason < VAN_VM_BT_LOCAL || reason > VAN_VM_BT_FAILED) return false;
    *out = static_cast<devices::bluetooth::LeReason>(reason);
    return true;
}

int32_t host_sensor_for(uint64_t host_sensors, int32_t id)
{
    if (id < 0 || id >= VAN_VM_SENSOR_COUNT) return -1;
    if ((host_sensors >> id) & 1) return id;
    int32_t calibrated = -1;
    switch (id) {
    case VAN_VM_SENSOR_MAGNETIC_FIELD_UNCALIBRATED:
        calibrated = VAN_VM_SENSOR_MAGNETIC_FIELD;
        break;
    case VAN_VM_SENSOR_GYROSCOPE_UNCALIBRATED:
        calibrated = VAN_VM_SENSOR_GYROSCOPE;
        break;
    case VAN_VM_SENSOR_ACCELERATION_UNCALIBRATED:
        calibrated = VAN_VM_SENSOR_ACCELERATION;
        break;
    default:
        return -1;
    }
    return (host_sensors >> calibrated) & 1 ? calibrated : -1;
}

bool camera_size_listed(const van_vm_camera& camera, uint32_t width, uint32_t height)
{
    for (const auto& s : camera.sizes) {
        if (s.width == 0 && s.height == 0) break;
        if (s.width == width && s.height == height) return true;
    }
    return false;
}

bool copy_battery(const van_vm_battery& battery, van_vm_battery* out)
{
    if (battery.size < kBatterySizeV1) return false;
    van_vm_battery b;
    std::memset(&b, 0, sizeof(b));
    std::memcpy(&b, &battery, std::min<uint64_t>(battery.size, sizeof(b)));
    b.size = sizeof(b);
    *out = b;
    return true;
}

dev::goldfish::BatteryState battery_state(const van_vm_battery& battery)
{
    dev::goldfish::HostBatteryInfo info;
    if (battery.percent < 0) {
        info.ac_online = true;
        info.charging = false;
        info.capacity_percent = 100;
    } else {
        info.charging = battery.charging != 0;
        info.ac_online = battery.ac != 0 || info.charging;
        info.capacity_percent = std::min(battery.percent, 100);
    }
    return dev::goldfish::battery_state_from_host(info);
}

bool valid_location(const van_vm_location& fix)
{
    return std::isfinite(fix.latitude_deg) && std::isfinite(fix.longitude_deg) && std::fabs(fix.latitude_deg) <= 90.0 &&
           std::fabs(fix.longitude_deg) <= 180.0;
}

bool valid_sensor_event(int32_t sensor, const float* values, uint32_t count)
{
    if (sensor < 0 || sensor >= VAN_VM_SENSOR_COUNT || !values || count == 0 || count > kMaxSensorValues) return false;
    for (uint32_t i = 0; i < count; i++) {
        if (!std::isfinite(values[i])) return false;
    }
    return true;
}

void LatestFrame::start(uint32_t width, uint32_t height)
{
    std::lock_guard lock(mu_);
    started_ = true;
    have_ = false;
    unread_ = false;
    width_ = width;
    height_ = height;
    timestamp_ns_ = 0;
    nv21_.assign(nv21_size(width, height), 0);
    counts_ = Counts{};
}

void LatestFrame::stop()
{
    std::lock_guard lock(mu_);
    started_ = false;
    have_ = false;
    unread_ = false;
    std::vector<uint8_t>().swap(nv21_);
}

bool LatestFrame::started() const
{
    std::lock_guard lock(mu_);
    return started_;
}

bool LatestFrame::push(const uint8_t* nv21, size_t len, uint32_t width, uint32_t height, int64_t timestamp_ns)
{
    std::lock_guard lock(mu_);
    if (!started_ || !nv21 || width != width_ || height != height_ || len < nv21_.size()) {
        counts_.dropped++;
        return false;
    }
    std::memcpy(nv21_.data(), nv21, nv21_.size());
    timestamp_ns_ = timestamp_ns;
    have_ = true;
    unread_ = true;
    counts_.pushed++;
    return true;
}

bool LatestFrame::read(uint8_t* nv21, size_t len, int64_t* timestamp_ns)
{
    std::lock_guard lock(mu_);
    if (!started_ || !have_ || !nv21 || len != nv21_.size()) return false;
    std::memcpy(nv21, nv21_.data(), len);
    if (timestamp_ns) *timestamp_ns = timestamp_ns_;
    counts_.read++;
    if (unread_) counts_.fresh++;
    unread_ = false;
    return true;
}

LatestFrame::Counts LatestFrame::counts() const
{
    std::lock_guard lock(mu_);
    return counts_;
}

std::optional<Vibrator::Call> Vibrator::rumble(const dev::virtio::InputRumble& r, uint64_t now_ms)
{
    const bool playing = on_ && now_ms < until_ms_;
    const uint32_t magnitude = std::max(r.strong, r.weak);
    if (!r.play || magnitude == 0) {
        // a stop of the effect that plays (a silent play stops any),
        // before its end
        if (r.play || r.effect == effect_) on_ = false;
        if (!playing || on_) return std::nullopt;
        return Call{0, 0};
    }
    // the high byte: Android's 0..255 amplitude a, which EventHub sends
    // as a << 8 (and a full-scale encoding as a << 8 | a), exactly
    const uint32_t amplitude = std::max<uint32_t>(1, magnitude >> 8);
    const Call call{r.duration_ms < 0 ? UINT32_MAX : static_cast<uint32_t>(std::max<int32_t>(1, r.duration_ms)),
                    amplitude};
    if (held_) {
        // the ring's repeating waveform that Android's input stack still
        // steps after Telecom's stop; another shape is a new vibration,
        // which replaced it in the guest
        if (n_shapes_ == 0 || ring_shape(call)) {
            held_plays_++;
            return std::nullopt;
        }
        held_ = false;
        replaced_++;
    }
    recent_[plays_++ % kRecent] = Play{now_ms, call};
    on_ = true;
    effect_ = r.effect;
    until_ms_ = r.duration_ms < 0 ? UINT64_MAX : now_ms + call.duration_ms;
    return call;
}

bool Vibrator::ring_shape(const Call& c) const
{
    return std::any_of(shapes_, shapes_ + n_shapes_, [&c](const Call& s) {
        return s.duration_ms == c.duration_ms && s.amplitude == c.amplitude;
    });
}

void Vibrator::ring(uint64_t now_ms)
{
    held_ = false;
    ringing_ = true;
    ring_ms_ = now_ms;
}

std::optional<Vibrator::Call> Vibrator::hold(uint64_t now_ms)
{
    if (held_) return std::nullopt;
    const uint64_t from = ringing_ ? (ring_ms_ > kRingLeadMs ? ring_ms_ - kRingLeadMs : 0)
                                   : (now_ms > kRingShapesMs ? now_ms - kRingShapesMs : 0);
    ringing_ = false;
    const auto in = [from, now_ms](const Play& p) { return p.at_ms >= from && p.at_ms <= now_ms; };
    n_shapes_ = 0;
    const uint64_t first = plays_ > kRecent ? plays_ - kRecent : 0;
    for (uint64_t i = first; i + 1 < plays_; i++) {
        const Play& p = recent_[i % kRecent];
        if (in(p) && !ring_shape(p.call)) shapes_[n_shapes_++] = p.call;
    }
    if (plays_ > first && in(recent_[(plays_ - 1) % kRecent])) {
        const Call& latest = recent_[(plays_ - 1) % kRecent].call;
        if (n_shapes_ == 0) {
            shapes_[n_shapes_++] = latest;
        } else if (!ring_shape(latest)) {
            replaced_++;
            return std::nullopt;
        }
    }
    held_ = true;
    const bool playing = on_ && now_ms < until_ms_;
    on_ = false;
    if (!playing) return std::nullopt;
    return Call{0, 0};
}

std::optional<Vibrator::Call> Vibrator::off(uint64_t now_ms)
{
    const bool playing = on_ && now_ms < until_ms_;
    on_ = false;
    held_ = false;
    ringing_ = false;
    if (!playing) return std::nullopt;
    return Call{0, 0};
}

}  // namespace van::runtime::vm

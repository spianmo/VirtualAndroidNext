// SPDX-License-Identifier: GPL-2.0-or-later
//
// A VanServicesHost for tests: records every callback and answers from
// fields the test sets. Callbacks may run on transport or scheduler
// threads; the fields are guarded by `mu`.
#pragma once

#include <cstring>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "van/services/host.h"

namespace van_test {

struct RecordingHost {
    RecordingHost()
    {
        host.abi_version = VAN_SERVICES_HOST_ABI_VERSION;
        host.opaque = this;
        host.guest_event = [](void* o, VanGuestEvent e) {
            auto* h = self(o);
            std::lock_guard lock(h->mu);
            h->events.push_back(e);
        };
        host.boot_properties = [](void* o, VanBootPropertyFn add, void* ctx) {
            auto* h = self(o);
            std::vector<std::pair<std::string, std::optional<std::string>>> props;
            {
                std::lock_guard lock(h->mu);
                props = h->extra_properties;
            }
            for (const auto& [name, value] : props) add(ctx, name.c_str(), value ? value->c_str() : nullptr);
        };
        host.sensor_available_mask = [](void* o) {
            auto* h = self(o);
            std::lock_guard lock(h->mu);
            return h->sensor_mask;
        };
        host.sensor_set_enabled = [](void* o, VanSensor s, bool on, uint32_t ms) {
            auto* h = self(o);
            std::lock_guard lock(h->mu);
            h->sensor_calls.emplace_back(static_cast<int>(s), on, ms);
        };
        host.location_set_enabled = [](void* o, bool on) {
            auto* h = self(o);
            std::lock_guard lock(h->mu);
            h->location_calls.push_back(on);
        };
        host.clipboard_from_guest = [](void* o, const char* utf8, size_t len) {
            auto* h = self(o);
            std::lock_guard lock(h->mu);
            h->clipboard.emplace_back(utf8, len);
        };
        host.camera_count = [](void* o) {
            auto* h = self(o);
            std::lock_guard lock(h->mu);
            return static_cast<int>(h->cameras.size());
        };
        host.camera_info = [](void* o, int i, VanCameraInfo* out) {
            auto* h = self(o);
            std::lock_guard lock(h->mu);
            if (i < 0 || i >= static_cast<int>(h->cameras.size())) return false;
            *out = h->cameras[static_cast<size_t>(i)];
            return true;
        };
        host.camera_start = [](void* o, int i, int w, int hgt) {
            auto* h = self(o);
            std::lock_guard lock(h->mu);
            h->camera_starts.emplace_back(i, w, hgt);
            return h->camera_start_ok;
        };
        host.camera_stop = [](void* o, int i) {
            auto* h = self(o);
            std::lock_guard lock(h->mu);
            h->camera_stops.push_back(i);
        };
        host.camera_read_frame = [](void* o, int, uint8_t* nv21, size_t len, int64_t* ts) {
            auto* h = self(o);
            std::lock_guard lock(h->mu);
            if (h->frame.size() != len) return false;
            std::memcpy(nv21, h->frame.data(), len);
            *ts = 0;
            return true;
        };
        host.address_space_write = [](void* o, uint64_t offset, const void* data, size_t len) {
            auto* h = self(o);
            std::lock_guard lock(h->mu);
            h->address_space[offset] = std::string(static_cast<const char*>(data), len);
            return true;
        };
        host.multidisplay_bind = [](void* o, uint32_t id, uint32_t cb) {
            auto* h = self(o);
            std::lock_guard lock(h->mu);
            h->binds.emplace_back(id, cb);
        };
        host.lights_set_brightness = [](void* o, const char* light, unsigned v) {
            auto* h = self(o);
            std::lock_guard lock(h->mu);
            h->lights.emplace_back(light, v);
        };
        host.random_bytes = [](void* o, void* buf, size_t len) {
            auto* h = self(o);
            std::lock_guard lock(h->mu);
            for (size_t i = 0; i < len; i++) static_cast<uint8_t*>(buf)[i] = static_cast<uint8_t>(h->random_seed + i);
        };
    }
    RecordingHost(const RecordingHost&) = delete;
    RecordingHost& operator=(const RecordingHost&) = delete;

    template <typename T>
    T get(T RecordingHost::*field)
    {
        std::lock_guard lock(mu);
        return this->*field;
    }

    VanServicesHost host{};
    std::mutex mu;
    std::vector<VanGuestEvent> events;
    std::vector<std::pair<std::string, std::optional<std::string>>> extra_properties;
    uint32_t sensor_mask = 0x207ff;
    std::vector<std::tuple<int, bool, uint32_t>> sensor_calls;
    std::vector<bool> location_calls;
    std::vector<std::string> clipboard;
    std::vector<VanCameraInfo> cameras;
    bool camera_start_ok = true;
    std::vector<std::tuple<int, int, int>> camera_starts;
    std::vector<int> camera_stops;
    std::string frame;  // NV21 of the started size
    std::map<uint64_t, std::string> address_space;
    std::vector<std::pair<uint32_t, uint32_t>> binds;
    std::vector<std::pair<std::string, unsigned>> lights;
    uint8_t random_seed = 0x40;

private:
    static RecordingHost* self(void* o) { return static_cast<RecordingHost*>(o); }
};

}  // namespace van_test

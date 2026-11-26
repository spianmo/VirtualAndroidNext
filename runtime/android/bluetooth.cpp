// SPDX-License-Identifier: GPL-2.0-or-later
//
// The Bluetooth controller on the console port "bluetooth" and the host's
// LE central behind it (bluetooth.h).
#include "bluetooth.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "android_host.h"
#include "van/devices/bluetooth/hci_controller.h"
#include "van/runtime/port_endpoint.h"
#include "vm_host.h"

namespace van::runtime::android {
namespace {

namespace bt = van::devices::bluetooth;
namespace vmh = van::runtime::vm;
using van::devices::virtio::ConsolePort;

// How long the balanced off waits for a host callback in progress (they
// return at once: one that holds it longer does not return)
constexpr auto kOffWait = std::chrono::seconds(2);

class BluetoothEndpoint;

// The process's: the run's Bluetooth host, from its init to its balanced off
struct Bt {
    // the host's callbacks, each made under host_mu
    std::timed_mutex host_mu;
    bool forwarding = false;
    van_vm_host host{};
    Runtime* rt = nullptr;
    bool scanning = false;
    std::set<uint64_t> asked;  // connect(on) without its off yet
    uint64_t scans = 0, connects = 0, gatt = 0;
    // where the host's pushes go, under route_mu (held only to post)
    std::mutex route_mu;
    bool open = false;
    van::devices::Executor* loop = nullptr;
    std::weak_ptr<BluetoothEndpoint> endpoint;
};

Bt& state()
{
    static auto* b = new Bt;
    return *b;
}

// ---- the host's callbacks, on the device models' event loop ----

void host_scan(bool on, bool active)
{
    Bt& b = state();
    std::lock_guard lock(b.host_mu);
    if (!b.forwarding) return;
    b.scanning = on;
    if (on) b.scans++;
    b.rt->log("android: host bluetooth scan %s", on ? (active ? "on (active)" : "on (passive)") : "off");
    b.host.bluetooth_scan(b.host.opaque, on ? 1 : 0, active ? 1 : 0);
}

void host_connect(uint64_t peripheral, bool on)
{
    Bt& b = state();
    std::lock_guard lock(b.host_mu);
    if (!b.forwarding) return;
    if (on) {
        b.asked.insert(peripheral);
        b.connects++;
    } else {
        b.asked.erase(peripheral);
    }
    b.rt->log("android: host bluetooth connect %llu %s", static_cast<unsigned long long>(peripheral),
              on ? "on" : "off");
    b.host.bluetooth_connect(b.host.opaque, peripheral, on ? 1 : 0);
}

void host_gatt(const bt::GattRequest& r)
{
    Bt& b = state();
    std::lock_guard lock(b.host_mu);
    if (!b.forwarding) return;
    b.gatt++;
    van_vm_bt_gatt_request q{};
    q.size = sizeof(q);
    q.peripheral = r.peripheral;
    q.request = r.request;
    q.op = static_cast<uint32_t>(r.op);
    q.attribute = r.attribute;
    q.value = r.value.empty() ? nullptr : r.value.data();
    q.len = static_cast<uint32_t>(r.value.size());
    b.rt->debug("android: host bluetooth gatt %u of %u on %llu (request %llu)", q.op, q.attribute,
                static_cast<unsigned long long>(q.peripheral), static_cast<unsigned long long>(q.request));
    b.host.bluetooth_gatt(b.host.opaque, &q);
}

// The host's LE central as the controller drives it: each call posted to
// the device models' event loop (in order), made there while the run
// forwards them
class HostCentral final : public bt::LeHost {
public:
    explicit HostCentral(Runtime& rt) : rt_(rt) {}
    void scan(bool on, bool active) override { rt_.loop().post([on, active] { host_scan(on, active); }); }
    void connect(uint64_t peripheral, bool on) override
    {
        rt_.loop().post([peripheral, on] { host_connect(peripheral, on); });
    }
    void gatt(const bt::GattRequest& request) override { rt_.loop().post([request] { host_gatt(request); }); }

private:
    Runtime& rt_;
};

bt::HciController::Options options(bt::LeHost* le)
{
    bt::HciController::Options o;
    o.le_host = le;
    return o;
}

class BluetoothEndpoint final : public PortEndpoint {
public:
    BluetoothEndpoint(Runtime& rt, bool le)
        : rt_(rt), central_(le ? std::make_unique<HostCentral>(rt) : nullptr), hci_(&rt.loop(), options(central_.get()))
    {
    }

    bt::HciController& hci() { return hci_; }

    void attached(ConsolePort& port) override
    {
        hci_.set_output([&port](const uint8_t* data, size_t len) { return port.write(data, len); });
    }
    size_t on_data(ConsolePort&, const uint8_t* data, size_t len) override
    {
        hci_.receive(data, len);
        return len;
    }
    void on_guest_open(ConsolePort&, bool open) override
    {
        hci_.transport_open(open);
        rt_.log("android: bluetooth: the guest %s the port", open ? "opened" : "closed");
    }
    void on_writable(ConsolePort&) override { hci_.writable(); }
    // after the board's workers: no callback comes, no timer runs
    void stop() override
    {
        hci_.stop();
        const bt::HciController::Stats s = hci_.stats();
        char unknown[48] = "";
        if (s.unknown) {
            std::snprintf(unknown, sizeof(unknown), ", the last 0x%04x", static_cast<unsigned>(s.last_unknown));
        }
        rt_.log("android: bluetooth: %llu commands (%llu unknown%s), %llu resets, %llu inquiries (%llu ended), "
                "%llu pages, %llu events (%llu dropped), %llu data packets dropped",
                static_cast<unsigned long long>(s.commands), static_cast<unsigned long long>(s.unknown), unknown,
                static_cast<unsigned long long>(s.resets), static_cast<unsigned long long>(s.inquiries),
                static_cast<unsigned long long>(s.inquiries_done), static_cast<unsigned long long>(s.pages),
                static_cast<unsigned long long>(s.events), static_cast<unsigned long long>(s.dropped_events),
                static_cast<unsigned long long>(s.data_packets));
        if (!central_) return;
        auto n = [](uint64_t v) { return static_cast<unsigned long long>(v); };
        rt_.log("android: bluetooth: LE: %llu scans, %llu reports (%llu AD structures dropped), %llu connects "
                "(%llu connected, %llu failed), %llu disconnections, %llu ACL packets in, %llu out, %llu ATT "
                "(%llu to the host, %llu errors), %llu notifications, %llu pairings refused",
                n(s.le_scans), n(s.le_reports), n(s.le_ad_dropped), n(s.le_connects), n(s.le_connections),
                n(s.le_failed), n(s.le_disconnections), n(s.acl_in), n(s.acl_out), n(s.att_requests),
                n(s.gatt_requests), n(s.att_errors), n(s.notifications), n(s.smp_refused));
    }

private:
    Runtime& rt_;
    // before the controller, which calls it: destroyed after it
    std::unique_ptr<HostCentral> central_;
    bt::HciController hci_;
};

// A push to the run's controller, on the device models' event loop; false
// without a run that has the host's Bluetooth
template <class F>
bool route(F&& f)
{
    Bt& b = state();
    std::lock_guard lock(b.route_mu);
    if (!b.open || !b.loop) return false;
    b.loop->post([ep = b.endpoint, f = std::forward<F>(f)]() mutable {
        if (auto e = ep.lock()) f(e->hci());
    });
    return true;
}

}  // namespace

void add_bluetooth(Runtime& rt, const van_vm_host* host)
{
    const bool le = host && host->bluetooth == 1;
    auto endpoint = std::make_shared<BluetoothEndpoint>(rt, le);
    std::string why;
    if (!rt.add_port_endpoint("bluetooth", endpoint, &why)) {
        rt.log("android: bluetooth: no controller: %s", why.c_str());
        return;
    }
    rt.log("android: bluetooth: controller on console port bluetooth (Bluetooth 4.2, %s)",
           le ? "the host's LE central" : "no radio");
    if (!le) return;
    Bt& b = state();
    {
        std::lock_guard lock(b.host_mu);
        b.host = *host;
        b.rt = &rt;
        b.forwarding = true;
        b.scanning = false;
        b.asked.clear();
        b.scans = b.connects = b.gatt = 0;
    }
    std::lock_guard lock(b.route_mu);
    b.open = true;
    b.loop = &rt.loop();
    b.endpoint = endpoint;
}

bool bluetooth_off(Runtime& rt)
{
    Bt& b = state();
    {
        std::lock_guard lock(b.route_mu);
        b.open = false;
        b.loop = nullptr;
        b.endpoint.reset();
    }
    if (!b.host_mu.try_lock_for(kOffWait)) {
        rt.log("android: the host's bluetooth callback did not return for %lld s: its scan and connections are "
               "not called off",
               static_cast<long long>(kOffWait.count()));
        return false;
    }
    std::lock_guard lock(b.host_mu, std::adopt_lock);
    if (!b.forwarding) return true;
    b.forwarding = false;
    if (b.scanning) {
        rt.log("android: host bluetooth scan off at the run's end");
        b.host.bluetooth_scan(b.host.opaque, 0, 0);
    }
    for (uint64_t id : b.asked) {
        rt.log("android: host bluetooth connect %llu off at the run's end", static_cast<unsigned long long>(id));
        b.host.bluetooth_connect(b.host.opaque, id, 0);
    }
    rt.log("android: host bluetooth calls this run: %llu scans, %llu connects, %llu GATT requests",
           static_cast<unsigned long long>(b.scans), static_cast<unsigned long long>(b.connects),
           static_cast<unsigned long long>(b.gatt));
    b.scanning = false;
    b.asked.clear();
    b.rt = nullptr;
    return true;
}

// ---- the host's pushes (android_host.h) ----

bool bluetooth_advertisement(const van_vm_bt_advertisement& advertisement)
{
    bt::Advertisement a;
    if (!vmh::to_advertisement(advertisement, &a)) return false;
    return route([a = std::move(a)](bt::HciController& h) { h.le_advertisement(a); });
}

bool bluetooth_connected(uint64_t peripheral, const van_vm_bt_attribute* attributes, uint32_t count, uint32_t mtu)
{
    std::vector<bt::GattAttribute> db;
    if (peripheral == 0 || !vmh::to_database(attributes, count, &db)) return false;
    const auto m = static_cast<uint16_t>(std::min<uint32_t>(mtu, bt::att::kMaxMtu));
    return route([peripheral, db = std::move(db), m](bt::HciController& h) { h.le_connected(peripheral, db, m); });
}

bool bluetooth_disconnected(uint64_t peripheral, int32_t reason)
{
    bt::LeReason r;
    if (peripheral == 0 || !vmh::to_reason(reason, &r)) return false;
    return route([peripheral, r](bt::HciController& h) { h.le_disconnected(peripheral, r); });
}

bool bluetooth_gatt_result(uint64_t peripheral, uint64_t request, int32_t att_error, const uint8_t* value, size_t len)
{
    if (peripheral == 0 || att_error < 0 || att_error > 0xff || (len && !value)) return false;
    std::vector<uint8_t> v(value, value + (value ? len : 0));
    const auto e = static_cast<uint8_t>(att_error);
    return route([peripheral, request, e, v = std::move(v)](bt::HciController& h) {
        h.le_gatt_result(peripheral, request, e, v);
    });
}

bool bluetooth_notification(uint64_t peripheral, uint32_t attribute, const uint8_t* value, size_t len)
{
    if (peripheral == 0 || (len && !value)) return false;
    std::vector<uint8_t> v(value, value + (value ? len : 0));
    return route([peripheral, attribute, v = std::move(v)](bt::HciController& h) {
        h.le_notification(peripheral, attribute, v);
    });
}

}  // namespace van::runtime::android

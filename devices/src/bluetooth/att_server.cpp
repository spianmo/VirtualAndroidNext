// SPDX-License-Identifier: GPL-2.0-or-later
//
// The GATT server of a connection's ATT channel (att_server.h).
#include "van/devices/bluetooth/att_server.h"

#include <algorithm>
#include <set>

namespace van::devices::bluetooth {
namespace {

using Bytes = std::vector<uint8_t>;

uint16_t get16(const uint8_t* p) { return static_cast<uint16_t>(p[0] | p[1] << 8); }

void put16(Bytes& b, uint16_t v)
{
    b.push_back(static_cast<uint8_t>(v));
    b.push_back(static_cast<uint8_t>(v >> 8));
}

bool is(const Uuid& u, uint16_t v)
{
    const auto s = u.short16();
    return s && *s == v;
}

// A UUID from ATT's little-endian bytes (2 or 16)
Uuid from_att(const uint8_t* le, size_t len)
{
    uint8_t be[16];
    for (size_t i = 0; i < len; i++) be[i] = le[len - 1 - i];
    return Uuid::of(be, len);
}

// The handle a request names first (its handle, or its range's start); 0
// for one without
uint16_t request_handle(const std::vector<uint8_t>& pdu)
{
    switch (pdu[0]) {
    case att::kFindInfoReq: case att::kFindByTypeReq: case att::kReadByTypeReq: case att::kReadReq:
    case att::kReadBlobReq: case att::kReadByGroupReq: case att::kWriteReq: case att::kPrepareWriteReq:
        return pdu.size() >= 3 ? get16(pdu.data() + 1) : 0;
    default:
        return 0;
    }
}

// PDUs a server sends that a client has no business sending: ignored
bool server_pdu(uint8_t op)
{
    switch (op) {
    case 0x01: case 0x03: case 0x05: case 0x07: case 0x09: case 0x0b: case 0x0d: case 0x0f:
    case 0x11: case 0x13: case 0x17: case 0x19: case 0x1b: case 0x1d: case 0x21: case 0x23:
        return true;
    default:
        return false;
    }
}

}  // namespace

// ---- the table ----

bool GattTable::build(const std::vector<GattAttribute>& host)
{
    std::vector<GattEntry> e;
    std::map<uint32_t, uint16_t> values;
    std::map<uint16_t, uint16_t> cccds;
    uint16_t service_changed = 0;
    bool full = false;
    auto add = [&](GattEntry x) -> uint16_t {
        if (e.size() >= 0xffff) {
            full = true;
            return 0;
        }
        x.handle = static_cast<uint16_t>(e.size() + 1);
        e.push_back(std::move(x));
        return e.back().handle;
    };
    auto local = [](uint16_t type, Bytes value) {
        GattEntry x;
        x.type = Uuid::of16(type);
        x.value = std::move(value);
        return x;
    };
    auto declaration = [](uint8_t props, uint16_t value_handle, const Uuid& uuid) {
        Bytes v = {props};
        put16(v, value_handle);
        const Bytes u = uuid.att();
        v.insert(v.end(), u.begin(), u.end());
        return v;
    };

    // ours: GAP, GATT
    const uint16_t gap = add(local(gatt::kPrimaryService, Uuid::of16(gatt::kGapService).att()));
    add(local(gatt::kCharacteristic, declaration(prop::kRead, 3, Uuid::of16(gatt::kDeviceName))));
    GattEntry name;
    name.type = Uuid::of16(gatt::kDeviceName);
    name.source = GattEntry::Source::DeviceName;
    add(name);
    add(local(gatt::kCharacteristic, declaration(prop::kRead, 5, Uuid::of16(gatt::kAppearance))));
    add(local(gatt::kAppearance, {0, 0}));
    e[gap - 1].group_end = static_cast<uint16_t>(e.size());
    const uint16_t gatt_service = add(local(gatt::kPrimaryService, Uuid::of16(gatt::kGattService).att()));
    add(local(gatt::kCharacteristic, declaration(prop::kIndicate, 8, Uuid::of16(gatt::kServiceChanged))));
    GattEntry sc;
    sc.type = Uuid::of16(gatt::kServiceChanged);
    sc.source = GattEntry::Source::ServiceChanged;
    sc.properties = prop::kIndicate;
    service_changed = add(sc);
    GattEntry sc_cccd;
    sc_cccd.type = Uuid::of16(gatt::kCccd);
    sc_cccd.source = GattEntry::Source::Cccd;
    sc_cccd.characteristic = service_changed;
    cccds[service_changed] = add(sc_cccd);
    e[gatt_service - 1].group_end = static_cast<uint16_t>(e.size());

    // the host's
    size_t service = 0;  // index + 1 of the open service's declaration
    bool skipping = false;
    uint16_t value = 0;  // the open characteristic's value handle
    uint8_t props = 0;
    bool has_cccd = false;
    std::set<uint32_t> ids;
    std::map<uint32_t, size_t> services;  // id -> index + 1 (0: left out)
    std::vector<std::pair<size_t, uint32_t>> includes;
    auto close_characteristic = [&] {
        if (value && (props & (prop::kNotify | prop::kIndicate)) && !has_cccd) {
            GattEntry c;
            c.type = Uuid::of16(gatt::kCccd);
            c.source = GattEntry::Source::Cccd;
            c.characteristic = value;
            cccds[value] = add(c);
        }
        value = 0;
        props = 0;
        has_cccd = false;
    };
    auto close_service = [&] {
        close_characteristic();
        if (service) e[service - 1].group_end = static_cast<uint16_t>(e.size());
        service = 0;
    };
    for (const GattAttribute& a : host) {
        switch (a.kind) {
        case GattKind::PrimaryService:
        case GattKind::SecondaryService: {
            close_service();
            if (!a.uuid.valid()) return false;
            skipping = is(a.uuid, gatt::kGapService) || is(a.uuid, gatt::kGattService);
            if (skipping) {
                if (a.id) services[a.id] = 0;
                break;
            }
            const uint16_t type =
                a.kind == GattKind::PrimaryService ? gatt::kPrimaryService : gatt::kSecondaryService;
            if (!add(local(type, a.uuid.att()))) return false;
            service = e.size();
            if (a.id) services[a.id] = service;
            break;
        }
        case GattKind::Include:
            if (skipping) break;
            if (!service || value) return false;  // after its service, before its characteristics
            if (!add(local(gatt::kInclude, {}))) return false;
            includes.emplace_back(e.size(), a.include);
            break;
        case GattKind::Characteristic: {
            if (skipping) break;
            if (!service || !a.id || !ids.insert(a.id).second || !a.uuid.valid()) return false;
            close_characteristic();
            props = static_cast<uint8_t>(a.properties);
            const uint16_t decl = add(local(gatt::kCharacteristic, {}));
            GattEntry v;
            v.type = a.uuid;
            v.source = GattEntry::Source::HostValue;
            v.host_id = a.id;
            v.properties = props;
            value = add(v);
            if (full) return false;
            e[decl - 1].value = declaration(props, value, a.uuid);
            values[a.id] = value;
            break;
        }
        case GattKind::Descriptor: {
            if (skipping) break;
            if (!value || !a.id || !ids.insert(a.id).second || !a.uuid.valid()) return false;
            if (is(a.uuid, gatt::kCccd)) {
                if (has_cccd) break;  // the guest's configuration is one
                GattEntry c;
                c.type = a.uuid;
                c.source = GattEntry::Source::Cccd;
                c.characteristic = value;
                cccds[value] = add(c);
                has_cccd = true;
            } else {
                GattEntry d;
                d.type = a.uuid;
                d.source = GattEntry::Source::HostDescriptor;
                d.host_id = a.id;
                add(d);
            }
            break;
        }
        }
        if (full) return false;
    }
    close_service();
    if (full) return false;
    for (const auto& [index, id] : includes) {
        auto it = services.find(id);
        if (it == services.end() || it->second == 0) return false;
        const GattEntry& s = e[it->second - 1];
        Bytes v;
        put16(v, s.handle);
        put16(v, s.group_end);
        if (s.value.size() == 2) v.insert(v.end(), s.value.begin(), s.value.end());
        e[index - 1].value = std::move(v);
    }
    entries_ = std::move(e);
    values_ = std::move(values);
    cccds_ = std::move(cccds);
    service_changed_ = service_changed;
    return true;
}

const GattEntry* GattTable::find(uint16_t handle) const
{
    if (handle == 0 || handle > entries_.size()) return nullptr;
    return &entries_[handle - 1u];
}

uint16_t GattTable::value_handle(uint32_t host_id) const
{
    auto it = values_.find(host_id);
    return it == values_.end() ? 0 : it->second;
}

uint16_t GattTable::cccd_handle(uint16_t value_handle) const
{
    auto it = cccds_.find(value_handle);
    return it == cccds_.end() ? 0 : it->second;
}

// ---- the server ----

AttServer::AttServer(uint64_t peripheral, uint64_t* next_request, uint16_t server_mtu)
    : peripheral_(peripheral),
      next_request_(next_request),
      server_mtu_(std::clamp<uint16_t>(server_mtu, att::kDefaultMtu, att::kMaxMtu))
{
}

bool AttServer::set_database(const std::vector<GattAttribute>& db, Out* out)
{
    GattTable t;
    if (!t.build(db)) return false;
    const bool again = table_.last_handle() != 0;
    const uint16_t sc_cccd = table_.cccd_handle(table_.service_changed_handle());
    const uint16_t sc = sc_cccd ? cccd(sc_cccd) : 0;
    // what the old table's handles asked for ends here, never served
    // against the new one: the request waiting for the host (its late
    // answer ignored; an Execute Write's remaining writes dropped) and the
    // requests queued behind it get Unlikely Error, in order; a Prepare
    // Write queue makes its Execute Write fail
    if (pending_) {
        error(pending_->opcode, pending_->handle, att::kUnlikely, out);
        pending_.reset();
    }
    executing_.clear();
    bool executed = false;  // a queued Execute Write took the Prepare Write queue
    for (const Bytes& q : queued_) {
        error(q[0], request_handle(q), att::kUnlikely, out);
        if (q[0] == att::kExecuteWriteReq) executed = true;
    }
    queued_.clear();
    if (executed) {
        prepared_lost_ = 0;
    } else if (!prepared_.empty() && !prepared_lost_) {
        prepared_lost_ = prepared_.front().handle;
    }
    table_ = std::move(t);
    cccd_.clear();
    if (sc) cccd_[table_.cccd_handle(table_.service_changed_handle())] = sc;
    cached_handle_ = 0;
    cached_.clear();
    prepared_.clear();
    prepared_bytes_ = 0;
    indications_.clear();
    if (again && (sc & 2)) {
        Bytes range;
        put16(range, 0x0001);
        put16(range, 0xffff);
        indicate(table_.service_changed_handle(), std::move(range), out);
    }
    return true;
}

uint16_t AttServer::cccd(uint16_t handle) const
{
    auto it = cccd_.find(handle);
    return it == cccd_.end() ? 0 : it->second;
}

void AttServer::error(uint8_t opcode, uint16_t handle, uint8_t code, Out* out)
{
    Bytes p = {att::kErrorRsp, opcode};
    put16(p, handle);
    p.push_back(code);
    out->pdus.push_back(std::move(p));
    stats_.errors++;
}

uint64_t AttServer::ask(GattOp op, uint32_t attribute, std::vector<uint8_t> value, Out* out)
{
    const uint64_t id = ++*next_request_;
    GattRequest r;
    r.peripheral = peripheral_;
    r.request = id;
    r.op = op;
    r.attribute = attribute;
    r.value = std::move(value);
    out->host.push_back(std::move(r));
    stats_.host_requests++;
    return id;
}

std::optional<std::vector<uint8_t>> AttServer::local_value(const GattEntry& e) const
{
    switch (e.source) {
    case GattEntry::Source::Local:
        return e.value;
    case GattEntry::Source::DeviceName:
        return Bytes(name_.begin(), name_.begin() + static_cast<std::ptrdiff_t>(std::min(name_.size(), att::kMaxValue)));
    case GattEntry::Source::Cccd: {
        Bytes v;
        put16(v, cccd(e.handle));
        return v;
    }
    default:
        return std::nullopt;
    }
}

void AttServer::guest_pdu(const uint8_t* pdu, size_t len, Out* out)
{
    if (len == 0) return;
    const uint8_t op = pdu[0];
    if (op == att::kConfirmation) {
        if (!indicating_) return;
        indicating_ = false;
        if (!indications_.empty()) {
            auto next = std::move(indications_.front());
            indications_.pop_front();
            indicate(next.first, std::move(next.second), out);
        }
        return;
    }
    if (op & 0x40) {  // a command: at any time
        stats_.requests++;
        if (op == att::kWriteCmd) write(op, pdu + 1, len - 1, out);
        return;  // a signed write or an unknown command: dropped
    }
    if (server_pdu(op)) return;
    if (pending_) {
        if (queued_.size() < kMaxQueued) queued_.emplace_back(pdu, pdu + len);
        return;
    }
    serve(Bytes(pdu, pdu + len), out);
    drain(out);
}

void AttServer::drain(Out* out)
{
    while (!pending_ && !queued_.empty()) {
        Bytes pdu = std::move(queued_.front());
        queued_.pop_front();
        serve(pdu, out);
    }
}

void AttServer::serve(const std::vector<uint8_t>& pdu, Out* out)
{
    stats_.requests++;
    const uint8_t op = pdu[0];
    const uint8_t* p = pdu.data() + 1;
    const size_t n = pdu.size() - 1;
    switch (op) {
    case att::kMtuReq: {
        if (n != 2) return error(op, 0, att::kInvalidPdu, out);
        if (!mtu_exchanged_) {
            mtu_exchanged_ = true;
            mtu_ = std::max(att::kDefaultMtu, std::min(get16(p), server_mtu_));
        }
        Bytes r = {att::kMtuRsp};
        put16(r, server_mtu_);
        out->pdus.push_back(std::move(r));
        return;
    }
    case att::kFindInfoReq:
        return find_information(p, n, out);
    case att::kFindByTypeReq:
        return find_by_type(p, n, out);
    case att::kReadByTypeReq:
        return read_by_type(p, n, out);
    case att::kReadByGroupReq:
        return read_by_group(p, n, out);
    case att::kReadReq:
    case att::kReadBlobReq:
        return read(op, p, n, out);
    case att::kWriteReq:
        return write(op, p, n, out);
    case att::kPrepareWriteReq:
        return prepare_write(p, n, out);
    case att::kExecuteWriteReq:
        return execute_write(p, n, out);
    default:
        // Read Multiple (both kinds) and requests ATT does not have
        return error(op, 0, att::kRequestNotSupported, out);
    }
}

void AttServer::find_information(const uint8_t* p, size_t n, Out* out)
{
    if (n != 4) return error(att::kFindInfoReq, 0, att::kInvalidPdu, out);
    const uint16_t start = get16(p), end = get16(p + 2);
    if (start == 0 || start > end) return error(att::kFindInfoReq, start, att::kInvalidHandle, out);
    Bytes r = {att::kFindInfoRsp, 0};
    size_t size = 0;
    for (const GattEntry& e : table_.entries()) {
        if (e.handle < start) continue;
        if (e.handle > end) break;
        const Bytes u = e.type.att();
        if (size == 0) {
            size = u.size();
            r[1] = size == 2 ? 1 : 2;
        }
        if (u.size() != size || r.size() + 2 + size > mtu_) break;
        put16(r, e.handle);
        r.insert(r.end(), u.begin(), u.end());
    }
    if (size == 0) return error(att::kFindInfoReq, start, att::kAttributeNotFound, out);
    out->pdus.push_back(std::move(r));
}

void AttServer::find_by_type(const uint8_t* p, size_t n, Out* out)
{
    if (n < 6) return error(att::kFindByTypeReq, 0, att::kInvalidPdu, out);
    const uint16_t start = get16(p), end = get16(p + 2), type = get16(p + 4);
    if (start == 0 || start > end) return error(att::kFindByTypeReq, start, att::kInvalidHandle, out);
    const Bytes want(p + 6, p + n);
    Bytes r = {att::kFindByTypeRsp};
    for (const GattEntry& e : table_.entries()) {
        if (e.handle < start) continue;
        if (e.handle > end) break;
        if (!is(e.type, type)) continue;
        const auto v = local_value(e);
        if (!v || *v != want) continue;
        if (r.size() + 4 > mtu_) break;
        put16(r, e.handle);
        put16(r, e.group_end ? e.group_end : e.handle);
    }
    if (r.size() == 1) return error(att::kFindByTypeReq, start, att::kAttributeNotFound, out);
    out->pdus.push_back(std::move(r));
}

void AttServer::read_by_type(const uint8_t* p, size_t n, Out* out)
{
    if (n != 6 && n != 20) return error(att::kReadByTypeReq, 0, att::kInvalidPdu, out);
    const uint16_t start = get16(p), end = get16(p + 2);
    if (start == 0 || start > end) return error(att::kReadByTypeReq, start, att::kInvalidHandle, out);
    const Uuid type = from_att(p + 4, n - 4);
    const size_t most = std::min<size_t>(mtu_ - 4u, 253);
    Bytes r = {att::kReadByTypeRsp, 0};
    for (const GattEntry& e : table_.entries()) {
        if (e.handle < start) continue;
        if (e.handle > end) break;
        if (!(e.type == type)) continue;
        const auto v = local_value(e);
        if (r.size() == 2) {
            // the first: the host's value through a read, or a refusal
            if (e.source == GattEntry::Source::ServiceChanged ||
                (e.source == GattEntry::Source::HostValue && !(e.properties & prop::kRead))) {
                return error(att::kReadByTypeReq, e.handle, att::kReadNotPermitted, out);
            }
            if (!v) {
                Pending pend;
                pend.kind = Pending::Kind::ReadByType;
                pend.opcode = att::kReadByTypeReq;
                pend.handle = e.handle;
                pend.request = ask(GattOp::Read, e.host_id, {}, out);
                pending_ = pend;
                return;
            }
            r[1] = static_cast<uint8_t>(2 + std::min(v->size(), most));
        } else if (!v || 2 + std::min(v->size(), most) != r[1]) {
            break;
        }
        if (r.size() + r[1] > mtu_) break;
        put16(r, e.handle);
        r.insert(r.end(), v->begin(), v->begin() + static_cast<std::ptrdiff_t>(r[1] - 2u));
    }
    if (r.size() == 2) return error(att::kReadByTypeReq, start, att::kAttributeNotFound, out);
    out->pdus.push_back(std::move(r));
}

void AttServer::read_by_group(const uint8_t* p, size_t n, Out* out)
{
    if (n != 6 && n != 20) return error(att::kReadByGroupReq, 0, att::kInvalidPdu, out);
    const uint16_t start = get16(p), end = get16(p + 2);
    if (start == 0 || start > end) return error(att::kReadByGroupReq, start, att::kInvalidHandle, out);
    const Uuid type = from_att(p + 4, n - 4);
    if (!is(type, gatt::kPrimaryService) && !is(type, gatt::kSecondaryService)) {
        return error(att::kReadByGroupReq, start, att::kUnsupportedGroupType, out);
    }
    Bytes r = {att::kReadByGroupRsp, 0};
    for (const GattEntry& e : table_.entries()) {
        if (e.handle < start) continue;
        if (e.handle > end) break;
        if (!(e.type == type)) continue;
        const size_t len = 4 + e.value.size();
        if (r[1] == 0) {
            r[1] = static_cast<uint8_t>(len);
        } else if (len != r[1]) {
            break;
        }
        if (r.size() + len > mtu_) break;
        put16(r, e.handle);
        put16(r, e.group_end);
        r.insert(r.end(), e.value.begin(), e.value.end());
    }
    if (r[1] == 0) return error(att::kReadByGroupReq, start, att::kAttributeNotFound, out);
    out->pdus.push_back(std::move(r));
}

void AttServer::respond_read(uint8_t opcode, uint16_t handle, uint16_t offset, const std::vector<uint8_t>& value,
                             Out* out)
{
    if (offset > value.size()) return error(opcode, handle, att::kInvalidOffset, out);
    const size_t len = std::min<size_t>(value.size() - offset, mtu_ - 1u);
    Bytes r = {static_cast<uint8_t>(opcode + 1)};
    r.insert(r.end(), value.begin() + offset, value.begin() + offset + static_cast<std::ptrdiff_t>(len));
    out->pdus.push_back(std::move(r));
}

void AttServer::read(uint8_t opcode, const uint8_t* p, size_t n, Out* out)
{
    const bool blob = opcode == att::kReadBlobReq;
    if (n != (blob ? 4u : 2u)) return error(opcode, 0, att::kInvalidPdu, out);
    const uint16_t handle = get16(p);
    const uint16_t offset = blob ? get16(p + 2) : 0;
    const GattEntry* e = table_.find(handle);
    if (!e) return error(opcode, handle, att::kInvalidHandle, out);
    if (const auto v = local_value(*e)) return respond_read(opcode, handle, offset, *v, out);
    if (e->source == GattEntry::Source::ServiceChanged ||
        (e->source == GattEntry::Source::HostValue && !(e->properties & prop::kRead))) {
        return error(opcode, handle, att::kReadNotPermitted, out);
    }
    if (blob && offset > 0 && cached_handle_ == handle) return respond_read(opcode, handle, offset, cached_, out);
    Pending pend;
    pend.kind = Pending::Kind::Read;
    pend.opcode = opcode;
    pend.handle = handle;
    pend.offset = offset;
    pend.request = ask(GattOp::Read, e->host_id, {}, out);
    pending_ = pend;
}

void AttServer::write(uint8_t opcode, const uint8_t* p, size_t n, Out* out)
{
    const bool command = opcode == att::kWriteCmd;
    if (n < 2) {
        if (!command) error(opcode, 0, att::kInvalidPdu, out);
        return;
    }
    const uint16_t handle = get16(p);
    Bytes value(p + 2, p + n);
    const GattEntry* e = table_.find(handle);
    auto refuse = [&](uint8_t code) {
        if (!command) error(opcode, handle, code, out);
    };
    if (!e) return refuse(att::kInvalidHandle);
    if (value.size() > att::kMaxValue) return refuse(att::kInvalidValueLength);
    if (handle == cached_handle_) cached_handle_ = 0;
    switch (e->source) {
    case GattEntry::Source::Cccd: {
        if (value.size() != 2) return refuse(att::kInvalidValueLength);
        const uint16_t v = get16(value.data());
        const GattEntry* c = table_.find(e->characteristic);
        const uint8_t props = c ? c->properties : 0;
        const uint16_t allowed = static_cast<uint16_t>(((props & prop::kNotify) ? 1 : 0) | ((props & prop::kIndicate) ? 2 : 0));
        if (v & ~allowed) return refuse(att::kCccdImproper);
        const uint16_t old = cccd(handle);
        if (!c || c->source != GattEntry::Source::HostValue || (old != 0) == (v != 0)) {
            cccd_[handle] = v;
            if (!command) out->pdus.push_back({att::kWriteRsp});
            return;
        }
        const uint64_t id = ask(v ? GattOp::NotifyOn : GattOp::NotifyOff, c->host_id, {}, out);
        if (command) {
            cccd_[handle] = v;
            return;
        }
        Pending pend;
        pend.kind = Pending::Kind::Cccd;
        pend.opcode = opcode;
        pend.handle = handle;
        pend.cccd_value = v;
        pend.request = id;
        pending_ = pend;
        return;
    }
    case GattEntry::Source::HostValue: {
        if (command) {
            if (e->properties & (prop::kWriteNoResponse | prop::kWrite)) {
                ask(GattOp::WriteNoResponse, e->host_id, std::move(value), out);
            }
            return;
        }
        if (!(e->properties & prop::kWrite)) return refuse(att::kWriteNotPermitted);
        break;
    }
    case GattEntry::Source::HostDescriptor:
        break;
    default:
        return refuse(att::kWriteNotPermitted);
    }
    const uint64_t id = ask(GattOp::Write, e->host_id, std::move(value), out);
    if (command) return;  // a descriptor's: its result is not waited for
    Pending pend;
    pend.kind = Pending::Kind::Write;
    pend.opcode = opcode;
    pend.handle = handle;
    pend.request = id;
    pending_ = pend;
}

void AttServer::prepare_write(const uint8_t* p, size_t n, Out* out)
{
    if (n < 4) return error(att::kPrepareWriteReq, 0, att::kInvalidPdu, out);
    const uint16_t handle = get16(p), offset = get16(p + 2);
    const GattEntry* e = table_.find(handle);
    if (!e) return error(att::kPrepareWriteReq, handle, att::kInvalidHandle, out);
    const bool writable = (e->source == GattEntry::Source::HostValue && (e->properties & prop::kWrite)) ||
                          e->source == GattEntry::Source::HostDescriptor;
    if (!writable) return error(att::kPrepareWriteReq, handle, att::kWriteNotPermitted, out);
    if (prepared_.size() >= kMaxPrepared || prepared_bytes_ + (n - 4) > kMaxPreparedBytes) {
        return error(att::kPrepareWriteReq, handle, att::kPrepareQueueFull, out);
    }
    prepared_.push_back(Prepared{handle, offset, Bytes(p + 4, p + n)});
    prepared_bytes_ += n - 4;
    Bytes r = {att::kPrepareWriteRsp};
    r.insert(r.end(), p, p + n);
    out->pdus.push_back(std::move(r));
}

void AttServer::execute_write(const uint8_t* p, size_t n, Out* out)
{
    if (n != 1 || p[0] > 1) return error(att::kExecuteWriteReq, 0, att::kInvalidPdu, out);
    std::vector<Prepared> queue;
    queue.swap(prepared_);
    prepared_bytes_ = 0;
    const uint16_t lost = prepared_lost_;
    prepared_lost_ = 0;
    if (p[0] == 0) {  // cancelled
        out->pdus.push_back({att::kExecuteWriteRsp});
        return;
    }
    if (lost) return error(att::kExecuteWriteReq, lost, att::kUnlikely, out);  // a database change dropped some
    std::deque<std::pair<uint16_t, Bytes>> writes;
    for (Prepared& q : queue) {
        auto it = std::find_if(writes.begin(), writes.end(), [&](const auto& w) { return w.first == q.handle; });
        if (it == writes.end()) {
            writes.emplace_back(q.handle, Bytes());
            it = writes.end() - 1;
        }
        if (q.offset != it->second.size()) return error(att::kExecuteWriteReq, q.handle, att::kInvalidOffset, out);
        if (it->second.size() + q.value.size() > att::kMaxValue) {
            return error(att::kExecuteWriteReq, q.handle, att::kInvalidValueLength, out);
        }
        it->second.insert(it->second.end(), q.value.begin(), q.value.end());
    }
    executing_ = std::move(writes);
    execute_next(out);
}

void AttServer::execute_next(Out* out)
{
    pending_.reset();
    while (!executing_.empty()) {
        auto [handle, value] = std::move(executing_.front());
        executing_.pop_front();
        const GattEntry* e = table_.find(handle);
        if (!e || (e->source != GattEntry::Source::HostValue && e->source != GattEntry::Source::HostDescriptor)) {
            continue;  // gone with a new database
        }
        if (handle == cached_handle_) cached_handle_ = 0;
        Pending pend;
        pend.kind = Pending::Kind::Execute;
        pend.opcode = att::kExecuteWriteReq;
        pend.handle = handle;
        pend.request = ask(GattOp::Write, e->host_id, std::move(value), out);
        pending_ = pend;
        return;
    }
    out->pdus.push_back({att::kExecuteWriteRsp});
}

void AttServer::host_result(uint64_t request, uint8_t att_error, const std::vector<uint8_t>& value, Out* out)
{
    if (!pending_ || pending_->request != request) return;
    const Pending p = *pending_;
    pending_.reset();
    Bytes v(value.begin(), value.begin() + static_cast<std::ptrdiff_t>(std::min(value.size(), att::kMaxValue)));
    switch (p.kind) {
    case Pending::Kind::Read:
        if (att_error) {
            error(p.opcode, p.handle, att_error, out);
            break;
        }
        cached_handle_ = p.handle;
        cached_ = v;
        respond_read(p.opcode, p.handle, p.offset, v, out);
        break;
    case Pending::Kind::ReadByType: {
        if (att_error) {
            error(p.opcode, p.handle, att_error, out);
            break;
        }
        cached_handle_ = p.handle;
        cached_ = v;
        const size_t len = std::min<size_t>({v.size(), mtu_ - 4u, 253});
        Bytes r = {att::kReadByTypeRsp, static_cast<uint8_t>(2 + len)};
        put16(r, p.handle);
        r.insert(r.end(), v.begin(), v.begin() + static_cast<std::ptrdiff_t>(len));
        out->pdus.push_back(std::move(r));
        break;
    }
    case Pending::Kind::Write:
        if (att_error) {
            error(p.opcode, p.handle, att_error, out);
        } else {
            out->pdus.push_back({att::kWriteRsp});
        }
        break;
    case Pending::Kind::Cccd:
        if (att_error) {
            error(p.opcode, p.handle, att_error, out);
        } else {
            cccd_[p.handle] = p.cccd_value;
            out->pdus.push_back({att::kWriteRsp});
        }
        break;
    case Pending::Kind::Execute:
        if (att_error) {
            executing_.clear();
            error(p.opcode, p.handle, att_error, out);
        } else {
            execute_next(out);
        }
        break;
    }
    drain(out);
}

void AttServer::indicate(uint16_t handle, std::vector<uint8_t> value, Out* out)
{
    if (indicating_) {
        if (indications_.size() >= kMaxIndications) {
            indications_.pop_front();
            stats_.dropped++;
        }
        indications_.emplace_back(handle, std::move(value));
        return;
    }
    Bytes r = {att::kIndication};
    put16(r, handle);
    r.insert(r.end(), value.begin(), value.end());
    out->pdus.push_back(std::move(r));
    indicating_ = true;
    stats_.indications++;
}

void AttServer::host_notification(uint32_t attribute, const std::vector<uint8_t>& value, Out* out)
{
    const uint16_t handle = table_.value_handle(attribute);
    const uint16_t c = handle ? table_.cccd_handle(handle) : 0;
    const uint16_t config = c ? cccd(c) : 0;
    Bytes v(value.begin(), value.begin() + static_cast<std::ptrdiff_t>(std::min<size_t>(value.size(), mtu_ - 3u)));
    if (config & 1) {
        Bytes r = {att::kNotification};
        put16(r, handle);
        r.insert(r.end(), v.begin(), v.end());
        out->pdus.push_back(std::move(r));
        stats_.notifications++;
    } else if (config & 2) {
        indicate(handle, std::move(v), out);
    } else {
        stats_.dropped++;
    }
}

}  // namespace van::devices::bluetooth

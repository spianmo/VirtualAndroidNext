// SPDX-License-Identifier: GPL-2.0-or-later
//
// The native-code packs of an instance (native_store.h).
#include "native_store.h"

#include <dirent.h>
#include <fcntl.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <unistd.h>
#ifdef __linux__
#include <sys/statfs.h>
#endif

#include <algorithm>
#include <cerrno>
#include <cinttypes>
#include <cstdio>
#include <cstring>

#include "json.h"
#include "van/engine.h"

namespace van::runtime::native {

namespace {

constexpr char kState[] = "state.json";
constexpr char kPrefix[] = "pack-";
constexpr char kSuffix[] = ".dylib";
constexpr size_t kHead = 65536;   // the Mach-O header and load commands

bool ends_with(const std::string& s, const char* suffix)
{
    const size_t n = std::strlen(suffix);
    return s.size() >= n && s.compare(s.size() - n, n, suffix) == 0;
}

std::vector<std::string> list(const std::string& dir)
{
    std::vector<std::string> out;
    DIR* d = ::opendir(dir.c_str());
    if (!d) return out;
    while (dirent* e = ::readdir(d)) {
        const std::string n = e->d_name;
        if (n != "." && n != "..") out.push_back(n);
    }
    ::closedir(d);
    std::sort(out.begin(), out.end());
    return out;
}

bool is_dir(const std::string& path)
{
    struct stat st{};
    return ::lstat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

void remove_tree(const std::string& path)
{
    if (is_dir(path)) {
        for (const std::string& n : list(path)) remove_tree(path + "/" + n);
        ::rmdir(path.c_str());
    } else {
        ::unlink(path.c_str());
    }
}

bool make_dir(const std::string& path, std::string* error)
{
    if (::mkdir(path.c_str(), 0755) == 0 || errno == EEXIST) return true;
    if (error) *error = "cannot make " + path + ": " + std::strerror(errno);
    return false;
}

// pack-<digits>.dylib
bool pack_name(const std::string& n, uint64_t* sequence)
{
    const size_t p = std::strlen(kPrefix), s = std::strlen(kSuffix);
    if (n.size() <= p + s || n.compare(0, p, kPrefix) != 0 || !ends_with(n, kSuffix)) return false;
    uint64_t v = 0;
    for (size_t i = p; i < n.size() - s; i++) {
        if (n[i] < '0' || n[i] > '9' || v > UINT64_MAX / 10) return false;
        v = v * 10 + uint64_t(n[i] - '0');
    }
    *sequence = v;
    return true;
}

std::string name_of(uint64_t sequence)
{
    char b[48];
    std::snprintf(b, sizeof(b), "%s%06" PRIu64 "%s", kPrefix, sequence, kSuffix);
    return b;
}

bool read_at(int fd, uint64_t off, uint8_t* out, size_t len)
{
    size_t got = 0;
    while (got < len) {
        const ssize_t n = ::pread(fd, out + got, len - got, off_t(off + got));
        if (n <= 0) return false;
        got += size_t(n);
    }
    return true;
}

// A pack's header from its file: the offset from the load commands, then its 512 bytes
bool read_header(const std::string& path, van_pack_native_info* info, uint64_t* offset, uint64_t* size,
                 std::string* error)
{
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        *error = std::string("cannot open: ") + std::strerror(errno);
        return false;
    }
    struct stat st{};
    bool ok = ::fstat(fd, &st) == 0;
    std::vector<uint8_t> head(std::min<uint64_t>(kHead, ok ? uint64_t(st.st_size) : 0));
    char why[256] = {};
    ok = ok && read_at(fd, 0, head.data(), head.size()) &&
         van_pack_native_header_offset(head.data(), head.size(), offset, why, sizeof(why)) == 0;
    uint8_t h[VAN_PACK_NATIVE_HEADER_SIZE];
    ok = ok && read_at(fd, *offset, h, sizeof(h)) &&
         van_pack_native_read_header(h, *offset, uint64_t(st.st_size), info, why, sizeof(why)) == 0;
    ::close(fd);
    if (!ok) *error = why[0] ? why : "cannot read its header";
    *size = uint64_t(st.st_size);
    return ok;
}

std::string hex(const uint8_t* p, size_t n)
{
    static const char d[] = "0123456789abcdef";
    std::string s;
    for (size_t i = 0; i < n; i++) {
        s += d[p[i] >> 4];
        s += d[p[i] & 15];
    }
    return s;
}

}  // namespace

std::string image_key(const std::string& fingerprint)
{
    std::vector<uint32_t> words((fingerprint.size() + 3) / 4, 0);
    if (!fingerprint.empty()) std::memcpy(words.data(), fingerprint.data(), fingerprint.size());
    const uint64_t h = van_code_hash(words.data(), words.size());
    char b[24];
    std::snprintf(b, sizeof(b), "%016" PRIx64, h);
    return b;
}

uint64_t free_bytes(const std::string& path)
{
    struct statfs s{};
    if (::statfs(path.c_str(), &s) != 0) return 0;
    return uint64_t(s.f_bavail) * uint64_t(s.f_bsize);
}

bool write_atomically(const std::string& path, const uint8_t* data, size_t len, std::string* error)
{
    const std::string tmp = path + ".tmp";
    const int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) {
        if (error) *error = "cannot create " + tmp + ": " + std::strerror(errno);
        return false;
    }
    size_t done = 0;
    while (done < len) {
        const ssize_t n = ::write(fd, data + done, len - done);
        if (n <= 0) {
            if (error) *error = "cannot write " + tmp + ": " + std::strerror(errno);
            ::close(fd);
            ::unlink(tmp.c_str());
            return false;
        }
        done += size_t(n);
    }
#ifdef F_FULLFSYNC
    const bool synced = ::fcntl(fd, F_FULLFSYNC) == 0 || ::fsync(fd) == 0;
#else
    const bool synced = ::fsync(fd) == 0;
#endif
    ::close(fd);
    if (!synced || ::rename(tmp.c_str(), path.c_str()) != 0) {
        if (error) *error = "cannot write " + path + ": " + std::strerror(errno);
        ::unlink(tmp.c_str());
        return false;
    }
    const size_t slash = path.rfind('/');
    const int d = ::open(slash == std::string::npos ? "." : path.substr(0, slash).c_str(), O_RDONLY | O_CLOEXEC);
    if (d >= 0) {
        ::fsync(d);
        ::close(d);
    }
    return true;
}

bool Store::open(const std::string& root, const van_pack_native_info& expect, int64_t now, const Log& log,
                 std::string* error)
{
    root_ = root;
    dir_.clear();
    packs_.clear();
    next_sequence_ = 1;
    last_generation_ = 0;
    killed_ = 0;
    fingerprint_ = expect.fingerprint;
    if (!make_dir(root, error)) return false;
    const std::string key = image_key(fingerprint_);
    // another image's packs: never loaded again (the image changed)
    for (const std::string& n : list(root)) {
        if (n == key) continue;
        remove_tree(root + "/" + n);
        log("dropped the packs of another image (" + n + ")");
    }
    const std::string dir = root + "/" + key;
    if (!make_dir(dir, error)) return false;
    dir_ = dir;

    // state.json: the order of use, the sequence, the last generation
    std::vector<std::pair<std::string, int64_t>> used;
    {
        std::vector<uint8_t> text;
        std::string why;
        json::Value v;
        if (read(kState, &text, &why) &&
            json::parse(std::string_view(reinterpret_cast<const char*>(text.data()), text.size()), v, &why) &&
            v.is_object()) {
            if (const json::Value* s = v.find("next_sequence"); s && s->is_int() && s->as_int() > 0)
                next_sequence_ = uint64_t(s->as_int());
            if (const json::Value* g = v.find("last_generation"); g && g->is_int()) last_generation_ = g->as_int();
            if (const json::Value* p = v.find("packs"); p && p->is_array())
                for (const json::Value& e : p->items()) {
                    const json::Value* n = e.find("name");
                    const json::Value* u = e.find("last_used");
                    if (n && n->is_string() && u && u->is_int()) used.emplace_back(n->as_string(), u->as_int());
                }
        }
    }

    const std::vector<std::string> names = list(dir);
    for (const std::string& n : names) {
        const std::string p = dir + "/" + n;
        if (ends_with(n, ".tmp")) {
            ::unlink(p.c_str());
        } else if (ends_with(n, ".attempt")) {
            // a load of that pack ended the process: never again
            const std::string pack = n.substr(0, n.size() - std::strlen(".attempt"));
            ::unlink(path(pack).c_str());
            ::unlink(p.c_str());
            killed_++;
            log("deleted " + pack + ": loading it ended the process before");
        }
    }
    for (const std::string& n : list(dir)) {
        uint64_t seq = 0;
        if (n == kState) continue;
        if (!pack_name(n, &seq)) {
            remove_tree(dir + "/" + n);
            continue;
        }
        van_pack_native_info info;
        uint64_t offset = 0, size = 0;
        std::string why;
        if (!read_header(dir + "/" + n, &info, &offset, &size, &why)) {
            remove(n);
            log("deleted " + n + ": " + why);
            continue;
        }
        van_pack_native_info same = expect;
        std::memcpy(same.certificate_sha256, info.certificate_sha256, 32);
        const int d = van_pack_native_compare(&info, &same);
        if (d != VAN_PACK_NATIVE_SAME || info.sequence != seq) {
            ::unlink((dir + "/" + n).c_str());
            log("deleted " + n + ": " +
                (d != VAN_PACK_NATIVE_SAME ? van_pack_native_compare_text(d) : "its number is not its name's"));
            continue;
        }
        PackFile f;
        f.name = n;
        f.sequence = seq;
        f.bytes = size;
        f.header_offset = offset;
        f.units = info.units;
        f.created = info.created;
        f.last_used = info.created;
        std::memcpy(f.certificate.data(), info.certificate_sha256, 32);
        for (const auto& [un, t] : used)
            if (un == n) f.last_used = t;
        if (f.last_used > now) f.last_used = now;
        next_sequence_ = std::max(next_sequence_, seq + 1);
        packs_.push_back(f);
    }
    std::sort(packs_.begin(), packs_.end(), [](const PackFile& a, const PackFile& b) { return a.sequence < b.sequence; });
    return save(error);
}

const PackFile* Store::find(const std::string& name) const
{
    for (const PackFile& f : packs_)
        if (f.name == name) return &f;
    return nullptr;
}

uint64_t Store::bytes() const
{
    uint64_t n = 0;
    for (const PackFile& f : packs_) n += f.bytes;
    return n;
}

uint64_t Store::next_sequence(uint64_t at_least)
{
    next_sequence_ = std::max(next_sequence_, at_least + 1);
    return next_sequence_++;
}

void forget_all(const std::string& root, const Log& log)
{
    uint32_t n = 0;
    for (const std::string& name : list(root)) {
        remove_tree(root + "/" + name);
        n++;
    }
    if (n) log("forgot every pack");
}

bool Store::add(const uint8_t* data, size_t len, const van_pack_native_info& info, uint64_t header_offset,
                int64_t now, uint64_t reserve, std::string* error)
{
    if (!is_open()) {
        if (error) *error = "no pack directory";
        return false;
    }
    const uint64_t avail = free_bytes(dir_);
    if (avail < uint64_t(len) + reserve) {
        if (error)
            *error = "low disk: " + std::to_string(avail >> 20) + " MiB free, a pack needs " +
                     std::to_string((uint64_t(len) + reserve) >> 20) + " MiB with the reserve";
        return false;
    }
    const std::string name = name_of(info.sequence);
    if (!write_atomically(path(name), data, len, error)) return false;
    PackFile f;
    f.name = name;
    f.sequence = info.sequence;
    f.bytes = len;
    f.header_offset = header_offset;
    f.units = info.units;
    f.code_bytes = info.code_bytes;
    f.created = info.created;
    f.last_used = now;
    std::memcpy(f.certificate.data(), info.certificate_sha256, 32);
    packs_.push_back(f);
    next_sequence_ = std::max(next_sequence_, info.sequence + 1);
    return save(error);
}

bool Store::replace(const std::string& name, const uint8_t* data, size_t len, const std::array<uint8_t, 32>& certificate,
                    std::string* error)
{
    for (PackFile& f : packs_)
        if (f.name == name) {
            if (!write_atomically(path(name), data, len, error)) return false;
            f.bytes = len;
            f.certificate = certificate;
            return save(error);
        }
    if (error) *error = name + " is not a pack of this image";
    return false;
}

bool Store::read(const std::string& name, std::vector<uint8_t>* out, std::string* error) const
{
    const int fd = ::open(path(name).c_str(), O_RDONLY | O_CLOEXEC);
    struct stat st{};
    if (fd < 0 || ::fstat(fd, &st) != 0) {
        if (error) *error = "cannot read " + name + ": " + std::strerror(errno);
        if (fd >= 0) ::close(fd);
        return false;
    }
    out->resize(size_t(st.st_size));
    const bool ok = read_at(fd, 0, out->data(), out->size());
    ::close(fd);
    if (!ok && error) *error = "cannot read " + name;
    return ok;
}

void Store::remove(const std::string& name)
{
    ::unlink(path(name).c_str());
    ::unlink(path(name + ".attempt").c_str());
    packs_.erase(std::remove_if(packs_.begin(), packs_.end(), [&](const PackFile& f) { return f.name == name; }),
                 packs_.end());
}

void Store::touch(const std::string& name, int64_t now)
{
    for (PackFile& f : packs_)
        if (f.name == name && now > f.last_used) f.last_used = now;
}

bool Store::mark(const std::string& name)
{
    const std::string m = path(name + ".attempt");
    const int fd = ::open(m.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) return false;
    const bool ok = ::fsync(fd) == 0;
    ::close(fd);
    return ok;
}

void Store::unmark(const std::string& name) { ::unlink(path(name + ".attempt").c_str()); }

std::vector<std::string> Store::over_budget(uint64_t budget) const
{
    std::vector<const PackFile*> order;
    for (const PackFile& f : packs_) order.push_back(&f);
    std::sort(order.begin(), order.end(), [](const PackFile* a, const PackFile* b) {
        return a->last_used != b->last_used ? a->last_used < b->last_used : a->sequence < b->sequence;
    });
    uint64_t total = bytes();
    std::vector<std::string> out;
    for (const PackFile* f : order) {
        if (total <= budget) break;
        out.push_back(f->name);
        total -= f->bytes;
    }
    return out;
}

bool Store::save(std::string* error) const
{
    if (!is_open()) return true;
    std::vector<json::Value> packs;
    for (const PackFile& f : packs_)
        packs.push_back(json::Value::make_object({{"name", json::Value::make_string(f.name)},
                                                  {"last_used", json::Value::make_int(f.last_used)},
                                                  {"units", json::Value::make_int(f.units)},
                                                  {"bytes", json::Value::make_int(int64_t(f.bytes))},
                                                  {"certificate", json::Value::make_string(hex(f.certificate.data(), 32))}}));
    const json::Value v = json::Value::make_object({
        {"format", json::Value::make_int(1)},
        {"fingerprint", json::Value::make_string(fingerprint_)},
        {"next_sequence", json::Value::make_int(int64_t(next_sequence_))},
        {"last_generation", json::Value::make_int(last_generation_)},
        {"packs", json::Value::make_array(std::move(packs))},
    });
    const std::string text = json::write(v) + "\n";
    return write_atomically(path(kState), reinterpret_cast<const uint8_t*>(text.data()), text.size(), error);
}

void Store::forget(const Log& log)
{
    if (root_.empty()) return;
    forget_all(root_, log);
    packs_.clear();
    if (!dir_.empty()) {
        std::string why;
        make_dir(dir_, &why);
        save(&why);
    }
}

}  // namespace van::runtime::native

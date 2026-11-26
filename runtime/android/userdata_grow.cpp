// SPDX-License-Identifier: GPL-2.0-or-later
//
// Growing the userdata filesystem (userdata_grow.h).
#include "userdata_grow.h"

#include <cstdio>
#include <utility>
#include <vector>

namespace van::runtime::android::grow {
namespace {

bool fail(std::string* why, std::string what)
{
    if (why) *why = std::move(what);
    return false;
}

// A non-negative integer member; absent: 0
bool uint_member(const json::Value& doc, const char* key, uint64_t* out, std::string* why)
{
    const json::Value* v = doc.find(key);
    if (!v || v->is_null()) {
        *out = 0;
        return true;
    }
    if (!v->is_int() || v->as_int() < 0) return fail(why, std::string(key) + " is not a size");
    *out = static_cast<uint64_t>(v->as_int());
    return true;
}

std::string string_member(const json::Value& doc, const char* key)
{
    const json::Value* v = doc.find(key);
    return v && v->is_string() ? v->as_string() : std::string();
}

bool parse_uint(std::string_view s, uint64_t* out)
{
    if (s.empty() || s.size() > 19) return false;
    uint64_t v = 0;
    for (const char c : s) {
        if (c < '0' || c > '9') return false;
        v = v * 10 + static_cast<uint64_t>(c - '0');
    }
    *out = v;
    return true;
}

std::string trimmed(std::string_view s)
{
    while (!s.empty() && (s.back() == '\r' || s.back() == ' ' || s.back() == '\t')) s.remove_suffix(1);
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
    return std::string(s);
}

std::string bytes(uint64_t n)
{
    char buf[64];
    if (n >= (1ull << 30))
        std::snprintf(buf, sizeof buf, "%.2f GiB", static_cast<double>(n) / static_cast<double>(1ull << 30));
    else
        std::snprintf(buf, sizeof buf, "%.1f MiB", static_cast<double>(n) / static_cast<double>(1ull << 20));
    return buf;
}

// The table's target lines ("<start>-<end>: <target>, ..."): their start,
// end and target
struct Target {
    uint64_t start = 0, end = 0;
    std::string name;
};

std::vector<Target> targets(const std::string& table)
{
    std::vector<Target> out;
    size_t at = 0;
    while (at < table.size()) {
        size_t nl = table.find('\n', at);
        if (nl == std::string::npos) nl = table.size();
        const std::string_view line(table.data() + at, nl - at);
        at = nl + 1;
        const size_t dash = line.find('-');
        const size_t colon = line.find(": ");
        if (dash == std::string_view::npos || colon == std::string_view::npos || dash > colon) continue;
        Target t;
        if (!parse_uint(line.substr(0, dash), &t.start) || !parse_uint(line.substr(dash + 1, colon - dash - 1), &t.end))
            continue;
        std::string_view rest = line.substr(colon + 2);
        const size_t comma = rest.find(',');
        t.name = trimmed(rest.substr(0, comma == std::string_view::npos ? rest.size() : comma));
        out.push_back(std::move(t));
    }
    return out;
}

// The probe's script, run by the shell su starts: key=value lines, the
// device's facts only where /data is mounted
constexpr const char* kProbeScript =
    "echo root=$(id -u); m=; t=; "
    "while read -r d p f o; do if [ \"$p\" = /data ]; then m=$d; t=$f; break; fi; done < /proc/mounts; "
    "echo \"mount=$m\"; echo \"type=$t\"; "
    "if [ -n \"$m\" ]; then "
    "b=$(readlink -f \"$m\"); n=${b##*/}; echo \"device=$b\"; "
    "echo \"device_bytes=$(blockdev --getsize64 \"$b\")\"; "
    "if [ -d \"/sys/block/$n/dm\" ]; then dn=$(cat \"/sys/block/$n/dm/name\"); echo \"dm_name=$dn\"; "
    "echo \"dm_slaves=$(ls \"/sys/block/$n/slaves\" | tr \"\\n\" \" \")\"; "
    "dmctl table \"$dn\" 2>&1 | while read -r l; do echo \"dm_table=$l\"; done; fi; "
    "tune2fs -l \"$b\" 2>/dev/null | while read -r l; do case \"$l\" in "
    "\"Block count:\"*) echo \"blocks=${l##* }\";; \"Block size:\"*) echo \"block_size=${l##* }\";; "
    "\"Blocks per group:\"*) echo \"blocks_per_group=${l##* }\";; esac; done; "
    "set -- $(df -k /data | tail -n 1); echo \"df_kib=$2\"; "
    "fi; echo end=1";

// The command for the guest's shell: the script in a root shell where the
// image has su
std::string as_root(const std::string& script)
{
    return "if ! command -v su >/dev/null 2>&1; then echo su=missing; echo end=1; exit 0; fi; su 0 sh -c '" + script +
           "' 2>&1";
}

}  // namespace

bool parse_record(std::string_view text, Record* out, std::string* why)
{
    Record r;
    if (!json::parse(text, r.doc, why)) return false;
    if (!r.doc.is_object()) return fail(why, "not an object");
    const json::Value* format = r.doc.find("format");
    if (!format || !format->is_int() || format->as_int() != kRecordFormat)
        return fail(why, "not a record of format " + std::to_string(kRecordFormat));
    if (!uint_member(r.doc, "from_bytes", &r.from_bytes, why) || !uint_member(r.doc, "to_bytes", &r.to_bytes, why) ||
        !uint_member(r.doc, "fs_bytes", &r.fs_bytes, why))
        return false;
    uint64_t attempts = 0;
    if (!uint_member(r.doc, "attempts", &attempts, why)) return false;
    r.attempts = attempts > 1000 ? 1000 : static_cast<int>(attempts);
    // a record without the member: any try may have resized
    const json::Value* resized = r.doc.find("resized");
    r.resized = resized && resized->is_bool() ? resized->as_bool() : (r.attempts > 0 || r.fs_bytes > 0);
    r.backup = string_member(r.doc, "backup");
    r.error = string_member(r.doc, "error");
    r.reason = string_member(r.doc, "reason");
    if (r.backup.find('/') != std::string::npos || r.backup == "." || r.backup == "..")
        return fail(why, "backup is not a file name");
    *out = std::move(r);
    return true;
}

std::string record_text(const Record& r)
{
    // the runtime's members, in the record's order where it has them
    std::vector<std::pair<std::string, json::Value>> own;
    own.emplace_back("attempts", json::Value::make_int(r.attempts));
    own.emplace_back("fs_bytes", json::Value::make_int(static_cast<int64_t>(r.fs_bytes)));
    own.emplace_back("resized", json::Value::make_bool(r.resized));
    own.emplace_back("error", json::Value::make_string(r.error));
    own.emplace_back("reason", json::Value::make_string(r.reason));
    std::vector<bool> placed(own.size(), false);
    std::vector<std::pair<std::string, json::Value>> members;
    for (const auto& [key, value] : r.doc.members()) {
        size_t i = 0;
        while (i < own.size() && own[i].first != key) i++;
        if (i == own.size()) {
            members.emplace_back(key, value);
        } else if (!placed[i]) {
            members.push_back(own[i]);
            placed[i] = true;
        }
    }
    for (size_t i = 0; i < own.size(); i++)
        if (!placed[i]) members.push_back(own[i]);
    return json::write(json::Value::make_object(std::move(members))) + "\n";
}

Plan plan(bool have_record, const Record& r)
{
    if (!have_record) return Plan::None;
    return r.attempts >= kMaxAttempts ? Plan::GivenUp : Plan::Grow;
}

std::string probe_command() { return as_root(kProbeScript); }

std::string resize_command(const std::string& device)
{
    // the device's facts again after resize2fs; the caller checked the path
    const std::string b = "\"" + device + "\"";
    return as_root("echo root=$(id -u); r=$(resize2fs " + b +
                   " 2>&1); s=$?; echo \"$r\" | while read -r l; do echo \"resize=$l\"; done; "
                   "echo \"resize_status=$s\"; "
                   "tune2fs -l " +
                   b +
                   " 2>/dev/null | while read -r l; do case \"$l\" in "
                   "\"Block count:\"*) echo \"blocks=${l##* }\";; \"Block size:\"*) echo \"block_size=${l##* }\";; "
                   "\"Blocks per group:\"*) echo \"blocks_per_group=${l##* }\";; esac; done; "
                   "set -- $(df -k /data | tail -n 1); echo \"df_kib=$2\"; echo end=1");
}

Answer parse_answer(std::string_view output)
{
    Answer a;
    bool root_seen = false;
    size_t at = 0;
    while (at < output.size()) {
        size_t nl = output.find('\n', at);
        if (nl == std::string_view::npos) nl = output.size();
        const std::string line = trimmed(output.substr(at, nl - at));
        at = nl + 1;
        const size_t eq = line.find('=');
        const std::string key = eq == std::string::npos ? std::string() : line.substr(0, eq);
        const std::string value = eq == std::string::npos ? std::string() : line.substr(eq + 1);
        uint64_t n = 0;
        if (key == "su" && value == "missing") {
            a.su_missing = true;
        } else if (key == "root") {
            root_seen = true;
            if (value != "0") a.su_error = "su gave uid " + value;
        } else if (key == "end" && value == "1") {
            a.complete = root_seen || a.su_missing;
        } else if (key == "mount") {
            a.mount = value;
        } else if (key == "type") {
            a.type = value;
        } else if (key == "device") {
            a.device = value;
        } else if (key == "device_bytes" && parse_uint(value, &n)) {
            a.device_bytes = n;
        } else if (key == "dm_name") {
            a.dm_name = value;
        } else if (key == "dm_slaves") {
            a.dm_slaves = trimmed(value);
        } else if (key == "dm_table") {
            if (!a.dm_table.empty()) a.dm_table += '\n';
            a.dm_table += value;
        } else if (key == "blocks" && parse_uint(value, &n)) {
            a.blocks = n;
        } else if (key == "block_size" && parse_uint(value, &n)) {
            a.block_size = n;
        } else if (key == "blocks_per_group" && parse_uint(value, &n)) {
            a.blocks_per_group = n;
        } else if (key == "df_kib" && parse_uint(value, &n)) {
            a.df_kib = n;
        } else if (key == "resize") {
            if (!a.resize_output.empty()) a.resize_output += '\n';
            a.resize_output += value;
        } else if (key == "resize_status" && parse_uint(value, &n) && n < 256) {
            a.resize_status = static_cast<int>(n);
        } else if (!root_seen && !line.empty()) {
            // su's own complaint, before the script ran
            if (!a.su_error.empty()) a.su_error += "; ";
            a.su_error += line;
        }
    }
    if (!root_seen && !a.su_missing && a.su_error.empty()) a.su_error = "no answer from su";
    return a;
}

bool safe_device(const std::string& path)
{
    const std::string prefix = "/dev/block/";
    if (path.size() <= prefix.size() || path.compare(0, prefix.size(), prefix) != 0) return false;
    if (path.find("..") != std::string::npos) return false;
    for (const char c : path) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '/' ||
                        c == '-' || c == '_' || c == '.';
        if (!ok) return false;
    }
    return true;
}

Outcome probe_outcome(const Answer& a, uint64_t disk_bytes, const std::string& disk)
{
    Outcome o;
    o.kind = Outcome::Kind::Failed;
    if (a.su_missing) {
        o.detail = "the image has no su: growing /data needs root";
        o.reason = kReasonNoSu;
        return o;
    }
    if (!a.su_error.empty()) {
        o.detail = "su did not give root: " + a.su_error;
        o.reason = kReasonNoRoot;
        return o;
    }
    if (!a.complete) {
        o.detail = "the probe's answer is incomplete";
        o.reason = kReasonNoAnswer;
        return o;
    }
    // what follows: /data where it cannot grow
    o.reason = kReasonUnsupported;
    if (a.mount.empty()) {
        o.detail = "/data is not mounted";
        return o;
    }
    if (a.type != "ext4") {
        o.detail = "/data is " + (a.type.empty() ? std::string("of no type") : a.type) + ", not ext4";
        return o;
    }
    if (!safe_device(a.device)) {
        o.detail = "/data is on an unexpected device: " + a.device;
        return o;
    }
    if (a.device_bytes == 0) {
        o.detail = "the size of " + a.device + " is unknown";
        return o;
    }
    if (a.device_bytes != disk_bytes) {
        o.detail = "the guest's " + a.device + " has " + std::to_string(a.device_bytes) + " bytes, the disk " +
                   std::to_string(disk_bytes);
        return o;
    }
    if (!a.dm_name.empty()) {
        const std::vector<Target> t = targets(a.dm_table);
        const bool one_key = t.size() == 1 && t[0].name == "default-key" && t[0].start == 0 &&
                             t[0].end * 512 == a.device_bytes;
        if (a.dm_slaves != disk || !one_key) {
            o.detail = "/data is on " + a.dm_name + " (" + (t.empty() ? std::string("no table") : t[0].name) +
                       (t.size() > 1 ? " and more" : "") + " over " +
                       (a.dm_slaves.empty() ? std::string("nothing") : a.dm_slaves) +
                       "): only the disk itself or one default-key target over all of it grows";
            return o;
        }
    } else {
        const size_t slash = a.device.rfind('/');
        if (a.device.substr(slash + 1) != disk) {
            o.detail = "/data is on " + a.device + ", not on the userdata disk " + disk;
            return o;
        }
    }
    if (a.block_size == 0 || a.blocks == 0 || a.blocks_per_group == 0) {
        o.detail = "tune2fs did not give the filesystem's size";
        return o;
    }
    const uint64_t fs = a.blocks * a.block_size;
    o.fs_bytes = fs;
    if (fs > a.device_bytes) {
        o.detail = "the filesystem (" + std::to_string(fs) + " bytes) is larger than its device";
        return o;
    }
    o.reason.clear();
    if (fs + a.block_size > a.device_bytes) {
        o.kind = Outcome::Kind::Full;
        o.detail = "the filesystem has " + bytes(fs) + " of the disk's " + bytes(a.device_bytes) + "; df /data " +
                   std::to_string(a.df_kib) + " KiB";
        return o;
    }
    // resize2fs decides on a remainder smaller than a group
    o.kind = Outcome::Kind::Resize;
    o.detail = "the filesystem has " + bytes(fs) + " of the disk's " + bytes(a.device_bytes);
    return o;
}

Outcome resize_outcome(const Answer& probe, const Answer& a)
{
    Outcome o;
    o.kind = Outcome::Kind::Failed;
    if (!a.su_error.empty() || a.su_missing) {
        o.detail = "su did not give root: " + (a.su_missing ? std::string("no su") : a.su_error);
        o.reason = kReasonNoRoot;
        return o;
    }
    if (!a.complete) {
        o.detail = "resize2fs's answer is incomplete";
        o.reason = kReasonNoAnswer;
        return o;
    }
    const uint64_t fs = a.blocks * a.block_size;
    o.fs_bytes = fs;
    o.reason = kReasonResize;
    if (a.resize_status != 0) {
        std::string last;
        for (size_t at = 0; at < a.resize_output.size();) {
            size_t nl = a.resize_output.find('\n', at);
            if (nl == std::string::npos) nl = a.resize_output.size();
            if (nl > at) last = a.resize_output.substr(at, nl - at);
            at = nl + 1;
        }
        o.detail = "resize2fs " +
                   (a.resize_status < 0 ? std::string("did not run") : "exited with " + std::to_string(a.resize_status)) +
                   (last.empty() ? std::string() : ": " + last);
        return o;
    }
    if (fs == 0 || a.blocks_per_group == 0) {
        o.detail = "tune2fs did not give the filesystem's size after resize2fs";
        return o;
    }
    const uint64_t group = a.blocks_per_group * a.block_size;
    if (fs + group <= probe.device_bytes) {
        o.detail = "the filesystem has " + bytes(fs) + " of the disk's " + bytes(probe.device_bytes) +
                   " after resize2fs";
        return o;
    }
    if (fs == probe.blocks * probe.block_size) {
        // resize2fs left out the rest, smaller than a group's metadata
        o.kind = Outcome::Kind::Full;
        o.reason.clear();
        o.detail = "resize2fs left the filesystem at " + bytes(fs) + " of the disk's " + bytes(probe.device_bytes) +
                   " (the rest is too small for a block group); df /data " + std::to_string(a.df_kib) + " KiB";
        return o;
    }
    if (a.df_kib <= probe.df_kib) {
        o.detail = "df /data shows " + std::to_string(a.df_kib) + " KiB after resize2fs, " +
                   std::to_string(probe.df_kib) + " KiB before";
        return o;
    }
    o.kind = Outcome::Kind::Grew;
    o.reason.clear();
    o.detail = "from " + bytes(probe.blocks * probe.block_size) + " to " + bytes(fs) + "; df /data " +
               std::to_string(probe.df_kib) + " -> " + std::to_string(a.df_kib) + " KiB";
    return o;
}

JobResult run_job(Record r, uint64_t disk_bytes, const std::string& disk, const JobHost& host)
{
    std::string out, why;
    bool answered = false;
    for (int i = 0; i < kProbeTries && !answered && !host.cancelled(); i++) {
        if (i && !host.pause(kProbeRetry)) return JobResult::Cancelled;
        answered = host.shell(probe_command(), kProbeTimeout, &out, &why);
        if (!answered && !host.cancelled()) host.log("probe try " + std::to_string(i + 1) + ": " + why);
    }
    if (host.cancelled()) return JobResult::Cancelled;
    r.attempts++;
    // a failed try: its error and kind, and the filesystem's size where
    // measured (a measurement since the last resize2fs stays valid)
    auto failed = [&](const std::string& error, const char* reason, uint64_t fs_bytes) {
        r.error = error;
        r.reason = reason;
        if (fs_bytes) r.fs_bytes = fs_bytes;
        host.save(record_text(r));
        host.log("try " + std::to_string(r.attempts) + " of " + std::to_string(kMaxAttempts) + " failed: " + r.error +
                 (r.attempts >= kMaxAttempts ? "; given up" : ""));
        return JobResult::Failed;
    };
    auto finished = [&](JobResult result, const std::string& how) {
        host.finish(r.backup);
        host.log(how + "; the record and the copy from before it deleted");
        return result;
    };
    if (!answered) return failed("the guest's adbd did not answer: " + why, kReasonNoAnswer, 0);
    const Answer probe = parse_answer(out);
    const Outcome p = probe_outcome(probe, disk_bytes, disk);
    if (p.kind == Outcome::Kind::Full) return finished(JobResult::Full, "/data fills the disk already (" + p.detail + ")");
    if (p.kind != Outcome::Kind::Resize) return failed(p.detail, p.reason.c_str(), p.fs_bytes);
    // the try counts from here: a run that ends during resize2fs leaves it
    // counted, resized, its filesystem unmeasured
    r.resized = true;
    r.error = "the run ended during resize2fs";
    r.reason = kReasonInterrupted;
    r.fs_bytes = 0;
    if (!host.save(record_text(r))) return JobResult::NotSaved;
    host.log("resize2fs " + probe.device + " (" + p.detail + ")");
    const auto t0 = std::chrono::steady_clock::now();
    if (!host.shell(resize_command(probe.device), kResizeTimeout, &out, &why)) {
        if (host.cancelled()) return JobResult::Cancelled;
        return failed("resize2fs did not answer: " + why, kReasonNoAnswer, 0);
    }
    const auto ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    const Outcome done = resize_outcome(probe, parse_answer(out));
    if (done.kind == Outcome::Kind::Grew)
        return finished(JobResult::Grew, "/data grew (" + done.detail + " in " + std::to_string(ms) + " ms)");
    if (done.kind == Outcome::Kind::Full)
        return finished(JobResult::Full, "/data fills the disk already (" + done.detail + ")");
    return failed(done.detail, done.reason.c_str(), done.fs_bytes);
}

}  // namespace van::runtime::android::grow

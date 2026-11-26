// SPDX-License-Identifier: GPL-2.0-or-later
//
// runtime-userdata-grow: the userdata filesystem's grow
// (android/userdata_grow.h) without a guest. The record: its format, the
// members the runtime reads, a backup that is no plain file name refused,
// its text with this try's attempts, fs_bytes, resized, error and reason
// and every other member kept (read back the same; a record without
// resized counts as resized after a try); the plan (no record, a try left,
// given up after 3); the commands (the probe names no resize2fs, the
// grow's device quoted, both scripts free of single quotes inside su's
// sh -c); the answers of the API 37 image (a probe of /data on
// dm-default-key over vdc before and after the grow from 2 to 10 GiB,
// resize2fs's output) and the decisions on them with their kinds: a
// resize (also for less than a group), a filesystem that fills the disk
// already, and the refusals (no su, su without root, an incomplete answer,
// /data not mounted or not ext4, a device size other than the disk's, a
// dm-crypt or second target, a target over another disk or not over all
// of it, /data on another disk, an unexpected device path, no tune2fs
// sizes, a filesystem larger than its device); after resize2fs: grown, a
// rest too small for a group left out (full), a failure with its last line
// and the filesystem measured, a filesystem short of the device's last
// group, df not larger, an incomplete answer. The job (run_job()) with a
// scripted guest shell: the record it saves before resize2fs (counted,
// resized, interrupted, unmeasured) and after each outcome (grown or full:
// clone and record deleted; a failure: attempts, error, reason, the
// measured size, kept when unmeasured; given up at the third try, which
// the next plan reads), a probe without an answer retried, a stop during
// resize2fs, a record it cannot write. And the runtime's JSON writer that
// the record's text uses.
#include <string>
#include <vector>

#include "check.h"
#include "json.h"
#include "userdata_grow.h"

namespace gr = van::runtime::android::grow;
namespace json = van::runtime::json;

namespace {

constexpr uint64_t kGiB = 1ull << 30;

// The probe's answer of the API 37 image after the disk grew from 2 to
// 10 GiB (the research boot's values)
const char* kProbe = R"(root=0
mount=/dev/block/dm-5
type=ext4
device=/dev/block/dm-5
device_bytes=10737418240
dm_name=userdata
dm_slaves=vdc
dm_table=Targets in the device-mapper table for userdata:
dm_table=0-20971520: default-key, aes-xts-plain64 - 0 254:32 0 3 allow_discards sector_size:4096 iv_large_sectors
blocks=524288
block_size=4096
blocks_per_group=32768
df_kib=1998672
end=1
)";

// resize2fs's answer on it
const char* kResized = R"(root=0
resize=resize2fs 1.47.2 (1-Jan-2025)
resize=Filesystem at /dev/block/dm-5 is mounted on /data; on-line resizing required
resize=old_desc_blocks = 1, new_desc_blocks = 2
resize=The filesystem on /dev/block/dm-5 is now 2621440 (4k) blocks long.
resize=
resize_status=0
blocks=2621440
block_size=4096
blocks_per_group=32768
df_kib=10255664
end=1
)";

std::string replaced(std::string text, const std::string& from, const std::string& to)
{
    const size_t at = text.find(from);
    REQUIRE(at != std::string::npos);
    return text.replace(at, from.size(), to);
}

gr::Outcome probe(const std::string& text, uint64_t disk = 10 * kGiB, const std::string& name = "vdc")
{
    return gr::probe_outcome(gr::parse_answer(text), disk, name);
}

size_t count(const std::string& s, char c)
{
    size_t n = 0;
    for (const char x : s) n += x == c;
    return n;
}

}  // namespace

TEST(record_parse_and_text)
{
    const std::string doc = R"({"format": 1, "from_bytes": 2147483648, "to_bytes": 10737418240,
        "backup": "userdata.img.before-grow", "requested_at": 1764000000, "attempts": 1, "fs_bytes": 0,
        "error": "", "future": {"x": [1, "two"]}})";
    gr::Record r;
    std::string why;
    REQUIRE(gr::parse_record(doc, &r, &why));
    CHECK_EQ(r.from_bytes, 2 * kGiB);
    CHECK_EQ(r.to_bytes, 10 * kGiB);
    CHECK_EQ(r.backup, std::string("userdata.img.before-grow"));
    CHECK_EQ(r.attempts, 1);
    CHECK(r.error.empty());
    r.attempts = 2;
    r.fs_bytes = 3 * kGiB;
    r.error = "resize2fs exited with 1: \"quoted\"\tand\\more\x01";
    const std::string text = gr::record_text(r);
    CHECK(text.back() == '\n');
    gr::Record back;
    REQUIRE(gr::parse_record(text, &back, &why));
    CHECK_EQ(back.attempts, 2);
    CHECK_EQ(back.fs_bytes, 3 * kGiB);
    CHECK_EQ(back.error, r.error);
    CHECK_EQ(back.to_bytes, 10 * kGiB);
    // the members the runtime does not know are kept, in their order
    const json::Value* future = back.doc.find("future");
    REQUIRE(future && future->is_object());
    CHECK(text.find("\"requested_at\":1764000000") != std::string::npos);
    CHECK(text.find("\"future\":{\"x\":[1,\"two\"]}") != std::string::npos);
    CHECK(text.find("\"backup\":\"userdata.img.before-grow\"") < text.find("\"attempts\":2"));
    // a record without the runtime's members gets them
    REQUIRE(gr::parse_record(R"({"format":1,"from_bytes":1,"to_bytes":2})", &r, &why));
    CHECK_EQ(r.attempts, 0);
    r.attempts = 1;
    r.error = "x";
    REQUIRE(gr::parse_record(gr::record_text(r), &back, &why));
    CHECK_EQ(back.attempts, 1);
    CHECK_EQ(back.error, std::string("x"));
    // resized and reason: read, written, kept in the record's order; a
    // record without resized counts as resized after a try
    CHECK(!back.resized);
    CHECK(back.reason.empty());
    REQUIRE(gr::parse_record(R"({"format":1,"from_bytes":1,"to_bytes":2,"attempts":1})", &r, &why));
    CHECK(r.resized);
    REQUIRE(gr::parse_record(R"({"format":1,"from_bytes":1,"to_bytes":2,"fs_bytes":4096})", &r, &why));
    CHECK(r.resized);
    REQUIRE(gr::parse_record(R"({"format":1,"reason":"no_su","resized":true,"from_bytes":1,"to_bytes":2,
        "attempts":1,"resized_by":"x"})", &r, &why));
    CHECK(r.resized);
    CHECK_EQ(r.reason, std::string("no_su"));
    r.resized = false;
    r.reason = gr::kReasonResize;
    const std::string kept = gr::record_text(r);
    REQUIRE(gr::parse_record(kept, &back, &why));
    CHECK(!back.resized);
    CHECK_EQ(back.reason, std::string(gr::kReasonResize));
    CHECK(kept.find("\"reason\":\"resize_failed\"") < kept.find("\"from_bytes\""));
    CHECK(kept.find("\"resized\":false") < kept.find("\"from_bytes\""));
    CHECK(kept.find("\"resized_by\":\"x\"") != std::string::npos);
    // refusals
    CHECK(!gr::parse_record(R"({"format":2,"from_bytes":1,"to_bytes":2})", &r, &why));
    CHECK(why.find("format 1") != std::string::npos);
    CHECK(!gr::parse_record(R"({"format":1,"from_bytes":-1,"to_bytes":2})", &r, &why));
    CHECK(!gr::parse_record(R"({"format":1,"from_bytes":1,"to_bytes":"2"})", &r, &why));
    CHECK(!gr::parse_record(R"({"format":1,"backup":"../userdata.img"})", &r, &why));
    CHECK(!gr::parse_record(R"([1])", &r, &why));
    CHECK(!gr::parse_record("{", &r, &why));
}

TEST(plan_by_the_record)
{
    gr::Record r;
    CHECK(gr::plan(false, r) == gr::Plan::None);
    CHECK(gr::plan(true, r) == gr::Plan::Grow);
    r.attempts = 2;
    CHECK(gr::plan(true, r) == gr::Plan::Grow);
    r.attempts = gr::kMaxAttempts;
    CHECK(gr::plan(true, r) == gr::Plan::GivenUp);
}

TEST(commands)
{
    const std::string p = gr::probe_command();
    CHECK(p.find("resize2fs") == std::string::npos);
    CHECK(p.find("su 0 sh -c '") != std::string::npos);
    CHECK(p.find("echo su=missing") != std::string::npos);
    CHECK_EQ(count(p, '\''), size_t{2});
    CHECK(p.find("tune2fs -l") != std::string::npos);
    CHECK(p.find("dmctl table") != std::string::npos);
    const std::string r = gr::resize_command("/dev/block/dm-5");
    CHECK(r.find("resize2fs \"/dev/block/dm-5\"") != std::string::npos);
    CHECK_EQ(count(r, '\''), size_t{2});
    CHECK(r.find("end=1") != std::string::npos);
    CHECK(gr::safe_device("/dev/block/dm-5"));
    CHECK(gr::safe_device("/dev/block/mapper/userdata"));
    CHECK(!gr::safe_device("/dev/block/"));
    CHECK(!gr::safe_device("/dev/sda"));
    CHECK(!gr::safe_device("/dev/block/dm-5;reboot"));
    CHECK(!gr::safe_device("/dev/block/dm-5\""));
    CHECK(!gr::safe_device("/dev/block/../../system/bin/sh"));
    CHECK(!gr::safe_device("/dev/block/dm 5"));
}

TEST(parse_the_probe)
{
    const gr::Answer a = gr::parse_answer(kProbe);
    CHECK(a.complete);
    CHECK(!a.su_missing);
    CHECK(a.su_error.empty());
    CHECK_EQ(a.mount, std::string("/dev/block/dm-5"));
    CHECK_EQ(a.type, std::string("ext4"));
    CHECK_EQ(a.device_bytes, 10 * kGiB);
    CHECK_EQ(a.dm_name, std::string("userdata"));
    CHECK_EQ(a.dm_slaves, std::string("vdc"));
    CHECK_EQ(a.blocks, uint64_t{524288});
    CHECK_EQ(a.block_size, uint64_t{4096});
    CHECK_EQ(a.blocks_per_group, uint64_t{32768});
    CHECK_EQ(a.df_kib, uint64_t{1998672});
    CHECK_EQ(a.resize_status, -1);
    // line endings of a tty-less shell and the slaves' trailing space
    const gr::Answer crlf = gr::parse_answer(replaced(replaced(kProbe, "\ntype=ext4\n", "\r\ntype=ext4\r\n"),
                                                      "dm_slaves=vdc", "dm_slaves=vdc "));
    CHECK_EQ(crlf.type, std::string("ext4"));
    CHECK_EQ(crlf.dm_slaves, std::string("vdc"));
}

TEST(probe_decisions)
{
    // the disk grew from 2 to 10 GiB: resize
    gr::Outcome o = probe(kProbe);
    CHECK(o.kind == gr::Outcome::Kind::Resize);
    CHECK_EQ(o.fs_bytes, 2 * kGiB);
    CHECK(o.reason.empty());
    // the filesystem fills the disk: nothing to do
    o = probe(replaced(kProbe, "blocks=524288", "blocks=2621440"));
    CHECK(o.kind == gr::Outcome::Kind::Full);
    // less than a group short (50 MiB): resize2fs decides
    o = probe(replaced(kProbe, "blocks=524288", "blocks=2608640"));
    CHECK(o.kind == gr::Outcome::Kind::Resize);
    o = probe(replaced(kProbe, "blocks=524288", "blocks=2621439"));  // one block short
    CHECK(o.kind == gr::Outcome::Kind::Resize);
    o = probe(replaced(kProbe, "blocks=524288", "blocks=2588672"));  // one group short
    CHECK(o.kind == gr::Outcome::Kind::Resize);
    // /data on the disk itself (no device-mapper layer)
    std::string plain = replaced(kProbe, "device=/dev/block/dm-5", "device=/dev/block/vdc");
    for (const char* line : {"dm_name=userdata\n", "dm_slaves=vdc\n",
                             "dm_table=Targets in the device-mapper table for userdata:\n"})
        plain = replaced(plain, line, "");
    plain = replaced(plain, "dm_table=0-20971520: default-key, aes-xts-plain64 - 0 254:32 0 3 allow_discards "
                            "sector_size:4096 iv_large_sectors\n", "");
    CHECK(probe(plain).kind == gr::Outcome::Kind::Resize);
    CHECK(probe(plain, 10 * kGiB, "vdd").kind == gr::Outcome::Kind::Failed);

    struct Case {
        std::string text;
        const char* expect;
        const char* reason = gr::kReasonUnsupported;
    };
    const Case refusals[] = {
        {"su=missing\nend=1\n", "no su", gr::kReasonNoSu},
        {"su: uid 2000 not allowed to su\n", "uid 2000 not allowed", gr::kReasonNoRoot},
        {replaced(kProbe, "root=0", "root=2000"), "uid 2000", gr::kReasonNoRoot},
        {"", "no answer from su", gr::kReasonNoRoot},
        {replaced(kProbe, "end=1\n", ""), "incomplete", gr::kReasonNoAnswer},
        {"root=0\nmount=\ntype=\nend=1\n", "not mounted"},
        {replaced(kProbe, "type=ext4", "type=f2fs"), "f2fs, not ext4"},
        {replaced(kProbe, "device=/dev/block/dm-5", "device=/dev/block/dm-5;reboot"), "unexpected device"},
        {replaced(kProbe, "device_bytes=10737418240", "device_bytes="), "unknown"},
        {replaced(kProbe, "device_bytes=10737418240", "device_bytes=2147483648"), "2147483648 bytes"},
        {replaced(kProbe, "default-key, aes-xts-plain64", "crypt, aes-cbc-essiv:sha256"), "crypt over vdc"},
        {replaced(kProbe, "end=1", "dm_table=20971520-20971528: linear, 254:48 0\nend=1"), "and more"},
        {replaced(kProbe, "dm_slaves=vdc", "dm_slaves=vdd"), "over vdd"},
        {replaced(kProbe, "0-20971520: default-key", "0-4194304: default-key"), "default-key over vdc"},
        {replaced(kProbe, "dm_slaves=vdc", "dm_slaves="), "over nothing"},
        {replaced(kProbe, "blocks_per_group=32768\n", ""), "tune2fs did not give"},
        {replaced(kProbe, "blocks=524288", "blocks=2621441"), "larger than its device"},
    };
    for (const Case& c : refusals) {
        o = probe(c.text);
        CHECK(o.kind == gr::Outcome::Kind::Failed);
        if (o.detail.find(c.expect) == std::string::npos)
            rt_test::fail(__FILE__, __LINE__, "\"" + o.detail + "\" lacks \"" + c.expect + "\"");
        if (o.reason != c.reason)
            rt_test::fail(__FILE__, __LINE__, "\"" + o.detail + "\": reason " + o.reason + ", not " + c.reason);
    }
    // /data on another disk than the userdata disk
    o = probe(plain, 10 * kGiB, "vdb");
    CHECK(o.detail.find("not on the userdata disk vdb") != std::string::npos);
}

TEST(resize_decisions)
{
    const gr::Answer before = gr::parse_answer(kProbe);
    gr::Outcome o = gr::resize_outcome(before, gr::parse_answer(kResized));
    CHECK(o.kind == gr::Outcome::Kind::Grew);
    CHECK_EQ(o.fs_bytes, 10 * kGiB);
    CHECK(o.detail.find("1998672 -> 10255664 KiB") != std::string::npos);
    CHECK(o.detail.find("from 2.00 GiB to 10.00 GiB") != std::string::npos);
    // resize2fs failed: its last line, the filesystem as measured
    std::string failed = replaced(kResized, "resize_status=0", "resize_status=1");
    failed = replaced(failed, "resize=The filesystem on /dev/block/dm-5 is now 2621440 (4k) blocks long.\nresize=\n",
                      "resize=resize2fs: Permission denied to resize filesystem\n");
    failed = replaced(failed, "blocks=2621440", "blocks=524288");
    o = gr::resize_outcome(before, gr::parse_answer(failed));
    CHECK(o.kind == gr::Outcome::Kind::Failed);
    CHECK(o.detail.find("exited with 1: resize2fs: Permission denied") != std::string::npos);
    CHECK_EQ(o.fs_bytes, 2 * kGiB);
    CHECK_EQ(o.reason, std::string(gr::kReasonResize));
    // a rest smaller than a group: resize2fs has nothing to do (full); the
    // same answer with a group or more left is a failure
    const gr::Answer nearly = gr::parse_answer(replaced(kProbe, "blocks=524288", "blocks=2608640"));
    const std::string nothing = replaced(
        replaced(replaced(kResized, "blocks=2621440", "blocks=2608640"), "df_kib=10255664", "df_kib=10200000"),
        "resize=The filesystem on /dev/block/dm-5 is now 2621440 (4k) blocks long.\n",
        "resize=The filesystem is already 2608640 (4k) blocks long.  Nothing to do!\n");
    const gr::Answer nearly_after = gr::parse_answer(replaced(nothing, "df_kib=10200000", "df_kib=0"));
    gr::Answer nearly_before = nearly;
    nearly_before.df_kib = 0;
    o = gr::resize_outcome(nearly_before, nearly_after);
    CHECK(o.kind == gr::Outcome::Kind::Full);
    CHECK(o.reason.empty());
    CHECK(o.detail.find("too small for a block group") != std::string::npos);
    o = gr::resize_outcome(before, gr::parse_answer(replaced(nothing, "blocks=2608640", "blocks=524288")));
    CHECK(o.kind == gr::Outcome::Kind::Failed);
    // a partial last group added: grown
    o = gr::resize_outcome(nearly, gr::parse_answer(kResized));
    CHECK(o.kind == gr::Outcome::Kind::Grew);
    // short of the device's last group
    o = gr::resize_outcome(before, gr::parse_answer(replaced(kResized, "blocks=2621440", "blocks=2588672")));
    CHECK(o.kind == gr::Outcome::Kind::Failed);
    CHECK(o.detail.find("after resize2fs") != std::string::npos);
    CHECK_EQ(o.fs_bytes, uint64_t{2588672} * 4096);
    // df as before
    o = gr::resize_outcome(before, gr::parse_answer(replaced(kResized, "df_kib=10255664", "df_kib=1998672")));
    CHECK(o.kind == gr::Outcome::Kind::Failed);
    CHECK(o.detail.find("df /data shows 1998672 KiB") != std::string::npos);
    // incomplete, not run, no root
    o = gr::resize_outcome(before, gr::parse_answer(replaced(kResized, "end=1\n", "")));
    CHECK(o.kind == gr::Outcome::Kind::Failed && o.detail.find("incomplete") != std::string::npos);
    o = gr::resize_outcome(before, gr::parse_answer(replaced(kResized, "resize_status=0\n", "")));
    CHECK(o.kind == gr::Outcome::Kind::Failed && o.detail.find("did not run") != std::string::npos);
    o = gr::resize_outcome(before, gr::parse_answer("su: not allowed\n"));
    CHECK(o.kind == gr::Outcome::Kind::Failed && o.detail.find("su did not give root") != std::string::npos);
    CHECK_EQ(o.reason, std::string(gr::kReasonNoRoot));
}

namespace {

// A guest whose shell answers from a script: one entry a command (false:
// no answer), the job's saves, deletions and lines recorded
struct ScriptedGuest {
    struct Reply {
        bool answered;
        std::string out;
        bool stop = false;  // the run stops while the command runs
    };
    std::vector<Reply> replies;
    std::vector<std::string> commands;
    std::vector<std::string> saved;
    std::vector<std::string> lines;
    std::vector<std::string> finished;
    int pauses = 0;
    bool stopped = false;
    bool save_fails = false;

    gr::JobHost host()
    {
        gr::JobHost h;
        h.shell = [this](const std::string& command, std::chrono::milliseconds, std::string* out, std::string* why) {
            commands.push_back(command);
            REQUIRE(commands.size() <= replies.size());
            const Reply& r = replies[commands.size() - 1];
            if (r.stop) stopped = true;
            *out = r.out;
            if (!r.answered) *why = "no answer";
            return r.answered;
        };
        h.cancelled = [this] { return stopped; };
        h.pause = [this](std::chrono::milliseconds) {
            pauses++;
            return !stopped;
        };
        h.save = [this](const std::string& text) {
            if (save_fails) return false;
            saved.push_back(text);
            return true;
        };
        h.finish = [this](const std::string& backup) { finished.push_back(backup); };
        h.log = [this](const std::string& line) { lines.push_back(line); };
        return h;
    }

    gr::Record saved_record(size_t i) const
    {
        gr::Record r;
        std::string why;
        REQUIRE(i < saved.size());
        REQUIRE(gr::parse_record(saved[i], &r, &why));
        return r;
    }

    bool logged(const std::string& text) const
    {
        for (const auto& l : lines)
            if (l.find(text) != std::string::npos) return true;
        return false;
    }
};

gr::Record pending(int attempts = 0, uint64_t fs_bytes = 0, bool resized = false)
{
    gr::Record r;
    std::string why;
    REQUIRE(gr::parse_record(R"({"format":1,"from_bytes":2147483648,"to_bytes":10737418240,
        "backup":"userdata.img.before-grow","requested_at":1764000000,"attempts":0,"fs_bytes":0,
        "resized":false,"error":"","reason":""})",
                             &r, &why));
    r.attempts = attempts;
    r.fs_bytes = fs_bytes;
    r.resized = resized;
    return r;
}

}  // namespace

TEST(job_grows)
{
    ScriptedGuest guest;
    guest.replies = {{true, kProbe}, {true, kResized}};
    CHECK(gr::run_job(pending(), 10 * kGiB, "vdc", guest.host()) == gr::JobResult::Grew);
    REQUIRE(guest.commands.size() == 2);
    CHECK(guest.commands[1].find("resize2fs \"/dev/block/dm-5\"") != std::string::npos);
    // before resize2fs: the try counted, resized, interrupted, unmeasured
    REQUIRE(guest.saved.size() == 1);
    const gr::Record before = guest.saved_record(0);
    CHECK_EQ(before.attempts, 1);
    CHECK(before.resized);
    CHECK_EQ(before.reason, std::string(gr::kReasonInterrupted));
    CHECK_EQ(before.error, std::string("the run ended during resize2fs"));
    CHECK_EQ(before.fs_bytes, uint64_t{0});
    CHECK(gr::plan(true, before) == gr::Plan::Grow);
    // done: the clone, then the record deleted
    REQUIRE(guest.finished.size() == 1);
    CHECK_EQ(guest.finished[0], std::string("userdata.img.before-grow"));
    CHECK(guest.logged("/data grew (from 2.00 GiB to 10.00 GiB; df /data 1998672 -> 10255664 KiB in "));
    CHECK(!guest.logged("failed"));
}

TEST(job_full)
{
    // at the probe: nothing saved, nothing run
    ScriptedGuest guest;
    guest.replies = {{true, replaced(kProbe, "blocks=524288", "blocks=2621440")}};
    CHECK(gr::run_job(pending(), 10 * kGiB, "vdc", guest.host()) == gr::JobResult::Full);
    CHECK_EQ(guest.commands.size(), size_t{1});
    CHECK(guest.saved.empty());
    CHECK_EQ(guest.finished.size(), size_t{1});
    CHECK(guest.logged("/data fills the disk already"));
    // resize2fs has nothing to do with a rest smaller than a group
    ScriptedGuest rest;
    const std::string nearly = replaced(kProbe, "blocks=524288", "blocks=2608640");
    rest.replies = {{true, nearly},
                    {true, replaced(replaced(kResized, "blocks=2621440", "blocks=2608640"), "df_kib=10255664",
                                    "df_kib=1998672")}};
    CHECK(gr::run_job(pending(), 10 * kGiB, "vdc", rest.host()) == gr::JobResult::Full);
    CHECK_EQ(rest.commands.size(), size_t{2});
    CHECK_EQ(rest.saved.size(), size_t{1});
    CHECK_EQ(rest.finished.size(), size_t{1});
    CHECK(rest.logged("too small for a block group"));
}

TEST(job_failures)
{
    // no su: one save, counted, its kind, resized and the measured size
    // as they were
    ScriptedGuest nosu;
    nosu.replies = {{true, "su=missing\nend=1\n"}};
    CHECK(gr::run_job(pending(0, 0, false), 10 * kGiB, "vdc", nosu.host()) == gr::JobResult::Failed);
    REQUIRE(nosu.saved.size() == 1);
    gr::Record r = nosu.saved_record(0);
    CHECK_EQ(r.attempts, 1);
    CHECK_EQ(r.reason, std::string(gr::kReasonNoSu));
    CHECK(r.error.find("no su") != std::string::npos);
    CHECK(!r.resized);
    CHECK_EQ(r.fs_bytes, uint64_t{0});
    CHECK(nosu.finished.empty());
    CHECK(nosu.logged("try 1 of 3 failed: the image has no su"));
    CHECK_EQ(nosu.commands.size(), size_t{1});

    // resize2fs failed: two saves, the last with the size measured after it
    ScriptedGuest bad;
    std::string failed = replaced(kResized, "resize_status=0", "resize_status=1");
    failed = replaced(failed, "blocks=2621440", "blocks=786432");
    bad.replies = {{true, kProbe}, {true, failed}};
    CHECK(gr::run_job(pending(1, 2 * kGiB, true), 10 * kGiB, "vdc", bad.host()) == gr::JobResult::Failed);
    REQUIRE(bad.saved.size() == 2);
    r = bad.saved_record(1);
    CHECK_EQ(r.attempts, 2);
    CHECK(r.resized);
    CHECK_EQ(r.reason, std::string(gr::kReasonResize));
    CHECK(r.error.find("exited with 1") != std::string::npos);
    CHECK_EQ(r.fs_bytes, 3 * kGiB);
    CHECK(bad.finished.empty());
    CHECK(gr::plan(true, r) == gr::Plan::Grow);

    // the third try fails: given up, which the next plan reads
    ScriptedGuest last;
    last.replies = {{true, kProbe}, {true, failed}};
    CHECK(gr::run_job(r, 10 * kGiB, "vdc", last.host()) == gr::JobResult::Failed);
    r = last.saved_record(1);
    CHECK_EQ(r.attempts, 3);
    CHECK(last.logged("try 3 of 3 failed"));
    CHECK(last.logged("given up"));
    CHECK(gr::plan(true, r) == gr::Plan::GivenUp);

    // /data where it cannot grow
    ScriptedGuest other;
    other.replies = {{true, replaced(kProbe, "type=ext4", "type=f2fs")}};
    CHECK(gr::run_job(pending(), 10 * kGiB, "vdc", other.host()) == gr::JobResult::Failed);
    CHECK_EQ(other.saved_record(0).reason, std::string(gr::kReasonUnsupported));
}

TEST(job_without_answers)
{
    // the probe unanswered 3 times, 2 pauses: no_answer, a size measured
    // since the last resize2fs kept
    ScriptedGuest quiet;
    quiet.replies = {{false, ""}, {false, ""}, {false, ""}};
    CHECK(gr::run_job(pending(1, 5 * kGiB, true), 10 * kGiB, "vdc", quiet.host()) == gr::JobResult::Failed);
    CHECK_EQ(quiet.commands.size(), size_t{3});
    CHECK_EQ(quiet.pauses, 2);
    REQUIRE(quiet.saved.size() == 1);
    gr::Record r = quiet.saved_record(0);
    CHECK_EQ(r.attempts, 2);
    CHECK_EQ(r.reason, std::string(gr::kReasonNoAnswer));
    CHECK_EQ(r.fs_bytes, 5 * kGiB);
    CHECK(quiet.logged("probe try 3: no answer"));
    // answered at the second try
    ScriptedGuest late;
    late.replies = {{false, ""}, {true, kProbe}, {true, kResized}};
    CHECK(gr::run_job(pending(), 10 * kGiB, "vdc", late.host()) == gr::JobResult::Grew);
    CHECK_EQ(late.pauses, 1);
    // resize2fs unanswered: no_answer, unmeasured, resized
    ScriptedGuest lost;
    lost.replies = {{true, kProbe}, {false, ""}};
    CHECK(gr::run_job(pending(), 10 * kGiB, "vdc", lost.host()) == gr::JobResult::Failed);
    REQUIRE(lost.saved.size() == 2);
    r = lost.saved_record(1);
    CHECK_EQ(r.attempts, 1);
    CHECK(r.resized);
    CHECK_EQ(r.reason, std::string(gr::kReasonNoAnswer));
    CHECK_EQ(r.fs_bytes, uint64_t{0});
}

TEST(job_stopped_and_unsaved)
{
    // the run stops during resize2fs: the try stays counted as interrupted
    ScriptedGuest stop;
    stop.replies = {{true, kProbe}, {false, "", true}};
    CHECK(gr::run_job(pending(), 10 * kGiB, "vdc", stop.host()) == gr::JobResult::Cancelled);
    REQUIRE(stop.saved.size() == 1);
    CHECK_EQ(stop.saved_record(0).reason, std::string(gr::kReasonInterrupted));
    CHECK(stop.finished.empty());
    // the run stops during the probe: nothing counted
    ScriptedGuest early;
    early.replies = {{false, "", true}};
    CHECK(gr::run_job(pending(), 10 * kGiB, "vdc", early.host()) == gr::JobResult::Cancelled);
    CHECK(early.saved.empty());
    // the record cannot be written before resize2fs: resize2fs not run
    ScriptedGuest unsaved;
    unsaved.save_fails = true;
    unsaved.replies = {{true, kProbe}};
    CHECK(gr::run_job(pending(), 10 * kGiB, "vdc", unsaved.host()) == gr::JobResult::NotSaved);
    CHECK_EQ(unsaved.commands.size(), size_t{1});
    CHECK(unsaved.finished.empty());
}

TEST(json_writer)
{
    json::Value v;
    std::string why;
    REQUIRE(json::parse(R"({"a":[1,-2,true,false,null],"b":"x\"y\\z\n\t\u0001","c":{}})", v, &why));
    const std::string text = json::write(v);
    CHECK_EQ(text, std::string(R"({"a":[1,-2,true,false,null],"b":"x\"y\\z\n\t\u0001","c":{}})"));
    json::Value back;
    REQUIRE(json::parse(text, back, &why));
    CHECK_EQ(json::write(back), text);
}

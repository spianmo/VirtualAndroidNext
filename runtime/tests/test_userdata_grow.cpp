// SPDX-License-Identifier: GPL-2.0-or-later
//
// runtime-userdata-grow: the userdata filesystem's grow
// (android/userdata_grow.h) without a guest. The record: its format, the
// members the runtime reads, a backup that is no plain file name refused,
// its text with this try's attempts, fs_bytes and error and every other
// member kept (read back the same); the plan (no record, a try left, given
// up after 3); the commands (the probe names no resize2fs, the grow's
// device quoted, both scripts free of single quotes inside su's sh -c);
// the answers of the API 37 image (a probe of /data on dm-default-key over
// vdc before and after the grow from 2 to 10 GiB, resize2fs's output) and
// the decisions on them: a resize, a filesystem that fills the disk
// already, and the refusals (no su, su without root, an incomplete answer,
// /data not mounted or not ext4, a device size other than the disk's, a
// dm-crypt or second target, a target over another disk or not over all
// of it, /data on another disk, an unexpected device path, no tune2fs
// sizes, a filesystem larger than its device); after resize2fs: grown, a
// failure with its last line and the filesystem measured, a filesystem
// short of the device's last group, df not larger, an incomplete answer.
// And the runtime's JSON writer that the record's text uses.
#include <string>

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
    // the filesystem fills the disk (within its last group): nothing to do
    o = probe(replaced(kProbe, "blocks=524288", "blocks=2621440"));
    CHECK(o.kind == gr::Outcome::Kind::Full);
    o = probe(replaced(kProbe, "blocks=524288", "blocks=2600000"));
    CHECK(o.kind == gr::Outcome::Kind::Full);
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
    };
    const Case refusals[] = {
        {"su=missing\nend=1\n", "no su"},
        {"su: uid 2000 not allowed to su\n", "uid 2000 not allowed"},
        {replaced(kProbe, "root=0", "root=2000"), "uid 2000"},
        {"", "no answer from su"},
        {replaced(kProbe, "end=1\n", ""), "incomplete"},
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

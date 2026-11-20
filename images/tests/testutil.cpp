// SPDX-License-Identifier: GPL-2.0-or-later
#include "testutil.hpp"

#include <cstring>
#include <stdexcept>

#include <zlib.h>

#include "cpio.hpp"
#include "fileio.hpp"
#include "van/images/hash.hpp"

namespace vt {

namespace fs = std::filesystem;
using van::images::crc32_ieee;

namespace {

void le16(std::string &s, std::uint32_t v)
{
    s.push_back(char(v & 0xFF));
    s.push_back(char((v >> 8) & 0xFF));
}
void le32(std::string &s, std::uint32_t v)
{
    for (int i = 0; i < 4; i++)
        s.push_back(char((v >> (8 * i)) & 0xFF));
}
void le64(std::string &s, std::uint64_t v)
{
    le32(s, std::uint32_t(v));
    le32(s, std::uint32_t(v >> 32));
}

std::string raw_deflate(const std::string &in)
{
    z_stream z;
    std::memset(&z, 0, sizeof z);
    if (deflateInit2(&z, 6, Z_DEFLATED, -MAX_WBITS, 8, Z_DEFAULT_STRATEGY) != Z_OK)
        throw std::runtime_error("deflateInit2");
    std::string out(deflateBound(&z, uLong(in.size())) + 16, '\0');
    z.next_in = reinterpret_cast<Bytef *>(const_cast<char *>(in.data()));
    z.avail_in = uInt(in.size());
    z.next_out = reinterpret_cast<Bytef *>(out.data());
    z.avail_out = uInt(out.size());
    if (deflate(&z, Z_FINISH) != Z_STREAM_END)
        throw std::runtime_error("deflate");
    out.resize(z.total_out);
    deflateEnd(&z);
    return out;
}

void put_le32(std::string &s, std::size_t off, std::uint32_t v)
{
    for (int i = 0; i < 4; i++)
        s[off + i] = char((v >> (8 * i)) & 0xFF);
}
void put_le64(std::string &s, std::size_t off, std::uint64_t v)
{
    put_le32(s, off, std::uint32_t(v));
    put_le32(s, off + 4, std::uint32_t(v >> 32));
}

} // namespace

void write_zip(const fs::path &file, const std::vector<ZipMember> &members, const ZipOptions &opt)
{
    std::string out, cd;
    for (const auto &m : members) {
        bool dir = !m.name.empty() && m.name.back() == '/';
        std::string payload = (m.deflate && !dir) ? raw_deflate(m.data) : m.data;
        std::uint16_t method = (m.deflate && !dir) ? 8 : 0;
        std::uint32_t crc = crc32_ieee(0, m.data.data(), m.data.size());
        std::uint64_t offset = out.size();
        std::string extra_local, extra_cd;
        std::uint32_t size32 = std::uint32_t(m.data.size()), csize32 = std::uint32_t(payload.size());
        std::uint32_t off32 = std::uint32_t(offset);
        if (opt.zip64) {
            size32 = csize32 = off32 = 0xFFFFFFFFu;
            le16(extra_local, 0x0001);
            le16(extra_local, 16);
            le64(extra_local, m.data.size());
            le64(extra_local, payload.size());
            le16(extra_cd, 0x0001);
            le16(extra_cd, 24);
            le64(extra_cd, m.data.size());
            le64(extra_cd, payload.size());
            le64(extra_cd, offset);
        }
        le32(out, 0x04034b50);
        le16(out, opt.zip64 ? 45 : 20);
        le16(out, 0);
        le16(out, method);
        le16(out, 0);
        le16(out, 0x21);
        le32(out, crc);
        le32(out, csize32);
        le32(out, size32);
        le16(out, std::uint32_t(m.name.size()));
        le16(out, std::uint32_t(extra_local.size()));
        out += m.name;
        out += extra_local;
        out += payload;

        le32(cd, 0x02014b50);
        le16(cd, (3 << 8) | 45);
        le16(cd, opt.zip64 ? 45 : 20);
        le16(cd, 0);
        le16(cd, method);
        le16(cd, 0);
        le16(cd, 0x21);
        le32(cd, crc);
        le32(cd, csize32);
        le32(cd, size32);
        le16(cd, std::uint32_t(m.name.size()));
        le16(cd, std::uint32_t(extra_cd.size()));
        le16(cd, 0);
        le16(cd, 0);
        le16(cd, 0);
        le32(cd, (dir ? 040755u : m.unix_mode) << 16);
        le32(cd, off32);
        cd += m.name;
        cd += extra_cd;
    }
    std::uint64_t cd_offset = out.size();
    out += cd;
    if (opt.zip64) {
        std::uint64_t z64 = out.size();
        le32(out, 0x06064b50);
        le64(out, 44);
        le16(out, 45);
        le16(out, 45);
        le32(out, 0);
        le32(out, 0);
        le64(out, members.size());
        le64(out, members.size());
        le64(out, cd.size());
        le64(out, cd_offset);
        le32(out, 0x07064b50);
        le32(out, 0);
        le64(out, z64);
        le32(out, 1);
    }
    le32(out, 0x06054b50);
    le16(out, 0);
    le16(out, 0);
    le16(out, opt.zip64 ? 0xFFFF : std::uint32_t(members.size()));
    le16(out, opt.zip64 ? 0xFFFF : std::uint32_t(members.size()));
    le32(out, opt.zip64 ? 0xFFFFFFFFu : std::uint32_t(cd.size()));
    le32(out, opt.zip64 ? 0xFFFFFFFFu : std::uint32_t(cd_offset));
    le16(out, std::uint32_t(opt.comment.size()));
    out += opt.comment;
    van::images::io::write_file_atomic(file, out);
}

std::string gpt_image(const std::vector<std::pair<std::string, std::uint32_t>> &parts, int ext4_partition)
{
    const std::uint64_t first = 2048;
    std::uint64_t total = first;
    for (const auto &p : parts)
        total += p.second;
    total += 34;
    std::string img(std::size_t(total * 512), '\0');
    // Protective MBR.
    img[510] = char(0x55);
    img[511] = char(0xAA);
    std::string h(92, '\0');
    std::memcpy(h.data(), "EFI PART", 8);
    put_le32(h, 8, 0x00010000);
    put_le32(h, 12, 92);
    put_le64(h, 24, 1);
    put_le64(h, 32, total - 1);
    put_le64(h, 40, 34);
    put_le64(h, 48, total - 34);
    put_le64(h, 72, 2);
    put_le32(h, 80, 128);
    put_le32(h, 84, 128);
    std::memcpy(&img[512], h.data(), h.size());
    std::uint64_t lba = first;
    for (std::size_t i = 0; i < parts.size(); i++) {
        std::size_t e = 1024 + i * 128;
        img[e] = char(0xAF);   // non-zero type GUID
        img[e + 16] = char(i + 1);
        put_le64(img, e + 32, lba);
        put_le64(img, e + 40, lba + parts[i].second - 1);
        for (std::size_t k = 0; k < parts[i].first.size(); k++)
            img[e + 56 + 2 * k] = parts[i].first[k];
        if (int(i) == ext4_partition) {
            img[std::size_t(lba * 512 + 1080)] = char(0x53);
            img[std::size_t(lba * 512 + 1081)] = char(0xEF);
        }
        lba += parts[i].second;
    }
    return img;
}

std::string bare_ext4_image(std::size_t size)
{
    std::string img(size, '\0');
    img[1080] = char(0x53);
    img[1081] = char(0xEF);
    return img;
}

namespace {

std::string ramdisk_cpio()
{
    using van::images::cpio::Entry;
    return van::images::cpio::write_newc(
        {{"init", 0100750, std::string("\x7f" "ELF fake first-stage init"), 0, 0},
         {"lib", 040755, {}, 0, 0},
         {"lib/modules", 040755, {}, 0, 0},
         {"lib/modules/modules.load", 0100644, "virtio_blk.ko\n", 0, 0}});
}

} // namespace

std::string fake_ramdisk_gzip()
{
    std::string in = ramdisk_cpio();
    z_stream z;
    std::memset(&z, 0, sizeof z);
    deflateInit2(&z, 6, Z_DEFLATED, 16 + MAX_WBITS, 8, Z_DEFAULT_STRATEGY);
    std::string out(deflateBound(&z, uLong(in.size())) + 64, '\0');
    z.next_in = reinterpret_cast<Bytef *>(in.data());
    z.avail_in = uInt(in.size());
    z.next_out = reinterpret_cast<Bytef *>(out.data());
    z.avail_out = uInt(out.size());
    deflate(&z, Z_FINISH);
    out.resize(z.total_out);
    deflateEnd(&z);
    return out;
}

std::string fake_ramdisk_lz4()
{
    // Legacy frame: magic 0x184C2102, then blocks of (le32 compressed size,
    // LZ4 block). One block of literals only: token 0xF0 + length bytes.
    std::string in = ramdisk_cpio();
    std::string block;
    std::size_t n = in.size();
    block.push_back(char(0xF0));
    std::size_t rest = n - 15;
    while (rest >= 255) {
        block.push_back(char(0xFF));
        rest -= 255;
    }
    block.push_back(char(rest));
    block += in;
    std::string out;
    le32(out, 0x184C2102);
    le32(out, std::uint32_t(block.size()));
    out += block;
    return out;
}

std::vector<ZipMember> stock_image(Layout layout)
{
    const std::string p = "arm64-v8a/";
    std::vector<ZipMember> m;
    auto add = [&](const std::string &name, std::string data, bool deflate = true) {
        m.push_back({p + name, std::move(data), deflate, 0100644});
    };
    m.push_back({p, {}, false, 040755});
    std::string api, tag = "default", rev = "6", ext;
    switch (layout) {
    case Layout::Api37: api = "37.0"; ext = "22"; break;
    case Layout::Api37Ps16k: api = "37.0"; tag = "google_apis,page_size_16kb"; rev = "8"; ext = "22"; break;
    // The real API 33 r02 archive ships this unexpanded build variable.
    case Layout::Api33: api = "33"; rev = "2"; ext = "${PLATFORM_SDK_EXTENSION_VERSION}"; break;
    case Layout::Api30: api = "30"; rev = "2"; break;
    case Layout::Api29: api = "29"; rev = "8"; break;
    case Layout::Api28: api = "28"; rev = "2"; break;
    case Layout::Api24: api = "24"; rev = "9"; break;
    }
    std::string sp = "Pkg.Desc=Android SDK System Image\nPkg.Revision=" + rev +
                     "\nAndroidVersion.ApiLevel=" + api + "\n";
    if (!ext.empty())
        sp += "AndroidVersion.ExtensionLevel=" + ext + "\nAndroidVersion.IsBaseSdk=true\n";
    sp += "SystemImage.Abi=arm64-v8a\nSystemImage.GpuSupport=true\nSystemImage.TagId=" + tag + "\n";
    add("source.properties", sp);
    add("build.prop", "# synthetic\nro.build.id=TEST.1\nro.build.version.sdk=" + api.substr(0, 2) +
                          "\nro.build.version.release=x\nro.zygote=zygote64\nro.product.cpu.abilist=arm64-v8a\n"
                          "ro.unrelated=1\n");
    add("advancedFeatures.ini", "GLESDynamicVersion = on\nVirtioVsockPipe = on\nVulkan = off\n");
    add("NOTICE.txt", std::string(3000, 'n'));
    std::string kernel(70000, '\0');
    for (std::size_t i = 0; i < kernel.size(); i++)
        kernel[i] = char((i * 2654435761u) >> 24);
    add("kernel-ranchu", kernel);
    bool modern = layout == Layout::Api37 || layout == Layout::Api37Ps16k || layout == Layout::Api33;
    add("ramdisk.img", modern ? fake_ramdisk_lz4() : fake_ramdisk_gzip(), false);
    if (layout != Layout::Api28 && layout != Layout::Api24)
        add("VerifiedBootParams.textproto",
            "# androidboot.vbmeta.size=6784\nmajor_version: 2\nparam: \"androidboot.vbmeta.size=6784\"\n"
            "param: \"androidboot.vbmeta.hash_alg=sha256\"\n"
            "param: \"androidboot.vbmeta.digest=3f7c1a0da110857be30997f221bcefb8f0f687866fd41cfa56f0604357d4ca84\"\n");
    switch (layout) {
    case Layout::Api37:
    case Layout::Api37Ps16k:
        add("system.img", gpt_image({{"vbmeta", 64}, {"super", 2048}}));
        add("vendor.img", gpt_image({{"vendor", 256}}, 0));
        add("encryptionkey.img", gpt_image({{"metadata", 512}}, 0));
        add("kernel_cmdline.txt", "8250.nr_uarts=1\n");
        add("data/empty_data_disk", "This special file tells the host side to keep the data partition empty.\n");
        add("data/local.prop", "ro.logd.size=2M\n");
        add("data/misc/emulator/version.txt", "# synthetic\n");
        break;
    case Layout::Api33:
    case Layout::Api30:
        add("system.img", gpt_image({{"vbmeta", 64}, {"super", 2048}}));
        add("vendor.img", gpt_image({{"vendor", 256}}, 0));
        add("encryptionkey.img", gpt_image({{"metadata", 512}}, 0));
        add("userdata.img", std::string(1 << 20, '\0'));
        break;
    case Layout::Api29:
        add("system.img", gpt_image({{"vbmeta", 64}, {"super", 2048}}));
        add("vendor.img", gpt_image({{"vendor", 256}}, 0));
        add("encryptionkey.img", std::string(1 << 20, '\0'));
        add("userdata.img", std::string(1 << 20, '\0'));
        break;
    case Layout::Api28:
        add("system.img", gpt_image({{"system", 2048}}, 0));
        add("vendor.img", gpt_image({{"vendor", 256}}, 0));
        add("encryptionkey.img", std::string(1 << 20, '\0'));
        add("userdata.img", std::string(1 << 20, '\0'));
        break;
    case Layout::Api24:
        add("system.img", bare_ext4_image(1 << 20));
        add("userdata.img", std::string(1 << 20, '\0'));
        add("kernel-qemu", kernel);
        break;
    }
    return m;
}

} // namespace vt

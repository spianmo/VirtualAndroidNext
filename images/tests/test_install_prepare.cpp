// SPDX-License-Identifier: GPL-2.0-or-later
//
// Installer and boot inputs on synthetic archives of every layout.
#include <algorithm>
#include <cstring>

#include "bootconfig.hpp"
#include "check.hpp"
#include "cpio.hpp"
#include "fileio.hpp"
#include "json.hpp"
#include "testutil.hpp"
#include "van/images/catalog.hpp"
#include "van/images/ext4.hpp"
#include "van/images/hash.hpp"
#include "van/images/install.hpp"
#include "van/images/prepare.hpp"
#include "van/images/profile.hpp"
#include "van/images/store.hpp"

using namespace van::images;
namespace fs = std::filesystem;

namespace {

const ProfileSet &profiles()
{
    static ProfileSet set = ProfileSet::load_dir(vt::profiles_dir());
    return set;
}

fs::path make_zip(const fs::path &dir, vt::Layout layout, const std::string &name)
{
    fs::path z = dir / name;
    vt::write_zip(z, vt::stock_image(layout));
    return z;
}

InstallResult do_install(const fs::path &zip, const fs::path &store)
{
    InstallRequest req;
    req.source = zip;
    req.store = store;
    req.profiles = &profiles();
    req.expected_sha1 = sha1_file(zip);
    req.expected_size = fs::file_size(zip);
    return install(req);
}

bool has(const std::string &cmdline, const std::string &word)
{
    std::string padded = " " + cmdline + " ";
    return padded.find(" " + word + " ") != std::string::npos;
}

std::map<std::string, std::string> as_map(const std::vector<std::pair<std::string, std::string>> &kv)
{
    return {kv.begin(), kv.end()};
}

} // namespace

TEST(install, api37_layout_and_manifest)
{
    fs::path dir = vt::scratch("install37");
    fs::path zip = make_zip(dir, vt::Layout::Api37, "arm64-v8a-37.0_r06.zip");
    std::vector<std::string> stages;
    InstallRequest req;
    req.source = zip;
    req.store = dir / "store";
    req.profiles = &profiles();
    req.expected_sha1 = sha1_file(zip);
    req.license_sha1 = sha1_hex("licence text");
    InstallResult r = install(req, [&](std::string_view s, std::uint64_t, std::uint64_t) {
        if (stages.empty() || stages.back() != s)
            stages.emplace_back(s);
        return true;
    });
    CHECK_EQ(r.dir, dir / "store" / "android-37.0_default_arm64-v8a-r6");
    CHECK(std::find(stages.begin(), stages.end(), "verify") != stages.end());
    CHECK(std::find(stages.begin(), stages.end(), "extract") != stages.end());
    const Manifest &m = r.manifest;
    CHECK_EQ(m.package_path, std::string("system-images;android-37.0;default;arm64-v8a"));
    CHECK_EQ(m.api_level, std::string("37.0"));
    CHECK_EQ(m.android, std::string("17"));
    CHECK_EQ(m.revision, 6);
    CHECK_EQ(m.extension_level, 22);
    CHECK(m.source_verified);
    CHECK_EQ(m.layout.system, std::string("gpt-super"));
    CHECK_EQ(m.layout.system_partitions.size(), std::size_t(2));
    CHECK_EQ(m.layout.userdata, std::string("empty_data_disk"));
    CHECK_EQ(m.layout.vendor, std::string("image"));
    CHECK_EQ(m.layout.metadata, std::string("gpt-metadata"));
    CHECK_EQ(m.layout.kernel, std::string("kernel-ranchu"));
    CHECK_EQ(m.profile, std::string("api37.0"));
    CHECK_EQ(m.tier, 1);
    CHECK_EQ(m.vbmeta.at("size"), std::string("6784"));
    CHECK_EQ(m.vbmeta.at("hash_alg"), std::string("sha256"));
    CHECK_EQ(m.kernel_cmdline, std::string("8250.nr_uarts=1"));
    CHECK_EQ(m.build.at("ro.build.id"), std::string("TEST.1"));
    CHECK(!m.build.count("ro.unrelated"));
    CHECK_EQ(m.source_properties.at("SystemImage.TagId"), std::string("default"));
    CHECK_EQ(m.advanced_features.size(), std::size_t(2));
    CHECK(m.notes.size() >= 1);   // identity from source.properties
    for (const auto &n : m.notes)
        CHECK(n.find("layout:") == std::string::npos);
    CHECK(fs::is_regular_file(r.dir / "system.img"));
    CHECK(fs::is_regular_file(r.dir / "data" / "empty_data_disk"));
    CHECK(m.file("kernel-ranchu") != nullptr);
    CHECK_EQ(m.file("kernel-ranchu")->size, std::uint64_t(70000));
    // The manifest round-trips through JSON.
    Manifest back = Manifest::load(r.dir);
    CHECK_EQ(back.to_json(), m.to_json());
    CHECK_EQ(back.license_sha1, sha1_hex("licence text"));
    // No staging directory is left behind; a second install needs replace.
    for (const auto &e : fs::directory_iterator(dir / "store"))
        CHECK(e.path().filename().string().rfind(".partial", 0) != 0);
    CHECK_THROWS_WITH(install(req), "already installed");
    req.replace = true;
    CHECK(install(req).dir == r.dir);
}

TEST(install, every_layout)
{
    fs::path dir = vt::scratch("install-layouts");
    struct Want {
        vt::Layout layout;
        const char *system, *userdata, *vendor, *metadata, *profile;
        int tier;
    };
    for (const Want &w : {Want{vt::Layout::Api33, "gpt-super", "seed", "image", "gpt-metadata", "api33", 1},
                          // 28-30: unsupported levels (their profiles' notes)
                          Want{vt::Layout::Api30, "gpt-super", "seed", "image", "gpt-metadata", "", 0},
                          Want{vt::Layout::Api29, "gpt-super", "seed", "image", "raw", "", 0},
                          Want{vt::Layout::Api28, "gpt-system", "seed", "image", "raw", "", 0},
                          Want{vt::Layout::Api24, "bare-ext4", "seed", "none", "none", "", 0},
                          Want{vt::Layout::Api37Ps16k, "gpt-super", "empty_data_disk", "image", "gpt-metadata", "", 0}}) {
        fs::path zip = make_zip(dir, w.layout, "img-" + std::to_string(int(w.layout)) + ".zip");
        InstallResult r = do_install(zip, dir / "store");
        CHECK_EQ(r.manifest.layout.system, std::string(w.system));
        CHECK_EQ(r.manifest.layout.userdata, std::string(w.userdata));
        CHECK_EQ(r.manifest.layout.vendor, std::string(w.vendor));
        CHECK_EQ(r.manifest.layout.metadata, std::string(w.metadata));
        CHECK_EQ(r.manifest.profile, std::string(w.profile));
        CHECK_EQ(r.manifest.tier, w.tier);
        for (const auto &n : r.manifest.notes)
            CHECK(n.find("layout:") == std::string::npos);
    }
    // Unexpanded build variables in source.properties count as absent.
    Manifest m33 = Manifest::load(dir / "store" / "android-33_default_arm64-v8a-r2");
    CHECK_EQ(m33.extension_level, 0);
    bool noted = false;
    for (const auto &n : m33.notes)
        noted = noted || n.find("ExtensionLevel is not a number") != std::string::npos;
    CHECK(noted);
    // The 16 KiB image keeps its identity and the reason.
    Manifest m = Manifest::load(dir / "store" / "android-37.0_google_apis_ps16k_arm64-v8a-r8");
    CHECK_EQ(m.page_size, 16384u);
    CHECK(m.support_reason.find("16 KiB") != std::string::npos);
    Manifest old = Manifest::load(dir / "store" / "android-24_default_arm64-v8a-r9");
    CHECK(old.support_reason.find("below 28") != std::string::npos);
}

TEST(install, catalog_identity_and_checks)
{
    fs::path dir = vt::scratch("install-catalog");
    fs::path zip = make_zip(dir, vt::Layout::Api37, "a.zip");
    Catalog cat;
    cat.add_index(io::read_file(vt::fixtures() / "repository" / "sys-img/android/sys-img2-5.xml"),
                  "https://dl.google.com/android/repository/sys-img/android/sys-img2-5.xml");
    InstallRequest req;
    req.source = zip;
    req.store = dir / "store";
    req.package = *cat.find(kDefaultPackagePath);
    req.profiles = &profiles();
    // The fixture's SHA-1 is made up: verification fails and leaves nothing.
    req.expected_sha1 = req.package->archive()->sha1;
    CHECK_THROWS_WITH(install(req), "does not match");
    req.expected_size = 12345;
    CHECK_THROWS_WITH(install(req), "size");
    req.expected_size = 0;
    req.expected_sha1 = sha1_file(zip);
    InstallResult r = install(req);
    CHECK_EQ(r.manifest.license_id, std::string("android-sdk-license"));
    CHECK_EQ(r.manifest.revision, 6);
    bool noted = false;
    for (const auto &n : r.manifest.notes)
        noted = noted || n.find("identity from source.properties") != std::string::npos;
    CHECK(!noted);
    // A package whose API differs from the archive is refused.
    req.package = *cat.find("system-images;android-36;default;arm64-v8a");
    req.replace = true;
    CHECK_THROWS_WITH(install(req), "the archive is API");
    std::size_t entries = 0;
    for (const auto &e : fs::directory_iterator(dir / "store")) {
        (void)e;
        entries++;
    }
    CHECK_EQ(entries, std::size_t(1));
}

TEST(install, cancel_and_unsafe_archives)
{
    fs::path dir = vt::scratch("install-bad");
    fs::path zip = make_zip(dir, vt::Layout::Api37, "a.zip");
    InstallRequest req;
    req.source = zip;
    req.store = dir / "store";
    req.profiles = &profiles();
    req.allow_unverified = true;
    int calls = 0;
    CHECK_THROWS_WITH(install(req, [&](std::string_view s, std::uint64_t, std::uint64_t) {
                          return !(s == "extract" && ++calls > 2);
                      }),
                      "cancelled");
    CHECK(fs::is_empty(dir / "store"));
    auto members = vt::stock_image(vt::Layout::Api37);
    members.push_back({"arm64-v8a/../../evil", "x", true, 0100644});
    vt::write_zip(dir / "evil.zip", members);
    req.source = dir / "evil.zip";
    CHECK_THROWS_WITH(install(req), "unsafe path");
    members.pop_back();
    members.push_back({"arm64-v8a/link", "target", false, 0120777});
    vt::write_zip(dir / "link.zip", members);
    req.source = dir / "link.zip";
    CHECK_THROWS_WITH(install(req), "symbolic link");
    CHECK(fs::is_empty(dir / "store"));
}

TEST(install, from_directory)
{
    fs::path dir = vt::scratch("install-dir");
    fs::path src = dir / "unpacked" / "arm64-v8a";
    for (const auto &m : vt::stock_image(vt::Layout::Api33)) {
        if (m.name.back() == '/')
            continue;
        fs::path out = dir / "unpacked" / m.name;
        fs::create_directories(out.parent_path());
        io::write_file_atomic(out, m.data);
    }
    InstallRequest req;
    req.source = dir / "unpacked";   // finds arm64-v8a/ itself
    req.store = dir / "store";
    req.profiles = &profiles();
    // A directory cannot be verified: importing it must be asked for.
    CHECK_THROWS_WITH(install(req), "allow_unverified");
    req.allow_unverified = true;
    CHECK_EQ(install_target(req), dir / "store" / "android-33_default_arm64-v8a-r2");
    InstallResult r = install(req);
    CHECK_EQ(r.dir, install_target(req));
    CHECK_EQ(r.manifest.source_kind, std::string("directory"));
    CHECK_EQ(r.manifest.profile, std::string("api33"));
    CHECK(!r.manifest.source_verified);
    CHECK(r.manifest.file("system.img") != nullptr);
    CHECK_EQ(r.manifest.file("source.properties")->crc32,
             crc32_ieee(0, io::read_file(src / "source.properties").data(),
                        io::read_file(src / "source.properties").size()));
}

TEST(install, verification_required)
{
    fs::path dir = vt::scratch("install-verify");
    fs::path zip = make_zip(dir, vt::Layout::Api37, "a.zip");
    InstallRequest req;
    req.source = zip;
    req.store = dir / "store";
    req.profiles = &profiles();
    // No expected SHA-1 and no explicit opt-out: refused before any work.
    CHECK_THROWS_WITH(install(req), "allow_unverified");
    CHECK(!fs::exists(dir / "store"));
    CHECK_EQ(install_target(req), dir / "store" / "android-37.0_default_arm64-v8a-r6");
    req.allow_unverified = true;
    InstallResult r = install(req);
    CHECK(!r.manifest.source_verified);
    CHECK_EQ(r.manifest.source_sha1, sha1_file(zip));
    bool noted = false;
    for (const auto &n : r.manifest.notes)
        noted = noted || n.find("not verified") != std::string::npos;
    CHECK(noted);
}

TEST(install, errors_are_error)
{
    // Standard-library failures reach C++ callers as van::images::Error.
    auto is_error = [](auto &&fn) {
        try {
            fn();
        } catch (const Error &) {
            return true;
        } catch (...) {
            return false;
        }
        return false;
    };
    fs::path dir = vt::scratch("errors");
    CHECK(is_error([] { verify_file("/nonexistent/van-images/x.zip", "", 0); }));
    CHECK(is_error([] { (void)sha1_file("/nonexistent/van-images/x.zip"); }));
    CHECK(is_error([] { (void)ProfileSet::load_dir("/nonexistent/van-images"); }));
    CHECK(is_error([] { (void)Profile::load("/nonexistent/van-images/x.profile"); }));
    CHECK(is_error([] { (void)Manifest::load("/nonexistent/van-images"); }));
    CHECK(is_error([] { (void)BootInputs::load("/nonexistent/van-images/boot.json"); }));
    io::write_file_atomic(dir / "file", "x");
    CHECK(is_error([&] {
        InstallRequest req;
        req.source = make_zip(dir, vt::Layout::Api37, "a.zip");
        req.store = dir / "file" / "store";   // below a regular file
        req.allow_unverified = true;
        (void)install(req);
    }));
    CHECK(is_error([&] {
        Ext4Options o;
        o.size_bytes = 32 << 20;
        (void)make_ext4(dir / "file" / "x.img", o);
    }));
    CHECK(is_error([&] { (void)list_installed(dir / "file"); }) || list_installed(dir / "file").empty());
}

TEST(prepare, api37_bootconfig_initrd_disks)
{
    fs::path dir = vt::scratch("prepare37");
    InstallResult inst = do_install(make_zip(dir, vt::Layout::Api37, "a.zip"), dir / "store");
    PrepareSettings s;
    s.serial = "TESTSERIAL1";
    s.userdata_mib = 128;
    s.adb_pubkey = "QAAAAFAKEKEY= user@host\n";
    s.props["qemu.vsync"] = "30";
    s.props["androidboot.extra.key"] = "yes";
    s.props["logcat"] = "";   // removes
    PrepareResult r = prepare(inst.dir, dir / "vm", profiles(), s);
    CHECK_EQ(r.boot.profile, std::string("api37.0"));
    CHECK_EQ(r.boot.tier, 1);
    CHECK_EQ(r.boot.ram_mib, 4096u);
    // androidboot.* travel in bootconfig; the command line says "bootconfig".
    CHECK(has(r.boot.kernel_cmdline, "bootconfig"));
    CHECK(has(r.boot.kernel_cmdline, "8250.nr_uarts=1"));
    CHECK(r.boot.kernel_cmdline.find("androidboot.") == std::string::npos);
    CHECK_EQ(r.boot.kernel_cmdline.find("8250.nr_uarts=1"), r.boot.kernel_cmdline.rfind("8250.nr_uarts=1"));
    CHECK_EQ(r.boot.props_delivery, std::string("bootconfig"));
    auto bc = as_map(r.boot.androidboot);
    CHECK_EQ(bc.at("androidboot.hardware"), std::string("ranchu"));
    CHECK_EQ(bc.at("androidboot.boot_devices"), std::string("a003600.virtio_mmio"));
    CHECK_EQ(bc.at("androidboot.qemu"), std::string("1"));
    CHECK_EQ(bc.at("androidboot.hardware.gltransport"), std::string("pipe"));
    CHECK_EQ(bc.at("androidboot.opengles.version"), std::string("196608"));
    CHECK_EQ(bc.at("androidboot.vbmeta.size"), std::string("6784"));
    CHECK_EQ(bc.at("androidboot.vbmeta.digest"),
             std::string("3f7c1a0da110857be30997f221bcefb8f0f687866fd41cfa56f0604357d4ca84"));
    CHECK_EQ(bc.at("androidboot.veritymode"), std::string("enforcing"));
    CHECK_EQ(bc.at("androidboot.serialno"), std::string("TESTSERIAL1"));
    CHECK_EQ(bc.at("androidboot.qemu.adb.pubkey"), std::string("QAAAAFAKEKEY= user@host"));
    CHECK_EQ(bc.at("androidboot.qemu.vsync"), std::string("30"));
    CHECK_EQ(bc.at("androidboot.extra.key"), std::string("yes"));
    CHECK_EQ(bc.at("androidboot.dalvik.vm.heapsize"), std::string("576m"));
    CHECK_EQ(bc.at("androidboot.qemu.skin"), std::string("720x1280"));
    // The Wi-Fi's radio (devices.wifi, the host's access point)
    CHECK_EQ(bc.at("androidboot.qemu.virtiowifi"), std::string("1"));
    // Not in the B1 set: the host has no codecs or Vulkan; gralloc
    // defaults to ranchu.
    for (const char *k : {"androidboot.hardware.gralloc", "androidboot.hardware.vulkan",
                          "androidboot.qemu.cpuvulkan.version", "androidboot.qemu.hwcodec.avcdec",
                          "androidboot.qemu.avd_name", "androidboot.qemu.camera_hq_edge_processing"})
        CHECK(!bc.count(k));
    CHECK(!bc.count("androidboot.logcat"));
    CHECK(!bc.count("androidboot.selinux"));
    CHECK(!bc.count("androidboot.first_stage_console"));
    CHECK(!bc.count("androidboot.verifiedbootstate"));
    CHECK(!bc.count("androidboot.debug.sf.nobootanimation"));
    CHECK_EQ(r.boot.selinux, std::string("enforcing"));
    CHECK(r.boot.boot_animation);
    CHECK_EQ(r.boot.hw_timeout_multiplier, 0u);
    CHECK(r.boot.debug_props.empty());
    // The display the host reports: the default skin and density, the
    // overridden vsync.
    CHECK_EQ(r.boot.display.width, 720u);
    CHECK_EQ(r.boot.display.height, 1280u);
    CHECK_EQ(r.boot.display.density, 320u);
    CHECK_EQ(r.boot.display.vsync, 30u);

    // initrd = stock ramdisk, zero padding, overlay cpio, bootconfig.
    CHECK(r.boot.initrd.has_value());
    const BootInitrd &in = *r.boot.initrd;
    std::string initrd = io::read_file(in.path);
    std::string ramdisk = io::read_file(inst.dir / "ramdisk.img");
    CHECK_EQ(initrd.substr(0, ramdisk.size()), ramdisk);
    CHECK(in.overlay_offset >= ramdisk.size() + 4);
    CHECK_EQ(in.overlay_offset % 4, std::uint64_t(0));
    for (std::uint64_t i = ramdisk.size(); i < in.overlay_offset; i++)
        CHECK_EQ(initrd[std::size_t(i)], '\0');
    auto entries = cpio::read_newc(std::string_view(initrd).substr(std::size_t(in.overlay_offset),
                                                                   std::size_t(in.overlay_size)));
    bool found = false;
    for (const auto &e : entries)
        if (e.name == "lib/modules/modules.load") {
            found = true;
            CHECK(e.data.empty());
            CHECK_EQ(e.mode, 0100644u);
        }
    CHECK(found);
    auto parsed = bootconfig::parse(initrd);
    CHECK_EQ(parsed.offset, in.bootconfig_offset);
    CHECK_EQ(in.size, std::uint64_t(initrd.size()));
    CHECK_EQ(in.ramdisk_size, std::uint64_t(ramdisk.size()));
    CHECK_EQ(as_map(bootconfig::parse_text(parsed.text)), bc);
    CHECK_EQ(initrd.size() % 4, std::size_t(0));

    CHECK_EQ(r.boot.disks.size(), std::size_t(5));
    const char *roles[] = {"system", "cache", "userdata", "metadata", "vendor"};
    // docs/architecture.md, "Virtual hardware": disks at a003600..a003e00.
    const std::uint64_t mmio[] = {0xa003600, 0xa003800, 0xa003a00, 0xa003c00, 0xa003e00};
    for (int i = 0; i < 5; i++) {
        CHECK_EQ(r.boot.disks[i].role, std::string(roles[i]));
        CHECK_EQ(r.boot.disks[i].mmio, mmio[i]);
        CHECK(fs::is_regular_file(r.boot.disks[i].path));
    }
    CHECK(r.boot.disks[0].read_only);
    CHECK_EQ(r.boot.disks[0].path, inst.dir / "system.img");
    CHECK_EQ(r.boot.disks[4].path, inst.dir / "vendor.img");
    CHECK_EQ(fs::file_size(r.boot.disks[2].path), std::uint64_t(128) << 20);
    CHECK_EQ(fs::file_size(r.boot.disks[1].path), std::uint64_t(66) << 20);
    CHECK(io::read_file(r.boot.disks[3].path, 64 << 20) == io::read_file(inst.dir / "encryptionkey.img", 64 << 20));

    json::Value boot = json::parse(io::read_file(r.boot_json));
    CHECK_EQ(boot.at("format").as_int(), std::int64_t(2));
    CHECK_EQ(boot.at("kernel_cmdline").as_string(), r.boot.kernel_cmdline);
    CHECK_EQ(boot.at("disks").items().size(), std::size_t(5));
    // docs/architecture.md: graphics on the goldfish pipe, the rest on vsock.
    const json::Value &tr = boot.at("transport");
    CHECK_EQ(tr.get_string("graphics"), std::string("goldfish_pipe"));
    CHECK_EQ(tr.get_string("pipe_device"), std::string("goldfish_pipe_dprctd"));
    CHECK_EQ(tr.get_string("services"), std::string("vsock"));
    CHECK_EQ(tr.get_string("services_fallback"), std::string("none"));
    CHECK_EQ(tr.get_string("adb"), std::string("vsock"));
    CHECK_EQ(tr.at("graphics_services").items().size(), std::size_t(3));
    CHECK_EQ(tr.at("graphics_services").items()[0].as_string(), std::string("opengles"));
    CHECK(tr.find("pipe") == nullptr);
    CHECK_EQ(tr.at("vsock_pipe_port").as_int(), std::int64_t(5000));
    CHECK_EQ(tr.at("vsock_guest_cid").as_int(), std::int64_t(77));
    CHECK_EQ(tr.at("vsock_host_cid").as_int(), std::int64_t(2));
    CHECK_EQ(tr.at("vsock_refused_port").as_int(), std::int64_t(5001));
    CHECK_EQ(tr.at("adb_port").as_int(), std::int64_t(5555));
    // The board: every stock device of API 37, uwb console port included.
    const json::Value &dev = boot.at("devices");
    for (const char *k : {"rng", "net", "battery", "sync", "rtc", "pipe", "address_space", "vsock", "console",
                          "keyboard"})
        CHECK(dev.at(k).as_bool());
    CHECK(!dev.at("goldfish_events").as_bool());
    CHECK_EQ(dev.at("touchscreens").as_int(), std::int64_t(1));
    const auto &ports = dev.at("console_ports").items();
    CHECK_EQ(ports.size(), std::size_t(4));
    CHECK_EQ(ports[2].get_string("name"), std::string("uwb"));
    CHECK(ports[2].at("console").as_bool());
    CHECK_EQ(ports[3].get_string("name"), std::string("bluetooth"));
    CHECK(!ports[3].at("console").as_bool());
    CHECK_EQ(ports[3].at("id").as_int(), std::int64_t(3));
    // The second console with the radio HAL's "modem" (port 1: vport9p1),
    // the sound card from API 33 on and the Wi-Fi radio from 31.
    CHECK(dev.at("console2").as_bool());
    const auto &ports2 = dev.at("console2_ports").items();
    CHECK_EQ(ports2.size(), std::size_t(1));
    if (ports2.size() == 1) {
        CHECK_EQ(ports2[0].at("id").as_int(), std::int64_t(1));
        CHECK_EQ(ports2[0].get_string("name"), std::string("modem"));
        CHECK(!ports2[0].at("console").as_bool());
    }
    CHECK(dev.at("sound").as_bool());
    CHECK(dev.at("wifi").as_bool());
    CHECK_EQ(boot.at("display").at("width").as_int(), std::int64_t(720));
    CHECK_EQ(boot.at("display").at("density").as_int(), std::int64_t(320));
    CHECK(boot.at("boot_animation").as_bool());
    CHECK_EQ(boot.at("hw_timeout_multiplier").as_int(), std::int64_t(0));
    CHECK(boot.at("debug_props").members().empty());
    CHECK_EQ(boot.at("disks").items()[4].at("mmio").as_int(), std::int64_t(0xa003e00));
    CHECK_EQ(boot.at("serial").as_string(), std::string("TESTSERIAL1"));
    // The public reader returns what prepare wrote.
    BootInputs back = BootInputs::load(r.boot_json);
    CHECK_EQ(back.to_json(), r.boot.to_json());
    CHECK_EQ(back.to_json(), io::read_file(r.boot_json));
    CHECK_EQ(back.transport.vsock_pipe_port, 5000u);
    CHECK_EQ(back.disks.size(), std::size_t(5));
    CHECK_EQ(back.disks[2].role, std::string("userdata"));
    CHECK(back.initrd.has_value());
    CHECK_EQ(back.initrd->bootconfig_offset, in.bootconfig_offset);
    CHECK_EQ(back.image_dir, inst.dir);
    CHECK_EQ(back.devices.console_ports, r.boot.devices.console_ports);
    // The peripheral keys round-trip and are optional when read.
    {
        BootInputs p = back;
        p.devices.console2 = p.devices.sound = true;
        p.devices.wifi = false;
        p.devices.console2_ports = parse_console_ports("- port:modem");
        BootInputs q = BootInputs::from_json(p.to_json());
        CHECK(q.devices.console2 && q.devices.sound && !q.devices.wifi);
        CHECK_EQ(q.devices.console2_ports, p.devices.console2_ports);
        BootInputs plain = back;
        plain.devices.console2 = false;
        plain.devices.console2_ports.clear();
        plain.devices.sound = false;  // (API 37's boot.json has the sound card)
        std::string old_json = plain.to_json();
        for (const char *k : {"\"console2\": false,", "\"sound\": false,", "\"wifi\": true,",
                              "\"console2_ports\": [],"}) {
            const auto at = old_json.find(k);
            CHECK(at != std::string::npos);
            if (at != std::string::npos)
                old_json.erase(at, std::strlen(k));
        }
        BootInputs o = BootInputs::from_json(old_json);
        CHECK(!o.devices.console2 && !o.devices.sound && !o.devices.wifi && o.devices.console2_ports.empty());
    }
    CHECK_EQ(back.transport.graphics_services, r.boot.transport.graphics_services);
    std::string other = io::read_file(r.boot_json);
    other.replace(other.find("\"format\": 2"), 11, "\"format\": 1");
    CHECK_THROWS_WITH(BootInputs::from_json(other), "format 1");
    CHECK_THROWS(BootInputs::from_json("{}"));
    CHECK_EQ(boot.at("device_tree").get_string("hardware"), std::string("ranchu"));
    CHECK_EQ(boot.at("qemud_props").get_string("qemu.sf.lcd_density"), std::string("320"));
    CHECK(boot.at("qemud_props").find("qemu.timezone") == nullptr);
    CHECK_EQ(io::read_file(dir / "vm" / "cmdline.txt"), r.boot.kernel_cmdline + "\n");

    // Instance data survives a second prepare unless reset.
    io::File(r.boot.disks[2].path, io::File::Mode::ReadWrite).write_at(100 << 20, "marker", 6);
    s.userdata_mib = 256;
    PrepareResult again = prepare(inst.dir, dir / "vm", profiles(), s);
    CHECK(!again.was_created("userdata"));
    CHECK_EQ(fs::file_size(again.boot.disks[2].path), std::uint64_t(128) << 20);
    s.reset_data = true;
    PrepareResult reset = prepare(inst.dir, dir / "vm", profiles(), s);
    CHECK(reset.was_created("userdata"));
    CHECK_EQ(fs::file_size(reset.boot.disks[2].path), std::uint64_t(256) << 20);
}

TEST(prepare, api30_cmdline_props)
{
    fs::path dir = vt::scratch("prepare30");
    InstallResult inst = do_install(make_zip(dir, vt::Layout::Api30, "a.zip"), dir / "store");
    PrepareSettings s;
    s.userdata_mib = 64;
    s.ram_mib = 3000;
    s.avd_name = "Pixel_Test";
    // API 30 is unsupported: refused with its profile's note, prepared only
    // with unsupported_level (developers)
    CHECK_THROWS_WITH(prepare(inst.dir, dir / "vm", profiles(), s), "ION allocator");
    CHECK(!fs::exists(dir / "vm" / "boot.json"));
    s.unsupported_level = true;
    PrepareResult r = prepare(inst.dir, dir / "vm", profiles(), s);
    CHECK_EQ(r.boot.tier, 0);
    CHECK_EQ(r.boot.profile, std::string("api30"));
    CHECK_EQ(r.boot.ram_mib, 3000u);
    CHECK_EQ(r.boot.props_delivery, std::string("cmdline"));
    CHECK(fs::exists(dir / "vm" / "instance.json"));
    CHECK(!fs::exists(dir / "vm" / "bootconfig.txt"));
    CHECK(!has(r.boot.kernel_cmdline, "bootconfig"));
    CHECK(has(r.boot.kernel_cmdline, "androidboot.hardware=ranchu"));
    CHECK(has(r.boot.kernel_cmdline, "androidboot.boot_devices=a003600.virtio_mmio"));
    CHECK(has(r.boot.kernel_cmdline, "androidboot.vbmeta.size=6784"));
    CHECK(has(r.boot.kernel_cmdline, "qemu=1"));
    CHECK(has(r.boot.kernel_cmdline, "android.qemud=1"));
    CHECK(has(r.boot.kernel_cmdline, "qemu.gltransport=pipe"));
    CHECK(has(r.boot.kernel_cmdline, "qemu.opengles.version=196608"));
    CHECK(has(r.boot.kernel_cmdline, "qemu.avd_name=Pixel_Test"));
    CHECK(has(r.boot.kernel_cmdline, "qemu.camera_protocol_ver=1"));
    CHECK(r.boot.kernel_cmdline.find("androidboot.serialno=VAN") != std::string::npos);
    CHECK(r.boot.initrd.has_value() && r.boot.initrd->overlay_size > 0);
    CHECK_EQ(r.boot.initrd->bootconfig_size, std::uint64_t(0));
    CHECK_THROWS(bootconfig::parse(io::read_file(r.boot.initrd->path)));
    json::Value boot = json::parse(io::read_file(r.boot_json));
    // 28-30: every pipe service, adb included, on the goldfish pipe.
    CHECK_EQ(boot.at("transport").get_string("graphics"), std::string("goldfish_pipe"));
    CHECK_EQ(boot.at("transport").get_string("services"), std::string("goldfish_pipe"));
    CHECK_EQ(boot.at("transport").get_string("services_fallback"), std::string("none"));
    CHECK_EQ(boot.at("transport").get_string("pipe_device"), std::string("goldfish_pipe"));
    CHECK_EQ(boot.at("transport").get_string("adb"), std::string("qemud"));
    CHECK_EQ(boot.at("qemud_props").get_string("qemu.logcat"), std::string("start"));
    CHECK_EQ(boot.at("qemud_props").get_string("qemu.cmdline"),
             std::string("androidboot.logcat=*:I androidboot.consolepipe=qemu_pipe,pipe:logcat"));
    CHECK(!boot.at("devices").at("vsock").as_bool());
    CHECK(!boot.at("devices").at("console").as_bool());
    CHECK(boot.at("devices").at("console_ports").items().empty());
    CHECK(boot.at("devices").at("pipe").as_bool());
    CHECK(has(r.boot.kernel_cmdline, "qemu.skin=720x1280"));
    CHECK(!has(r.boot.kernel_cmdline, "binder.misc_devices=1"));
    CHECK(has(r.boot.kernel_cmdline, "mac80211_hwsim.radios=0"));
    CHECK(has(r.boot.kernel_cmdline, "goldfish_pipe_dprctd.device_name=goldfish_pipe"));
    // The same instance always gets the same serial, generated once and kept
    // in instance.json, also when the instance directory moves.
    PrepareResult r2 = prepare(inst.dir, dir / "vm", profiles(), s);
    CHECK_EQ(r2.boot.kernel_cmdline, r.boot.kernel_cmdline);
    CHECK_EQ(r.boot.serial.rfind("VAN", 0), std::size_t(0));
    CHECK_EQ(r.boot.serial.size(), std::size_t(15));
    CHECK(has(r.boot.kernel_cmdline, "androidboot.serialno=" + r.boot.serial));
    fs::rename(dir / "vm", dir / "moved");
    PrepareResult r3 = prepare(inst.dir, dir / "moved", profiles(), s);
    CHECK_EQ(r3.boot.serial, r.boot.serial);
    // Another instance gets another serial; a given serial wins.
    PrepareResult r4 = prepare(inst.dir, dir / "vm-other", profiles(), s);
    CHECK(r4.boot.serial != r.boot.serial);
    s.serial = "GIVEN1";
    CHECK_EQ(prepare(inst.dir, dir / "moved", profiles(), s).boot.serial, std::string("GIVEN1"));
    s.serial.clear();
    CHECK_EQ(prepare(inst.dir, dir / "moved", profiles(), s).boot.serial, r.boot.serial);
}

TEST(prepare, api33_pipe_device_release_and_boot_animation)
{
    // 33 opens /dev/goldfish_pipe: the kernel's pipe driver is named so on
    // the command line, as is the release suffix; its composer needs the
    // boot animation, which no_boot_animation therefore keeps (the
    // profile's "none").
    fs::path dir = vt::scratch("prepare33");
    InstallResult inst = do_install(make_zip(dir, vt::Layout::Api33, "a.zip"), dir / "store");
    CHECK_EQ(inst.manifest.tier, 1);
    PrepareSettings s;
    s.userdata_mib = 64;
    s.no_boot_animation = true;
    PrepareResult r = prepare(inst.dir, dir / "vm", profiles(), s);
    CHECK_EQ(r.boot.profile, std::string("api33"));
    CHECK(has(r.boot.kernel_cmdline, "goldfish_pipe_dprctd.device_name=goldfish_pipe"));
    // a -mainline release: libvintf skips the kernel requirements
    CHECK(has(r.boot.kernel_cmdline, "uts_release_suffix=-mainline"));
    // a oneway call to a frozen process completes as before Linux 6.7
    CHECK(has(r.boot.kernel_cmdline, "binder.pending_frozen=0"));
    CHECK(r.boot.boot_animation);
    CHECK(!as_map(r.boot.androidboot).count("androidboot.debug.sf.nobootanimation"));
    json::Value boot = json::parse(io::read_file(r.boot_json));
    CHECK(boot.at("boot_animation").as_bool());
    CHECK_EQ(boot.at("transport").get_string("pipe_device"), std::string("goldfish_pipe"));
    // 37 opens the driver's own name: no parameter, and the option applies
    fs::path dir37 = vt::scratch("prepare33-37");
    InstallResult i37 = do_install(make_zip(dir37, vt::Layout::Api37, "a.zip"), dir37 / "store");
    PrepareResult r37 = prepare(i37.dir, dir37 / "vm", profiles(), s);
    CHECK(r37.boot.kernel_cmdline.find("goldfish_pipe_dprctd.device_name") == std::string::npos);
    CHECK(r37.boot.kernel_cmdline.find("uts_release_suffix") == std::string::npos);
    CHECK(r37.boot.kernel_cmdline.find("binder.pending_frozen") == std::string::npos);
    CHECK(!r37.boot.boot_animation);
    CHECK_EQ(as_map(r37.boot.androidboot).at("androidboot.debug.sf.nobootanimation"), std::string("1"));
}

TEST(prepare, host_codecs_option)
{
    // 37.0: the c2.goldfish H.264 and HEVC decoders on the host's, never
    // VP8/VP9; a later prepare without the option drops them; a profile
    // without options.host_codecs gets nothing
    fs::path dir = vt::scratch("prepare-host-codecs");
    InstallResult inst = do_install(make_zip(dir, vt::Layout::Api37, "a.zip"), dir / "store");
    PrepareSettings s;
    s.userdata_mib = 64;
    s.host_codecs = true;
    auto bc = as_map(prepare(inst.dir, dir / "vm", profiles(), s).boot.androidboot);
    CHECK_EQ(bc.at("androidboot.qemu.hwcodec.avcdec"), std::string("2"));
    CHECK_EQ(bc.at("androidboot.qemu.hwcodec.hevcdec"), std::string("2"));
    CHECK(!bc.count("androidboot.qemu.hwcodec.vpxdec"));
    s.host_codecs = false;
    bc = as_map(prepare(inst.dir, dir / "vm", profiles(), s).boot.androidboot);
    CHECK(!bc.count("androidboot.qemu.hwcodec.avcdec"));
    CHECK(!bc.count("androidboot.qemu.hwcodec.hevcdec"));
    InstallResult old = do_install(make_zip(dir, vt::Layout::Api33, "b.zip"), dir / "store33");
    s.host_codecs = true;
    bc = as_map(prepare(old.dir, dir / "vm33", profiles(), s).boot.androidboot);
    for (const auto &[k, v] : bc)
        CHECK(k.rfind("androidboot.qemu.hwcodec.", 0) != 0);
}

TEST(prepare, vulkan_option)
{
    // 37.0: the guest's Vulkan driver, ANGLE as the system's GLES with its
    // MSAA render-to-texture emulation off; a later prepare without the
    // option drops them; a profile without options.vulkan gets nothing
    fs::path dir = vt::scratch("prepare-vulkan");
    InstallResult inst = do_install(make_zip(dir, vt::Layout::Api37, "a.zip"), dir / "store");
    PrepareSettings s;
    s.userdata_mib = 64;
    s.vulkan = true;
    auto bc = as_map(prepare(inst.dir, dir / "vm", profiles(), s).boot.androidboot);
    CHECK_EQ(bc.at("androidboot.hardware.vulkan"), std::string("ranchu"));
    CHECK_EQ(bc.at("androidboot.hardwareegl"), std::string("angle"));
    CHECK_EQ(bc.at("androidboot.hardware.angle_feature_overrides_disabled"),
             std::string("enableMultisampledRenderToTexture"));
    CHECK_EQ(bc.at("androidboot.opengles.version"), std::string("196608"));
    s.vulkan = false;
    bc = as_map(prepare(inst.dir, dir / "vm", profiles(), s).boot.androidboot);
    CHECK(!bc.count("androidboot.hardware.vulkan"));
    CHECK(!bc.count("androidboot.hardwareegl"));
    CHECK(!bc.count("androidboot.hardware.angle_feature_overrides_disabled"));
    InstallResult old = do_install(make_zip(dir, vt::Layout::Api33, "b.zip"), dir / "store33");
    s.vulkan = true;
    bc = as_map(prepare(old.dir, dir / "vm33", profiles(), s).boot.androidboot);
    CHECK(!bc.count("androidboot.hardware.vulkan"));
    CHECK(!bc.count("androidboot.hardwareegl"));
}

TEST(prepare, api37_b1_options)
{
    // The B1 launch: no boot animation, permissive SELinux, the debug ramdisk
    // with ro.hw_timeout_multiplier.
    fs::path dir = vt::scratch("prepare37-b1");
    InstallResult inst = do_install(make_zip(dir, vt::Layout::Api37, "a.zip"), dir / "store");
    PrepareSettings s;
    s.serial = "B1SERIAL";
    s.userdata_mib = 64;
    s.no_boot_animation = true;
    s.selinux = "permissive";
    s.hw_timeout_multiplier = 20;
    s.debug_props["persist.example"] = "x y";
    PrepareResult r = prepare(inst.dir, dir / "vm", profiles(), s);
    CHECK_EQ(r.boot.kernel_cmdline, std::string("cgroup_disable=pressure 8250.nr_uarts=1 loop.max_part=7 "
                                                "printk.devkmsg=on mac80211_hwsim.radios=0 bootconfig"));
    // research R1 section 6: the exact bootconfig, with the Wi-Fi.
    const std::map<std::string, std::string> want = {
        {"androidboot.boot_devices", "a003600.virtio_mmio"},
        {"androidboot.dalvik.vm.heapsize", "576m"},
        {"androidboot.debug.hwui.renderer", "skiagl"},
        {"androidboot.debug.sf.nobootanimation", "1"},
        {"androidboot.hardware", "ranchu"},
        {"androidboot.hardware.gltransport", "pipe"},
        {"androidboot.logcat", "*:I"},
        {"androidboot.opengles.version", "196608"},
        {"androidboot.qemu", "1"},
        {"androidboot.qemu.camera_protocol_ver", "1"},
        {"androidboot.qemu.gltransport.drawFlushInterval", "800"},
        {"androidboot.qemu.gltransport.name", "pipe"},
        {"androidboot.qemu.settings.system.screen_off_timeout", "2147483647"},
        {"androidboot.qemu.skin", "720x1280"},
        {"androidboot.qemu.virtiowifi", "1"},
        {"androidboot.qemu.vsync", "60"},
        {"androidboot.selinux", "permissive"},
        {"androidboot.serialno", "B1SERIAL"},
        {"androidboot.vbmeta.digest", "3f7c1a0da110857be30997f221bcefb8f0f687866fd41cfa56f0604357d4ca84"},
        {"androidboot.vbmeta.hash_alg", "sha256"},
        {"androidboot.vbmeta.size", "6784"},
        {"androidboot.verifiedbootstate", "orange"},
        {"androidboot.veritymode", "enforcing"},
    };
    CHECK_EQ(as_map(r.boot.androidboot), want);
    CHECK_EQ(r.boot.selinux, std::string("permissive"));
    CHECK(!r.boot.boot_animation);
    CHECK_EQ(r.boot.hw_timeout_multiplier, 20u);
    CHECK_EQ(as_map(r.boot.debug_props),
             (std::map<std::string, std::string>{{"persist.example", "x y"}, {"ro.hw_timeout_multiplier", "20"}}));
    // The overlay: modules.load, /force_debuggable and /adb_debug.prop.
    std::string initrd = io::read_file(r.boot.initrd->path);
    auto entries = cpio::read_newc(std::string_view(initrd).substr(std::size_t(r.boot.initrd->overlay_offset),
                                                                   std::size_t(r.boot.initrd->overlay_size)));
    std::map<std::string, std::string> files;
    for (const auto &e : entries)
        if ((e.mode & 0170000) == 0100000)
            files[e.name] = e.data;
    CHECK_EQ(files, (std::map<std::string, std::string>{
                        {"adb_debug.prop", "persist.example=x y\nro.hw_timeout_multiplier=20\n"},
                        {"force_debuggable", ""},
                        {"lib/modules/modules.load", ""}}));
    auto parsed = bootconfig::parse(initrd);
    CHECK_EQ(as_map(bootconfig::parse_text(parsed.text)), want);
    BootInputs back = BootInputs::load(r.boot_json);
    CHECK_EQ(back.to_json(), r.boot.to_json());
    CHECK_EQ(back.hw_timeout_multiplier, 20u);
    CHECK(!back.boot_animation);

    // A later launch without the options drops them again.
    PrepareSettings plain;
    plain.serial = "B1SERIAL";
    PrepareResult r2 = prepare(inst.dir, dir / "vm", profiles(), plain);
    auto bc2 = as_map(r2.boot.androidboot);
    CHECK(!bc2.count("androidboot.verifiedbootstate"));
    CHECK(!bc2.count("androidboot.selinux"));
    CHECK(!bc2.count("androidboot.debug.sf.nobootanimation"));
    std::string initrd2 = io::read_file(r2.boot.initrd->path);
    auto entries2 = cpio::read_newc(std::string_view(initrd2).substr(std::size_t(r2.boot.initrd->overlay_offset),
                                                                     std::size_t(r2.boot.initrd->overlay_size)));
    for (const auto &e : entries2)
        CHECK(e.name != "force_debuggable" && e.name != "adb_debug.prop");

    // Skin and density are per launch; a 1080x2340 stock-sized display.
    plain.skin = "1080x2340";
    plain.lcd_density = 440;
    PrepareResult r3 = prepare(inst.dir, dir / "vm", profiles(), plain);
    CHECK_EQ(as_map(r3.boot.androidboot).at("androidboot.qemu.skin"), std::string("1080x2340"));
    CHECK_EQ(r3.boot.display.width, 1080u);
    CHECK_EQ(r3.boot.display.height, 2340u);
    CHECK_EQ(r3.boot.display.density, 440u);
    CHECK_EQ(as_map(r3.boot.qemud_props).at("qemu.sf.lcd_density"), std::string("440"));
}

TEST(prepare, api29_binder_devices_and_options)
{
    fs::path dir = vt::scratch("prepare29");
    InstallResult inst = do_install(make_zip(dir, vt::Layout::Api29, "a.zip"), dir / "store");
    PrepareSettings s;
    s.userdata_mib = 64;
    s.unsupported_level = true;
    PrepareResult plain = prepare(inst.dir, dir / "vm", profiles(), s);
    CHECK_EQ(plain.boot.profile, std::string("api29"));
    CHECK(has(plain.boot.kernel_cmdline, "binder.misc_devices=1"));
    CHECK(has(plain.boot.kernel_cmdline, "androidboot.selinux=permissive"));
    CHECK_EQ(plain.boot.selinux, std::string("permissive"));
    CHECK_EQ(plain.boot.initrd->overlay_size, std::uint64_t(0));
    CHECK_EQ(plain.boot.transport.binder, std::string("devices"));
    CHECK(plain.boot.devices.address_space);
    CHECK(!plain.boot.devices.vsock);
    // First-stage init of 29-31 needs /userdebug_plat_sepolicy.cil as well:
    // no debug ramdisk there.
    s.hw_timeout_multiplier = 10;
    CHECK_THROWS_WITH(prepare(inst.dir, dir / "vm", profiles(), s), "no debug ramdisk");
    s.hw_timeout_multiplier = 0;
    s.no_boot_animation = true;
    s.selinux = "enforcing";
    PrepareResult r = prepare(inst.dir, dir / "vm", profiles(), s);
    CHECK(!has(r.boot.kernel_cmdline, "androidboot.selinux=permissive"));
    CHECK_EQ(r.boot.selinux, std::string("enforcing"));
    CHECK_EQ(as_map(r.boot.qemud_props).at("qemu.android.bootanim"), std::string("0"));
    CHECK(!r.boot.boot_animation);

    // A profile with a debug ramdisk but no modules overlay (a gzip
    // ramdisk): the overlay holds only the debug ramdisk files.
    fs::path pdir = dir / "profiles";
    fs::create_directories(pdir);
    for (const auto &e : fs::directory_iterator(vt::profiles_dir()))
        fs::copy_file(e.path(), pdir / e.path().filename());
    std::string text = io::read_file(pdir / "api29.profile");
    text.replace(text.find("debug_ramdisk = none"), 20, "debug_ramdisk = force_debuggable");
    io::write_file_atomic(pdir / "api29.profile", text);
    ProfileSet custom = ProfileSet::load_dir(pdir);
    s.hw_timeout_multiplier = 10;
    PrepareResult d = prepare(inst.dir, dir / "vm", custom, s);
    CHECK(has(d.boot.kernel_cmdline, "androidboot.verifiedbootstate=orange"));
    const BootInitrd &in = *d.boot.initrd;
    std::string initrd = io::read_file(in.path);
    CHECK(in.overlay_size > 0);
    CHECK_EQ(in.overlay_offset % 4, std::uint64_t(0));
    CHECK(in.overlay_offset >= in.ramdisk_size + 4);
    CHECK_EQ(in.overlay_offset + in.overlay_size, in.size);
    auto entries = cpio::read_newc(std::string_view(initrd).substr(std::size_t(in.overlay_offset)));
    std::map<std::string, std::string> files;
    for (const auto &e : entries)
        files[e.name] = e.data;
    CHECK_EQ(files, (std::map<std::string, std::string>{{"adb_debug.prop", "ro.hw_timeout_multiplier=10\n"},
                                                        {"force_debuggable", ""}}));
}

TEST(prepare, classifies_with_the_current_profiles)
{
    // Installed without profiles (or before its profile existed): the
    // manifest says unsupported, prepare decides with the profiles it gets.
    fs::path dir = vt::scratch("prepare-reclassify");
    fs::path zip = make_zip(dir, vt::Layout::Api37, "a.zip");
    InstallRequest req;
    req.source = zip;
    req.store = dir / "store";
    req.expected_sha1 = sha1_file(zip);
    InstallResult inst = install(req);
    CHECK_EQ(inst.manifest.tier, 0);
    CHECK_EQ(inst.manifest.profile, std::string());
    CHECK(inst.manifest.support_reason.find("no profiles") != std::string::npos);
    CHECK_EQ(classify(inst.manifest, &profiles()).tier, 1);
    PrepareSettings s;
    s.userdata_mib = 64;
    PrepareResult r = prepare(inst.dir, dir / "vm", profiles(), s);
    CHECK_EQ(r.boot.profile, std::string("api37.0"));
    CHECK_EQ(r.boot.tier, 1);
    // A profile directory without the image's API: refused with the reason.
    fs::path only30 = dir / "profiles30";
    fs::create_directories(only30);
    for (const char *f : {"api30.profile", "era-cmdline.inc", "common.inc"})
        fs::copy_file(vt::profiles_dir() / f, only30 / f);
    ProfileSet ps30 = ProfileSet::load_dir(only30);
    CHECK_THROWS_WITH(prepare(inst.dir, dir / "vm2", ps30, s), "no profile for API 37.0");
}

TEST(prepare, api28_without_initrd)
{
    fs::path dir = vt::scratch("prepare28");
    InstallResult inst = do_install(make_zip(dir, vt::Layout::Api28, "a.zip"), dir / "store");
    PrepareSettings s;
    s.userdata_mib = 64;
    s.unsupported_level = true;
    PrepareResult r = prepare(inst.dir, dir / "vm", profiles(), s);
    CHECK(!r.boot.initrd.has_value());
    CHECK(has(r.boot.kernel_cmdline, "root=/dev/vda1"));
    CHECK(has(r.boot.kernel_cmdline, "init=/init"));
    CHECK(has(r.boot.kernel_cmdline, "androidboot.selinux=permissive"));
    CHECK(r.boot.kernel_cmdline.find("vbmeta") == std::string::npos);
    CHECK(r.boot.kernel_cmdline.find("boot_devices") == std::string::npos);
    json::Value boot = json::parse(io::read_file(r.boot_json));
    CHECK(boot.at("initrd").is_null());
    CHECK_EQ(boot.at("device_tree").at("fstab").get_string("vendor.dev"),
             std::string("/dev/block/platform/a003e00.virtio_mmio/by-name/vendor"));
    CHECK_EQ(boot.at("transport").get_string("binder"), std::string("devices"));
    CHECK(has(r.boot.kernel_cmdline, "binder.misc_devices=1"));
    // The stock 28 board: goldfish_events input, no address space device.
    CHECK(boot.at("devices").at("goldfish_events").as_bool());
    CHECK(!boot.at("devices").at("address_space").as_bool());
    CHECK_EQ(boot.at("devices").at("touchscreens").as_int(), std::int64_t(0));
    CHECK(!boot.at("devices").at("keyboard").as_bool());
    // The raw 1 MiB key disk is copied as is.
    CHECK_EQ(fs::file_size(r.boot.disks[3].path), std::uint64_t(1) << 20);
    // No initrd, no debug ramdisk.
    s.hw_timeout_multiplier = 5;
    CHECK_THROWS_WITH(prepare(inst.dir, dir / "vm", profiles(), s), "no debug ramdisk");
    s.hw_timeout_multiplier = 0;
    s.no_boot_animation = true;
    CHECK_EQ(as_map(prepare(inst.dir, dir / "vm", profiles(), s).boot.qemud_props).at("qemu.android.bootanim"),
             std::string("0"));
}

TEST(prepare, refusals)
{
    fs::path dir = vt::scratch("prepare-bad");
    InstallResult k16 = do_install(make_zip(dir, vt::Layout::Api37Ps16k, "a.zip"), dir / "store");
    CHECK_THROWS_WITH(prepare(k16.dir, dir / "vm", profiles(), {}), "not supported");
    InstallResult old = do_install(make_zip(dir, vt::Layout::Api24, "b.zip"), dir / "store");
    CHECK_THROWS_WITH(prepare(old.dir, dir / "vm2", profiles(), {}), "below 28");
    InstallResult ok = do_install(make_zip(dir, vt::Layout::Api37, "c.zip"), dir / "store");
    PrepareSettings s;
    s.userdata_mib = 64;
    s.props["huge"] = std::string(40000, 'x');
    CHECK_THROWS_WITH(prepare(ok.dir, dir / "vm3", profiles(), s), "bootconfig");
    s.props.clear();
    s.ram_mib = 512;
    CHECK_THROWS_WITH(prepare(ok.dir, dir / "vm4", profiles(), s), "RAM");
    s.ram_mib = 0;
    s.serial = "bad serial";
    CHECK_THROWS_WITH(prepare(ok.dir, dir / "vm5", profiles(), s), "serial");
    s.serial.clear();
    CHECK_THROWS_WITH(prepare(ok.dir, dir / "vm6", profiles(), s,
                              [](std::string_view st, std::uint64_t, std::uint64_t) { return st != "userdata"; }),
                      "cancelled");
    CHECK(!fs::exists(dir / "vm6" / "userdata.img"));
    CHECK(!fs::exists(dir / "vm6" / "userdata.img.tmp"));
    InstallResult c30 = do_install(make_zip(dir, vt::Layout::Api30, "d.zip"), dir / "store");
    s.props["huge"] = std::string(5000, 'x');
    s.unsupported_level = true;
    CHECK_THROWS_WITH(prepare(c30.dir, dir / "vm7", profiles(), s), "command line");
    s.unsupported_level = false;
    s.props.clear();
    // Launch options are checked before any disk is made.
    PrepareSettings bad;
    bad.userdata_mib = 64;
    bad.skin = "720";
    CHECK_THROWS_WITH(prepare(ok.dir, dir / "vm8", profiles(), bad), "WxH");
    bad.skin = "0x1280";
    CHECK_THROWS_WITH(prepare(ok.dir, dir / "vm8", profiles(), bad), "WxH");
    bad.skin.clear();
    bad.lcd_density = 5;
    CHECK_THROWS_WITH(prepare(ok.dir, dir / "vm8", profiles(), bad), "density");
    bad.lcd_density = 0;
    bad.selinux = "disabled";
    CHECK_THROWS_WITH(prepare(ok.dir, dir / "vm8", profiles(), bad), "SELinux");
    bad.selinux.clear();
    bad.debug_props["bad name"] = "1";
    CHECK_THROWS_WITH(prepare(ok.dir, dir / "vm8", profiles(), bad), "debug property");
    bad.debug_props.clear();
    bad.debug_props["ro.x"] = "a\nb";
    CHECK_THROWS_WITH(prepare(ok.dir, dir / "vm8", profiles(), bad), "debug property");
    bad.debug_props.clear();
    bad.hw_timeout_multiplier = 5000;
    CHECK_THROWS_WITH(prepare(ok.dir, dir / "vm8", profiles(), bad), "hw_timeout_multiplier");
    CHECK(!fs::exists(dir / "vm8" / "userdata.img"));
}

TEST(store, list_remove_clean_licenses)
{
    fs::path dir = vt::scratch("store");
    fs::path store = dir / "store";
    CHECK(list_installed(store).empty());   // no store yet
    InstallResult a = do_install(make_zip(dir, vt::Layout::Api30, "a.zip"), store);
    InstallResult b = do_install(make_zip(dir, vt::Layout::Api37, "b.zip"), store);
    // A staging directory left by a killed install, a stray file and a
    // directory with a broken manifest.
    fs::create_directories(store / ".partial-android-36_default_arm64-v8a-r1" / "x");
    io::write_file_atomic(store / "stray.txt", "x");
    fs::create_directories(store / "broken");
    io::write_file_atomic(store / "broken" / kManifestName, "{not json");
    std::vector<std::string> problems;
    auto images = list_installed(store, &problems);
    CHECK_EQ(images.size(), std::size_t(2));
    CHECK_EQ(images[0].dir, b.dir);   // newest API first
    CHECK_EQ(images[1].dir, a.dir);
    CHECK(images[0].manifest.source_verified);
    CHECK_EQ(problems.size(), std::size_t(1));
    CHECK(problems[0].find("broken") != std::string::npos);

    CHECK_EQ(clean_partials(store), std::size_t(1));
    CHECK(!fs::exists(store / ".partial-android-36_default_arm64-v8a-r1"));
    CHECK_EQ(clean_partials(store), std::size_t(0));

    CHECK_THROWS_WITH(remove_installed(store, dir), "not an image directory");
    CHECK_THROWS_WITH(remove_installed(store, store / "stray.txt"), "not an installed image");
    remove_installed(store, a.dir);
    CHECK(!fs::exists(a.dir));
    CHECK_EQ(list_installed(store).size(), std::size_t(1));

    std::string sha = sha1_hex("licence text v1");
    CHECK(!license_accepted(store, "android-sdk-license", sha));
    record_license(store, "android-sdk-license", sha);
    CHECK(license_accepted(store, "android-sdk-license", sha));
    CHECK(!license_accepted(store, "android-sdk-license", sha1_hex("licence text v2")));
    CHECK(!license_accepted(store, "android-sdk-preview-license", sha));
    auto acc = license_acceptance(store, "android-sdk-license");
    CHECK(acc.has_value());
    CHECK_EQ(acc->text_sha1, sha);
    CHECK(acc->accepted_at > 0);
    record_license(store, "android-sdk-license", sha1_hex("licence text v2"));
    CHECK(!license_accepted(store, "android-sdk-license", sha));
    CHECK_THROWS(record_license(store, "x", "not a sha"));
    CHECK_THROWS(record_license(store, "", sha));
}

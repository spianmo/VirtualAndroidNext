// SPDX-License-Identifier: GPL-2.0-or-later
//
// The C API as Swift uses it.
#include <cstring>

#include "check.hpp"
#include "fileio.hpp"
#include "testutil.hpp"
#include "van/images.h"
#include "van/images/prepare.hpp"
#include "van/images/snapshot.hpp"

namespace fs = std::filesystem;

namespace {

std::string fixture(const std::string &rel)
{
    return van::images::io::read_file(vt::fixtures() / "repository" / rel);
}

} // namespace

TEST(capi, catalog)
{
    CHECK_EQ(van_img_api_version(), VAN_IMG_API_VERSION);
    CHECK_EQ(std::string(van_img_android_release_name(37)), std::string("17"));
    CHECK_EQ(std::string(van_img_android_release_name(32)), std::string("12L"));
    CHECK_EQ(std::string(van_img_android_release_name(-1)), std::string());
    CHECK_EQ(std::string(van_img_site_list_name(0)), std::string("addons_list-7.xml"));
    CHECK(van_img_site_list_name(100) == nullptr);
    char hex[41];
    van_img_sha1_hex("abc", 3, hex);
    CHECK_EQ(std::string(hex), std::string("a9993e364706816aba3e25717850c26c9cd0d89d"));

    van_img_error err;
    van_img_profiles *pr = van_img_profiles_load(vt::profiles_dir().c_str(), &err);
    CHECK(pr != nullptr);
    van_img_catalog *cat = van_img_catalog_new();
    std::string base = van_img_default_base_url();
    std::string list = fixture("addons_list-7.xml");
    CHECK_EQ(van_img_catalog_add_site_list(cat, (base + "addons_list-7.xml").c_str(), list.data(), list.size(), &err),
             VAN_IMG_OK);
    CHECK_EQ(van_img_catalog_site_count(cat), std::size_t(3));
    for (std::size_t i = 0; i < van_img_catalog_site_count(cat); i++) {
        std::string url = van_img_catalog_site_url(cat, i);
        std::string xml = fixture(url.substr(base.size()));
        CHECK_EQ(van_img_catalog_add_index(cat, url.c_str(), xml.data(), xml.size(), &err), VAN_IMG_OK);
    }
    CHECK_EQ(van_img_catalog_add_index(cat, "x", "<bad", 4, &err), VAN_IMG_ERR_FAILED);
    CHECK(std::strlen(err.message) > 0);
    van_img_catalog_set_profiles(cat, pr);
    van_img_catalog_substitute_base(cat, "https://mirrors.example.org/AndroidSDK/");

    CHECK_EQ(van_img_catalog_skipped_count(cat), std::size_t(0));
    CHECK(van_img_catalog_skipped(cat, 0) == nullptr);

    van_img_package_info info;
    CHECK(van_img_catalog_default(cat, &info));
    CHECK_EQ(std::string(info.path), std::string("system-images;android-37.0;default;arm64-v8a"));
    CHECK_EQ(std::string(info.android), std::string("17"));
    CHECK_EQ(info.revision, 6);
    CHECK_EQ(info.tier, 1);
    CHECK_EQ(info.page_size, 4096u);
    CHECK(!info.license_warning);
    CHECK_EQ(std::string(info.url).rfind("https://mirrors.example.org/AndroidSDK/sys-img/android/", 0), std::size_t(0));
    CHECK_EQ(std::string(info.profile_id), std::string("api37.0"));
    const char *text = van_img_catalog_license_text(cat, info.license_id);
    CHECK(text != nullptr);
    CHECK(std::string(text).find("Synthetic SDK licence") != std::string::npos);

    // The default's strings survive selections, and asking again returns the
    // same storage (one copy per package).
    van_img_package_info def;
    CHECK(van_img_catalog_default(cat, &def));
    const std::string def_url = def.url, def_reason = def.support_reason;
    CHECK(def.url == info.url);
    van_img_filter f;
    van_img_filter_init(&f);
    f.supported_only = true;
    std::size_t n = van_img_catalog_select(cat, &f);
    // the 4 KiB phone images of 33-37 (28-32 are unsupported levels)
    CHECK(n >= 8);
    CHECK(van_img_catalog_select(cat, nullptr) > 0);
    n = van_img_catalog_select(cat, &f);
    CHECK_EQ(std::string(def.url), def_url);
    CHECK_EQ(std::string(def.support_reason), def_reason);
    const char *first_url = nullptr;
    for (int round = 0; round < 3; round++)
        for (std::size_t i = 0; i < n; i++) {
            CHECK(van_img_catalog_result(cat, i, &info));
            CHECK(info.tier > 0);
            CHECK(info.api_major >= 33);
            CHECK(!info.preview);
            if (i == 0 && round == 0)
                first_url = info.url;
            if (i == 0)
                CHECK(info.url == first_url);
        }
    van_img_package_info found;
    CHECK(van_img_catalog_find(cat, def.path, 0, &found));
    CHECK(found.url == def.url);
    CHECK(!van_img_catalog_result(cat, n, &info));
    f.supported_only = false;
    f.page_size = 0;
    f.include_previews = true;
    f.api = "37";
    f.tag = "google_apis";
    n = van_img_catalog_select(cat, &f);
    bool saw16k = false;
    for (std::size_t i = 0; i < n; i++) {
        CHECK(van_img_catalog_result(cat, i, &info));
        CHECK_EQ(info.api_major, 37);
        if (info.page_size == 16384) {
            saw16k = true;
            CHECK_EQ(info.tier, 0);
            CHECK(info.license_warning);
        }
    }
    CHECK(saw16k);
    char warn[16];
    std::size_t wl = van_img_license_warning("android-sdk-arm-dbt-license", warn, sizeof warn);
    CHECK(wl > sizeof warn);
    CHECK_EQ(std::strlen(warn), sizeof warn - 1);
    CHECK_EQ(van_img_license_warning("android-sdk-license", warn, sizeof warn), std::size_t(0));
    CHECK(van_img_catalog_find(cat, "system-images;android-24;google_apis;arm64-v8a", 27, &info));
    CHECK_EQ(info.revision, 27);
    CHECK(!van_img_catalog_find(cat, "system-images;nope", 0, &info));
    // the profiles' defaults, through includes (common.inc: userdata_mib)
    std::int64_t v = 0;
    CHECK(van_img_profile_default(pr, "api37.0", "ram_mib", &v));
    CHECK_EQ(v, std::int64_t(4096));
    CHECK(van_img_profile_default(pr, "api37.0", "userdata_mib", &v));
    CHECK_EQ(v, std::int64_t(6144));
    CHECK(van_img_profile_default(pr, "api28", "ram_mib", &v));
    CHECK(v > 0);
    CHECK(!van_img_profile_default(pr, "api37.0", "no_such_key", &v));
    CHECK(!van_img_profile_default(pr, "no-such-profile", "ram_mib", &v));
    CHECK(!van_img_profile_default(pr, "api37.0", "logcat", &v));   // not an integer
    CHECK(!van_img_profile_default(nullptr, "api37.0", "ram_mib", &v));
    // the launch options a profile has: host_codecs and vulkan on 37.0 only
    CHECK(van_img_profile_has_option(pr, "api37.0", "host_codecs"));
    CHECK(van_img_profile_has_option(pr, "api37.0", "vulkan"));
    CHECK(!van_img_profile_has_option(pr, "api36", "vulkan"));
    CHECK(van_img_profile_has_option(pr, "api37.0", "no_boot_animation"));
    CHECK(!van_img_profile_has_option(pr, "api36", "host_codecs"));
    CHECK(!van_img_profile_has_option(pr, "api37.0", "no_such_option"));
    CHECK(!van_img_profile_has_option(pr, "no-such-profile", "host_codecs"));
    CHECK(!van_img_profile_has_option(nullptr, "api37.0", "host_codecs"));
    van_img_catalog_free(cat);
    van_img_profiles_free(pr);
}

namespace {

struct Counter {
    int calls = 0;
    int cancel_after = -1;
};

bool on_progress(void *ctx, const char *, uint64_t, uint64_t)
{
    auto *c = static_cast<Counter *>(ctx);
    c->calls++;
    return c->cancel_after < 0 || c->calls <= c->cancel_after;
}

} // namespace

TEST(capi, install_prepare_mkext4)
{
    fs::path dir = vt::scratch("capi");
    fs::path zip = dir / "img.zip";
    vt::write_zip(zip, vt::stock_image(vt::Layout::Api37));
    van_img_error err;
    van_img_profiles *pr = van_img_profiles_load(vt::profiles_dir().c_str(), &err);
    CHECK(pr != nullptr);

    char sha[41];
    std::string bytes = van::images::io::read_file(zip);
    van_img_sha1_hex(bytes.data(), bytes.size(), sha);
    CHECK_EQ(van_img_verify_file(zip.c_str(), sha, bytes.size(), nullptr, nullptr, &err), VAN_IMG_OK);
    CHECK_EQ(van_img_verify_file(zip.c_str(), "0000000000000000000000000000000000000000", 0, nullptr, nullptr, &err),
             VAN_IMG_ERR_FAILED);

    van_img_install_args ia;
    std::memset(&ia, 0, sizeof ia);
    ia.source = zip.c_str();
    std::string store = (dir / "store").string();
    ia.store_dir = store.c_str();
    ia.profiles = pr;
    char out[1024];
    // Nothing to verify against: refused unless asked for.
    CHECK_EQ(van_img_install(&ia, nullptr, nullptr, out, sizeof out, &err), VAN_IMG_ERR_FAILED);
    CHECK(std::string(err.message).find("allow_unverified") != std::string::npos);
    ia.expected_sha1 = sha;
    // Too small for the result: refused before any work.
    char tiny[4];
    CHECK_EQ(van_img_install(&ia, nullptr, nullptr, tiny, sizeof tiny, &err), VAN_IMG_ERR_SPACE);
    CHECK(!fs::exists(dir / "store" / "android-37.0_default_arm64-v8a-r6"));
    Counter cancel;
    cancel.cancel_after = 3;
    CHECK_EQ(van_img_install(&ia, on_progress, &cancel, out, sizeof out, &err), VAN_IMG_ERR_CANCELLED);
    CHECK_EQ(err.code, VAN_IMG_ERR_CANCELLED);
    Counter count;
    CHECK_EQ(van_img_install(&ia, on_progress, &count, out, sizeof out, &err), VAN_IMG_OK);
    CHECK(count.calls > 0);
    CHECK(fs::is_regular_file(fs::path(out) / "manifest.json"));
    ia.replace = true;
    CHECK_EQ(van_img_install(&ia, nullptr, nullptr, tiny, sizeof tiny, &err), VAN_IMG_ERR_SPACE);
    CHECK(fs::is_regular_file(fs::path(out) / "manifest.json"));

    van_img_prepare_args pa;
    std::memset(&pa, 0, sizeof pa);
    pa.installed_dir = out;
    std::string vm = (dir / "vm").string();
    pa.out_dir = vm.c_str();
    pa.profiles = pr;
    pa.userdata_mib = 64;
    pa.serial = "CAPI1";
    const char *keys[] = {"qemu.vsync"};
    const char *values[] = {"30"};
    pa.prop_keys = keys;
    pa.prop_values = values;
    pa.prop_count = 1;
    char boot[1024];
    CHECK_EQ(van_img_prepare(&pa, nullptr, nullptr, tiny, sizeof tiny, &err), VAN_IMG_ERR_SPACE);
    CHECK(!fs::exists(dir / "vm"));
    CHECK_EQ(van_img_prepare(&pa, nullptr, nullptr, boot, sizeof boot, &err), VAN_IMG_OK);
    CHECK_EQ(fs::path(boot), dir / "vm" / "boot.json");
    std::string json = van::images::io::read_file(boot);
    CHECK(json.find("\"androidboot.qemu.vsync\": \"30\"") != std::string::npos);
    CHECK(json.find("\"androidboot.serialno\": \"CAPI1\"") != std::string::npos);
    CHECK(json.find("\"androidboot.verifiedbootstate\"") == std::string::npos);
    // Launch options.
    pa.selinux = "permissive";
    pa.no_boot_animation = true;
    pa.hw_timeout_multiplier = 20;
    const char *dkeys[] = {"persist.capi"};
    const char *dvalues[] = {"1"};
    pa.debug_prop_keys = dkeys;
    pa.debug_prop_values = dvalues;
    pa.debug_prop_count = 1;
    CHECK_EQ(van_img_prepare(&pa, nullptr, nullptr, boot, sizeof boot, &err), VAN_IMG_OK);
    van::images::BootInputs bi = van::images::BootInputs::load(boot);
    CHECK_EQ(bi.selinux, std::string("permissive"));
    CHECK(!bi.boot_animation);
    CHECK_EQ(bi.hw_timeout_multiplier, 20u);
    auto boot_prop = [&](const char *key) {
        for (const auto &[k, v] : bi.androidboot)
            if (k == key)
                return v;
        return std::string("<absent>");
    };
    CHECK_EQ(boot_prop("androidboot.qemu.hwcodec.avcdec"), std::string("<absent>"));
    pa.host_codecs = true;  // the profile's options.host_codecs
    CHECK_EQ(van_img_prepare(&pa, nullptr, nullptr, boot, sizeof boot, &err), VAN_IMG_OK);
    bi = van::images::BootInputs::load(boot);
    CHECK_EQ(boot_prop("androidboot.qemu.hwcodec.avcdec"), std::string("2"));
    CHECK_EQ(boot_prop("androidboot.qemu.hwcodec.hevcdec"), std::string("2"));
    CHECK_EQ(boot_prop("androidboot.qemu.hwcodec.vpxdec"), std::string("<absent>"));
    pa.host_codecs = false;
    CHECK_EQ(boot_prop("androidboot.hardware.vulkan"), std::string("<absent>"));
    pa.vulkan = true;  // the profile's options.vulkan
    CHECK_EQ(van_img_prepare(&pa, nullptr, nullptr, boot, sizeof boot, &err), VAN_IMG_OK);
    bi = van::images::BootInputs::load(boot);
    CHECK_EQ(boot_prop("androidboot.hardware.vulkan"), std::string("ranchu"));
    CHECK_EQ(boot_prop("androidboot.hardwareegl"), std::string("angle"));
    pa.vulkan = false;
    CHECK_EQ(bi.debug_props.size(), std::size_t(2));
    pa.debug_prop_keys = nullptr;
    CHECK_EQ(van_img_prepare(&pa, nullptr, nullptr, boot, sizeof boot, &err), VAN_IMG_ERR_ARGUMENT);
    pa.debug_prop_count = 0;
    pa.selinux = "bogus";
    CHECK_EQ(van_img_prepare(&pa, nullptr, nullptr, boot, sizeof boot, &err), VAN_IMG_ERR_FAILED);
    CHECK(std::string(err.message).find("SELinux") != std::string::npos);
    pa.selinux = nullptr;
    pa.profiles = nullptr;
    CHECK_EQ(van_img_prepare(&pa, nullptr, nullptr, boot, sizeof boot, &err), VAN_IMG_ERR_ARGUMENT);

    std::string f = (dir / "x.img").string();
    CHECK_EQ(van_img_mkext4(f.c_str(), 32 << 20, "vol", &err), VAN_IMG_OK);
    CHECK_EQ(fs::file_size(f), std::uint64_t(32) << 20);
    CHECK_EQ(van_img_mkext4(f.c_str(), 1 << 20, nullptr, &err), VAN_IMG_ERR_FAILED);

    // Licences and the store.
    char lsha[41];
    van_img_sha1_hex("licence", 7, lsha);
    CHECK(!van_img_license_accepted(store.c_str(), "android-sdk-license", lsha));
    CHECK_EQ(van_img_license_record(store.c_str(), "android-sdk-license", lsha, &err), VAN_IMG_OK);
    CHECK(van_img_license_accepted(store.c_str(), "android-sdk-license", lsha));
    CHECK(!van_img_license_accepted(store.c_str(), "android-sdk-license", sha));
    CHECK_EQ(van_img_license_record(store.c_str(), "x", "bad", &err), VAN_IMG_ERR_FAILED);
    fs::create_directories(dir / "store" / ".partial-android-30_default_arm64-v8a-r1");
    van_img_store *st = van_img_store_open(store.c_str(), pr, &err);
    CHECK(st != nullptr);
    CHECK_EQ(van_img_store_count(st), std::size_t(1));
    van_img_installed_info ii;
    CHECK(van_img_store_image(st, 0, &ii));
    CHECK_EQ(std::string(ii.dir), std::string(out));
    CHECK_EQ(std::string(ii.package_path), std::string("system-images;android-37.0;default;arm64-v8a"));
    CHECK_EQ(ii.tier, 1);
    CHECK_EQ(std::string(ii.profile_id), std::string("api37.0"));
    CHECK(ii.verified);
    CHECK_EQ(std::string(ii.source_sha1), std::string(sha));
    CHECK(!van_img_store_image(st, 1, &ii));
    std::size_t cleaned = 0;
    CHECK_EQ(van_img_store_clean_partials(store.c_str(), &cleaned, &err), VAN_IMG_OK);
    CHECK_EQ(cleaned, std::size_t(1));
    CHECK_EQ(van_img_store_remove(st, 0, &err), VAN_IMG_OK);
    CHECK(!fs::exists(out));
    CHECK(!van_img_store_image(st, 0, &ii));
    CHECK_EQ(van_img_store_remove(st, 0, &err), VAN_IMG_ERR_ARGUMENT);
    van_img_store_free(st);
    st = van_img_store_open(store.c_str(), nullptr, &err);
    CHECK_EQ(van_img_store_count(st), std::size_t(0));
    van_img_store_free(st);

    van_img_profiles_free(pr);
    CHECK(van_img_profiles_load("/nonexistent/profiles", &err) == nullptr);
}

TEST(capi, snapshots)
{
    fs::path dir = vt::scratch("capi-snapshots");
    fs::path zip = dir / "img.zip";
    vt::write_zip(zip, vt::stock_image(vt::Layout::Api37));
    van_img_error err;
    van_img_profiles *pr = van_img_profiles_load(vt::profiles_dir().c_str(), &err);
    CHECK(pr != nullptr);
    char sha[41];
    std::string bytes = van::images::io::read_file(zip);
    van_img_sha1_hex(bytes.data(), bytes.size(), sha);
    van_img_install_args ia;
    std::memset(&ia, 0, sizeof ia);
    ia.source = zip.c_str();
    std::string store = (dir / "store").string();
    ia.store_dir = store.c_str();
    ia.profiles = pr;
    ia.expected_sha1 = sha;
    char image[1024];
    CHECK_EQ(van_img_install(&ia, nullptr, nullptr, image, sizeof image, &err), VAN_IMG_OK);
    std::string vm = (dir / "vm").string();
    van_img_prepare_args pa;
    std::memset(&pa, 0, sizeof pa);
    pa.installed_dir = image;
    pa.out_dir = vm.c_str();
    pa.profiles = pr;
    pa.userdata_mib = 64;
    CHECK_EQ(van_img_prepare(&pa, nullptr, nullptr, nullptr, 0, &err), VAN_IMG_OK);

    van_img_snapshots *list = van_img_snapshots_open(vm.c_str(), &err);
    CHECK(list != nullptr);
    CHECK_EQ(van_img_snapshots_count(list), std::size_t(0));
    van_img_snapshots_free(list);

    // VAN_IMG_SNAPSHOT_ID_SIZE bytes suffice, one less does not
    char id[VAN_IMG_SNAPSHOT_ID_SIZE], tiny[8];
    CHECK_EQ(van_img_snapshot_create(vm.c_str(), "First", "capi", nullptr, nullptr, tiny, sizeof tiny, &err),
             VAN_IMG_ERR_SPACE);
    CHECK_EQ(van_img_snapshot_create(vm.c_str(), "First", "capi", nullptr, nullptr, id, sizeof id - 1, &err),
             VAN_IMG_ERR_SPACE);
    CHECK(std::string(err.message).find(std::to_string(VAN_IMG_SNAPSHOT_ID_SIZE) + " bytes") != std::string::npos);
    CHECK(!fs::exists(dir / "vm" / "snapshots") || fs::is_empty(dir / "vm" / "snapshots"));
    Counter count;
    CHECK_EQ(van_img_snapshot_create(vm.c_str(), "First", "capi 1.0", on_progress, &count, id, sizeof id, &err),
             VAN_IMG_OK);
    CHECK(count.calls > 0);
    Counter cancel;
    cancel.cancel_after = 1;
    CHECK_EQ(van_img_snapshot_create(vm.c_str(), nullptr, nullptr, on_progress, &cancel, nullptr, 0, &err),
             VAN_IMG_ERR_CANCELLED);

    list = van_img_snapshots_open(vm.c_str(), &err);
    CHECK_EQ(van_img_snapshots_count(list), std::size_t(1));
    van_img_snapshot_info info;
    CHECK(van_img_snapshots_get(list, 0, &info));
    CHECK_EQ(std::string(info.id), std::string(id));
    CHECK_EQ(std::string(info.name), std::string("First"));
    CHECK_EQ(std::string(info.creator), std::string("capi 1.0"));
    CHECK_EQ(std::string(info.store_id), std::string("android-37.0_default_arm64-v8a"));
    CHECK_EQ(info.revision, 6);
    CHECK(info.created > 0);
    CHECK_EQ(info.file_count, std::size_t(4));
    CHECK(info.size >= (std::uint64_t(64) << 20));
    const char *name = nullptr;
    uint64_t size = 0;
    CHECK(van_img_snapshots_file(list, 0, 0, &name, &size));
    CHECK_EQ(std::string(name), std::string("userdata.img"));
    CHECK_EQ(size, std::uint64_t(64) << 20);
    CHECK(!van_img_snapshots_file(list, 0, 4, &name, &size));
    CHECK(!van_img_snapshots_get(list, 1, &info));
    CHECK_EQ(van_img_snapshots_problem_count(list), std::size_t(0));
    van_img_snapshots_free(list);

    uint64_t allocated = 0;
    int64_t priv = -2;
    CHECK_EQ(van_img_snapshot_usage(vm.c_str(), id, &allocated, &priv, &err), VAN_IMG_OK);
    CHECK(allocated > 0);
    CHECK(priv >= -1);

    CHECK_EQ(van_img_snapshot_rename(vm.c_str(), id, "Renamed", &err), VAN_IMG_OK);
    CHECK_EQ(van_img_snapshot_rename(vm.c_str(), id, "", &err), VAN_IMG_ERR_FAILED);
    CHECK_EQ(van_img_snapshot_rename(vm.c_str(), "20990101-000000-000-0000", "x", &err), VAN_IMG_ERR_ARGUMENT);
    CHECK_EQ(van_img_snapshot_restore(vm.c_str(), "20990101-000000-000-0000", nullptr, nullptr, &err),
             VAN_IMG_ERR_ARGUMENT);
    CHECK_EQ(van_img_snapshot_restore(vm.c_str(), id, nullptr, nullptr, &err), VAN_IMG_OK);
    CHECK_EQ(van_img_snapshot_check(vm.c_str(), id, &err), VAN_IMG_OK);
    CHECK_EQ(van_img_snapshot_check(vm.c_str(), "20990101-000000-000-0000", &err), VAN_IMG_ERR_ARGUMENT);
    CHECK_EQ(van_img_snapshot_check(nullptr, id, &err), VAN_IMG_ERR_ARGUMENT);
    {
        // in use: the lock held as the runtime holds it (the check needs none)
        auto lock = van::images::InstanceLock::try_lock(vm);
        CHECK(lock.has_value());
        CHECK_EQ(van_img_snapshot_check(vm.c_str(), id, &err), VAN_IMG_OK);
        CHECK_EQ(van_img_snapshot_restore(vm.c_str(), id, nullptr, nullptr, &err), VAN_IMG_ERR_BUSY);
        CHECK(std::string(err.message).find("in use") != std::string::npos);
        CHECK_EQ(van_img_snapshot_create(vm.c_str(), nullptr, nullptr, nullptr, nullptr, nullptr, 0, &err),
                 VAN_IMG_ERR_BUSY);
    }
    // another revision in the instance's boot.json
    std::string boot = van::images::io::read_file(dir / "vm" / "boot.json");
    std::string other = boot;
    auto at = other.find("\"revision\": 6");
    CHECK(at != std::string::npos);
    other.replace(at, std::strlen("\"revision\": 6"), "\"revision\": 7");
    van::images::io::write_file_atomic(dir / "vm" / "boot.json", other);
    CHECK_EQ(van_img_snapshot_restore(vm.c_str(), id, nullptr, nullptr, &err), VAN_IMG_ERR_OTHER_IMAGE);
    CHECK_EQ(van_img_snapshot_check(vm.c_str(), id, &err), VAN_IMG_ERR_OTHER_IMAGE);
    van::images::io::write_file_atomic(dir / "vm" / "boot.json", boot);
    // a damaged snapshot (a file of another length)
    {
        fs::path cache = dir / "vm" / "snapshots" / id / "cache.img";
        const auto length = fs::file_size(cache);
        fs::resize_file(cache, 4096);
        CHECK_EQ(van_img_snapshot_check(vm.c_str(), id, &err), VAN_IMG_ERR_FAILED);
        CHECK(std::string(err.message).find("damaged") != std::string::npos);
        fs::resize_file(cache, length);
        CHECK_EQ(van_img_snapshot_check(vm.c_str(), id, &err), VAN_IMG_OK);
    }

    CHECK_EQ(van_img_snapshot_delete(vm.c_str(), id, &err), VAN_IMG_OK);
    CHECK_EQ(van_img_snapshot_delete(vm.c_str(), id, &err), VAN_IMG_ERR_ARGUMENT);
    CHECK_EQ(van_img_snapshot_delete(nullptr, id, &err), VAN_IMG_ERR_ARGUMENT);
    CHECK(van_img_snapshots_open(nullptr, &err) == nullptr);
    van_img_profiles_free(pr);
}

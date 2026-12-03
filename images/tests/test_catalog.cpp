// SPDX-License-Identifier: GPL-2.0-or-later
//
// Catalog and profiles, on the synthetic indexes in images/fixtures and the
// real profiles in images/profiles.
#include <algorithm>

#include "check.hpp"
#include "fileio.hpp"
#include "van/images/catalog.hpp"
#include "van/images/profile.hpp"

using namespace van::images;
namespace fs = std::filesystem;

namespace {

const std::string kBase = "https://dl.google.com/android/repository/";

std::string fixture(const std::string &rel)
{
    return io::read_file(vt::fixtures() / "repository" / rel);
}

Catalog load_all()
{
    Catalog c;
    for (const char *rel : {"sys-img/android/sys-img2-5.xml", "sys-img/google_apis/sys-img2-5.xml",
                            "sys-img/android-wear/sys-img2-5.xml"})
        c.add_index(fixture(rel), kBase + rel);
    return c;
}

const ProfileSet &profiles()
{
    static ProfileSet set = ProfileSet::load_dir(vt::profiles_dir());
    return set;
}

} // namespace

TEST(catalog, site_lists)
{
    auto v7 = parse_site_list(fixture("addons_list-7.xml"), kBase + "addons_list-7.xml");
    CHECK_EQ(v7.size(), std::size_t(3));   // the add-on site is skipped
    CHECK_EQ(v7[0].url, kBase + "sys-img/android/sys-img2-5.xml");
    CHECK_EQ(v7[0].display_name, std::string("Android System Images"));
    auto v3 = parse_site_list(fixture("addons_list-3.xml"), "https://mirror.example/sdk/addons_list-3.xml");
    CHECK_EQ(v3.size(), std::size_t(1));
    CHECK_EQ(v3[0].url, std::string("https://mirror.example/sdk/sys-img/android/sys-img2-1.xml"));
    CHECK_THROWS(parse_site_list("<other/>", kBase));
}

TEST(catalog, package_fields)
{
    Catalog c = load_all();
    const Package *p = c.find(kDefaultPackagePath);
    CHECK(p != nullptr);
    CHECK_EQ(p->revision, 6);   // r5 is older
    CHECK_EQ(p->api.text, std::string("37.0"));
    CHECK_EQ(p->api.major, 37);
    CHECK_EQ(p->extension_level, 22);
    CHECK(p->base_extension);
    CHECK_EQ(p->platform, std::string("android-37.0"));
    CHECK_EQ(p->tag_id(), std::string("default"));
    CHECK_EQ(p->abi, std::string("arm64-v8a"));
    CHECK_EQ(p->license_id, std::string("android-sdk-license"));
    CHECK_EQ(p->channel, 0);
    CHECK_EQ(p->emulator_min, std::string("37.2.11"));
    CHECK_EQ(p->schema, 5);
    CHECK_EQ(p->site, std::string("sys-img/android"));
    CHECK_EQ(p->page_size(), 4096u);
    CHECK(!p->is_preview());
    CHECK_EQ(p->store_id(), std::string("android-37.0_default_arm64-v8a"));
    const Archive *a = p->archive();
    CHECK(a != nullptr);
    CHECK_EQ(a->size, std::uint64_t(865756849));
    CHECK_EQ(a->url, kBase + "sys-img/android/arm64-v8a-37.0_r06.zip");
    CHECK_EQ(a->sha1.size(), std::size_t(40));
    CHECK(c.find(kDefaultPackagePath, 5) != nullptr);
    CHECK(c.find(kDefaultPackagePath, 4) == nullptr);
    const std::string *lic = c.license_text("android-sdk-license");
    CHECK(lic != nullptr);
    CHECK(lic->find("<terms> & conditions") != std::string::npos);
}

TEST(catalog, quirks)
{
    Catalog c = load_all();
    // Tag versus path: google_apis_ps16k = tags google_apis + page_size_16kb.
    const Package *ps = c.find("system-images;android-37.0;google_apis_ps16k;arm64-v8a");
    CHECK(ps != nullptr);
    CHECK_EQ(ps->page_size(), 16384u);
    CHECK_EQ(ps->tag_id(), std::string("google_apis"));
    CHECK(ps->has_tag("page_size_16kb"));
    CHECK_EQ(ps->vendor_id, std::string("google"));
    // Wear: path tag android-wear-signed, tag id android-wear.
    const Package *w = c.find("system-images;android-37.0;android-wear-signed;arm64-v8a");
    CHECK(w != nullptr);
    CHECK_EQ(w->tag_id(), std::string("android-wear"));
    // Canary on channel 0 is still a preview; beta paths carry the beta fields.
    const Package *can = c.find("system-images;android-canary-20261104;google_apis_ps16k;arm64-v8a");
    CHECK(can != nullptr);
    CHECK_EQ(can->channel, 0);
    CHECK(can->is_preview());
    CHECK_EQ(can->canary_number, std::string("20261104"));
    CHECK_EQ(can->codename, std::string("CANARY"));
    CHECK_EQ(can->tags.size(), std::size_t(3));
    const Package *beta = c.find("system-images;android-37.2-beta3;google_apis_ps16k;arm64-v8a");
    CHECK(beta != nullptr);
    CHECK_EQ(beta->api.text, std::string("37.1"));
    CHECK_EQ(beta->beta_api_level, std::string("37.2"));
    CHECK_EQ(beta->beta_number, 3);
    CHECK(beta->is_preview());
    // String API levels.
    const Package *ext = c.find("system-images;android-36-ext19;google_apis;arm64-v8a");
    CHECK(ext != nullptr);
    CHECK(ext->api.extension_suffix);
    CHECK_EQ(ext->api.major, 36);
    CHECK_EQ(c.find("system-images;android-36.1;google_apis;arm64-v8a")->api.minor, 1);
    // Duplicate paths: the highest revision wins.
    CHECK_EQ(c.find("system-images;android-24;google_apis;arm64-v8a")->revision, 29);
    // Host-specific archives with identical content: one is picked.
    const Package *h = c.find("system-images;android-31;google_apis;arm64-v8a");
    CHECK_EQ(h->archives.size(), std::size_t(2));
    CHECK_EQ(h->archive()->host_os, std::string("linux"));
    // "../" in a relative URL.
    CHECK_EQ(c.find("system-images;android-35;google_apis;arm64-v8a")->archive()->url,
             kBase + "sys-img/google_apis/arm64-v8a-35_r09.zip");
    // Adding the same index twice adds nothing.
    std::size_t n = c.packages().size();
    c.add_index(fixture("sys-img/android/sys-img2-5.xml"), kBase + "sys-img/android/sys-img2-5.xml");
    CHECK_EQ(c.packages().size(), n);
}

TEST(catalog, legacy_schema_1)
{
    Catalog c;
    c.add_index(fixture("sys-img/android/sys-img2-1.xml"), kBase + "sys-img/android/sys-img2-1.xml");
    CHECK_EQ(c.packages().size(), std::size_t(3));
    const Package *p = c.find("system-images;android-36;default;arm64-v8a");
    CHECK(p != nullptr);
    CHECK_EQ(p->schema, 1);
    CHECK_EQ(p->extension_level, 0);
    CHECK_EQ(p->archive()->sha1.size(), std::size_t(40));
}

TEST(catalog, mirror_substitution)
{
    Catalog c = load_all();
    c.substitute_base("https://mirrors.example.org/AndroidSDK");
    const Package *p = c.find(kDefaultPackagePath);
    CHECK_EQ(p->archive()->url,
             std::string("https://mirrors.example.org/AndroidSDK/sys-img/android/arm64-v8a-37.0_r06.zip"));
    // An index fetched from a mirror resolves against the mirror directly.
    Catalog m;
    m.add_index(fixture("sys-img/android/sys-img2-5.xml"),
                "https://mirrors.example.org/AndroidSDK/sys-img/android/sys-img2-5.xml");
    CHECK_EQ(m.find(kDefaultPackagePath)->archive()->url,
             std::string("https://mirrors.example.org/AndroidSDK/sys-img/android/arm64-v8a-37.0_r06.zip"));
    CHECK_EQ(m.find(kDefaultPackagePath)->site, std::string("sys-img/android"));
}

TEST(catalog, select_filters)
{
    Catalog c = load_all();
    Filter f;   // arm64, 4 KiB, no previews, latest only
    auto list = c.select(f);
    for (const Package *p : list) {
        CHECK_EQ(p->abi, std::string("arm64-v8a"));
        CHECK_EQ(p->page_size(), 4096u);
        CHECK(!p->is_preview());
    }
    auto count_path = [&](const std::vector<const Package *> &v, const std::string &path) {
        return std::count_if(v.begin(), v.end(), [&](const Package *p) { return p->path == path; });
    };
    CHECK_EQ(count_path(list, std::string(kDefaultPackagePath)), 1);
    CHECK_EQ(list.front()->api.text, std::string("37.0"));   // newest first
    CHECK_EQ(list.front()->tag_id(), std::string("default"));   // default before google_apis
    f.latest_only = false;
    CHECK_EQ(count_path(c.select(f), std::string(kDefaultPackagePath)), 2);
    f = Filter();
    f.api = "37";
    for (const Package *p : c.select(f))
        CHECK_EQ(p->api.major, 37);
    f.api = "36.1";
    CHECK_EQ(c.select(f).size(), std::size_t(1));
    f = Filter();
    f.tags = {"google_apis"};
    for (const Package *p : c.select(f))
        CHECK(p->has_tag("google_apis"));
    f = Filter();
    f.page_size = 0;
    f.include_previews = true;
    auto all = c.select(f);
    CHECK(count_path(all, "system-images;android-canary-20261104;google_apis_ps16k;arm64-v8a") == 1);
    f.max_channel = 0;
    CHECK(count_path(c.select(f), "system-images;android-37.2-beta1;android-wear-signed;arm64-v8a") == 0);
    f = Filter();
    f.abi.clear();
    CHECK(count_path(c.select(f), "system-images;android-37.0;default;x86_64") == 1);
}

TEST(catalog, default_and_fallbacks)
{
    Catalog c = load_all();
    const Package *d = c.default_package(&profiles());
    CHECK(d != nullptr);
    CHECK_EQ(d->path, std::string(kDefaultPackagePath));
    CHECK_EQ(d->revision, 6);
    // Without API 37.0 default: the newest supported default-tag image.
    std::string text = fixture("sys-img/android/sys-img2-5.xml");
    std::string cut;
    std::size_t pos = 0;
    for (;;) {
        auto start = text.find("<remotePackage path=\"system-images;android-37.0;", pos);
        if (start == std::string::npos)
            break;
        auto end = text.find("</remotePackage>", start) + 16;
        cut += text.substr(pos, start - pos);
        pos = end;
    }
    cut += text.substr(pos);
    Catalog c2;
    c2.add_index(cut, kBase + "sys-img/android/sys-img2-5.xml");
    c2.add_index(fixture("sys-img/google_apis/sys-img2-5.xml"), kBase + "sys-img/google_apis/sys-img2-5.xml");
    const Package *f = c2.default_package(&profiles());
    CHECK(f != nullptr);
    CHECK_EQ(f->path, std::string("system-images;android-36;default;arm64-v8a"));
    // Only vendor images left: the newest supported one.
    Catalog c3;
    c3.add_index(fixture("sys-img/google_apis/sys-img2-5.xml"), kBase + "sys-img/google_apis/sys-img2-5.xml");
    const Package *g = c3.default_package(&profiles());
    CHECK(g != nullptr);
    CHECK_EQ(g->path, std::string("system-images;android-37.0;google_apis;arm64-v8a"));
    Catalog empty;
    CHECK(empty.default_package(&profiles()) == nullptr);
}

TEST(catalog, support_classification)
{
    Catalog c = load_all();
    const ProfileSet &ps = profiles();
    auto tier = [&](const std::string &path) { return classify(*c.find(path), &ps); };
    Support s = tier(std::string(kDefaultPackagePath));
    CHECK_EQ(s.tier, 1);
    CHECK_EQ(s.profile_id, std::string("api37.0"));
    CHECK_EQ(tier("system-images;android-33;default;arm64-v8a").tier, 1);
    // 28-32: unsupported, the profile's note the reason
    for (const char *api : {"32", "30", "29", "28"}) {
        Support u = tier(std::string("system-images;android-") + api + ";default;arm64-v8a");
        CHECK_EQ(u.tier, 0);
        CHECK(u.profile_id.empty());
        CHECK_EQ(u.reason, ps.by_id(std::string("api") + api)->get("profile.note"));
    }
    CHECK(tier("system-images;android-32;default;arm64-v8a").reason.find("more than one vCPU") !=
          std::string::npos);
    CHECK(tier("system-images;android-30;default;arm64-v8a").reason.find("ION") != std::string::npos);
    CHECK(tier("system-images;android-28;default;arm64-v8a").reason.find("SELinux") != std::string::npos);
    Support old = tier("system-images;android-27;default;arm64-v8a");
    CHECK_EQ(old.tier, 0);
    CHECK(old.reason.find("below 28") != std::string::npos);
    Support k16 = tier("system-images;android-37.0;google_apis_ps16k;arm64-v8a");
    CHECK_EQ(k16.tier, 0);
    CHECK(k16.reason.find("16 KiB") != std::string::npos);
    Support wear = tier("system-images;android-37.0;android-wear-signed;arm64-v8a");
    CHECK_EQ(wear.tier, 0);
    CHECK(wear.reason.find("form factor") != std::string::npos);
    Support minor = tier("system-images;android-36.1;google_apis;arm64-v8a");
    CHECK_EQ(minor.tier, 1);
    CHECK_EQ(minor.profile_id, std::string("api36"));
    CHECK_EQ(tier("system-images;android-36-ext19;google_apis;arm64-v8a").profile_id, std::string("api36"));
    CHECK_EQ(tier("system-images;android-37.0;default;x86_64").tier, 0);
    CHECK_EQ(classify(*c.find(kDefaultPackagePath), nullptr).tier, 0);
}

TEST(catalog, licenses)
{
    CHECK(!license_needs_warning("android-sdk-license"));
    CHECK(license_warning("android-sdk-license").empty());
    CHECK(license_needs_warning("android-sdk-arm-dbt-license"));
    CHECK(license_warning("android-sdk-arm-dbt-license").find("4.7") != std::string::npos);
    CHECK(license_warning("android-sdk-preview-license").find("preview") != std::string::npos);
    CHECK(!license_warning("android-googlexr-license").empty());
}

TEST(catalog, rejects_bad_indexes)
{
    Catalog c;
    CHECK_THROWS(c.add_index("<sdk-repository/>", kBase + "x.xml"));
    std::string bad_sha =
        "<s:sdk-sys-img xmlns:s='http://schemas.android.com/sdk/android/repo/sys-img2/05'>"
        "<remotePackage path='system-images;android-30;default;arm64-v8a'><type-details>"
        "<api-level>30</api-level><abi>arm64-v8a</abi></type-details><revision><major>1</major></revision>"
        "<archives><archive><complete><size>1</size><checksum type='sha1'>xyz</checksum>"
        "<url>a.zip</url></complete></archive></archives></remotePackage></s:sdk-sys-img>";
    // A package without a usable archive is skipped, with the reason; the
    // rest of the index is kept.
    std::string good =
        "<remotePackage path='system-images;android-31;default;arm64-v8a'><type-details>"
        "<api-level>31</api-level><abi>arm64-v8a</abi></type-details><revision><major>2</major></revision>"
        "<archives><archive><complete><size>10</size><checksum type='sha1'>"
        "0123456789abcdef0123456789abcdef01234567</checksum><url>b.zip</url></complete></archive>"
        "</archives></remotePackage>";
    std::string with_good = bad_sha;
    with_good.insert(with_good.find("</s:sdk-sys-img>"), good);
    c.add_index(with_good, kBase + "sys-img/x/sys-img2-5.xml");
    CHECK_EQ(c.packages().size(), std::size_t(1));
    CHECK_EQ(c.packages()[0].path, std::string("system-images;android-31;default;arm64-v8a"));
    CHECK_EQ(c.skipped().size(), std::size_t(1));
    CHECK_EQ(c.skipped()[0].path, std::string("system-images;android-30;default;arm64-v8a"));
    CHECK_EQ(c.skipped()[0].revision, 1);
    CHECK(c.skipped()[0].reason.find("SHA-1") != std::string::npos);
    // Only another checksum kind, only a patch archive, a malformed size or a
    // malformed API level: skipped as well.
    for (auto [from, to] : {std::pair<std::string, std::string>{"type='sha1'", "type='sha256'"},
                            {"<complete><size>1</size>", "<patch><size>1</size>"},
                            {"<size>1</size>", "<size>1x</size>"},
                            {"<api-level>30", "<api-level>x.y"}}) {
        Catalog d;
        std::string t = with_good;
        t.replace(t.find(from), from.size(), to);
        if (to.rfind("<patch>", 0) == 0)
            t.replace(t.find("</complete></archive>"), 11, "</patch>");
        d.add_index(t, kBase + "sys-img/x/sys-img2-5.xml");
        CHECK_EQ(d.packages().size(), std::size_t(1));
        CHECK_EQ(d.skipped().size(), std::size_t(1));
    }
    // A malformed file leaves the catalog unchanged.
    CHECK_THROWS(c.add_index(with_good.substr(0, with_good.size() - 20), kBase + "sys-img/y/sys-img2-5.xml"));
    CHECK_EQ(c.packages().size(), std::size_t(1));
}

TEST(profiles, all_valid)
{
    const ProfileSet &ps = profiles();
    CHECK_EQ(ps.profiles().size(), std::size_t(10));
    for (const auto &p : ps.profiles()) {
        auto bad = p.validate();
        if (!bad.empty())
            vt::fail(__FILE__, __LINE__, p.id() + ": " + bad.front());
    }
    for (int api = 28; api <= 37; api++) {
        const Profile *p = ps.for_api(api, 0);
        CHECK(p != nullptr);
        int tier = api >= 33 ? 1 : 0;
        CHECK_EQ(p->tier(), tier);
        CHECK_EQ(p->get("profile.note").empty(), tier > 0);
    }
    CHECK(ps.for_api(27, 0) == nullptr);
    CHECK_EQ(ps.for_api(37, 0)->id(), std::string("api37.0"));
    CHECK_EQ(ps.for_api(37, 5)->id(), std::string("api37.0"));
    CHECK_EQ(ps.by_id("api37.0")->get_int("defaults.ram_mib", 0), 4096L);
    CHECK_EQ(ps.by_id("api34")->get_int("defaults.ram_mib", 0), 2560L);
    CHECK_EQ(ps.by_id("api35")->get_int("defaults.ram_mib", 0), 2560L);
    CHECK_EQ(ps.by_id("api37.0")->get("props.opengles.version"), std::string("${opengles_version}"));
    // The pipe transport per API level (libqemupipe of each image).
    for (int api = 28; api <= 37; api++) {
        const Profile *p = ps.for_api(api, 0);
        CHECK_EQ(p->get("transport.graphics"), std::string("goldfish_pipe"));
        CHECK_EQ(p->get("transport.services"), std::string(api >= 31 ? "vsock" : "goldfish_pipe"));
        CHECK_EQ(p->get("transport.services_fallback"),
                 std::string(api >= 31 && api <= 33 ? "goldfish_pipe" : "none"));
        CHECK_EQ(p->get("transport.pipe_device"), std::string(api >= 34 ? "goldfish_pipe_dprctd" : "goldfish_pipe"));
        CHECK_EQ(p->get("devices.pipe"), std::string("1"));
        bool misc = p->get("kernel.cmdline").find("binder.misc_devices=1") != std::string::npos;
        CHECK_EQ(misc, api <= 29);
    }
    CHECK_EQ(ps.by_id("api37.0")->get("defaults.opengles_version"), std::string("196608"));
    CHECK_EQ(ps.by_id("api28")->get("boot.initrd"), std::string("none"));
    CHECK_EQ(ps.by_id("api30")->get("boot.props"), std::string("cmdline"));
    CHECK_EQ(ps.by_id("api31")->get("boot.props"), std::string("bootconfig"));
    // += appends to the included list.
    auto f = ps.by_id("api37.0")->get_list("kernel.features");
    CHECK(std::find(f.begin(), f.end(), "bpf_jited_len") != f.end());
    CHECK(std::find(f.begin(), f.end(), "ashmem") != f.end());
}

TEST(profiles, format)
{
    fs::path dir = vt::scratch("profile-format");
    io::write_file_atomic(dir / "base.inc", "# c\n[a]\nx = 1\nlist = p q\n");
    io::write_file_atomic(dir / "one.profile",
                          "include = base.inc\n[profile]\nid = one\napi = 30\n[a]\nlist += r\ny = two words\n");
    Profile p = Profile::load(dir / "one.profile");
    CHECK_EQ(p.id(), std::string("one"));
    CHECK_EQ(p.get("a.x"), std::string("1"));
    CHECK_EQ(p.get("a.list"), std::string("p q r"));
    CHECK_EQ(p.get("a.y"), std::string("two words"));
    CHECK_EQ(p.section("a").size(), std::size_t(3));
    CHECK(!p.validate().empty());   // most required keys are missing
    CHECK_THROWS(Profile::parse("[a]\nno equals\n", dir / "x"));
    CHECK_THROWS(Profile::parse("key = before section\n", dir / "x"));
    CHECK_THROWS(Profile::parse("include = ../escape.inc\n", dir / "x"));
    CHECK_THROWS(Profile::parse("[a b]\n", dir / "x"));
    io::write_file_atomic(dir / "loop.inc", "include = loop.inc\n");
    CHECK_THROWS_WITH(Profile::load(dir / "loop.inc"), "nested");
    // Unknown features and placeholders are reported.
    std::string text = io::read_file(vt::profiles_dir() / "api33.profile");
    fs::copy_file(vt::profiles_dir() / "era-bootconfig.inc", dir / "era-bootconfig.inc");
    fs::copy_file(vt::profiles_dir() / "common.inc", dir / "common.inc");
    io::write_file_atomic(dir / "bad.profile", text + "\n[kernel]\nfeatures += warp_drive\n[props]\nx = ${nope}\n");
    auto bad = Profile::load(dir / "bad.profile").validate();
    bool feature = false, placeholder = false;
    for (const auto &b : bad) {
        feature = feature || b.find("warp_drive") != std::string::npos;
        placeholder = placeholder || b.find("${nope}") != std::string::npos;
    }
    CHECK(feature);
    CHECK(placeholder);

    // The transport, device and binder invariants.
    auto problems = [&](const std::string &extra) {
        io::write_file_atomic(dir / "t.profile", text + "\n" + extra);
        auto v = Profile::load(dir / "t.profile").validate();
        std::string all;
        for (const auto &b : v)
            all += b + "\n";
        return all;
    };
    CHECK_EQ(problems(""), std::string());
    CHECK(problems("[transport]\npipe = vsock\n").find("unknown key transport.pipe") != std::string::npos);
    CHECK(problems("[transport]\nservices = goldfish_pipe\n").find("services_fallback must be none") !=
          std::string::npos);
    CHECK(problems("[transport]\ngraphics = vsock\n").find("transport.graphics") != std::string::npos);
    CHECK(problems("[devices]\nvsock = 0\n").find("devices.vsock and kernel feature vsock") != std::string::npos);
    CHECK(problems("[devices]\nvsock = 0\n").find("needs devices.vsock") != std::string::npos);
    CHECK(problems("[devices]\npipe = 0\n").find("graphics pipes need devices.pipe") != std::string::npos);
    CHECK(problems("[devices]\nconsole_ports = hvc bogus\n").find("bogus") != std::string::npos);
    CHECK(problems("[devices]\nconsole_ports =\n").find("exactly when devices.console") != std::string::npos);
    CHECK(problems("[devices]\nwarp = 1\n").find("unknown key devices.warp") != std::string::npos);
    CHECK(problems("[devices]\nrng = yes\n").find("devices.rng must be 0 or 1") != std::string::npos);
    // The optional peripheral switches: absent is 0; a second console with
    // generic named ports of its own; each device's kernel feature.
    CHECK_EQ(problems("[devices]\nsound = 0\nwifi = 0\nconsole2 = 0\n"), std::string());
    CHECK(problems("[devices]\nsound = on\n").find("devices.sound must be 0 or 1") != std::string::npos);
    // (api33.profile has the sound card, the Wi-Fi radio and their
    // features; api32 has no sound card, the command line era no radio)
    CHECK(problems("[devices]\nsound = 0\n").empty());
    {
        const std::string text32 = io::read_file(vt::profiles_dir() / "api32.profile");
        io::write_file_atomic(dir / "t32.profile", text32 + "\n[devices]\nsound = 1\n");
        std::string all;
        for (const auto &b : Profile::load(dir / "t32.profile").validate())
            all += b + "\n";
        CHECK(all.find("needs kernel feature virtio_snd") != std::string::npos);
    }
    CHECK_EQ(problems("[devices]\nsound = 1\nwifi = 1\n"), std::string());
    {
        fs::copy_file(vt::profiles_dir() / "era-cmdline.inc", dir / "era-cmdline.inc");
        io::write_file_atomic(dir / "w.profile",
                              io::read_file(vt::profiles_dir() / "api30.profile") + "\n[devices]\nwifi = 1\n");
        std::string all;
        for (const auto &b : Profile::load(dir / "w.profile").validate())
            all += b + "\n";
        CHECK(all.find("needs kernel feature mac80211_hwsim") != std::string::npos);
    }
    CHECK_EQ(problems("[devices]\nconsole2 = 1\nconsole2_ports = - port:modem\n"), std::string());
    CHECK(problems("[devices]\nconsole2 = 1\n").find("exactly when devices.console2") != std::string::npos);
    CHECK(problems("[devices]\nconsole2_ports = - port:modem\n").find("exactly when devices.console2") !=
          std::string::npos);
    CHECK(problems("[devices]\nconsole2 = 1\nconsole2_ports = hvc:modem\n").find("only port:<name>") !=
          std::string::npos);
    CHECK(problems("[devices]\nconsole2 = 1\nconsole2_ports = - port:bluetooth\n").find("on both consoles") !=
          std::string::npos);
    CHECK(problems("[kernel]\ncmdline += binder.misc_devices=1\n").find("binder.misc_devices=1 with") !=
          std::string::npos);
    CHECK(problems("[transport]\nbinder = devices\n").find("needs binder.misc_devices=1") != std::string::npos);
    CHECK(problems("[boot]\ndebug_ramdisk = maybe\n").find("boot.debug_ramdisk") != std::string::npos);
    CHECK(problems("[options]\nno_boot_animation = cmdline_props:x=1\n").find("boot.props = cmdline") !=
          std::string::npos);
    CHECK(problems("[options]\nno_boot_animation = x=1\n").find("options.no_boot_animation") !=
          std::string::npos);
    CHECK(problems("[options]\nspeed = props:x=1\n").find("unknown key options.speed") != std::string::npos);
    // host_codecs: optional, its effects checked as the others'
    CHECK(problems("[options]\nhost_codecs = props:qemu.hwcodec.avcdec=2\n").find("options.host_codecs") ==
          std::string::npos);
    CHECK(problems("[options]\nhost_codecs = qemu.hwcodec.avcdec=2\n").find("options.host_codecs") !=
          std::string::npos);
    CHECK(problems("").find("options.host_codecs") == std::string::npos);
    // vulkan: optional too
    CHECK(problems("[options]\nvulkan = props:hardware.vulkan=ranchu\n").find("options.vulkan") == std::string::npos);
    CHECK(problems("[options]\nvulkan = hardware.vulkan=ranchu\n").find("options.vulkan") != std::string::npos);
    CHECK(problems("").find("options.vulkan") == std::string::npos);
    CHECK(problems("[defaults]\nskin = 0x10\n").find("defaults.skin") != std::string::npos);

    auto ports = parse_console_ports("hvc hvc hvc:uwb port:bluetooth");
    CHECK_EQ(ports.size(), std::size_t(4));
    CHECK(ports[0].console && ports[0].name.empty() && ports[0].id == 0);
    CHECK(ports[2].console && ports[2].name == "uwb");
    CHECK(!ports[3].console && ports[3].name == "bluetooth" && ports[3].id == 3);
    CHECK(parse_console_ports("").empty());
    CHECK_THROWS(parse_console_ports("port:"));
    CHECK_THROWS(parse_console_ports("port:a port:a"));
    // "-" keeps an id unused: the stock modem port is id 1 of its device.
    auto modem = parse_console_ports("- port:modem");
    CHECK_EQ(modem.size(), std::size_t(1));
    CHECK(modem[0].id == 1 && modem[0].name == "modem" && !modem[0].console);
    CHECK(parse_console_ports("-").empty());
    std::string many;
    for (int i = 0; i < 32; i++)
        many += "- ";
    CHECK_THROWS(parse_console_ports(many));
    CHECK(parse_console_ports(many.substr(2)).empty());
    auto effects = parse_option_effects("props:debug.sf.nobootanimation=1 qemud_props:qemu.x=0");
    CHECK_EQ(effects.size(), std::size_t(2));
    CHECK_EQ(effects[1].target, std::string("qemud_props"));
    CHECK_EQ(effects[1].key, std::string("qemu.x"));
    CHECK_EQ(effects[1].value, std::string("0"));
    CHECK_THROWS(parse_option_effects("env:x=1"));
    // "none": the option has no effect on the level; alone only
    CHECK(parse_option_effects("none").empty());
    CHECK(parse_option_effects(" none ").empty());
    CHECK_THROWS(parse_option_effects("none props:x=1"));
    CHECK_THROWS(parse_option_effects("props:x=1 none"));
    CHECK_THROWS(parse_option_effects("none none"));
    CHECK_EQ(profiles().by_id("api33")->get("options.no_boot_animation"), std::string("none"));
    CHECK_EQ(profiles().by_id("api34")->get("options.no_boot_animation"), std::string("none"));
}

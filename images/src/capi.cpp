// SPDX-License-Identifier: GPL-2.0-or-later
//
// C API (include/van/images.h) over the C++ implementation. No exception
// crosses this boundary.
#include "van/images.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <deque>
#include <map>
#include <memory>
#include <new>

#include "van/images/catalog.hpp"
#include "van/images/ext4.hpp"
#include "van/images/hash.hpp"
#include "van/images/install.hpp"
#include "van/images/prepare.hpp"
#include "van/images/profile.hpp"
#include "van/images/snapshot.hpp"
#include "van/images/store.hpp"
#include "van/images/userdata.hpp"

using namespace van::images;

struct van_img_profiles {
    ProfileSet set;
};

struct van_img_catalog {
    Catalog cat;
    std::vector<Site> sites;
    const ProfileSet *profiles = nullptr;
    std::vector<const Package *> results;
    // Strings handed out through van_img_package_info, one entry per package;
    // dropped when packages, URLs or profiles change.
    struct Info {
        std::string android, tag, tag_display, url, sha1, store_id, profile_id, reason;
        std::uint64_t size = 0;
        int tier = 0;
    };
    std::map<const Package *, Info> infos;
    std::deque<std::string> skipped;   // formatted Catalog::skipped()
};

struct van_img_snapshots {
    std::vector<Snapshot> list;
    std::vector<std::string> problems;
};

struct van_img_store {
    struct Entry {
        InstalledImage image;
        Support support;
        std::string dir;
        bool removed = false;
    };
    std::string root;
    std::deque<Entry> entries;
};

namespace {

void set_error(van_img_error *err, int code, const char *msg)
{
    if (!err)
        return;
    err->code = code;
    std::snprintf(err->message, sizeof err->message, "%s", msg);
}

void clear_error(van_img_error *err)
{
    if (err) {
        err->code = VAN_IMG_OK;
        err->message[0] = '\0';
    }
}

template <class Fn> int guarded(van_img_error *err, Fn &&fn)
{
    clear_error(err);
    try {
        fn();
        return VAN_IMG_OK;
    } catch (const Cancelled &) {
        set_error(err, VAN_IMG_ERR_CANCELLED, "cancelled");
        return VAN_IMG_ERR_CANCELLED;
    } catch (const Busy &e) {
        set_error(err, VAN_IMG_ERR_BUSY, e.what());
        return VAN_IMG_ERR_BUSY;
    } catch (const InUse &e) {
        set_error(err, VAN_IMG_ERR_BUSY, e.what());
        return VAN_IMG_ERR_BUSY;
    } catch (const NoSpace &e) {
        set_error(err, VAN_IMG_ERR_NO_SPACE, e.what());
        return VAN_IMG_ERR_NO_SPACE;
    } catch (const DiskFull &e) {
        set_error(err, VAN_IMG_ERR_NO_SPACE, e.what());
        return VAN_IMG_ERR_NO_SPACE;
    } catch (const OtherImage &e) {
        set_error(err, VAN_IMG_ERR_OTHER_IMAGE, e.what());
        return VAN_IMG_ERR_OTHER_IMAGE;
    } catch (const Refused &e) {
        set_error(err, VAN_IMG_ERR_ARGUMENT, e.what());
        return VAN_IMG_ERR_ARGUMENT;
    } catch (const NoSuchSnapshot &e) {
        set_error(err, VAN_IMG_ERR_ARGUMENT, e.what());
        return VAN_IMG_ERR_ARGUMENT;
    } catch (const std::bad_alloc &) {
        set_error(err, VAN_IMG_ERR_FAILED, "out of memory");
        return VAN_IMG_ERR_FAILED;
    } catch (const std::exception &e) {
        set_error(err, VAN_IMG_ERR_FAILED, e.what());
        return VAN_IMG_ERR_FAILED;
    } catch (...) {
        set_error(err, VAN_IMG_ERR_FAILED, "unknown error");
        return VAN_IMG_ERR_FAILED;
    }
}

Progress wrap(van_img_progress_fn fn, void *ctx)
{
    if (!fn)
        return {};
    return [fn, ctx](std::string_view stage, std::uint64_t done, std::uint64_t total) {
        std::string s(stage);
        return fn(ctx, s.c_str(), done, total);
    };
}

int copy_out(const std::string &s, char *buf, std::size_t len, van_img_error *err)
{
    if (!buf || len <= s.size()) {
        set_error(err, VAN_IMG_ERR_SPACE, "output buffer too small");
        return VAN_IMG_ERR_SPACE;
    }
    std::memcpy(buf, s.c_str(), s.size() + 1);
    return VAN_IMG_OK;
}

const van_img_catalog::Info &info_of(van_img_catalog *c, const Package &p)
{
    auto [it, fresh] = c->infos.try_emplace(&p);
    van_img_catalog::Info &k = it->second;
    if (fresh) {
        try {
            k.android = android_release_name(p.api.major);
            k.tag = p.tag_id();
            for (const auto &t : p.tags)
                if (t.id == k.tag)
                    k.tag_display = t.display;
            if (const Archive *a = p.archive()) {
                k.url = a->url;
                k.sha1 = a->sha1;
                k.size = a->size;
            }
            k.store_id = p.store_id();
            Support s = classify(p, c->profiles);
            k.profile_id = s.profile_id;
            k.reason = s.reason;
            k.tier = s.tier;
        } catch (...) {
            c->infos.erase(it);
            throw;
        }
    }
    return k;
}

void fill(van_img_catalog *c, const Package &p, van_img_package_info *out)
{
    const van_img_catalog::Info &k = info_of(c, p);
    std::memset(out, 0, sizeof *out);
    out->path = p.path.c_str();
    out->platform = p.platform.c_str();
    out->tag = k.tag.c_str();
    out->tag_display = k.tag_display.c_str();
    out->abi = p.abi.c_str();
    out->api_level = p.api.text.c_str();
    out->android = k.android.c_str();
    out->codename = p.codename.c_str();
    out->display_name = p.display_name.c_str();
    out->vendor = p.vendor_id.c_str();
    out->license_id = p.license_id.c_str();
    out->channel = p.channel_ref.c_str();
    out->site = p.site.c_str();
    out->url = k.url.c_str();
    out->sha1 = k.sha1.c_str();
    out->store_id = k.store_id.c_str();
    out->api_major = p.api.major;
    out->api_minor = p.api.minor;
    out->extension_level = p.extension_level;
    out->revision = p.revision;
    out->channel_index = p.channel;
    out->page_size = p.page_size();
    out->size = k.size;
    out->preview = p.is_preview();
    out->license_warning = license_needs_warning(p.license_id);
    out->tier = k.tier;
    out->profile_id = k.profile_id.c_str();
    out->support_reason = k.reason.c_str();
}

bool fits(const std::string &s, const char *buf, std::size_t len)
{
    return !buf || len > s.size();
}

} // namespace

extern "C" {

int van_img_api_version(void) { return VAN_IMG_API_VERSION; }

const char *van_img_android_release_name(int api_major)
{
    static const std::deque<std::string> names = [] {
        std::deque<std::string> d;
        for (int i = 0; i < 64; i++)
            d.push_back(android_release_name(i));
        return d;
    }();
    if (api_major < 0 || api_major >= int(names.size()))
        return "";
    return names[std::size_t(api_major)].c_str();
}

void van_img_sha1_hex(const void *data, size_t len, char out[41])
{
    Sha1 h;
    h.update(data, len);
    std::string s = h.hex_digest();
    std::memcpy(out, s.c_str(), 41);
}

van_img_profiles *van_img_profiles_load(const char *dir, van_img_error *err)
{
    van_img_profiles *p = nullptr;
    if (!dir) {
        set_error(err, VAN_IMG_ERR_ARGUMENT, "no directory");
        return nullptr;
    }
    guarded(err, [&] { p = new van_img_profiles{ProfileSet::load_dir(dir)}; });
    return p;
}

void van_img_profiles_free(van_img_profiles *profiles) { delete profiles; }

bool van_img_profile_default(const van_img_profiles *profiles, const char *profile_id, const char *key,
                             int64_t *out)
{
    if (!profiles || !profile_id || !key || !out)
        return false;
    const Profile *p = profiles->set.by_id(profile_id);
    std::string k = std::string("defaults.") + key;
    if (!p || !p->has(k))
        return false;
    try {
        *out = p->get_int(k, 0);
    } catch (const std::exception &) {
        return false;
    }
    return true;
}

bool van_img_profile_has_option(const van_img_profiles *profiles, const char *profile_id, const char *option)
{
    if (!profiles || !profile_id || !option)
        return false;
    const Profile *p = profiles->set.by_id(profile_id);
    std::string k = std::string("options.") + option;
    if (!p || !p->has(k))
        return false;
    try {
        return !parse_option_effects(p->get(k)).empty();
    } catch (const std::exception &) {
        return false;
    }
}

van_img_catalog *van_img_catalog_new(void) { return new (std::nothrow) van_img_catalog(); }

void van_img_catalog_free(van_img_catalog *cat) { delete cat; }

const char *van_img_site_list_name(size_t i)
{
    constexpr std::size_t n = sizeof kSiteLists / sizeof kSiteLists[0];
    return i < n ? kSiteLists[i].data() : nullptr;
}

const char *van_img_default_base_url(void) { return kGoogleRepositoryBase.data(); }

int van_img_catalog_add_site_list(van_img_catalog *cat, const char *list_url, const void *xml,
                                  size_t len, van_img_error *err)
{
    if (!cat || !list_url || (!xml && len)) {
        set_error(err, VAN_IMG_ERR_ARGUMENT, "invalid argument");
        return VAN_IMG_ERR_ARGUMENT;
    }
    return guarded(err, [&] {
        auto sites = parse_site_list(std::string_view(static_cast<const char *>(xml), len), list_url);
        for (auto &s : sites)
            cat->sites.push_back(std::move(s));
    });
}

size_t van_img_catalog_site_count(const van_img_catalog *cat) { return cat ? cat->sites.size() : 0; }

const char *van_img_catalog_site_url(const van_img_catalog *cat, size_t i)
{
    return cat && i < cat->sites.size() ? cat->sites[i].url.c_str() : nullptr;
}

int van_img_catalog_add_index(van_img_catalog *cat, const char *index_url, const void *xml,
                              size_t len, van_img_error *err)
{
    if (!cat || !index_url || (!xml && len)) {
        set_error(err, VAN_IMG_ERR_ARGUMENT, "invalid argument");
        return VAN_IMG_ERR_ARGUMENT;
    }
    return guarded(err, [&] {
        cat->results.clear();
        cat->infos.clear();
        std::size_t before = cat->cat.skipped().size();
        cat->cat.add_index(std::string_view(static_cast<const char *>(xml), len), index_url);
        const auto &sk = cat->cat.skipped();
        for (std::size_t i = before; i < sk.size(); i++)
            cat->skipped.push_back(sk[i].path + " r" + std::to_string(sk[i].revision) + " (" +
                                   sk[i].index_url + "): " + sk[i].reason);
    });
}

size_t van_img_catalog_skipped_count(const van_img_catalog *cat) { return cat ? cat->skipped.size() : 0; }

const char *van_img_catalog_skipped(const van_img_catalog *cat, size_t i)
{
    return cat && i < cat->skipped.size() ? cat->skipped[i].c_str() : nullptr;
}

void van_img_catalog_substitute_base(van_img_catalog *cat, const char *mirror_base_url)
{
    if (cat && mirror_base_url && *mirror_base_url) {
        cat->infos.clear();
        cat->cat.substitute_base(mirror_base_url);
    }
}

void van_img_catalog_set_profiles(van_img_catalog *cat, const van_img_profiles *profiles)
{
    if (cat) {
        cat->infos.clear();
        cat->profiles = profiles ? &profiles->set : nullptr;
    }
}

void van_img_filter_init(van_img_filter *f)
{
    if (!f)
        return;
    std::memset(f, 0, sizeof *f);
    f->abi = "arm64-v8a";
    f->page_size = 4096;
    f->include_previews = false;
    f->max_channel = 3;
    f->latest_only = true;
}

size_t van_img_catalog_select(van_img_catalog *cat, const van_img_filter *f)
{
    if (!cat)
        return 0;
    try {
        Filter filter;
        van_img_filter def;
        if (!f) {
            van_img_filter_init(&def);
            f = &def;
        }
        filter.abi = f->abi ? f->abi : "";
        filter.page_size = f->page_size;
        filter.include_previews = f->include_previews;
        filter.max_channel = f->max_channel;
        if (f->tag && *f->tag)
            filter.tags.push_back(f->tag);
        if (f->api)
            filter.api = f->api;
        filter.latest_only = f->latest_only;
        cat->results = cat->cat.select(filter);
        if (f->supported_only) {
            std::vector<const Package *> keep;
            for (const Package *p : cat->results)
                if (info_of(cat, *p).tier > 0)
                    keep.push_back(p);
            cat->results = std::move(keep);
        }
    } catch (...) {
        cat->results.clear();
    }
    return cat->results.size();
}

bool van_img_catalog_result(van_img_catalog *cat, size_t i, van_img_package_info *out)
{
    if (!cat || !out || i >= cat->results.size())
        return false;
    try {
        fill(cat, *cat->results[i], out);
        return true;
    } catch (...) {
        return false;
    }
}

bool van_img_catalog_default(van_img_catalog *cat, van_img_package_info *out)
{
    if (!cat || !out)
        return false;
    try {
        const Package *p = cat->cat.default_package(cat->profiles);
        if (!p)
            return false;
        fill(cat, *p, out);
        return true;
    } catch (...) {
        return false;
    }
}

bool van_img_catalog_find(van_img_catalog *cat, const char *path, int revision,
                          van_img_package_info *out)
{
    if (!cat || !path || !out)
        return false;
    try {
        const Package *p = cat->cat.find(path, revision);
        if (!p)
            return false;
        fill(cat, *p, out);
        return true;
    } catch (...) {
        return false;
    }
}

const char *van_img_catalog_license_text(const van_img_catalog *cat, const char *license_id)
{
    if (!cat || !license_id)
        return nullptr;
    const std::string *t = cat->cat.license_text(license_id);
    return t ? t->c_str() : nullptr;
}

size_t van_img_license_warning(const char *license_id, char *buf, size_t buf_len)
{
    if (!license_id)
        return 0;
    std::string w = license_warning(license_id);
    if (buf && buf_len) {
        std::size_t n = std::min(w.size(), buf_len - 1);
        std::memcpy(buf, w.data(), n);
        buf[n] = '\0';
    }
    return w.size();
}

int van_img_verify_file(const char *path, const char *sha1_hex, uint64_t size,
                        van_img_progress_fn progress, void *ctx, van_img_error *err)
{
    if (!path || !sha1_hex) {
        set_error(err, VAN_IMG_ERR_ARGUMENT, "invalid argument");
        return VAN_IMG_ERR_ARGUMENT;
    }
    return guarded(err, [&] { verify_file(path, sha1_hex, size, wrap(progress, ctx)); });
}

int van_img_install(const van_img_install_args *args, van_img_progress_fn progress, void *ctx,
                    char *out_dir, size_t out_dir_len, van_img_error *err)
{
    if (!args || !args->source || !args->store_dir) {
        set_error(err, VAN_IMG_ERR_ARGUMENT, "source and store_dir are required");
        return VAN_IMG_ERR_ARGUMENT;
    }
    if (out_dir && !out_dir_len) {
        set_error(err, VAN_IMG_ERR_ARGUMENT, "out_dir_len is 0");
        return VAN_IMG_ERR_ARGUMENT;
    }
    std::string dir;
    bool space = false;
    int rc = guarded(err, [&] {
        InstallRequest req;
        req.source = args->source;
        req.store = args->store_dir;
        if (args->package_path && !args->catalog)
            throw Error("package_path needs the catalog");
        if (args->catalog && args->package_path) {
            const Package *p = args->catalog->cat.find(args->package_path, args->revision);
            if (!p)
                throw Error(std::string("package ") + args->package_path + " is not in the catalog");
            req.package = *p;
            if (const Archive *a = p->archive()) {
                req.expected_sha1 = a->sha1;
                req.expected_size = a->size;
            }
        }
        if (args->expected_sha1 && *args->expected_sha1)
            req.expected_sha1 = args->expected_sha1;
        if (args->expected_size)
            req.expected_size = args->expected_size;
        if (args->license_sha1)
            req.license_sha1 = args->license_sha1;
        req.profiles = args->profiles ? &args->profiles->set : nullptr;
        req.replace = args->replace;
        req.allow_unverified = args->allow_unverified;
        if (out_dir && !fits(install_target(req).string(), out_dir, out_dir_len)) {
            space = true;
            return;
        }
        dir = install(req, wrap(progress, ctx)).dir.string();
    });
    if (rc != VAN_IMG_OK)
        return rc;
    if (space || !fits(dir, out_dir, out_dir_len)) {
        set_error(err, VAN_IMG_ERR_SPACE, "out_dir is too small for the installed directory");
        return VAN_IMG_ERR_SPACE;
    }
    return out_dir ? copy_out(dir, out_dir, out_dir_len, err) : VAN_IMG_OK;
}

int van_img_license_record(const char *store_dir, const char *license_id, const char *text_sha1,
                           van_img_error *err)
{
    if (!store_dir || !license_id || !text_sha1) {
        set_error(err, VAN_IMG_ERR_ARGUMENT, "store_dir, license_id and text_sha1 are required");
        return VAN_IMG_ERR_ARGUMENT;
    }
    return guarded(err, [&] { record_license(store_dir, license_id, text_sha1); });
}

bool van_img_license_accepted(const char *store_dir, const char *license_id, const char *text_sha1)
{
    if (!store_dir || !license_id || !text_sha1)
        return false;
    try {
        return license_accepted(store_dir, license_id, text_sha1);
    } catch (...) {
        return false;
    }
}

van_img_store *van_img_store_open(const char *store_dir, const van_img_profiles *profiles,
                                  van_img_error *err)
{
    if (!store_dir) {
        set_error(err, VAN_IMG_ERR_ARGUMENT, "no store directory");
        return nullptr;
    }
    van_img_store *st = nullptr;
    guarded(err, [&] {
        auto s = std::make_unique<van_img_store>();
        s->root = store_dir;
        for (auto &img : list_installed(store_dir)) {
            van_img_store::Entry e;
            e.support = Support{img.manifest.tier, img.manifest.profile, img.manifest.support_reason};
            if (profiles) {
                try {
                    e.support = classify(img.manifest, &profiles->set);
                } catch (const Error &x) {
                    e.support = Support{0, {}, x.what()};
                }
            }
            e.dir = img.dir.string();
            e.image = std::move(img);
            s->entries.push_back(std::move(e));
        }
        st = s.release();
    });
    return st;
}

void van_img_store_free(van_img_store *store) { delete store; }

size_t van_img_store_count(const van_img_store *store) { return store ? store->entries.size() : 0; }

bool van_img_store_image(const van_img_store *store, size_t i, van_img_installed_info *out)
{
    if (!store || !out || i >= store->entries.size() || store->entries[i].removed)
        return false;
    const auto &e = store->entries[i];
    const Manifest &m = e.image.manifest;
    std::memset(out, 0, sizeof *out);
    out->dir = e.dir.c_str();
    out->package_path = m.package_path.c_str();
    out->store_id = m.store_id.c_str();
    out->api_level = m.api_level.c_str();
    out->android = m.android.c_str();
    out->tag = m.tag.c_str();
    out->abi = m.abi.c_str();
    out->license_id = m.license_id.c_str();
    out->license_sha1 = m.license_sha1.c_str();
    out->source_kind = m.source_kind.c_str();
    out->source_sha1 = m.source_sha1.c_str();
    out->profile_id = e.support.profile_id.c_str();
    out->support_reason = e.support.reason.c_str();
    out->revision = m.revision;
    out->api_major = m.api_major;
    out->api_minor = m.api_minor;
    out->page_size = m.page_size;
    out->tier = e.support.tier;
    out->preview = m.preview;
    out->verified = m.source_verified;
    out->source_size = m.source_size;
    return true;
}

int van_img_store_remove(van_img_store *store, size_t i, van_img_error *err)
{
    if (!store || i >= store->entries.size() || store->entries[i].removed) {
        set_error(err, VAN_IMG_ERR_ARGUMENT, "no such image");
        return VAN_IMG_ERR_ARGUMENT;
    }
    return guarded(err, [&] {
        remove_installed(store->root, store->entries[i].image.dir);
        store->entries[i].removed = true;
    });
}

int van_img_store_clean_partials(const char *store_dir, size_t *removed, van_img_error *err)
{
    if (removed)
        *removed = 0;
    if (!store_dir) {
        set_error(err, VAN_IMG_ERR_ARGUMENT, "no store directory");
        return VAN_IMG_ERR_ARGUMENT;
    }
    return guarded(err, [&] {
        std::size_t n = clean_partials(store_dir);
        if (removed)
            *removed = n;
    });
}

int van_img_prepare(const van_img_prepare_args *args, van_img_progress_fn progress, void *ctx,
                    char *boot_json, size_t boot_json_len, van_img_error *err)
{
    if (!args || !args->installed_dir || !args->out_dir || !args->profiles) {
        set_error(err, VAN_IMG_ERR_ARGUMENT, "installed_dir, out_dir and profiles are required");
        return VAN_IMG_ERR_ARGUMENT;
    }
    if (args->prop_count && (!args->prop_keys || !args->prop_values)) {
        set_error(err, VAN_IMG_ERR_ARGUMENT, "prop_keys/prop_values missing");
        return VAN_IMG_ERR_ARGUMENT;
    }
    if (args->debug_prop_count && (!args->debug_prop_keys || !args->debug_prop_values)) {
        set_error(err, VAN_IMG_ERR_ARGUMENT, "debug_prop_keys/debug_prop_values missing");
        return VAN_IMG_ERR_ARGUMENT;
    }
    if (boot_json && !boot_json_len) {
        set_error(err, VAN_IMG_ERR_ARGUMENT, "boot_json_len is 0");
        return VAN_IMG_ERR_ARGUMENT;
    }
    std::string path;
    bool space = false;
    int rc = guarded(err, [&] {
        std::string target = (std::filesystem::absolute(args->out_dir) / kBootJsonName).string();
        if (!fits(target, boot_json, boot_json_len)) {
            space = true;
            return;
        }
        PrepareSettings s;
        s.ram_mib = args->ram_mib;
        s.userdata_mib = args->userdata_mib;
        if (args->serial)
            s.serial = args->serial;
        if (args->skin)
            s.skin = args->skin;
        s.lcd_density = args->lcd_density;
        if (args->adb_pubkey)
            s.adb_pubkey = args->adb_pubkey;
        if (args->avd_name)
            s.avd_name = args->avd_name;
        if (args->timezone)
            s.timezone = args->timezone;
        for (std::size_t i = 0; i < args->prop_count; i++)
            s.props[args->prop_keys[i] ? args->prop_keys[i] : ""] =
                args->prop_values[i] ? args->prop_values[i] : "";
        s.reset_data = args->reset_data;
        if (args->selinux)
            s.selinux = args->selinux;
        s.no_boot_animation = args->no_boot_animation;
        s.host_codecs = args->host_codecs;
        s.vulkan = args->vulkan;
        s.hw_timeout_multiplier = args->hw_timeout_multiplier;
        for (std::size_t i = 0; i < args->debug_prop_count; i++)
            s.debug_props[args->debug_prop_keys[i] ? args->debug_prop_keys[i] : ""] =
                args->debug_prop_values[i] ? args->debug_prop_values[i] : "";
        path = prepare(args->installed_dir, args->out_dir, args->profiles->set, s,
                       wrap(progress, ctx))
                   .boot_json.string();
    });
    if (rc != VAN_IMG_OK)
        return rc;
    if (space || !fits(path, boot_json, boot_json_len)) {
        set_error(err, VAN_IMG_ERR_SPACE, "boot_json is too small for the path of boot.json");
        return VAN_IMG_ERR_SPACE;
    }
    return boot_json ? copy_out(path, boot_json, boot_json_len, err) : VAN_IMG_OK;
}

van_img_snapshots *van_img_snapshots_open(const char *instance_dir, van_img_error *err)
{
    if (!instance_dir) {
        set_error(err, VAN_IMG_ERR_ARGUMENT, "no instance directory");
        return nullptr;
    }
    van_img_snapshots *out = nullptr;
    guarded(err, [&] {
        auto l = std::make_unique<van_img_snapshots>();
        l->list = list_snapshots(instance_dir, &l->problems);
        out = l.release();
    });
    return out;
}

void van_img_snapshots_free(van_img_snapshots *list) { delete list; }

size_t van_img_snapshots_count(const van_img_snapshots *list) { return list ? list->list.size() : 0; }

bool van_img_snapshots_get(const van_img_snapshots *list, size_t i, van_img_snapshot_info *out)
{
    if (!list || !out || i >= list->list.size())
        return false;
    const Snapshot &s = list->list[i];
    std::memset(out, 0, sizeof *out);
    out->id = s.id.c_str();
    out->name = s.name.c_str();
    out->store_id = s.store_id.c_str();
    out->package_path = s.package.c_str();
    out->serial = s.serial.c_str();
    out->creator = s.creator.c_str();
    out->created = s.created;
    out->revision = s.revision;
    out->cloned = s.cloned;
    out->size = s.size();
    out->allocated = s.allocated();
    out->file_count = s.files.size();
    return true;
}

bool van_img_snapshots_file(const van_img_snapshots *list, size_t i, size_t j, const char **name,
                            uint64_t *size)
{
    if (!list || i >= list->list.size() || j >= list->list[i].files.size())
        return false;
    const SnapshotFile &f = list->list[i].files[j];
    if (name)
        *name = f.name.c_str();
    if (size)
        *size = f.size;
    return true;
}

size_t van_img_snapshots_problem_count(const van_img_snapshots *list)
{
    return list ? list->problems.size() : 0;
}

const char *van_img_snapshots_problem(const van_img_snapshots *list, size_t i)
{
    return list && i < list->problems.size() ? list->problems[i].c_str() : nullptr;
}

int van_img_snapshot_create(const char *instance_dir, const char *name, const char *creator,
                            van_img_progress_fn progress, void *ctx, char *id_out, size_t id_out_len,
                            van_img_error *err)
{
    if (!instance_dir) {
        set_error(err, VAN_IMG_ERR_ARGUMENT, "no instance directory");
        return VAN_IMG_ERR_ARGUMENT;
    }
    // an id has at most 64 characters
    if (id_out && id_out_len < VAN_IMG_SNAPSHOT_ID_SIZE) {
        set_error(err, VAN_IMG_ERR_SPACE,
                  ("id_out is too small (" + std::to_string(VAN_IMG_SNAPSHOT_ID_SIZE) + " bytes are needed)").c_str());
        return VAN_IMG_ERR_SPACE;
    }
    std::string id;
    int rc = guarded(err, [&] {
        SnapshotOptions o;
        if (name)
            o.name = name;
        if (creator)
            o.creator = creator;
        id = create_snapshot(instance_dir, o, wrap(progress, ctx)).id;
    });
    if (rc != VAN_IMG_OK)
        return rc;
    return id_out ? copy_out(id, id_out, id_out_len, err) : VAN_IMG_OK;
}

int van_img_snapshot_restore(const char *instance_dir, const char *id, van_img_progress_fn progress,
                             void *ctx, van_img_error *err)
{
    if (!instance_dir || !id) {
        set_error(err, VAN_IMG_ERR_ARGUMENT, "instance_dir and id are required");
        return VAN_IMG_ERR_ARGUMENT;
    }
    return guarded(err, [&] { restore_snapshot(instance_dir, id, wrap(progress, ctx)); });
}

int van_img_snapshot_check(const char *instance_dir, const char *id, van_img_error *err)
{
    if (!instance_dir || !id) {
        set_error(err, VAN_IMG_ERR_ARGUMENT, "instance_dir and id are required");
        return VAN_IMG_ERR_ARGUMENT;
    }
    return guarded(err, [&] { check_snapshot(instance_dir, id); });
}

int van_img_snapshot_rename(const char *instance_dir, const char *id, const char *name, van_img_error *err)
{
    if (!instance_dir || !id || !name) {
        set_error(err, VAN_IMG_ERR_ARGUMENT, "instance_dir, id and name are required");
        return VAN_IMG_ERR_ARGUMENT;
    }
    return guarded(err, [&] { rename_snapshot(instance_dir, id, name); });
}

int van_img_snapshot_delete(const char *instance_dir, const char *id, van_img_error *err)
{
    if (!instance_dir || !id) {
        set_error(err, VAN_IMG_ERR_ARGUMENT, "instance_dir and id are required");
        return VAN_IMG_ERR_ARGUMENT;
    }
    return guarded(err, [&] { delete_snapshot(instance_dir, id); });
}

int van_img_snapshot_usage(const char *instance_dir, const char *id, uint64_t *allocated,
                           int64_t *private_bytes, van_img_error *err)
{
    if (!instance_dir || !id) {
        set_error(err, VAN_IMG_ERR_ARGUMENT, "instance_dir and id are required");
        return VAN_IMG_ERR_ARGUMENT;
    }
    return guarded(err, [&] {
        SnapshotUsage u = snapshot_usage(instance_dir, id);
        if (allocated)
            *allocated = u.allocated;
        if (private_bytes)
            *private_bytes = u.private_bytes;
    });
}

int van_img_mkext4(const char *path, uint64_t size_bytes, const char *label, van_img_error *err)
{
    if (!path) {
        set_error(err, VAN_IMG_ERR_ARGUMENT, "no path");
        return VAN_IMG_ERR_ARGUMENT;
    }
    return guarded(err, [&] {
        Ext4Options o;
        o.size_bytes = size_bytes;
        if (label)
            o.label = label;
        make_ext4(path, o);
    });
}

int van_img_userdata_get(const char *instance_dir, van_img_userdata_info *out, van_img_error *err)
{
    if (!instance_dir || !out) {
        set_error(err, VAN_IMG_ERR_ARGUMENT, "invalid argument");
        return VAN_IMG_ERR_ARGUMENT;
    }
    *out = van_img_userdata_info{};
    return guarded(err, [&] {
        const UserdataState s = userdata_state(instance_dir);
        out->exists = s.exists;
        out->size = s.size;
        out->allocated = s.allocated;
        out->backup = s.backup;
        out->fixed = s.fixed;
        out->no_root = s.no_root;
        out->available = s.available;
        out->max_size = s.max_size;
        out->margin = kUserdataGrowMargin;
        out->grow_max_attempts = kUserdataGrowAttempts;
        if (s.grow) {
            out->grow_pending = true;
            out->grow_failed = s.grow->failed();
            out->grow_attempts = s.grow->attempts;
            out->grow_from = s.grow->from_bytes;
            out->grow_to = s.grow->to_bytes;
            out->grow_fs_bytes = s.grow->fs_bytes;
            out->grow_resized = s.grow->resized;
            out->grow_cancel_size = s.grow->cancel_size(s.size);
            out->grow_requested_at = s.grow->requested_at;
            std::snprintf(out->grow_error, sizeof out->grow_error, "%s", s.grow->error.c_str());
            std::snprintf(out->grow_reason, sizeof out->grow_reason, "%s", s.grow->reason.c_str());
        }
    });
}

int van_img_userdata_grow(const char *instance_dir, uint64_t new_size, uint32_t flags, uint64_t *out_size,
                          van_img_error *err)
{
    if (!instance_dir || (flags & ~VAN_IMG_GROW_NO_BACKUP)) {
        set_error(err, VAN_IMG_ERR_ARGUMENT, "invalid argument");
        return VAN_IMG_ERR_ARGUMENT;
    }
    return guarded(err, [&] {
        GrowOptions o;
        o.no_backup = (flags & VAN_IMG_GROW_NO_BACKUP) != 0;
        const std::uint64_t size = grow_userdata(instance_dir, new_size, o);
        if (out_size)
            *out_size = size;
    });
}

int van_img_userdata_grow_retry(const char *instance_dir, van_img_error *err)
{
    if (!instance_dir) {
        set_error(err, VAN_IMG_ERR_ARGUMENT, "invalid argument");
        return VAN_IMG_ERR_ARGUMENT;
    }
    return guarded(err, [&] { retry_userdata_grow(instance_dir); });
}

int van_img_userdata_grow_cancel(const char *instance_dir, bool restore, van_img_error *err)
{
    if (!instance_dir) {
        set_error(err, VAN_IMG_ERR_ARGUMENT, "invalid argument");
        return VAN_IMG_ERR_ARGUMENT;
    }
    return guarded(err, [&] { cancel_userdata_grow(instance_dir, restore); });
}

} // extern "C"

// SPDX-License-Identifier: GPL-2.0-or-later
//
// SDK repository indexes: site lists and sys-img2 indexes (schemas 1..5).
#include "van/images/catalog.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <set>

#include "errors.hpp"
#include "van/images/profile.hpp"
#include "xml.hpp"

namespace van::images {

namespace {

std::string url_directory(std::string_view url)
{
    auto q = url.find_first_of("?#");
    if (q != std::string_view::npos)
        url = url.substr(0, q);
    auto slash = url.rfind('/');
    return slash == std::string_view::npos ? std::string() : std::string(url.substr(0, slash + 1));
}

std::string resolve_url(std::string_view base_doc_url, std::string_view rel)
{
    std::string r = xml::trim(rel);
    if (r.find("://") != std::string::npos)
        return r;
    if (!r.empty() && r[0] == '/') {
        auto scheme = base_doc_url.find("://");
        if (scheme == std::string_view::npos)
            return r;
        auto host_end = base_doc_url.find('/', scheme + 3);
        return std::string(base_doc_url.substr(0, host_end)) + r;
    }
    std::string dir = url_directory(base_doc_url);
    auto scheme = dir.find("://");
    std::size_t root_end = scheme == std::string::npos ? 0 : dir.find('/', scheme + 3);
    if (root_end == std::string::npos)
        root_end = dir.size();
    for (;;) {
        if (r.rfind("./", 0) == 0) {
            r.erase(0, 2);
        } else if (r.rfind("../", 0) == 0) {
            r.erase(0, 3);
            if (dir.size() > root_end + 1)
                dir.erase(dir.rfind('/', dir.size() - 2) + 1);
        } else {
            break;
        }
    }
    return dir + r;
}

int to_int(const std::string &s, int fallback = 0)
{
    int v = 0;
    auto [p, ec] = std::from_chars(s.data(), s.data() + s.size(), v);
    return (ec == std::errc() && p == s.data() + s.size()) ? v : fallback;
}

std::uint64_t to_u64(const std::string &s)
{
    std::uint64_t v = 0;
    auto [p, ec] = std::from_chars(s.data(), s.data() + s.size(), v);
    if (ec != std::errc() || p != s.data() + s.size())
        throw Error("malformed size '" + s + "'");
    return v;
}

std::string lower(std::string s)
{
    for (auto &c : s)
        if (c >= 'A' && c <= 'Z')
            c = char(c - 'A' + 'a');
    return s;
}

int schema_version(const xml::Node &root)
{
    for (const auto &[k, v] : root.attrs) {
        if (k.rfind("xmlns", 0) != 0)
            continue;
        auto at = v.find("sys-img2/");
        if (at == std::string::npos)
            continue;
        return to_int(v.substr(at + 9), 0);
    }
    return 0;
}

std::string site_of(std::string_view index_url)
{
    std::string dir = url_directory(index_url);
    if (!dir.empty() && dir.back() == '/')
        dir.pop_back();
    // "sys-img/<dir>" whatever the base (Google's repository or a mirror).
    auto sysimg = dir.rfind("/sys-img/");
    if (sysimg != std::string::npos)
        return dir.substr(sysimg + 1);
    auto repo = dir.find("/repository/");
    if (repo != std::string::npos)
        return dir.substr(repo + 12);
    auto slash = dir.rfind('/');
    return slash == std::string::npos ? dir : dir.substr(slash + 1);
}

int channel_index(std::string_view ref)
{
    auto dash = ref.rfind('-');
    if (dash == std::string_view::npos)
        return 0;
    return to_int(std::string(ref.substr(dash + 1)), 0);
}

int tag_rank(const Package &p)
{
    std::string t = p.tag_id();
    if (t == "default")
        return 0;
    if (t == "google_apis")
        return 1;
    if (t == "google_apis_playstore")
        return 2;
    return 3;
}

} // namespace

bool Package::has_tag(std::string_view id) const
{
    for (const auto &t : tags)
        if (t.id == id)
            return true;
    return false;
}

std::uint32_t Package::page_size() const
{
    if (has_tag("page_size_16kb"))
        return 16384;
    auto ends = [&](std::string_view suf) {
        return path_tag.size() >= suf.size() &&
               path_tag.compare(path_tag.size() - suf.size(), suf.size(), suf) == 0;
    };
    return (ends("_ps16k") || ends("-ps16k")) ? 16384 : 4096;
}

bool Package::is_preview() const
{
    if (!codename.empty() || !canary_number.empty() || !beta_api_level.empty() || beta_number)
        return true;
    std::string pl = lower(platform);
    if (pl.find("-beta") != std::string::npos || pl.find("canary") != std::string::npos ||
        pl.find("preview") != std::string::npos)
        return true;
    if (license_id.find("preview") != std::string::npos)
        return true;
    return channel > 0;
}

std::string Package::tag_id() const
{
    for (const auto &t : tags)
        if (t.id != "page_size_16kb")
            return t.id;
    return path_tag;
}

std::string Package::store_id() const
{
    std::string s = platform + "_" + path_tag + "_" + abi;
    for (auto &c : s)
        if (!(std::isalnum(static_cast<unsigned char>(c)) || c == '.' || c == '-' || c == '_'))
            c = '_';
    return s;
}

const Archive *Package::archive() const
{
    for (std::string_view os : {"", "linux", "macosx"})
        for (const auto &a : archives)
            if (a.host_os == os)
                return &a;
    return archives.empty() ? nullptr : &archives.front();
}

std::vector<Site> parse_site_list(std::string_view text, std::string_view list_url)
{
    xml::Node root = xml::parse(text);
    if (root.local_name() != "site-list")
        throw Error("not an SDK site list (root <" + root.name + ">)");
    std::vector<Site> out;
    for (const xml::Node *site : root.children_named("site")) {
        std::string_view type = site->attr("type");
        std::string_view suffix = "sysImgSiteType";
        if (type.size() < suffix.size() ||
            type.substr(type.size() - suffix.size()) != suffix)
            continue;
        std::string url = site->child_text("url");
        if (url.empty())
            throw Error("site without <url> in site list");
        out.push_back({site->child_text("displayName"), resolve_url(list_url, url)});
    }
    return out;
}

namespace {

// One <remotePackage>. Throws Error for a package that cannot be used (no
// <type-details>, malformed API level, no usable archive); archives with
// other checksum kinds, patch-only archives and malformed archives are
// dropped, with the reason kept for the error message.
Package parse_package(const xml::Node &rp, const std::string &site, std::string_view index_url,
                      int schema, const std::vector<std::string> &seg)
{
    Package p;
    p.site = site;
    p.index_url = std::string(index_url);
    p.schema = schema;
    p.path = std::string(rp.attr("path"));
    p.platform = seg[1];
    p.path_tag = seg[2];
    p.abi = seg[3];
    if (const xml::Node *rev = rp.child("revision"))
        p.revision = to_int(rev->child_text("major"));

    const xml::Node *td = rp.child("type-details");
    if (!td)
        throw Error("no <type-details>");
    std::string api = td->child_text("api-level");
    if (api.empty())
        throw Error("no <api-level>");
    p.api = ApiLevel::parse(api);
    p.codename = td->child_text("codename");
    p.extension_level = to_int(td->child_text("extension-level"));
    std::string base = td->child_text("base-extension");
    p.base_extension = base.empty() || base == "true";
    p.canary_number = td->child_text("canary-number");
    p.beta_api_level = td->child_text("beta-api-level");
    p.beta_number = to_int(td->child_text("beta-number"));
    for (const xml::Node *t : td->children_named("tag"))
        p.tags.push_back({t->child_text("id"), t->child_text("display")});
    if (p.tags.empty())
        p.tags.push_back({p.path_tag, {}});
    if (const xml::Node *v = td->child("vendor")) {
        p.vendor_id = v->child_text("id");
        p.vendor_display = v->child_text("display");
    }
    std::string abi = td->child_text("abi");
    if (!abi.empty())
        p.abi = abi;
    for (const xml::Node *a : td->children_named("abis"))
        p.abis.push_back(xml::trim(a->text));
    for (const xml::Node *a : td->children_named("translatedAbis"))
        p.translated_abis.push_back(xml::trim(a->text));

    p.display_name = rp.child_text("display-name");
    if (const xml::Node *ul = rp.child("uses-license"))
        p.license_id = std::string(ul->attr("ref"));
    if (const xml::Node *ch = rp.child("channelRef"))
        p.channel_ref = std::string(ch->attr("ref"));
    if (p.channel_ref.empty())
        p.channel_ref = "channel-0";
    p.channel = channel_index(p.channel_ref);
    if (const xml::Node *deps = rp.child("dependencies")) {
        for (const xml::Node *d : deps->children_named("dependency")) {
            if (d->attr("path") != "emulator")
                continue;
            if (const xml::Node *mr = d->child("min-revision")) {
                std::string v = mr->child_text("major");
                for (const char *part : {"minor", "micro"}) {
                    std::string x = mr->child_text(part);
                    if (!x.empty())
                        v += "." + x;
                }
                p.emulator_min = v;
            }
        }
    }
    std::vector<std::string> dropped;
    if (const xml::Node *archives = rp.child("archives")) {
        for (const xml::Node *ar : archives->children_named("archive")) {
            const xml::Node *complete = ar->child("complete");
            if (!complete) {
                dropped.push_back("patch archive");   // not used for system images
                continue;
            }
            try {
                Archive a;
                a.host_os = ar->child_text("host-os");
                a.size = to_u64(complete->child_text("size"));
                const xml::Node *ck = complete->child("checksum");
                if (!ck)
                    throw Error("archive without checksum");
                std::string type(ck->attr("type"));
                if (!type.empty() && type != "sha1")
                    throw Error("checksum type '" + type + "' (only SHA-1 is used)");
                a.sha1 = lower(xml::trim(ck->text));
                if (a.sha1.size() != 40 ||
                    a.sha1.find_first_not_of("0123456789abcdef") != std::string::npos)
                    throw Error("malformed SHA-1 '" + a.sha1 + "'");
                a.url = resolve_url(index_url, complete->child_text("url"));
                if (a.url.empty() || a.url.back() == '/')
                    throw Error("archive without <url>");
                p.archives.push_back(std::move(a));
            } catch (const Error &e) {
                dropped.push_back(e.what());
            }
        }
    }
    if (p.archives.empty()) {
        std::string why = "no usable archive";
        for (std::size_t i = 0; i < dropped.size(); i++)
            why += (i ? "; " : " (") + dropped[i];
        if (!dropped.empty())
            why += ")";
        throw Error(why);
    }
    return p;
}

} // namespace

void Catalog::add_index(std::string_view text, std::string_view index_url)
{
    as_error([&] {
        // Parsed completely before anything is added: a failing index leaves the
        // catalog unchanged.
        xml::Node root = xml::parse(text);
        if (root.local_name() != "sdk-sys-img")
            throw Error("not a system-image index (root <" + root.name + ">)");
        int schema = schema_version(root);
        std::string site = site_of(index_url);

        std::vector<std::pair<std::string, std::string>> licenses;
        for (const xml::Node *lic : root.children_named("license")) {
            std::string id(lic->attr("id"));
            if (!id.empty())
                licenses.emplace_back(id, lic->text);
        }

        std::set<std::pair<std::string, int>> known;
        for (const auto &p : packages_)
            known.emplace(p.path, p.revision);

        std::vector<Package> added;
        std::vector<SkippedPackage> skipped;
        for (const xml::Node *rp : root.children_named("remotePackage")) {
            std::string path(rp->attr("path"));
            int revision = 0;
            if (const xml::Node *rev = rp->child("revision"))
                revision = to_int(rev->child_text("major"));
            if (path.empty()) {
                skipped.push_back({path, revision, std::string(index_url), "remotePackage without path"});
                continue;
            }
            std::vector<std::string> seg;
            for (std::size_t start = 0;;) {
                auto semi = path.find(';', start);
                seg.push_back(path.substr(start, semi == std::string::npos ? std::string::npos
                                                                           : semi - start));
                if (semi == std::string::npos)
                    break;
                start = semi + 1;
            }
            if (seg.size() != 4 || seg[0] != "system-images")
                continue;   // not a system image (legacy add-ons share the schema family)
            try {
                Package p = parse_package(*rp, site, index_url, schema, seg);
                if (!known.emplace(p.path, p.revision).second)
                    continue;
                added.push_back(std::move(p));
            } catch (const Error &e) {
                skipped.push_back({path, revision, std::string(index_url), e.what()});
            }
        }

        packages_.reserve(packages_.size() + added.size());
        skipped_.reserve(skipped_.size() + skipped.size());
        // try_emplace keeps the texts handed out by license_text() in place.
        for (auto &[id, text] : licenses)
            licenses_.try_emplace(std::move(id), std::move(text));
        for (auto &p : added)
            packages_.push_back(std::move(p));
        for (auto &s : skipped)
            skipped_.push_back(std::move(s));
    });
}

void Catalog::substitute_base(std::string_view to, std::string_view from)
{
    std::string target(to);
    if (!target.empty() && target.back() != '/')
        target.push_back('/');
    std::string source(from);
    if (!source.empty() && source.back() != '/')
        source.push_back('/');
    for (auto &p : packages_) {
        for (auto &a : p.archives)
            if (a.url.rfind(source, 0) == 0)
                a.url = target + a.url.substr(source.size());
        if (p.index_url.rfind(source, 0) == 0)
            p.index_url = target + p.index_url.substr(source.size());
    }
}

std::vector<const Package *> Catalog::select(const Filter &f) const
{
    ApiLevel want;
    bool want_minor = false;
    if (!f.api.empty()) {
        want = ApiLevel::parse(f.api);
        want_minor = f.api.find('.') != std::string::npos;
    }
    std::vector<const Package *> out;
    for (const auto &p : packages_) {
        if (!f.abi.empty() && p.abi != f.abi)
            continue;
        if (f.page_size && p.page_size() != f.page_size)
            continue;
        if (!f.include_previews && p.is_preview())
            continue;
        if (p.channel > f.max_channel)
            continue;
        if (!f.tags.empty()) {
            bool any = false;
            for (const auto &t : f.tags)
                any = any || p.has_tag(t) || p.path_tag == t;
            if (!any)
                continue;
        }
        if (!f.api.empty()) {
            if (p.api.major != want.major || (want_minor && p.api.minor != want.minor))
                continue;
        }
        out.push_back(&p);
    }
    if (f.latest_only) {
        std::vector<const Package *> latest;
        for (const Package *p : out) {
            auto it = std::find_if(latest.begin(), latest.end(),
                                   [&](const Package *q) { return q->path == p->path; });
            if (it == latest.end())
                latest.push_back(p);
            else if (p->revision > (*it)->revision)
                *it = p;
        }
        out = std::move(latest);
    }
    std::stable_sort(out.begin(), out.end(), [](const Package *a, const Package *b) {
        int c = compare(a->api, b->api);
        if (c != 0)
            return c > 0;
        if (a->platform != b->platform)
            return a->platform < b->platform;
        int ra = tag_rank(*a), rb = tag_rank(*b);
        if (ra != rb)
            return ra < rb;
        if (a->path != b->path)
            return a->path < b->path;
        return a->revision > b->revision;
    });
    return out;
}

const Package *Catalog::find(std::string_view path, int revision) const
{
    const Package *best = nullptr;
    for (const auto &p : packages_) {
        if (p.path != path)
            continue;
        if (revision > 0) {
            if (p.revision == revision)
                return &p;
        } else if (!best || p.revision > best->revision) {
            best = &p;
        }
    }
    return best;
}

const Package *Catalog::default_package(const ProfileSet *profiles) const
{
    Filter f;
    f.max_channel = 0;
    std::vector<const Package *> c = select(f);
    for (const Package *p : c)
        if (p->path == kDefaultPackagePath)
            return p;
    auto supported = [&](const Package *p) {
        return !profiles || classify(*p, profiles).tier > 0;
    };
    // Newest supported default-tag image, else the newest supported image of
    // any phone tag (default before google_apis before playstore).
    const Package *best_default = nullptr;
    const Package *best_any = nullptr;
    for (const Package *p : c) {
        if (!supported(p))
            continue;
        if (tag_rank(*p) == 0 && (!best_default || compare(p->api, best_default->api) > 0))
            best_default = p;
        if (!best_any) {
            best_any = p;
            continue;
        }
        int cmp = compare(p->api, best_any->api);
        if (cmp > 0 || (cmp == 0 && tag_rank(*p) < tag_rank(*best_any)))
            best_any = p;
    }
    return best_default ? best_default : best_any;
}

const std::string *Catalog::license_text(std::string_view id) const
{
    auto it = licenses_.find(std::string(id));
    return it == licenses_.end() ? nullptr : &it->second;
}

Support classify(const Package &p, const ProfileSet *profiles)
{
    Support s;
    if (p.abi != "arm64-v8a") {
        s.reason = "ABI " + p.abi + " is not arm64-v8a";
        return s;
    }
    if (p.page_size() != 4096) {
        s.reason = "16 KiB page-size image (page_size_16kb); the kernel offers 4 KiB guest "
                   "pages only";
        return s;
    }
    if (p.api.major < 28) {
        s.reason = "API " + std::to_string(p.api.major) + " (Android " +
                   android_release_name(p.api.major) + ") is below 28 and not supported yet";
        return s;
    }
    if (!profiles) {
        s.reason = "no profiles loaded";
        return s;
    }
    const Profile *pr = profiles->for_api(p.api);
    if (!pr) {
        s.reason = "no profile for API " + p.api.canonical();
        return s;
    }
    std::vector<std::string> families = pr->get_list("profile.tags");
    std::string tag = p.tag_id();
    if (!families.empty() && std::find(families.begin(), families.end(), tag) == families.end()) {
        s.reason = "form factor '" + tag + "' has no profile (phone images only)";
        return s;
    }
    if (pr->tier() <= 0) {
        s.reason = pr->get("profile.note", "profile marks API " + pr->api() + " unsupported");
        return s;
    }
    s.tier = pr->tier();
    s.profile_id = pr->id();
    s.reason = "tier " + std::to_string(s.tier) + " (profile " + pr->id() + ")";
    if (pr->api() != p.api.canonical())
        s.reason += ", using the API " + pr->api() + " profile";
    if (p.is_preview())
        s.reason += ", preview";
    return s;
}

bool license_needs_warning(std::string_view id) { return id != "android-sdk-license"; }

std::string license_warning(std::string_view id)
{
    if (id == "android-sdk-arm-dbt-license")
        return "This image is licensed under the Android SDK licence with clause 4.7 (Arm "
               "dynamic binary translation): ARM code may be run only for application "
               "development and debugging on x86 desktops, laptops, on-premise servers and "
               "cloud environments. Running it on a phone or tablet may fall outside these "
               "terms. The default-tag images use the plain SDK licence.";
    if (id.find("preview") != std::string_view::npos)
        return "This is a preview image: its licence forbids loading the preview onto a "
               "mobile handset or any hardware device other than a personal computer.";
    if (id == "android-sdk-license")
        return {};
    return "This image uses the licence '" + std::string(id) +
           "', not the plain Android SDK licence; read it before accepting.";
}

} // namespace van::images

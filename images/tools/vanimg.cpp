// SPDX-License-Identifier: GPL-2.0-or-later
//
// vanimg: command-line front end of the images component (macOS, Linux).
// Downloads go through curl (which honours https_proxy); everything else is
// the library.
#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <iostream>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include "fileio.hpp"
#include "json.hpp"
#include "van/images/catalog.hpp"
#include "van/images/ext4.hpp"
#include "van/images/hash.hpp"
#include "van/images/install.hpp"
#include "van/images/prepare.hpp"
#include "van/images/profile.hpp"
#include "van/images/snapshot.hpp"
#include "van/images/store.hpp"
#include "van/images/userdata.hpp"

extern char **environ;

namespace fs = std::filesystem;
using namespace van::images;

namespace {

constexpr int kExitUsage = 2;
constexpr int kExitLicense = 3;
constexpr int kExitInUse = 4;
constexpr int kExitOtherImage = 5;

const char kUsage[] = R"(usage: vanimg <command> [options]

commands:
  catalog                     fetch the SDK index files into the cache
  list [--api X] [--tag T] [--all] [--json]
                              list arm64-v8a images (default: 4 KiB, stable,
                              supported); --all adds 16 KiB, previews and
                              unsupported images
  show <package|api> [--license]
                              details of a package, or of all packages of an API
  fetch <package|api> --store DIR --accept-license [--tag T] [--downloads DIR]
                              download (curl, resumable), verify SHA-1, install
  install <zip|dir> --store DIR (--package PATH [--revision N] | --sha1 HEX |
                              --unverified) [--replace]
                              a zip is verified against the index (--package)
                              or --sha1; --unverified skips that (and is needed
                              for an unpacked directory)
  installed --store DIR [--json]
                              list the installed images
  remove <installed-dir> --store DIR
                              delete an installed image
  clean --store DIR           delete staging directories of unfinished installs
  prepare <installed-dir> --out DIR [--ram MiB] [--userdata-size GiB]
                              [--serial S] [--skin WxH] [--density DPI]
                              [--adb-pubkey FILE] [--avd-name N] [--timezone TZ]
                              [--selinux enforcing|permissive] [--no-boot-anim]
                              [--host-codecs] [--vulkan] [--hw-timeout-multiplier N]
                              [--debug-prop key=value]... [--prop key=value]... [--reset-data]
                              [--unsupported-level]
                              boot inputs of an instance; --hw-timeout-multiplier
                              and --debug-prop add the debug ramdisk (adb_debug.prop,
                              androidboot.verifiedbootstate=orange); --host-codecs:
                              the profile's host video decoding (a runtime that
                              serves it); --vulkan: the profile's Vulkan and ANGLE
                              (a renderer with Vulkan); --unsupported-level prepares an image of
                              a level its profile marks unsupported (developers)
  snapshot create <instance> [--name N] [--creator TEXT]
  snapshot list <instance> [--json]
  snapshot restore <instance> <id>
  snapshot rename <instance> <id> <name>
  snapshot delete <instance> <id>
  snapshot usage <instance> <id>
                              snapshots of an instance's storage (its guest
                              stopped); exit 4: the instance is in use, 5: the
                              snapshot is of another image or revision
  mkext4 <file> <size> [--label L]
                              empty ext4 (size with K, M or G suffix)
  userdata <instance-dir> [--json]
                              the instance's userdata disk and its pending grow
  grow <instance-dir> <size> [--no-backup]
                              grow the userdata disk to size (K, M or G suffix;
                              whole MiB); the runtime grows the filesystem at the
                              next boot. --no-backup: go on where the file system
                              cannot keep a clone of the disk
  grow <instance-dir> (--retry | --cancel [--restore])
                              try a pending grow again at the next boot, or drop
                              it (--restore: the clone from before it replaces
                              the disk)
  profiles [--check]          list (and validate) the profiles

common options:
  --cache DIR      index cache (env VAN_IMAGES_CACHE; default ~/.cache/vanimg)
  --mirror URL     repository mirror base (env VAN_IMAGES_MIRROR)
  --profiles DIR   profile directory (env VAN_IMAGES_PROFILES)
  --quiet          no progress output
)";

struct Args {
    std::string command;
    std::vector<std::string> positional;
    std::map<std::string, std::vector<std::string>> opts;

    bool flag(const std::string &k) const { return opts.count(k) != 0; }
    std::string get(const std::string &k, const std::string &def = {}) const
    {
        auto it = opts.find(k);
        return it == opts.end() || it->second.empty() ? def : it->second.back();
    }
    std::vector<std::string> all(const std::string &k) const
    {
        auto it = opts.find(k);
        return it == opts.end() ? std::vector<std::string>{} : it->second;
    }
};

const std::vector<std::string> kValueOptions = {
    "--cache", "--mirror", "--profiles", "--api", "--tag", "--store", "--downloads",
    "--package", "--revision", "--sha1", "--out", "--ram", "--userdata-size", "--serial",
    "--skin", "--density", "--adb-pubkey", "--avd-name", "--timezone", "--selinux",
    "--hw-timeout-multiplier", "--debug-prop", "--prop", "--label", "--max-time", "--name", "--creator"};

Args parse_args(int argc, char **argv)
{
    Args a;
    if (argc < 2)
        throw std::invalid_argument("missing command");
    a.command = argv[1];
    for (int i = 2; i < argc; i++) {
        std::string s = argv[i];
        if (s.rfind("--", 0) == 0) {
            std::string key = s, value;
            auto eq = s.find('=');
            bool takes = false;
            for (const auto &o : kValueOptions)
                takes = takes || o == s.substr(0, eq);
            if (eq != std::string::npos && takes) {
                key = s.substr(0, eq);
                value = s.substr(eq + 1);
            } else if (takes) {
                if (i + 1 >= argc)
                    throw std::invalid_argument(s + " needs a value");
                value = argv[++i];
            }
            a.opts[key].push_back(value);
        } else {
            a.positional.push_back(s);
        }
    }
    return a;
}

std::string env(const char *name)
{
    const char *v = std::getenv(name);
    return v ? v : "";
}

fs::path cache_dir(const Args &a)
{
    if (a.flag("--cache"))
        return a.get("--cache");
    if (!env("VAN_IMAGES_CACHE").empty())
        return env("VAN_IMAGES_CACHE");
    if (!env("XDG_CACHE_HOME").empty())
        return fs::path(env("XDG_CACHE_HOME")) / "vanimg";
    if (!env("HOME").empty())
        return fs::path(env("HOME")) / ".cache" / "vanimg";
    throw Error("no cache directory: pass --cache");
}

std::string mirror(const Args &a)
{
    std::string m = a.flag("--mirror") ? a.get("--mirror") : env("VAN_IMAGES_MIRROR");
    if (!m.empty() && m.back() != '/')
        m.push_back('/');
    return m;
}

fs::path profiles_dir(const Args &a)
{
    if (a.flag("--profiles"))
        return a.get("--profiles");
    if (!env("VAN_IMAGES_PROFILES").empty())
        return env("VAN_IMAGES_PROFILES");
    return VAN_IMAGES_DEFAULT_PROFILES;
}

// Runs a program (no shell) and waits for it; the program bounds its own
// run time (curl --max-time). Returns the exit status.
int run(const std::vector<std::string> &argv)
{
    std::vector<char *> cargs;
    for (const auto &s : argv)
        cargs.push_back(const_cast<char *>(s.c_str()));
    cargs.push_back(nullptr);
    pid_t pid;
    int rc = posix_spawnp(&pid, cargs[0], nullptr, nullptr, cargs.data(), environ);
    if (rc != 0)
        throw Error("cannot run " + argv[0] + ": " + std::strerror(rc));
    int status = 0;
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR)
            throw Error("waitpid failed");
    }
    return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + (WIFSIGNALED(status) ? WTERMSIG(status) : 0);
}

bool curl_small(const std::string &url, const fs::path &out)
{
    fs::create_directories(out.parent_path());
    fs::path tmp = out;
    tmp += ".part";
    int rc = run({"curl", "--fail", "--location", "--silent", "--show-error", "--connect-timeout",
                  "30", "--max-time", "300", "--retry", "2", "--output", tmp.string(), url});
    if (rc != 0) {
        std::error_code ec;
        fs::remove(tmp, ec);
        return false;
    }
    fs::rename(tmp, out);
    return true;
}

struct LoadedCatalog {
    Catalog cat;
    std::string site_list;
    std::vector<std::string> indexes;
};

// The cache mirrors the repository layout below <cache>/; index.txt lists the
// files of the last successful `vanimg catalog`.
LoadedCatalog load_catalog(const Args &a)
{
    fs::path dir = cache_dir(a);
    fs::path list = dir / "index.txt";
    std::error_code ec;
    if (!fs::is_regular_file(list, ec))
        throw Error("no catalog in " + dir.string() + "; run 'vanimg catalog' first");
    LoadedCatalog lc;
    std::string text = io::read_file(list);
    std::size_t pos = 0;
    while (pos < text.size()) {
        auto nl = text.find('\n', pos);
        std::string rel = text.substr(pos, nl == std::string::npos ? std::string::npos : nl - pos);
        pos = nl == std::string::npos ? text.size() : nl + 1;
        if (rel.empty())
            continue;
        if (rel.find("..") != std::string::npos || rel[0] == '/')
            throw Error("bad entry in " + list.string());
        std::string xml = io::read_file(dir / rel);
        lc.cat.add_index(xml, std::string(kGoogleRepositoryBase) + rel);
        lc.indexes.push_back(rel);
    }
    std::string m = mirror(a);
    if (!m.empty())
        lc.cat.substitute_base(m);
    return lc;
}

std::string human_size(std::uint64_t n)
{
    char buf[32];
    if (n >= (1ull << 30))
        std::snprintf(buf, sizeof buf, "%.2f GB", double(n) / 1e9);
    else
        std::snprintf(buf, sizeof buf, "%.0f MB", double(n) / 1e6);
    return buf;
}

double parse_number(const std::string &option, const std::string &s)
{
    std::size_t idx = 0;
    double v = 0;
    try {
        v = std::stod(s, &idx);
    } catch (const std::exception &) {
        idx = 0;
    }
    if (idx == 0 || idx != s.size() || !(v > 0))
        throw std::invalid_argument(option + " needs a positive number, not '" + s + "'");
    return v;
}

std::uint64_t parse_size(const std::string &s)
{
    if (s.empty())
        throw Error("empty size");
    std::size_t idx = s.find_first_not_of("0123456789.");
    if (idx == std::string::npos)
        idx = s.size();
    double v = parse_number("size", s.substr(0, idx));
    std::string suf = s.substr(idx);
    std::uint64_t mul = 1;
    if (suf == "K" || suf == "k" || suf == "KiB")
        mul = 1ull << 10;
    else if (suf == "M" || suf == "m" || suf == "MiB")
        mul = 1ull << 20;
    else if (suf == "G" || suf == "g" || suf == "GiB")
        mul = 1ull << 30;
    else if (!suf.empty())
        throw Error("bad size suffix '" + suf + "'");
    if (v <= 0)
        throw Error("size must be positive");
    return std::uint64_t(v * double(mul));
}

Progress make_progress(const Args &a)
{
    if (a.flag("--quiet") || !isatty(2))
        return {};
    auto last = std::make_shared<std::chrono::steady_clock::time_point>();
    auto last_stage = std::make_shared<std::string>();
    return [last, last_stage](std::string_view stage, std::uint64_t done, std::uint64_t total) {
        auto now = std::chrono::steady_clock::now();
        bool finished = total && done >= total;
        if (*last_stage == stage && !finished && now - *last < std::chrono::milliseconds(250))
            return true;
        *last = now;
        *last_stage = std::string(stage);
        if (total)
            std::fprintf(stderr, "\r%-10.*s %5.1f%%", int(stage.size()), stage.data(),
                         100.0 * double(done) / double(total));
        else
            std::fprintf(stderr, "\r%-10.*s %llu", int(stage.size()), stage.data(),
                         static_cast<unsigned long long>(done));
        if (finished)
            std::fputc('\n', stderr);
        return true;
    };
}

json::Value package_json(const Package &p, const ProfileSet *profiles)
{
    json::Value o = json::Value::object();
    Support s = classify(p, profiles);
    const Archive *ar = p.archive();
    o.set("path", p.path);
    o.set("api_level", p.api.text);
    o.set("android", android_release_name(p.api.major));
    o.set("tag", p.tag_id());
    o.set("revision", p.revision);
    o.set("abi", p.abi);
    o.set("page_size", p.page_size());
    o.set("preview", p.is_preview());
    o.set("channel", p.channel_ref);
    o.set("license", p.license_id);
    o.set("size", ar ? ar->size : 0);
    o.set("sha1", ar ? ar->sha1 : "");
    o.set("url", ar ? ar->url : "");
    o.set("tier", s.tier);
    o.set("profile", s.profile_id);
    o.set("reason", s.reason);
    return o;
}

std::optional<ProfileSet> try_profiles(const Args &a)
{
    try {
        return ProfileSet::load_dir(profiles_dir(a));
    } catch (const Error &e) {
        std::fprintf(stderr, "vanimg: warning: %s; support tiers unavailable\n", e.what());
        return std::nullopt;
    }
}

int cmd_catalog(const Args &a)
{
    fs::path dir = cache_dir(a);
    std::string m = mirror(a);
    std::string base = m.empty() ? std::string(kGoogleRepositoryBase) : m;
    std::string list_name;
    for (std::string_view name : kSiteLists) {
        if (curl_small(base + std::string(name), dir / std::string(name))) {
            list_name = std::string(name);
            break;
        }
        std::fprintf(stderr, "vanimg: %s%.*s unavailable\n", base.c_str(), int(name.size()), name.data());
    }
    if (list_name.empty())
        throw Error("no site list could be fetched from " + base);
    std::string list_xml = io::read_file(dir / list_name);
    auto sites = parse_site_list(list_xml, std::string(kGoogleRepositoryBase) + list_name);
    std::vector<std::string> got;
    Catalog cat;
    for (const auto &s : sites) {
        std::string rel = s.url.substr(kGoogleRepositoryBase.size());
        if (s.url.rfind(kGoogleRepositoryBase, 0) != 0 || rel.find("..") != std::string::npos) {
            std::fprintf(stderr, "vanimg: skipping site outside the repository: %s\n", s.url.c_str());
            continue;
        }
        if (!curl_small(base + rel, dir / rel)) {
            std::fprintf(stderr, "vanimg: cannot fetch %s%s\n", base.c_str(), rel.c_str());
            continue;
        }
        cat.add_index(io::read_file(dir / rel), s.url);
        got.push_back(rel);
    }
    for (const auto &sk : cat.skipped())
        std::fprintf(stderr, "vanimg: warning: skipped %s r%d: %s\n", sk.path.c_str(), sk.revision,
                     sk.reason.c_str());
    if (got.empty())
        throw Error("no system-image index could be fetched");
    std::string index;
    for (const auto &g : got)
        index += g + "\n";
    io::write_file_atomic(dir / "index.txt", index);
    Filter f;
    std::size_t arm64 = cat.select(f).size();
    std::printf("%s: %zu indexes from %s, %zu packages, %zu arm64-v8a 4 KiB stable images\n",
                list_name.c_str(), got.size(), base.c_str(), cat.packages().size(), arm64);
    auto profiles = try_profiles(a);
    if (const Package *d = cat.default_package(profiles ? &*profiles : nullptr))
        std::printf("default: %s r%d (Android %s)\n", d->path.c_str(), d->revision,
                    android_release_name(d->api.major).c_str());
    return 0;
}

int cmd_list(const Args &a)
{
    LoadedCatalog lc = load_catalog(a);
    auto profiles = try_profiles(a);
    const ProfileSet *ps = profiles ? &*profiles : nullptr;
    Filter f;
    bool all = a.flag("--all");
    if (all) {
        f.page_size = 0;
        f.include_previews = true;
    }
    if (a.flag("--previews"))
        f.include_previews = true;
    f.api = a.get("--api");
    if (a.flag("--tag"))
        f.tags.push_back(a.get("--tag"));
    std::vector<const Package *> pkgs = lc.cat.select(f);
    if (!all) {
        std::vector<const Package *> keep;
        for (const Package *p : pkgs)
            if (!ps || classify(*p, ps).tier > 0)
                keep.push_back(p);
        pkgs = std::move(keep);
    }
    if (a.flag("--json")) {
        json::Value arr = json::Value::array();
        for (const Package *p : pkgs)
            arr.push(package_json(*p, ps));
        std::fputs(arr.dump(2).c_str(), stdout);
        return 0;
    }
    const Package *def = lc.cat.default_package(ps);
    std::printf("%-4s %-6s %-7s %-24s %-4s %-9s %s\n", "TIER", "API", "ANDROID", "TAG", "REV",
                "SIZE", "PACKAGE");
    for (const Package *p : pkgs) {
        Support s = classify(*p, ps);
        const Archive *ar = p->archive();
        std::printf("%-4s %-6s %-7s %-24s %-4d %-9s %s%s\n",
                    s.tier ? std::to_string(s.tier).c_str() : "-", p->api.text.c_str(),
                    android_release_name(p->api.major).c_str(), p->path_tag.c_str(), p->revision,
                    ar ? human_size(ar->size).c_str() : "?", p->path.c_str(),
                    p == def ? "  (default)" : "");
        if (all && s.tier == 0)
            std::printf("     %s\n", s.reason.c_str());
    }
    return 0;
}

std::vector<const Package *> resolve(const LoadedCatalog &lc, const std::string &what,
                                     const std::string &tag, bool latest)
{
    if (what.find(';') != std::string::npos) {
        Filter f;
        f.abi.clear();
        f.page_size = 0;
        f.include_previews = true;
        f.latest_only = latest;
        std::vector<const Package *> out;
        for (const Package *p : lc.cat.select(f))
            if (p->path == what)
                out.push_back(p);
        return out;
    }
    Filter f;
    f.api = what;
    if (!tag.empty())
        f.tags.push_back(tag);
    f.latest_only = latest;
    return lc.cat.select(f);
}

int cmd_show(const Args &a)
{
    if (a.positional.size() != 1)
        throw std::invalid_argument("show needs one package path or API level");
    LoadedCatalog lc = load_catalog(a);
    auto profiles = try_profiles(a);
    auto pkgs = resolve(lc, a.positional[0], a.get("--tag"), false);
    if (pkgs.empty())
        throw Error("nothing matches " + a.positional[0]);
    for (const Package *p : pkgs) {
        Support s = classify(*p, profiles ? &*profiles : nullptr);
        std::printf("%s r%d\n", p->path.c_str(), p->revision);
        std::printf("  API %s (Android %s)%s%s, extension %d, %s\n", p->api.text.c_str(),
                    android_release_name(p->api.major).c_str(),
                    p->codename.empty() ? "" : ", codename ", p->codename.c_str(),
                    p->extension_level, p->display_name.c_str());
        std::string tags;
        for (const auto &t : p->tags)
            tags += (tags.empty() ? "" : ",") + t.id;
        std::printf("  tags %s, page size %u, %s, %s%s\n", tags.c_str(), p->page_size(),
                    p->channel_ref.c_str(), p->site.c_str(), p->is_preview() ? ", preview" : "");
        std::printf("  licence %s%s\n", p->license_id.c_str(),
                    license_needs_warning(p->license_id) ? " (restricted, see --license)" : "");
        std::printf("  support: %s\n", s.reason.c_str());
        for (const auto &ar : p->archives)
            std::printf("  archive %s%s %s sha1 %s\n          %s\n",
                        ar.host_os.empty() ? "" : ar.host_os.c_str(), ar.host_os.empty() ? "any" : "",
                        human_size(ar.size).c_str(), ar.sha1.c_str(), ar.url.c_str());
        if (a.flag("--license")) {
            if (const std::string *t = lc.cat.license_text(p->license_id))
                std::printf("\n%s\n", t->c_str());
            std::string w = license_warning(p->license_id);
            if (!w.empty())
                std::printf("\nWARNING: %s\n", w.c_str());
        }
    }
    return 0;
}

int install_and_report(const InstallRequest &req, const Progress &progress)
{
    InstallResult r = install(req, progress);
    std::printf("installed %s r%d -> %s\n", r.manifest.package_path.c_str(), r.manifest.revision,
                r.dir.string().c_str());
    std::printf("  layout: system %s, userdata %s, vendor %s, metadata %s\n",
                r.manifest.layout.system.c_str(), r.manifest.layout.userdata.c_str(),
                r.manifest.layout.vendor.c_str(), r.manifest.layout.metadata.c_str());
    std::printf("  support: %s\n", r.manifest.support_reason.c_str());
    for (const auto &n : r.manifest.notes)
        std::printf("  note: %s\n", n.c_str());
    return 0;
}

std::uint64_t size_or_zero(const fs::path &p)
{
    std::error_code ec;
    std::uint64_t n = fs::file_size(p, ec);
    return ec ? 0 : n;
}

// Downloads ar into `part` (resuming a partial file) and verifies size and
// SHA-1. A partial file that cannot be resumed or fails verification is
// deleted and the archive downloaded once more from the start.
void download_verified(const Args &a, const Archive &ar, const fs::path &part)
{
    std::error_code ec;
    for (int attempt = 0;; attempt++) {
        std::uint64_t have = size_or_zero(part);
        if (have > ar.size) {
            std::fprintf(stderr, "vanimg: %s is larger than the archive; starting over\n",
                         part.string().c_str());
            fs::remove(part, ec);
            have = 0;
        }
        const bool resumed = have > 0;
        if (have < ar.size) {
            std::string max_time = a.get("--max-time", "14400");
            std::vector<std::string> argv = {"curl", "--fail", "--location", "--connect-timeout", "30",
                                             "--speed-limit", "1024", "--speed-time", "120",
                                             "--max-time", max_time, "--retry", "3", "--retry-delay", "5"};
            if (a.flag("--quiet") || !isatty(2)) {
                argv.push_back("--silent");
                argv.push_back("--show-error");
            } else {
                argv.push_back("--progress-bar");
            }
            std::vector<std::string> fresh = argv;
            fresh.insert(fresh.end(), {"--output", part.string(), ar.url});
            std::vector<std::string> resume = argv;
            resume.insert(resume.end(), {"--continue-at", "-", "--output", part.string(), ar.url});
            std::fprintf(stderr, "vanimg: downloading %s (%s)%s\n", ar.url.c_str(),
                         human_size(ar.size).c_str(), resumed ? ", resuming" : "");
            int rc = run(resumed ? resume : fresh);
            if (rc != 0 && resumed) {
                // 33: the server ignores ranges; 22 may be 416 (range not
                // satisfiable). Either way: start over.
                std::fprintf(stderr, "vanimg: resuming failed (curl status %d); starting over\n", rc);
                fs::remove(part, ec);
                rc = run(fresh);
            }
            if (rc != 0)
                throw Error("curl failed with status " + std::to_string(rc) + "; the partial file " +
                            part.string() + " is kept for resuming");
        }
        try {
            verify_file(part, ar.sha1, ar.size, make_progress(a));
            return;
        } catch (const Error &e) {
            fs::remove(part, ec);
            if (!resumed || attempt > 0)
                throw Error(std::string(e.what()) + "; the download was deleted");
            std::fprintf(stderr, "vanimg: %s; deleted the partial file, downloading again\n", e.what());
        }
    }
}

int cmd_fetch(const Args &a)
{
    if (a.positional.size() != 1 || !a.flag("--store"))
        throw std::invalid_argument("fetch needs a package (or API level) and --store DIR");
    LoadedCatalog lc = load_catalog(a);
    auto profiles = try_profiles(a);
    auto pkgs = resolve(lc, a.positional[0], a.get("--tag", "default"), true);
    if (pkgs.empty())
        throw Error("nothing matches " + a.positional[0]);
    if (pkgs.size() > 1) {
        std::fprintf(stderr, "vanimg: %s matches several packages; name one:\n", a.positional[0].c_str());
        for (const Package *p : pkgs)
            std::fprintf(stderr, "  %s\n", p->path.c_str());
        return kExitUsage;
    }
    const Package &p = *pkgs.front();
    const Archive *ar = p.archive();
    if (!ar)
        throw Error(p.path + " has no archive");
    const std::string *text = lc.cat.license_text(p.license_id);
    if (!text)
        throw Error("the index has no text for licence " + p.license_id);
    std::string warning = license_warning(p.license_id);
    if (!a.flag("--accept-license")) {
        std::printf("%s r%d is licensed under '%s':\n\n%s\n\n", p.path.c_str(), p.revision,
                    p.license_id.c_str(), text->c_str());
        if (!warning.empty())
            std::printf("WARNING: %s\n\n", warning.c_str());
        std::printf("Re-run with --accept-license to accept these terms and download.\n");
        return kExitLicense;
    }
    if (!warning.empty())
        std::fprintf(stderr, "vanimg: WARNING: %s\n", warning.c_str());
    Support s = classify(p, profiles ? &*profiles : nullptr);
    if (s.tier == 0)
        std::fprintf(stderr, "vanimg: note: %s\n", s.reason.c_str());

    fs::path store = a.get("--store");
    std::string license_sha1 = sha1_hex(*text);
    record_license(store, p.license_id, license_sha1);

    fs::path downloads = a.flag("--downloads") ? fs::path(a.get("--downloads")) : store / "downloads";
    fs::create_directories(downloads);
    std::string file_name = p.site + "/" + ar->url.substr(ar->url.rfind('/') + 1);
    for (auto &c : file_name)
        if (c == '/')
            c = '_';
    fs::path zip = downloads / file_name;
    fs::path part = zip;
    part += ".part";
    std::error_code ec;
    if (!fs::exists(zip, ec)) {
        download_verified(a, *ar, part);
        fs::rename(part, zip);
    }
    InstallRequest req;
    req.source = zip;
    req.store = store;
    req.package = p;
    req.expected_sha1 = ar->sha1;
    req.expected_size = ar->size;
    req.license_sha1 = license_sha1;
    req.profiles = profiles ? &*profiles : nullptr;
    req.replace = a.flag("--replace");
    install_and_report(req, make_progress(a));
    if (!a.flag("--keep-zip"))
        fs::remove(zip, ec);
    return 0;
}

int cmd_install(const Args &a)
{
    if (a.positional.size() != 1 || !a.flag("--store"))
        throw std::invalid_argument("install needs a zip file or directory and --store DIR");
    if (!a.flag("--package") && !a.flag("--sha1") && !a.flag("--unverified"))
        throw std::invalid_argument("install needs --package PATH (verify against the index), "
                                    "--sha1 HEX or --unverified");
    if (fs::is_directory(a.positional[0]) && !a.flag("--unverified"))
        throw std::invalid_argument("an unpacked directory cannot be verified against the index; "
                                    "pass --unverified to import it");
    auto profiles = try_profiles(a);
    InstallRequest req;
    req.source = a.positional[0];
    req.store = a.get("--store");
    req.profiles = profiles ? &*profiles : nullptr;
    req.replace = a.flag("--replace");
    req.allow_unverified = a.flag("--unverified");
    req.expected_sha1 = a.get("--sha1");
    if (a.flag("--package")) {
        LoadedCatalog lc = load_catalog(a);
        int rev = a.flag("--revision") ? int(parse_number("--revision", a.get("--revision"))) : 0;
        const Package *p = lc.cat.find(a.get("--package"), rev);
        if (!p)
            throw Error("package " + a.get("--package") + " is not in the catalog");
        req.package = *p;
        if (const Archive *ar = p->archive(); ar && !fs::is_directory(req.source)) {
            if (req.expected_sha1.empty())
                req.expected_sha1 = ar->sha1;
            req.expected_size = ar->size;
        }
        if (const std::string *t = lc.cat.license_text(p->license_id))
            req.license_sha1 = sha1_hex(*t);
    }
    return install_and_report(req, make_progress(a));
}

int cmd_installed(const Args &a)
{
    if (!a.flag("--store"))
        throw std::invalid_argument("installed needs --store DIR");
    fs::path store = a.get("--store");
    auto profiles = try_profiles(a);
    std::vector<std::string> problems;
    std::vector<InstalledImage> images = list_installed(store, &problems);
    if (a.flag("--json")) {
        json::Value arr = json::Value::array();
        for (const auto &img : images) {
            Support s = classify(img.manifest, profiles ? &*profiles : nullptr);
            json::Value o = json::Value::object();
            o.set("dir", img.dir.string());
            o.set("path", img.manifest.package_path);
            o.set("revision", img.manifest.revision);
            o.set("api_level", img.manifest.api_level);
            o.set("android", img.manifest.android);
            o.set("verified", img.manifest.source_verified);
            o.set("tier", s.tier);
            o.set("profile", s.profile_id);
            o.set("reason", s.reason);
            arr.push(std::move(o));
        }
        std::fputs(arr.dump(2).c_str(), stdout);
    } else {
        std::printf("%-4s %-6s %-7s %-4s %-8s %s\n", "TIER", "API", "ANDROID", "REV", "VERIFIED", "DIR");
        for (const auto &img : images) {
            Support s = classify(img.manifest, profiles ? &*profiles : nullptr);
            std::printf("%-4s %-6s %-7s %-4d %-8s %s\n", s.tier ? std::to_string(s.tier).c_str() : "-",
                        img.manifest.api_level.c_str(), img.manifest.android.c_str(), img.manifest.revision,
                        img.manifest.source_verified ? "yes" : "no", img.dir.string().c_str());
        }
    }
    for (const auto &p : problems)
        std::fprintf(stderr, "vanimg: warning: %s\n", p.c_str());
    return 0;
}

int cmd_remove(const Args &a)
{
    if (a.positional.size() != 1 || !a.flag("--store"))
        throw std::invalid_argument("remove needs an installed image directory and --store DIR");
    remove_installed(a.get("--store"), a.positional[0]);
    std::printf("removed %s\n", a.positional[0].c_str());
    return 0;
}

int cmd_clean(const Args &a)
{
    if (!a.flag("--store"))
        throw std::invalid_argument("clean needs --store DIR");
    std::size_t n = clean_partials(a.get("--store"));
    std::printf("removed %zu unfinished install%s\n", n, n == 1 ? "" : "s");
    return 0;
}

int cmd_prepare(const Args &a)
{
    if (a.positional.size() != 1 || !a.flag("--out"))
        throw std::invalid_argument("prepare needs an installed image directory and --out DIR");
    ProfileSet profiles = ProfileSet::load_dir(profiles_dir(a));
    PrepareSettings s;
    if (a.flag("--ram"))
        s.ram_mib = std::uint32_t(parse_number("--ram", a.get("--ram")));
    if (a.flag("--userdata-size"))
        s.userdata_mib = std::uint64_t(parse_number("--userdata-size", a.get("--userdata-size")) * 1024.0);
    s.serial = a.get("--serial");
    s.skin = a.get("--skin");
    if (a.flag("--density"))
        s.lcd_density = std::uint32_t(parse_number("--density", a.get("--density")));
    if (a.flag("--adb-pubkey"))
        s.adb_pubkey = io::read_file(a.get("--adb-pubkey"), 64 << 10);
    s.avd_name = a.get("--avd-name");
    s.timezone = a.get("--timezone");
    s.selinux = a.get("--selinux");
    s.no_boot_animation = a.flag("--no-boot-anim");
    s.host_codecs = a.flag("--host-codecs");
    s.vulkan = a.flag("--vulkan");
    if (a.flag("--hw-timeout-multiplier"))
        s.hw_timeout_multiplier =
            std::uint32_t(parse_number("--hw-timeout-multiplier", a.get("--hw-timeout-multiplier")));
    auto pairs = [&](const char *opt, std::map<std::string, std::string> &out) {
        for (const auto &kv : a.all(opt)) {
            auto eq = kv.find('=');
            if (eq == std::string::npos)
                throw std::invalid_argument(std::string(opt) + " needs key=value");
            out[kv.substr(0, eq)] = kv.substr(eq + 1);
        }
    };
    pairs("--debug-prop", s.debug_props);
    pairs("--prop", s.props);
    s.reset_data = a.flag("--reset-data");
    s.unsupported_level = a.flag("--unsupported-level");
    PrepareResult r = prepare(a.positional[0], a.get("--out"), profiles, s, make_progress(a));
    const BootInputs &b = r.boot;
    std::printf("prepared %s (profile %s, tier %d, %u MiB RAM, serial %s)\n", r.out_dir.string().c_str(),
                b.profile.c_str(), b.tier, b.ram_mib, b.serial.c_str());
    std::printf("  cmdline: %s\n", b.kernel_cmdline.c_str());
    std::printf("  display: %ux%u, %u dpi, %u Hz; SELinux %s; boot animation %s; hw_timeout_multiplier %s\n",
                b.display.width, b.display.height, b.display.density, b.display.vsync, b.selinux.c_str(),
                b.boot_animation ? "on" : "off",
                b.hw_timeout_multiplier ? std::to_string(b.hw_timeout_multiplier).c_str() : "-");
    std::printf("  pipes: graphics on %s (/dev/%s), services on %s%s%s, adb on %s\n",
                b.transport.graphics.c_str(), b.transport.pipe_device.c_str(), b.transport.services.c_str(),
                b.transport.services_fallback == "none" ? "" : " then ",
                b.transport.services_fallback == "none" ? "" : b.transport.services_fallback.c_str(),
                b.transport.adb.c_str());
    if (b.initrd)
        std::printf("  initrd: %s (ramdisk %llu, overlay %llu@%llu, bootconfig %llu@%llu)\n",
                    b.initrd->path.string().c_str(), static_cast<unsigned long long>(b.initrd->ramdisk_size),
                    static_cast<unsigned long long>(b.initrd->overlay_size),
                    static_cast<unsigned long long>(b.initrd->overlay_offset),
                    static_cast<unsigned long long>(b.initrd->bootconfig_size),
                    static_cast<unsigned long long>(b.initrd->bootconfig_offset));
    for (const auto &d : b.disks)
        std::printf("  %s %-8s 0x%llx %s%s%s\n", d.slot.c_str(), d.role.c_str(),
                    static_cast<unsigned long long>(d.mmio), d.path.string().c_str(),
                    d.read_only ? " (ro)" : "", r.was_created(d.role) ? " (new)" : "");
    std::printf("  boot.json: %s\n", r.boot_json.string().c_str());
    return 0;
}

std::string utc_time(std::int64_t t)
{
    std::time_t tt = static_cast<std::time_t>(t);
    std::tm tm{};
    gmtime_r(&tt, &tm);
    char buf[32];
    std::strftime(buf, sizeof buf, "%Y-%m-%dT%H:%M:%SZ", &tm);
    return buf;
}

int cmd_snapshot(const Args &a)
{
    const auto &p = a.positional;
    if (p.size() < 2)
        throw std::invalid_argument("snapshot needs a subcommand (create, list, restore, rename, delete, usage) "
                                    "and an instance directory");
    const std::string &sub = p[0];
    const fs::path instance = p[1];
    if (sub == "create" && p.size() == 2) {
        SnapshotOptions o;
        o.name = a.get("--name");
        o.creator = a.flag("--creator") ? a.get("--creator") : "vanimg";
        Snapshot s = create_snapshot(instance, o, make_progress(a));
        std::printf("snapshot %s (%s): %zu files, %llu bytes, %s\n", s.id.c_str(), s.name.c_str(), s.files.size(),
                    static_cast<unsigned long long>(s.size()), s.cloned ? "cloned" : "copied");
        return 0;
    }
    if (sub == "list" && p.size() == 2) {
        std::vector<std::string> problems;
        std::vector<Snapshot> list = list_snapshots(instance, &problems);
        if (a.flag("--json")) {
            json::Value arr = json::Value::array();
            for (const auto &s : list) {
                json::Value o = json::Value::object();
                o.set("id", s.id);
                o.set("name", s.name);
                o.set("created", static_cast<long long>(s.created));
                o.set("store_id", s.store_id);
                o.set("revision", s.revision);
                o.set("serial", s.serial);
                o.set("creator", s.creator);
                o.set("cloned", s.cloned);
                o.set("size", static_cast<unsigned long long>(s.size()));
                o.set("allocated", static_cast<unsigned long long>(s.allocated()));
                json::Value files = json::Value::array();
                for (const auto &f : s.files)
                    files.push(f.name);
                o.set("files", std::move(files));
                arr.push(std::move(o));
            }
            std::fputs((arr.dump(2) + "\n").c_str(), stdout);
        } else {
            std::printf("%-22s %-20s %-14s %s\n", "ID", "CREATED", "SIZE", "NAME");
            for (const auto &s : list)
                std::printf("%-22s %-20s %-14llu %s\n", s.id.c_str(), utc_time(s.created).c_str(),
                            static_cast<unsigned long long>(s.size()), s.name.c_str());
        }
        for (const auto &problem : problems)
            std::fprintf(stderr, "vanimg: warning: %s\n", problem.c_str());
        return 0;
    }
    if (sub == "restore" && p.size() == 3) {
        restore_snapshot(instance, p[2], make_progress(a));
        std::printf("restored %s\n", p[2].c_str());
        return 0;
    }
    if (sub == "rename" && p.size() == 4) {
        rename_snapshot(instance, p[2], p[3]);
        std::printf("renamed %s\n", p[2].c_str());
        return 0;
    }
    if (sub == "delete" && p.size() == 3) {
        delete_snapshot(instance, p[2]);
        std::printf("deleted %s\n", p[2].c_str());
        return 0;
    }
    if (sub == "usage" && p.size() == 3) {
        SnapshotUsage u = snapshot_usage(instance, p[2]);
        std::printf("allocated %llu private %lld\n", static_cast<unsigned long long>(u.allocated),
                    static_cast<long long>(u.private_bytes));
        return 0;
    }
    throw std::invalid_argument("snapshot " + sub + ": wrong arguments");
}

int cmd_mkext4(const Args &a)
{
    if (a.positional.size() != 2)
        throw std::invalid_argument("mkext4 needs a file and a size");
    Ext4Options o;
    o.size_bytes = parse_size(a.positional[1]);
    o.label = a.get("--label");
    Ext4Info i = make_ext4(a.positional[0], o, make_progress(a));
    std::printf("%s: %llu blocks of %u, %u groups, %u inodes, journal %u blocks, %llu free blocks\n",
                a.positional[0].c_str(), static_cast<unsigned long long>(i.blocks), i.block_size,
                i.groups, i.inodes, i.journal_blocks, static_cast<unsigned long long>(i.free_blocks));
    return 0;
}

int cmd_userdata(const Args &a)
{
    if (a.positional.size() != 1)
        throw std::invalid_argument("userdata needs an instance directory");
    const UserdataState u = userdata_state(a.positional[0]);
    if (a.flag("--json")) {
        json::Value o = json::Value::object();
        o.set("exists", u.exists);
        o.set("size", static_cast<std::int64_t>(u.size));
        o.set("allocated", static_cast<std::int64_t>(u.allocated));
        o.set("fixed", u.fixed);
        o.set("no_root", u.no_root);
        o.set("available", static_cast<std::int64_t>(u.available));
        o.set("max_size", static_cast<std::int64_t>(u.max_size));
        o.set("backup", u.backup);
        if (u.grow) {
            json::Value g = json::Value::object();
            g.set("from_bytes", static_cast<std::int64_t>(u.grow->from_bytes));
            g.set("to_bytes", static_cast<std::int64_t>(u.grow->to_bytes));
            g.set("attempts", u.grow->attempts);
            g.set("failed", u.grow->failed());
            g.set("fs_bytes", static_cast<std::int64_t>(u.grow->fs_bytes));
            g.set("resized", u.grow->resized);
            g.set("cancel_size", static_cast<std::int64_t>(u.grow->cancel_size(u.size)));
            g.set("error", u.grow->error);
            g.set("reason", u.grow->reason);
            o.set("grow", std::move(g));
        } else {
            o.set("grow", nullptr);
        }
        std::printf("%s\n", o.dump(2).c_str());
        return 0;
    }
    if (!u.exists) {
        std::printf("no userdata disk yet (the first prepare makes it)\n");
        return 0;
    }
    std::printf("userdata: %llu bytes, %llu allocated; at most %llu bytes now (%llu free)%s\n",
                static_cast<unsigned long long>(u.size), static_cast<unsigned long long>(u.allocated),
                static_cast<unsigned long long>(u.max_size), static_cast<unsigned long long>(u.available),
                u.fixed     ? "; the image's encryption fixes its size"
                : u.no_root ? "; the image has no root access to grow its filesystem"
                            : "");
    if (u.grow)
        std::printf("grow: %llu -> %llu bytes, %d of %d tries%s%s; a cancel leaves %llu bytes%s%s\n",
                    static_cast<unsigned long long>(u.grow->from_bytes),
                    static_cast<unsigned long long>(u.grow->to_bytes), u.grow->attempts, kUserdataGrowAttempts,
                    u.grow->failed() ? ", given up" : "", u.backup ? ", clone kept" : "",
                    static_cast<unsigned long long>(u.grow->cancel_size(u.size)),
                    u.grow->error.empty() ? "" : "; last error: ", u.grow->error.c_str());
    return 0;
}

int cmd_grow(const Args &a)
{
    const bool retry = a.flag("--retry"), cancel = a.flag("--cancel");
    if (retry || cancel) {
        if (a.positional.size() != 1 || (retry && cancel) || (retry && a.flag("--restore")))
            throw std::invalid_argument("grow needs an instance directory and --retry or --cancel [--restore]");
        if (retry) {
            retry_userdata_grow(a.positional[0]);
            std::printf("the grow is tried again at the next boot\n");
        } else {
            cancel_userdata_grow(a.positional[0], a.flag("--restore"));
            std::printf("the grow is cancelled%s\n", a.flag("--restore") ? "; the disk from before it is back" : "");
        }
        return 0;
    }
    if (a.positional.size() != 2 || a.flag("--restore"))
        throw std::invalid_argument("grow needs an instance directory and a size");
    GrowOptions o;
    o.no_backup = a.flag("--no-backup");
    const std::uint64_t size = grow_userdata(a.positional[0], parse_size(a.positional[1]), o);
    std::printf("userdata: %llu bytes; the filesystem grows at the next boot\n",
                static_cast<unsigned long long>(size));
    return 0;
}

int cmd_profiles(const Args &a)
{
    ProfileSet set = ProfileSet::load_dir(profiles_dir(a));
    int bad = 0;
    for (const auto &p : set.profiles()) {
        std::printf("%-10s API %-5s Android %-4s tier %d  %s\n", p.id().c_str(), p.api().c_str(),
                    p.get("profile.android").c_str(), p.tier(), p.file().filename().string().c_str());
        if (a.flag("--check"))
            for (const auto &problem : p.validate()) {
                std::printf("  error: %s\n", problem.c_str());
                bad++;
            }
    }
    if (a.flag("--check"))
        std::printf("%zu profiles, %d problems\n", set.profiles().size(), bad);
    return bad ? 1 : 0;
}

} // namespace

int main(int argc, char **argv)
{
    Args a;
    try {
        a = parse_args(argc, argv);
    } catch (const std::exception &e) {
        std::fprintf(stderr, "vanimg: %s\n%s", e.what(), kUsage);
        return kExitUsage;
    }
    try {
        if (a.command == "catalog")
            return cmd_catalog(a);
        if (a.command == "list")
            return cmd_list(a);
        if (a.command == "show")
            return cmd_show(a);
        if (a.command == "fetch")
            return cmd_fetch(a);
        if (a.command == "install")
            return cmd_install(a);
        if (a.command == "installed")
            return cmd_installed(a);
        if (a.command == "remove")
            return cmd_remove(a);
        if (a.command == "clean")
            return cmd_clean(a);
        if (a.command == "prepare")
            return cmd_prepare(a);
        if (a.command == "snapshot")
            return cmd_snapshot(a);
        if (a.command == "mkext4")
            return cmd_mkext4(a);
        if (a.command == "profiles")
            return cmd_profiles(a);
        if (a.command == "userdata")
            return cmd_userdata(a);
        if (a.command == "grow")
            return cmd_grow(a);
        if (a.command == "help" || a.command == "--help" || a.command == "-h") {
            std::fputs(kUsage, stdout);
            return 0;
        }
        std::fprintf(stderr, "vanimg: unknown command '%s'\n%s", a.command.c_str(), kUsage);
        return kExitUsage;
    } catch (const std::invalid_argument &e) {
        std::fprintf(stderr, "vanimg: %s\n", e.what());
        return kExitUsage;
    } catch (const InUse &e) {
        std::fprintf(stderr, "\nvanimg: error: %s\n", e.what());
        return kExitInUse;
    } catch (const OtherImage &e) {
        std::fprintf(stderr, "\nvanimg: error: %s\n", e.what());
        return kExitOtherImage;
    } catch (const std::exception &e) {
        std::fprintf(stderr, "\nvanimg: error: %s\n", e.what());
        return 1;
    }
}

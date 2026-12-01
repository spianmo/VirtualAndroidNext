// SPDX-License-Identifier: GPL-2.0-or-later
//
// van-pack: the pack/ library on the command line (the tooling tests, and a
// Mac preparing dylibs for a device check). Hosts only.
//
//   van-pack probe --platform ios|macos --seed N --text-size N --install-name NAME --out FILE
//   van-pack sign --in FILE --out FILE --identifier ID [--team T] [--time UNIX]
//                 [--page-shift N] [--reserve N]
//                 [--certificate LEAF.der --sign-command CMD [--chain CA.der]...]
//       without --certificate: ad hoc; CMD (run by /bin/sh) reads the message
//       to sign on its standard input and writes the RSA PKCS#1 v1.5 SHA-256
//       signature to its standard output (e.g. openssl dgst -sha256 -sign KEY)
//   van-pack inspect FILE          the signature, its hashes checked (JSON)
//   van-pack extract FILE CD CMS   the CodeDirectory and the CMS blob to files
//   van-pack cert FILE.der         a certificate's facts (JSON)
//   van-pack requirement --identifier ID --common-name CN --out FILE
//                                  the requirements blob (fade0c01) a signature
//                                  of an Apple Development leaf of that CN gets
//   van-pack profile FILE          a provisioning profile's facts (JSON)
//   van-pack load FILE SEED TEXT-SIZE   (Darwin) dlopen a probe dylib, call it,
//                                  compare (exit 0: loaded, called, equal)
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <cinttypes>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>

#if defined(__APPLE__)
#include <dlfcn.h>
#endif

#include "macho.h"
#include "probe.h"
#include "profile.h"
#include "sign.h"
#include "x509.h"

using namespace van::pack;

namespace {

int usage()
{
    std::fprintf(stderr, "usage: van-pack probe|sign|inspect|extract|cert|requirement|profile|load ... "
                         "(see the source's header)\n");
    return 2;
}

bool read_file(const std::string &path, Bytes &out)
{
    std::ifstream f(path, std::ios::binary);
    if (!f)
        return false;
    out.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    return true;
}

bool write_file(const std::string &path, const Bytes &data, bool executable)
{
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    if (!f)
        return false;
    f.write(reinterpret_cast<const char *>(data.data()), std::streamsize(data.size()));
    f.close();
    if (executable)
        chmod(path.c_str(), 0755);
    return bool(f);
}

std::string json_string(const std::string &s)
{
    std::string o = "\"";
    for (char c : s) {
        if (c == '"' || c == '\\') {
            o += '\\';
            o += c;
        } else if (std::uint8_t(c) < 0x20) {
            char buf[8];
            std::snprintf(buf, sizeof buf, "\\u%04x", c);
            o += buf;
        } else {
            o += c;
        }
    }
    return o + "\"";
}

// runs `command` with `input` on its standard input; its standard output
bool run_filter(const std::string &command, const Bytes &input, Bytes &output, std::string &error)
{
    int in[2], out[2];
    if (pipe(in) != 0 || pipe(out) != 0) {
        error = "pipe failed";
        return false;
    }
    pid_t pid = fork();
    if (pid < 0) {
        error = "fork failed";
        return false;
    }
    if (pid == 0) {
        dup2(in[0], 0);
        dup2(out[1], 1);
        close(in[0]);
        close(in[1]);
        close(out[0]);
        close(out[1]);
        execl("/bin/sh", "sh", "-c", command.c_str(), static_cast<char *>(nullptr));
        _exit(127);
    }
    close(in[0]);
    close(out[1]);
    std::signal(SIGPIPE, SIG_IGN);
    std::size_t off = 0;
    while (off < input.size()) {
        ssize_t n = write(in[1], input.data() + off, input.size() - off);
        if (n <= 0)
            break;
        off += std::size_t(n);
    }
    close(in[1]);
    std::uint8_t buf[4096];
    while (true) {
        ssize_t n = read(out[0], buf, sizeof buf);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            break;
        output.insert(output.end(), buf, buf + n);
    }
    close(out[0]);
    int status = 0;
    waitpid(pid, &status, 0);
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        error = "the signing command failed";
        return false;
    }
    return true;
}

struct Args {
    std::vector<std::string> positional;
    std::vector<std::pair<std::string, std::string>> named;
    std::string get(const std::string &k, const std::string &def = "") const
    {
        for (auto &[n, v] : named)
            if (n == k)
                return v;
        return def;
    }
    std::vector<std::string> all(const std::string &k) const
    {
        std::vector<std::string> out;
        for (auto &[n, v] : named)
            if (n == k)
                out.push_back(v);
        return out;
    }
};

Args parse_args(int argc, char **argv, int from)
{
    Args a;
    for (int i = from; i < argc; i++) {
        std::string s = argv[i];
        if (s.rfind("--", 0) == 0 && i + 1 < argc)
            a.named.emplace_back(s.substr(2), argv[++i]);
        else
            a.positional.push_back(s);
    }
    return a;
}

int cmd_probe(const Args &a)
{
    ProbeSpec spec;
    spec.platform = a.get("platform", "ios") == "macos" ? macho::Platform::macOS : macho::Platform::iOS;
    spec.seed = std::strtoull(a.get("seed", "1").c_str(), nullptr, 0);
    spec.text_size = std::strtoull(a.get("text-size", "4096").c_str(), nullptr, 0);
    spec.install_name = a.get("install-name", "@rpath/probe.dylib");
    Bytes out;
    std::string error;
    if (!macho::write_dylib(probe_dylib(spec), out, nullptr, error) || !write_file(a.get("out"), out, true)) {
        std::fprintf(stderr, "van-pack: %s\n", error.empty() ? "cannot write the output" : error.c_str());
        return 1;
    }
    return 0;
}

int cmd_sign(const Args &a)
{
    Bytes image;
    if (!read_file(a.get("in"), image)) {
        std::fprintf(stderr, "van-pack: cannot read %s\n", a.get("in").c_str());
        return 1;
    }
    sign::Options o;
    o.identifier = a.get("identifier");
    o.team_id = a.get("team");
    o.signing_time = std::strtoll(a.get("time", "0").c_str(), nullptr, 0);
    if (!o.signing_time)
        o.signing_time = std::int64_t(::time(nullptr));
    o.page_shift = unsigned(std::strtoul(a.get("page-shift", "0").c_str(), nullptr, 0));
    o.reserve = std::strtoull(a.get("reserve", "0").c_str(), nullptr, 0);
    sign::Identity id;
    const bool with_identity = !a.get("certificate").empty();
    if (with_identity) {
        if (!read_file(a.get("certificate"), id.certificate)) {
            std::fprintf(stderr, "van-pack: cannot read the certificate\n");
            return 1;
        }
        for (const std::string &c : a.all("chain")) {
            Bytes der;
            if (!read_file(c, der)) {
                std::fprintf(stderr, "van-pack: cannot read %s\n", c.c_str());
                return 1;
            }
            id.chain.push_back(der);
        }
        std::string command = a.get("sign-command");
        id.sign = [command](const Bytes &message, const Digest &, Bytes &signature, std::string &error) {
            return run_filter(command, message, signature, error);
        };
    }
    std::string error;
    if (!sign::sign_macho(image, o, with_identity ? &id : nullptr, error)) {
        std::fprintf(stderr, "van-pack: %s\n", error.c_str());
        return 1;
    }
    if (!write_file(a.get("out"), image, true)) {
        std::fprintf(stderr, "van-pack: cannot write %s\n", a.get("out").c_str());
        return 1;
    }
    return 0;
}

int cmd_inspect(const Args &a, bool extract)
{
    if (a.positional.empty())
        return usage();
    Bytes image;
    if (!read_file(a.positional[0], image)) {
        std::fprintf(stderr, "van-pack: cannot read %s\n", a.positional[0].c_str());
        return 1;
    }
    sign::Signature sig;
    std::string error;
    if (!sign::read_signature(image, sig, error)) {
        std::fprintf(stderr, "van-pack: %s\n", error.c_str());
        return 1;
    }
    if (extract) {
        if (a.positional.size() < 3)
            return usage();
        if (!write_file(a.positional[1], sig.code_directory, false) || !write_file(a.positional[2], sig.cms, false)) {
            std::fprintf(stderr, "van-pack: cannot write the blobs\n");
            return 1;
        }
        return 0;
    }
    bool hashes = sign::verify_hashes(image, sig, error);
    std::printf("{\"cd_version\": %u, \"flags\": %u, \"hash_type\": %u, \"page_shift\": %u, \"special_slots\": %u, "
                "\"code_slots\": %u, \"code_limit\": %u, \"exec_seg_base\": %" PRIu64 ", \"exec_seg_limit\": %" PRIu64
                ", \"identifier\": %s, \"team_id\": %s, \"cdhash\": \"%s\", \"cms_size\": %zu, "
                "\"requirements_size\": %zu, \"hashes_ok\": %s%s%s}\n",
                sig.cd_version, sig.flags, sig.hash_type, sig.page_shift, sig.special_slots, sig.code_slots,
                sig.code_limit, sig.exec_seg_base, sig.exec_seg_limit, json_string(sig.identifier).c_str(),
                json_string(sig.team_id).c_str(), to_hex(sig.cdhash.data(), 32).c_str(), sig.cms.size(),
                sig.requirements.size(), hashes ? "true" : "false", hashes ? "" : ", \"error\": ",
                hashes ? "" : json_string(error).c_str());
    return hashes ? 0 : 1;
}

int cmd_cert(const Args &a)
{
    if (a.positional.empty())
        return usage();
    Bytes der;
    if (!read_file(a.positional[0], der))
        return 1;
    std::string error;
    auto c = parse_certificate(der, error);
    if (!c) {
        std::fprintf(stderr, "van-pack: %s\n", error.c_str());
        return 1;
    }
    std::printf("{\"common_name\": %s, \"team_id\": %s, \"issuer_common_name\": %s, \"not_before\": %" PRId64
                ", \"not_after\": %" PRId64 ", \"sha256\": \"%s\", \"rsa_bits\": %zu, \"apple_chain\": %s}\n",
                json_string(c->subject.common_name).c_str(), json_string(c->subject.org_unit).c_str(),
                json_string(c->issuer.common_name).c_str(), c->not_before, c->not_after,
                to_hex(c->sha256.data(), 32).c_str(), c->rsa_modulus_bytes * 8,
                sign::apple_chain(*c).empty() ? "false" : "true");
    return 0;
}

int cmd_requirement(const Args &a)
{
    if (a.get("identifier").empty() || a.get("common-name").empty() || a.get("out").empty())
        return usage();
    if (!write_file(a.get("out"), sign::apple_designated_requirement(a.get("identifier"), a.get("common-name")),
                    false)) {
        std::fprintf(stderr, "van-pack: cannot write %s\n", a.get("out").c_str());
        return 1;
    }
    return 0;
}

int cmd_profile(const Args &a)
{
    if (a.positional.empty())
        return usage();
    Bytes data;
    if (!read_file(a.positional[0], data))
        return 1;
    std::string error;
    auto p = parse_profile(data.data(), data.size(), error);
    if (!p) {
        std::fprintf(stderr, "van-pack: %s\n", error.c_str());
        return 1;
    }
    std::string certs;
    for (const Digest &d : p->developer_certificate_sha256)
        certs += std::string(certs.empty() ? "" : ", ") + "\"" + to_hex(d.data(), 32) + "\"";
    std::printf("{\"name\": %s, \"uuid\": %s, \"team_id\": %s, \"application_identifier\": %s, \"creation\": %" PRId64
                ", \"expiration\": %" PRId64 ", \"get_task_allow\": %s, \"certificates\": [%s]}\n",
                json_string(p->name).c_str(), json_string(p->uuid).c_str(), json_string(p->team_identifiers[0]).c_str(),
                json_string(p->application_identifier).c_str(), p->creation, p->expiration,
                p->get_task_allow ? "true" : "false", certs.c_str());
    return 0;
}

int cmd_load(const Args &a)
{
#if defined(__APPLE__)
    if (a.positional.size() < 3)
        return usage();
    std::uint64_t seed = std::strtoull(a.positional[1].c_str(), nullptr, 0);
    std::size_t text_size = std::strtoull(a.positional[2].c_str(), nullptr, 0);
    void *h = dlopen(a.positional[0].c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!h) {
        std::printf("load: dlopen failed: %s\n", dlerror());
        return 1;
    }
    auto fn = reinterpret_cast<std::uint64_t (*)(std::uint64_t)>(dlsym(h, "van_pack_probe"));
    auto table = static_cast<const std::uint64_t *>(dlsym(h, "van_pack_probe_table"));
    if (!fn || !table) {
        std::printf("load: symbols missing\n");
        return 1;
    }
    const std::uint64_t x = 0x0123456789abcdefull;
    std::uint64_t got = fn(x), want = probe_expected(seed, text_size, x);
    std::printf("load: van_pack_probe(0x%" PRIx64 ") = 0x%" PRIx64 ", expected 0x%" PRIx64 ", table magic %s\n", x,
                got, want, table[0] == PROBE_MAGIC && table[1] == seed ? "ok" : "wrong");
    return got == want && table[0] == PROBE_MAGIC && table[1] == seed ? 0 : 1;
#else
    (void)a;
    std::fprintf(stderr, "van-pack load: Darwin only\n");
    return 77;
#endif
}

} // namespace

int main(int argc, char **argv)
{
    if (argc < 2)
        return usage();
    std::string cmd = argv[1];
    Args a = parse_args(argc, argv, 2);
    if (cmd == "probe")
        return cmd_probe(a);
    if (cmd == "sign")
        return cmd_sign(a);
    if (cmd == "inspect")
        return cmd_inspect(a, false);
    if (cmd == "extract")
        return cmd_inspect(a, true);
    if (cmd == "cert")
        return cmd_cert(a);
    if (cmd == "requirement")
        return cmd_requirement(a);
    if (cmd == "profile")
        return cmd_profile(a);
    if (cmd == "load")
        return cmd_load(a);
    return usage();
}

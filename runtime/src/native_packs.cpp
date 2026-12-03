// SPDX-License-Identifier: GPL-2.0-or-later
//
// Making, signing and loading native-code packs (native_packs.h).
#include "native_packs.h"

#include <dlfcn.h>
#ifdef __APPLE__
#include <TargetConditionals.h>
#else
#include <link.h>
#endif

#include <algorithm>
#include <cinttypes>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "van/codegen.h"
#include "van/cpu_profile.h"

namespace van::runtime::native {

static_assert(sizeof(van_unit_link) == 8 && offsetof(van_unit_link, target) == 0 &&
              offsetof(van_unit_link, exit) == 4);
static_assert(sizeof(van_unit_exit) == 8 && offsetof(van_unit_exit, target) == 0 &&
              offsetof(van_unit_exit, mode) == 4);

namespace {

std::string hex(const uint8_t* p, size_t n)
{
    static const char d[] = "0123456789abcdef";
    std::string s;
    for (size_t i = 0; i < n; i++) {
        s += d[p[i] >> 4];
        s += d[p[i] & 15];
    }
    return s;
}

// The build of the image (dylib, framework, executable) holding addr
std::string build_of(const void* addr)
{
    Dl_info dl{};
    if (!dladdr(addr, &dl) || !dl.dli_fbase) return "unknown";
#ifdef __APPLE__
    const auto* base = static_cast<const uint8_t*>(dl.dli_fbase);
    uint32_t magic, ncmds, sizeofcmds;
    std::memcpy(&magic, base, 4);
    if (magic != 0xfeedfacf) return "unknown";
    std::memcpy(&ncmds, base + 16, 4);
    std::memcpy(&sizeofcmds, base + 20, 4);
    size_t off = 32;
    for (uint32_t i = 0; i < ncmds && off + 8 <= 32 + size_t(sizeofcmds); i++) {
        uint32_t cmd, size;
        std::memcpy(&cmd, base + off, 4);
        std::memcpy(&size, base + off + 4, 4);
        if (size < 8) break;
        if (cmd == 0x1b && size >= 24) return hex(base + off + 8, 16);   // LC_UUID
        off += size;
    }
    return "unknown";
#else
    // the object holding addr: its GNU build id (the linker's hash of its
    // contents), else a hash of the bytes of its executable segments as the
    // file holds them (p_filesz, rounded down to whole words, and within
    // the segment's mapping)
    struct Find {
        uintptr_t addr = 0;
        std::string id;
        uint64_t hash = 0;
        bool found = false;
    } f;
    f.addr = reinterpret_cast<uintptr_t>(addr);
    dl_iterate_phdr(
        [](dl_phdr_info* info, size_t, void* p) -> int {
            auto* f = static_cast<Find*>(p);
            bool mine = false;
            for (int i = 0; i < info->dlpi_phnum; i++) {
                const auto& ph = info->dlpi_phdr[i];
                const uintptr_t lo = info->dlpi_addr + ph.p_vaddr;
                if (ph.p_type == PT_LOAD && f->addr >= lo && f->addr < lo + ph.p_memsz) mine = true;
            }
            if (!mine) return 0;
            f->found = true;
            for (int i = 0; i < info->dlpi_phnum && f->id.empty(); i++) {
                const auto& ph = info->dlpi_phdr[i];
                if (ph.p_type != PT_NOTE) continue;
                const auto* n = reinterpret_cast<const uint8_t*>(info->dlpi_addr + ph.p_vaddr);
                for (uint64_t off = 0; off + 12 <= ph.p_memsz;) {
                    uint32_t namesz, descsz, type;
                    std::memcpy(&namesz, n + off, 4);
                    std::memcpy(&descsz, n + off + 4, 4);
                    std::memcpy(&type, n + off + 8, 4);
                    const uint64_t name = off + 12, desc = name + ((uint64_t(namesz) + 3) & ~uint64_t(3));
                    const uint64_t next = desc + ((uint64_t(descsz) + 3) & ~uint64_t(3));
                    if (next > ph.p_memsz) break;
                    if (type == 3 /* NT_GNU_BUILD_ID */ && namesz == 4 && std::memcmp(n + name, "GNU", 4) == 0 &&
                        descsz > 0) {
                        f->id = hex(n + desc, std::min<size_t>(descsz, 20));
                        break;
                    }
                    off = next;
                }
            }
            if (!f->id.empty()) return 1;
            uint64_t h = 0;
            for (int i = 0; i < info->dlpi_phnum; i++) {
                const auto& ph = info->dlpi_phdr[i];
                if (ph.p_type != PT_LOAD || !(ph.p_flags & PF_X)) continue;
                const auto* words = reinterpret_cast<const uint32_t*>(info->dlpi_addr + ph.p_vaddr);
                h = h * 31 + van_code_hash(words, std::min(ph.p_filesz, ph.p_memsz) / 4);
            }
            f->hash = h;
            return 1;
        },
        &f);
    if (!f.found) return "unknown";
    if (!f.id.empty()) return f.id;
    char b[24];
    std::snprintf(b, sizeof(b), "%016" PRIx64, f.hash);
    return b;
#endif
}

int sign_callback(void* context, const uint8_t* message, size_t message_len, const uint8_t digest[32],
                  uint8_t* signature, size_t* signature_len)
{
    std::vector<uint8_t> sig;
    if (!static_cast<Identity*>(context)->sign(message, message_len, digest, &sig) || sig.size() > *signature_len)
        return 1;
    std::memcpy(signature, sig.data(), sig.size());
    *signature_len = sig.size();
    return 0;
}

std::string identifier(const std::string& key, uint64_t sequence)
{
    char b[96];
    std::snprintf(b, sizeof(b), "org.virtualandroidnext.pack.native.%s.%06" PRIu64, key.c_str(), sequence);
    return b;
}

// Signs image in place with identity (its certificate's SHA-256 in *sha) or ad hoc
bool sign_image(van_pack_bytes* image, const std::string& id, Identity* identity, int64_t now,
                std::array<uint8_t, 32>* sha, std::string* error)
{
    van_pack_sign_options o{};
    o.identifier = id.c_str();
    o.signing_time = now;
    char why[512] = {};
    std::vector<uint8_t> der;
    if (identity && identity->certificate(&der)) {
        const CertificateFacts c = certificate_facts(der);
        if (!c.valid) {
            *error = "the signing certificate cannot be read";
            return false;
        }
        if (sha) *sha = c.sha256;
        van_pack_identity who{der.data(), der.size(), sign_callback, identity};
        if (van_pack_sign(image, &o, &who, why, sizeof(why)) != 0) {
            *error = std::string("signing failed: ") + why;
            return false;
        }
        return true;
    }
    if (sha) sha->fill(0);
    if (van_pack_sign(image, &o, nullptr, why, sizeof(why)) != 0) {
        *error = std::string("signing failed: ") + why;
        return false;
    }
    return true;
}

bool header_of(const std::vector<uint8_t>& file, uint64_t* offset, std::string* error)
{
    char why[256] = {};
    if (van_pack_native_header_offset(file.data(), file.size(), offset, why, sizeof(why)) != 0) {
        *error = why;
        return false;
    }
    return true;
}

bool build_signed(const std::vector<van_pack_unit>& units, van_pack_native_info info, const std::string& key,
                  Identity* identity, int64_t now, std::vector<uint8_t>* out, uint64_t* header_offset,
                  std::string* error)
{
    const uint32_t platform = pack_platform();
    if (!platform) {
        *error = "this build cannot load native-code packs";
        return false;
    }
    // the header names the certificate that signs it
    std::vector<uint8_t> der;
    std::memset(info.certificate_sha256, 0, 32);
    if (identity && identity->certificate(&der)) {
        const CertificateFacts c = certificate_facts(der);
        if (!c.valid) {
            *error = "the signing certificate cannot be read";
            return false;
        }
        std::memcpy(info.certificate_sha256, c.sha256.data(), 32);
    }
    info.created = now;
    char install[96];
    std::snprintf(install, sizeof(install), "@rpath/van-native-%s-%06" PRIu64 ".dylib", key.c_str(), info.sequence);
    van_pack_bytes image{};
    char why[512] = {};
    if (van_pack_native_build(platform, install, &info, units.data(), units.size(), &image, why, sizeof(why)) != 0) {
        *error = std::string("the pack could not be built: ") + why;
        return false;
    }
    std::array<uint8_t, 32> sha{};
    const bool ok = sign_image(&image, identifier(key, info.sequence), identity, now, &sha, error);
    if (ok) {
        out->assign(image.data, image.data + image.size);
        if (std::memcmp(sha.data(), info.certificate_sha256, 32) != 0) {
            // the identity changed between the two calls: its header names another
            van_pack_bytes_free(&image);
            *error = "the signing identity changed while the pack was made";
            return false;
        }
    }
    van_pack_bytes_free(&image);
    return ok && header_of(*out, header_offset, error);
}

}  // namespace

CertificateFacts certificate_facts(const std::vector<uint8_t>& der)
{
    CertificateFacts f;
    char why[128];
    van_pack_certificate* c = van_pack_certificate_parse(der.data(), der.size(), why, sizeof(why));
    if (!c) return f;
    f.valid = true;
    van_pack_certificate_sha256(c, f.sha256.data());
    f.not_before = van_pack_certificate_not_before(c);
    f.not_after = van_pack_certificate_not_after(c);
    f.rsa_bits = van_pack_certificate_rsa_bits(c);
    f.apple_chain = van_pack_certificate_apple_chain(c) != 0;
    van_pack_certificate_free(c);
    return f;
}

const std::string& generator_identity()
{
    static const std::string id = [] {
        char b[128];
        std::snprintf(b, sizeof(b), "codegen abi %u version %u build %s", van_codegen_abi_version(),
                      van_codegen_version(), build_of(reinterpret_cast<const void*>(&van_codegen_generate)).c_str());
        return std::string(b);
    }();
    return id;
}

van_pack_native_info expected_info(uint32_t map, const std::string& fingerprint)
{
    van_pack_native_info i;
    std::memset(&i, 0, sizeof(i));
    i.format = VAN_PACK_FORMAT_VERSION;
    i.unit_abi = van_codegen_abi_version();
    i.map = map;
    i.map_hash = van_unit_map_hash(map);
    i.profile_hash = van_unit_profile_hash();
    i.hwcap = VAN_PROFILE_HWCAP;
    i.hwcap2 = VAN_PROFILE_HWCAP2;
    i.midr = VAN_PROFILE_MIDR_EL1;
    i.ctr = VAN_PROFILE_CTR_EL0;
    i.dczid = VAN_PROFILE_DCZID_EL0;
    std::snprintf(i.generator, sizeof(i.generator), "%s", generator_identity().c_str());
    std::snprintf(i.fingerprint, sizeof(i.fingerprint), "%s", fingerprint.c_str());
    return i;
}

uint32_t pack_platform()
{
#if defined(__APPLE__) && defined(__aarch64__) && TARGET_OS_IPHONE && !TARGET_OS_SIMULATOR
    return VAN_PACK_PLATFORM_IOS;
#elif defined(__APPLE__) && defined(__aarch64__) && TARGET_OS_OSX
    return VAN_PACK_PLATFORM_MACOS;
#else
    return 0;
#endif
}

Generated generate_unit(const uint8_t page[4096], const std::vector<uint16_t>& hints, uint32_t map, int* err)
{
    Generated g;
    *err = 0;
    g.unit = van_codegen_generate(page, hints.data(), hints.size(), map, VAN_CODEGEN_F_LINT, err);
    if (!g.unit) return g;
    van_unit d;
    van_codegen_describe(g.unit, van_codegen_code(g.unit), &d);
    g.index = d.index;
    std::memcpy(g.digest.data(), d.digest, 16);
    g.covered = van_codegen_unit_stats(g.unit)->covered;
    return g;
}

void free_units(std::vector<Generated>& units)
{
    for (Generated& g : units) van_codegen_free(g.unit);
    units.clear();
}

uint64_t pack_unit_bytes(const Generated& g)
{
    van_unit d;
    van_codegen_describe(g.unit, van_codegen_code(g.unit), &d);
    // pack/README.md, Native-code packs: the hot and the cold part each
    // 16-byte aligned; 1024 entries of 4 bytes, the links and exits (8 bytes
    // each), the relocations (4 bytes each), 8-byte aligned; a 96-byte record
    size_t nrelocs = 0;
    van_codegen_relocs(g.unit, &nrelocs);
    const uint64_t code = ((uint64_t(d.code_size) + 15) & ~uint64_t(15)) + ((uint64_t(d.cold_size) + 15) & ~uint64_t(15));
    const uint64_t tables =
        (4096 + 8 * uint64_t(d.nlinks) + 8 * uint64_t(d.nexits) + 4 * uint64_t(nrelocs) + 7) & ~uint64_t(7);
    const uint64_t bytes = code + tables + 96;
    // a SHA-256 hash of every 4 KiB page of the signed file
    return bytes + (bytes + 4095) / 4096 * 32;
}

bool make_pack(const std::vector<Generated>& units, van_pack_native_info info, const std::string& key,
               Identity* identity, int64_t now, std::vector<uint8_t>* out, uint64_t* header_offset,
               std::string* error)
{
    std::vector<van_pack_unit> views(units.size());
    for (size_t k = 0; k < units.size(); k++) {
        van_unit d;
        van_codegen_describe(units[k].unit, van_codegen_code(units[k].unit), &d);
        van_pack_unit& v = views[k];
        std::memset(&v, 0, sizeof(v));
        v.index = d.index;
        std::memcpy(v.digest, d.digest, 16);
        v.code = d.code;
        v.code_size = static_cast<uint32_t>(d.code_size);
        v.nlinks = d.nlinks;
        v.nics = d.nics;
        v.nexits = d.nexits;
        v.entries = d.entries;
        v.links = reinterpret_cast<const uint32_t*>(d.links);
        v.exits = reinterpret_cast<const uint32_t*>(d.exits);
        // the parts as van_codegen made them: the cold part right after the hot part
        v.cold = d.cold;
        v.cold_size = static_cast<uint32_t>(d.cold_size);
        size_t nrelocs = 0;
        v.relocs = van_codegen_relocs(units[k].unit, &nrelocs);
        v.nrelocs = static_cast<uint32_t>(nrelocs);
        v.cold_delta = static_cast<int64_t>(d.code_size);
    }
    return build_signed(views, info, key, identity, now, out, header_offset, error);
}

bool make_pack(const std::vector<van_pack_unit>& units, van_pack_native_info info, const std::string& key,
               Identity* identity, int64_t now, std::vector<uint8_t>* out, uint64_t* header_offset,
               std::string* error)
{
    return build_signed(units, info, key, identity, now, out, header_offset, error);
}

bool sign_again(std::vector<uint8_t>* file, const std::string& key, uint64_t sequence, Identity* identity,
                int64_t now, std::array<uint8_t, 32>* certificate, std::string* error)
{
    std::vector<uint8_t> der;
    std::array<uint8_t, 32> sha{};
    if (identity && identity->certificate(&der)) {
        const CertificateFacts c = certificate_facts(der);
        if (!c.valid) {
            *error = "the signing certificate cannot be read";
            return false;
        }
        sha = c.sha256;
    }
    van_pack_bytes image{};
    image.data = static_cast<uint8_t*>(std::malloc(file->size()));
    if (!image.data) {
        *error = "out of memory";
        return false;
    }
    std::memcpy(image.data, file->data(), file->size());
    image.size = file->size();
    char why[256] = {};
    std::array<uint8_t, 32> signed_by{};
    bool ok = van_pack_native_set_certificate(&image, sha.data(), why, sizeof(why)) == 0;
    if (!ok) *error = why;
    ok = ok && sign_image(&image, identifier(key, sequence), identity, now, &signed_by, error);
    if (ok && signed_by != sha) {
        *error = "the signing identity changed while the pack was signed";
        ok = false;
    }
    if (ok) {
        file->assign(image.data, image.data + image.size);
        *certificate = sha;
    }
    van_pack_bytes_free(&image);
    return ok;
}

bool load_pack(const std::string& path, const van_pack_native_info& expect, Loaded* out, bool* refused,
               std::string* error)
{
    *refused = false;
    if (!pack_platform()) {
        *error = "native-code packs are Mach-O dylibs: this build cannot load them";
        return false;
    }
    void* h = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!h) {
        const char* e = dlerror();
        *error = std::string("dlopen refused it: ") + (e ? e : "no reason");
        *refused = true;
        return false;
    }
    const void* header = dlsym(h, VAN_PACK_NATIVE_EXPORT);
    Dl_info dl{};
    if (!header || !dladdr(header, &dl) || !dl.dli_fbase) {
        *error = "no van_native_pack in it";
        dlclose(h);
        return false;
    }
    van_pack_native_info info;
    size_t count = 0;
    char why[512] = {};
    if (van_pack_native_read_loaded(dl.dli_fbase, header, &info, nullptr, 0, &count, why, sizeof(why)) != 0) {
        *error = why;
        dlclose(h);
        return false;
    }
    std::vector<van_pack_unit> views(count);
    van_pack_native_read_loaded(dl.dli_fbase, header, &info, views.data(), views.size(), &count, why, sizeof(why));
    const int d = van_pack_native_compare(&info, &expect);
    if (d != VAN_PACK_NATIVE_SAME) {
        *error = std::string("its header names ") + van_pack_native_compare_text(d);
        dlclose(h);
        return false;
    }
    // every page of its code read once: the system checks a page's hash as
    // it maps it, so a page that fails does it here, under the load marker
    uintptr_t lo = UINTPTR_MAX, hi = 0;
    for (const van_pack_unit& v : views) {
        lo = std::min(lo, reinterpret_cast<uintptr_t>(v.code));
        hi = std::max(hi, reinterpret_cast<uintptr_t>(v.code) + v.code_size);
        if (v.cold) {
            lo = std::min(lo, reinterpret_cast<uintptr_t>(v.cold));
            hi = std::max(hi, reinterpret_cast<uintptr_t>(v.cold) + v.cold_size);
        }
    }
    uint8_t sum = 0;
    for (uintptr_t p = lo & ~uintptr_t(4095); p < hi; p += 4096) sum ^= *reinterpret_cast<const volatile uint8_t*>(p);
    asm volatile("" : : "r"(sum));
    out->handle = h;
    out->info = info;
    out->views = views;
    out->units.resize(count);
    for (size_t k = 0; k < count; k++) {
        const van_pack_unit& v = views[k];
        van_unit& u = out->units[k];
        std::memset(&u, 0, sizeof(u));
        u.abi = info.unit_abi;
        u.map = info.map;
        u.map_hash = info.map_hash;
        u.profile_hash = info.profile_hash;
        u.index = v.index;
        std::memcpy(u.digest, v.digest, 16);
        u.code = v.code;
        u.code_size = v.code_size;
        u.cold = v.cold;
        u.cold_size = v.cold_size;
        u.entries = v.entries;
        u.links = reinterpret_cast<const van_unit_link*>(v.links);
        u.exits = reinterpret_cast<const van_unit_exit*>(v.exits);
        u.nlinks = v.nlinks;
        u.nics = v.nics;
        u.nexits = v.nexits;
        u.flags = 0;
    }
    return true;
}

void close_pack(Loaded* pack)
{
    if (pack->handle) dlclose(pack->handle);
    pack->handle = nullptr;
    pack->units.clear();
    pack->views.clear();
}

}  // namespace van::runtime::native

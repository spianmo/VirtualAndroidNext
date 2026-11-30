// SPDX-License-Identifier: GPL-2.0-or-later
//
// The code signature's blobs are big-endian; the layouts below are those of
// codesign's output for a dylib (codesign -dvvvvvv and a hex dump of the
// signature; csreq -b for the requirement's encoding). CMS: RFC 5652 sections
// 5.1 (SignedData), 5.3 (SignerInfo), 5.4 (the signature covers the DER of
// the signed attributes with the SET OF tag), 11.1-11.3 (content type,
// message digest, signing time).
#include "sign.h"

#include <cstring>

#include "apple_ca.h"
#include "base64.h"
#include "der.h"
#include "macho.h"

namespace van::pack::sign {

namespace {

constexpr const char *OID_SIGNED_DATA = "1.2.840.113549.1.7.2";
constexpr const char *OID_DATA = "1.2.840.113549.1.7.1";
constexpr const char *OID_SHA256 = "2.16.840.1.101.3.4.2.1";
constexpr const char *OID_SHA256_WITH_RSA = "1.2.840.113549.1.1.11";
constexpr const char *OID_CONTENT_TYPE = "1.2.840.113549.1.9.3";
constexpr const char *OID_MESSAGE_DIGEST = "1.2.840.113549.1.9.4";
constexpr const char *OID_SIGNING_TIME = "1.2.840.113549.1.9.5";
constexpr const char *OID_APPLE_CDHASHES_PLIST = "1.2.840.113635.100.9.1";
constexpr const char *OID_APPLE_CDHASHES = "1.2.840.113635.100.9.2";

constexpr std::size_t CD_HEADER = 0x58;
constexpr std::size_t CDHASH_TRUNCATED = 20;

// requirement expression opcodes and match operations (as csreq encodes them)
constexpr std::uint32_t OP_IDENT = 2, OP_AND = 6, OP_CERT_FIELD = 11, OP_CERT_GENERIC = 14,
                        OP_APPLE_GENERIC_ANCHOR = 15;
constexpr std::uint32_t MATCH_EXISTS = 0, MATCH_EQUAL = 1;
constexpr std::uint32_t REQUIREMENT_DESIGNATED = 3, REQUIREMENT_EXPRESSION_FORM = 1;
// Apple's WWDR intermediate marker extension (TN3127's requirement examples)
const std::uint8_t OID_WWDR_MARKER[] = {0x2a, 0x86, 0x48, 0x86, 0xf7, 0x63, 0x64, 0x06, 0x02, 0x01};

void put_req_data(Bytes &b, const void *data, std::size_t len)
{
    put_be32(b, std::uint32_t(len));
    put_bytes(b, data, len);
    pad_to(b, 4);
}

void put_req_string(Bytes &b, const std::string &s) { put_req_data(b, s.data(), s.size()); }

} // namespace

Bytes code_directory(const std::uint8_t *image, const CodeDirectoryParams &p)
{
    const std::uint64_t page = std::uint64_t(1) << p.page_shift;
    const std::uint32_t code_slots = std::uint32_t((p.code_limit + page - 1) / page);
    const std::uint32_t special_slots = 2;
    const std::size_t ident_off = CD_HEADER;
    const std::size_t team_off = p.team_id.empty() ? 0 : ident_off + p.identifier.size() + 1;
    const std::size_t hash_off = (team_off ? team_off + p.team_id.size() + 1 : ident_off + p.identifier.size() + 1) +
                                 special_slots * 32;
    const std::size_t length = hash_off + std::size_t(code_slots) * 32;
    const bool limit64 = p.code_limit > 0xffffffffu;

    Bytes cd;
    cd.reserve(length);
    put_be32(cd, MAGIC_CODEDIRECTORY);
    put_be32(cd, std::uint32_t(length));
    put_be32(cd, CD_VERSION);
    put_be32(cd, p.flags);
    put_be32(cd, std::uint32_t(hash_off));
    put_be32(cd, std::uint32_t(ident_off));
    put_be32(cd, special_slots);
    put_be32(cd, code_slots);
    put_be32(cd, limit64 ? 0 : std::uint32_t(p.code_limit));
    put_u8(cd, 32);            // hash size
    put_u8(cd, HASH_SHA256);   // hash type
    put_u8(cd, 0);             // platform
    put_u8(cd, std::uint8_t(p.page_shift));
    put_be32(cd, 0);           // spare2
    put_be32(cd, 0);           // scatter offset
    put_be32(cd, std::uint32_t(team_off));
    put_be32(cd, 0);           // spare3
    put_be64(cd, limit64 ? p.code_limit : 0);
    put_be64(cd, p.exec_seg_base);
    put_be64(cd, p.exec_seg_limit);
    put_be64(cd, p.exec_seg_flags);
    put_cstr(cd, p.identifier);
    if (team_off)
        put_cstr(cd, p.team_id);
    // special slots, -2 first: the requirements, then the Info.plist (none)
    put_bytes(cd, p.requirements_hash.data(), 32);
    cd.insert(cd.end(), 32, 0);
    for (std::uint32_t i = 0; i < code_slots; i++) {
        std::uint64_t start = std::uint64_t(i) * page;
        std::uint64_t len = std::min(page, p.code_limit - start);
        Digest d = Sha256::of(image + start, std::size_t(len));
        put_bytes(cd, d.data(), 32);
    }
    return cd;
}

Bytes empty_requirements()
{
    Bytes b;
    put_be32(b, MAGIC_REQUIREMENTS);
    put_be32(b, 12);
    put_be32(b, 0);
    return b;
}

Bytes apple_designated_requirement(const std::string &identifier, const std::string &leaf_common_name)
{
    Bytes expr;
    // right-nested, as codesign encodes the requirement it generates (csreq
    // nests the same text to the left)
    put_be32(expr, OP_AND);
    put_be32(expr, OP_IDENT);
    put_req_string(expr, identifier);
    put_be32(expr, OP_AND);
    put_be32(expr, OP_APPLE_GENERIC_ANCHOR);
    put_be32(expr, OP_AND);
    put_be32(expr, OP_CERT_FIELD);
    put_be32(expr, 0);   // leaf
    put_req_string(expr, "subject.CN");
    put_be32(expr, MATCH_EQUAL);
    put_req_string(expr, leaf_common_name);
    put_be32(expr, OP_CERT_GENERIC);
    put_be32(expr, 1);   // the leaf's issuer
    put_req_data(expr, OID_WWDR_MARKER, sizeof OID_WWDR_MARKER);
    put_be32(expr, MATCH_EXISTS);

    Bytes req;
    put_be32(req, MAGIC_REQUIREMENT);
    put_be32(req, std::uint32_t(12 + expr.size()));
    put_be32(req, REQUIREMENT_EXPRESSION_FORM);
    put_bytes(req, expr);

    Bytes set;
    put_be32(set, MAGIC_REQUIREMENTS);
    put_be32(set, std::uint32_t(20 + req.size()));
    put_be32(set, 1);
    put_be32(set, REQUIREMENT_DESIGNATED);
    put_be32(set, 20);
    put_bytes(set, req);
    return set;
}

std::string cdhashes_plist(const std::vector<Bytes> &truncated)
{
    std::string s =
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
        "<plist version=\"1.0\">\n<dict>\n\t<key>cdhashes</key>\n\t<array>\n";
    for (const Bytes &h : truncated)
        s += "\t\t<data>\n\t\t" + base64_encode(h) + "\n\t\t</data>\n";
    s += "\t</array>\n</dict>\n</plist>\n";
    return s;
}

std::vector<Bytes> apple_chain(const Certificate &leaf)
{
    std::vector<Bytes> chain;
    const Certificate *cur = &leaf;
    std::vector<Certificate> found;
    found.reserve(4);
    for (int depth = 0; depth < 4; depth++) {
        if (cur->issuer.der == cur->subject.der)
            break;   // self-signed: the root
        const Certificate *issuer = nullptr;
        for (const Certificate &ca : apple_certificates())
            if (ca.subject.der == cur->issuer.der)
                issuer = &ca;
        if (!issuer)
            return {};
        chain.push_back(issuer->der);
        found.push_back(*issuer);
        cur = &found.back();
    }
    return chain;
}

Bytes cms_signed_attributes(const Bytes &code_directory, std::int64_t signing_time)
{
    Digest cdhash = Sha256::of(code_directory);
    Bytes full(cdhash.begin(), cdhash.end());
    Bytes truncated(cdhash.begin(), cdhash.begin() + CDHASH_TRUNCATED);
    std::vector<Bytes> attrs;
    attrs.push_back(der::seq({der::oid(OID_CONTENT_TYPE), der::set_of({der::oid(OID_DATA)})}));
    attrs.push_back(der::seq({der::oid(OID_SIGNING_TIME), der::set_of({der::time(signing_time)})}));
    attrs.push_back(der::seq({der::oid(OID_MESSAGE_DIGEST), der::set_of({der::octets(full)})}));
    attrs.push_back(der::seq({der::oid(OID_APPLE_CDHASHES),
                              der::set_of({der::seq({der::oid(OID_SHA256), der::octets(full)})})}));
    attrs.push_back(der::seq({der::oid(OID_APPLE_CDHASHES_PLIST),
                              der::set_of({der::octets(cdhashes_plist({truncated}))})}));
    return der::set_of(std::move(attrs));
}

bool cms_signed_data(const CmsInput &in, const SignFunction *sign, Bytes &out, std::string &error)
{
    if (in.leaf.rsa_modulus_bytes == 0) {
        error = "signing: the certificate's key is not RSA";
        return false;
    }
    Bytes attrs = cms_signed_attributes(in.code_directory, in.signing_time);
    Bytes signature;
    if (sign) {
        Digest digest = Sha256::of(attrs);
        if (!(*sign)(attrs, digest, signature, error)) {
            if (error.empty())
                error = "signing: the signature callback failed";
            return false;
        }
        if (signature.size() != in.leaf.rsa_modulus_bytes) {
            error = "signing: the signature has " + std::to_string(signature.size()) + " bytes, the key " +
                    std::to_string(in.leaf.rsa_modulus_bytes);
            return false;
        }
    } else {
        signature.assign(in.leaf.rsa_modulus_bytes, 0);
    }
    // signedAttrs [0] IMPLICIT: the SET's content under the context tag
    der::Reader ar(attrs.data(), attrs.size());
    der::Element set;
    ar.next(set);
    Bytes signed_attrs = der::tlv(der::CONTEXT_0, set.value, set.length);

    std::vector<Bytes> certs;
    certs.push_back(in.leaf.der);
    for (const Bytes &c : in.chain)
        certs.push_back(c);
    // certificates [0] IMPLICIT CertificateSet: a SET OF in DER order
    Bytes cert_set = der::set_of(certs);
    der::Reader cr(cert_set.data(), cert_set.size());
    der::Element cs;
    cr.next(cs);
    Bytes certificates = der::tlv(der::CONTEXT_0, cs.value, cs.length);

    Bytes alg_sha256 = der::seq({der::oid(OID_SHA256), der::null()});
    Bytes signer = der::seq({
        der::integer_u64(1),
        der::seq({in.leaf.issuer.der, in.leaf.serial}),   // IssuerAndSerialNumber
        alg_sha256,
        signed_attrs,
        der::seq({der::oid(OID_SHA256_WITH_RSA), der::null()}),
        der::octets(signature),
    });
    Bytes signed_data = der::seq({
        der::integer_u64(1),
        der::set_of({alg_sha256}),
        der::seq({der::oid(OID_DATA)}),   // detached: no eContent
        certificates,
        der::set_of({signer}),
    });
    out = der::seq({der::oid(OID_SIGNED_DATA), der::context(0, signed_data)});
    return true;
}

bool sign_macho(Bytes &image, const Options &options, const Identity *identity, std::string &error)
{
    macho::Image info;
    if (!macho::parse(image, info, error))
        return false;
    // a main executable would need CS_EXECSEG_MAIN_BINARY, as codesign sets
    // it; packs are dylibs
    if (info.filetype != macho::FILE_DYLIB && info.filetype != 8 /* MH_BUNDLE */) {
        error = "signing: not a dylib or bundle";
        return false;
    }
    if (options.identifier.empty()) {
        error = "signing: no identifier";
        return false;
    }
    const macho::Segment *text = info.segment("__TEXT");
    const macho::Segment *linkedit = info.segment("__LINKEDIT");
    if (!text || !linkedit || &info.segments.back() != linkedit) {
        error = "signing: no __TEXT, or __LINKEDIT is not the last segment";
        return false;
    }
    std::uint64_t content_end = linkedit->fileoff + linkedit->filesize;
    if (info.code_signature_command) {
        if (info.signature_offset < linkedit->fileoff) {
            error = "signing: the old signature is outside __LINKEDIT";
            return false;
        }
        content_end = info.signature_offset;
    } else if (32 + std::uint64_t(info.sizeofcmds) + 16 > info.first_section_offset) {
        error = "signing: no room for CMD_CODE_SIGNATURE after the load commands";
        return false;
    }
    if (content_end > image.size()) {
        error = "signing: __LINKEDIT past the end of the file";
        return false;
    }
    // codesign hashes arm64 code in 16 KiB pages on every platform (the
    // linker's own ad hoc signature uses 4 KiB)
    const unsigned page_shift = options.page_shift ? options.page_shift : 14;
    if (page_shift < 12 || page_shift > 16) {
        error = "signing: unsupported page size";
        return false;
    }

    std::optional<Certificate> leaf;
    std::vector<Bytes> chain;
    std::string team = options.team_id;
    Bytes requirements = empty_requirements();
    if (identity) {
        leaf = parse_certificate(identity->certificate, error);
        if (!leaf)
            return false;
        if (!identity->sign) {
            error = "signing: no signature callback";
            return false;
        }
        chain = identity->chain.empty() ? apple_chain(*leaf) : identity->chain;
        // a leaf alone, with a Team ID, never loads: no signature without a chain
        if (chain.empty()) {
            error = "signing: the certificate is not issued by a bundled Apple CA (its issuer's name is none of "
                    "theirs) and no chain was given";
            return false;
        }
        if (team.empty())
            team = leaf->subject.org_unit;
        // Apple's chain gets Xcode's designated requirement; another chain
        // (a test identity) none, as ad hoc
        if (identity->chain.empty())
            requirements = apple_designated_requirement(options.identifier, leaf->subject.common_name);
    }

    const std::uint64_t dataoff = align_up(content_end, 16);
    CodeDirectoryParams cdp;
    cdp.identifier = options.identifier;
    cdp.team_id = identity ? team : std::string();
    cdp.flags = identity ? 0 : CD_FLAG_ADHOC;
    cdp.code_limit = dataoff;
    cdp.page_shift = page_shift;
    cdp.exec_seg_base = text->fileoff;
    cdp.exec_seg_limit = text->filesize;
    cdp.exec_seg_flags = options.exec_seg_flags;
    cdp.requirements_hash = Sha256::of(requirements);

    // the signature's size first (a placeholder signature of the key's size)
    const std::uint64_t page = std::uint64_t(1) << page_shift;
    const std::size_t cd_size = CD_HEADER + options.identifier.size() + 1 + (cdp.team_id.empty() ? 0 : cdp.team_id.size() + 1) +
                                2 * 32 + std::size_t((dataoff + page - 1) / page) * 32;
    std::size_t cms_size = 0;
    CmsInput cms_in;
    if (identity) {
        cms_in.code_directory.assign(cd_size, 0);
        cms_in.leaf = *leaf;
        cms_in.chain = chain;
        cms_in.signing_time = options.signing_time;
        Bytes placeholder;
        if (!cms_signed_data(cms_in, nullptr, placeholder, error))
            return false;
        cms_size = placeholder.size();
    }
    const std::size_t superblob_size = 12 + 3 * 8 + cd_size + requirements.size() + 8 + cms_size;
    const std::size_t datasize = options.reserve ? options.reserve : std::size_t(align_up(superblob_size, 16));
    if (datasize < superblob_size) {
        error = "signing: the reserved space (" + std::to_string(datasize) + " bytes) is smaller than the signature (" +
                std::to_string(superblob_size) + ")";
        return false;
    }
    if (dataoff + datasize > 0xffffffffu) {
        error = "signing: image larger than 4 GiB";
        return false;
    }

    // the layout: LC_CODE_SIGNATURE, __LINKEDIT's sizes, the file's end
    image.resize(dataoff);
    image.resize(dataoff + datasize, 0);
    std::uint8_t *p = image.data();
    std::size_t cmd = info.code_signature_command;
    if (!cmd) {
        cmd = 32 + info.sizeofcmds;
        std::memset(p + cmd, 0, 16);
        set_le32(p + cmd, macho::CMD_CODE_SIGNATURE);
        set_le32(p + cmd + 4, 16);
        set_le32(p + 16, info.ncmds + 1);
        set_le32(p + 20, info.sizeofcmds + 16);
    }
    set_le32(p + cmd + 8, std::uint32_t(dataoff));
    set_le32(p + cmd + 12, std::uint32_t(datasize));
    const std::uint64_t le_filesize = dataoff + datasize - linkedit->fileoff;
    set_le64(p + linkedit->command_offset + 32, align_up(le_filesize, macho::SEGMENT_ALIGN));
    set_le64(p + linkedit->command_offset + 48, le_filesize);

    Bytes cd = code_directory(image.data(), cdp);
    if (cd.size() != cd_size) {
        error = "signing: CodeDirectory size mismatch";
        return false;
    }
    Bytes cms;
    if (identity) {
        cms_in.code_directory = cd;
        if (!cms_signed_data(cms_in, &identity->sign, cms, error))
            return false;
        if (cms.size() != cms_size) {
            error = "signing: CMS size mismatch";
            return false;
        }
    }
    Bytes sb;
    put_be32(sb, MAGIC_SUPERBLOB);
    put_be32(sb, std::uint32_t(superblob_size));
    put_be32(sb, 3);
    std::uint32_t off = 12 + 3 * 8;
    put_be32(sb, SLOT_CODEDIRECTORY);
    put_be32(sb, off);
    off += std::uint32_t(cd.size());
    put_be32(sb, SLOT_REQUIREMENTS);
    put_be32(sb, off);
    off += std::uint32_t(requirements.size());
    put_be32(sb, SLOT_SIGNATURE);
    put_be32(sb, off);
    put_bytes(sb, cd);
    put_bytes(sb, requirements);
    put_be32(sb, MAGIC_BLOBWRAPPER);
    put_be32(sb, std::uint32_t(8 + cms.size()));
    put_bytes(sb, cms);
    if (sb.size() != superblob_size) {
        error = "signing: SuperBlob size mismatch";
        return false;
    }
    std::memcpy(p + dataoff, sb.data(), sb.size());
    return true;
}

bool read_signature(const Bytes &image, Signature &out, std::string &error)
{
    out = Signature{};
    macho::Image info;
    if (!macho::parse(image, info, error))
        return false;
    if (!info.code_signature_command || info.signature_size < 12) {
        error = "signature: none";
        return false;
    }
    const std::uint8_t *sb = image.data() + info.signature_offset;
    const std::size_t sb_max = info.signature_size;
    if (get_be32(sb) != MAGIC_SUPERBLOB || get_be32(sb + 4) > sb_max) {
        error = "signature: no SuperBlob";
        return false;
    }
    const std::uint32_t sb_len = get_be32(sb + 4), count = get_be32(sb + 8);
    if (12 + std::uint64_t(count) * 8 > sb_len) {
        error = "signature: malformed SuperBlob index";
        return false;
    }
    for (std::uint32_t i = 0; i < count; i++) {
        std::uint32_t type = get_be32(sb + 12 + 8 * i), off = get_be32(sb + 16 + 8 * i);
        if (off + 8ull > sb_len || off + std::uint64_t(get_be32(sb + off + 4)) > sb_len) {
            error = "signature: blob past the SuperBlob";
            return false;
        }
        const std::uint8_t *blob = sb + off;
        const std::uint32_t len = get_be32(blob + 4);
        if (type == SLOT_CODEDIRECTORY)
            out.code_directory.assign(blob, blob + len);
        else if (type == SLOT_REQUIREMENTS)
            out.requirements.assign(blob, blob + len);
        else if (type == SLOT_SIGNATURE && len > 8)
            out.cms.assign(blob + 8, blob + len);
    }
    const Bytes &cd = out.code_directory;
    if (cd.size() < CD_HEADER || get_be32(cd.data()) != MAGIC_CODEDIRECTORY) {
        error = "signature: no CodeDirectory";
        return false;
    }
    const std::uint8_t *c = cd.data();
    out.cd_version = get_be32(c + 8);
    out.flags = get_be32(c + 12);
    const std::uint32_t hash_off = get_be32(c + 16), ident_off = get_be32(c + 20);
    out.special_slots = get_be32(c + 24);
    out.code_slots = get_be32(c + 28);
    out.code_limit = get_be32(c + 32);
    out.hash_type = c[37];
    out.page_shift = c[39];
    const std::uint32_t team_off = get_be32(c + 48);
    out.exec_seg_base = get_be64(c + 64);
    out.exec_seg_limit = get_be64(c + 72);
    out.exec_seg_flags = get_be64(c + 80);
    if (ident_off >= cd.size() || team_off >= cd.size() || hash_off + 32ull * out.code_slots > cd.size() ||
        hash_off < 32ull * out.special_slots) {
        error = "signature: malformed CodeDirectory";
        return false;
    }
    out.identifier = std::string(reinterpret_cast<const char *>(c + ident_off), strnlen(reinterpret_cast<const char *>(c + ident_off), cd.size() - ident_off));
    if (team_off)
        out.team_id = std::string(reinterpret_cast<const char *>(c + team_off), strnlen(reinterpret_cast<const char *>(c + team_off), cd.size() - team_off));
    out.cdhash = Sha256::of(cd);
    return true;
}

bool verify_hashes(const Bytes &image, const Signature &sig, std::string &error)
{
    const std::uint8_t *c = sig.code_directory.data();
    const std::uint32_t hash_off = get_be32(c + 16);
    if (sig.hash_type != HASH_SHA256 || sig.page_shift < 12 || sig.page_shift > 16) {
        error = "signature: unsupported hash or page size";
        return false;
    }
    const std::uint64_t page = std::uint64_t(1) << sig.page_shift;
    if (sig.code_limit > image.size() || (sig.code_limit + page - 1) / page != sig.code_slots) {
        error = "signature: code limit and slots disagree";
        return false;
    }
    for (std::uint32_t i = 0; i < sig.code_slots; i++) {
        std::uint64_t start = std::uint64_t(i) * page;
        Digest d = Sha256::of(image.data() + start, std::size_t(std::min(page, sig.code_limit - start)));
        if (std::memcmp(d.data(), c + hash_off + 32 * i, 32) != 0) {
            error = "signature: page " + std::to_string(i) + " does not match its hash";
            return false;
        }
    }
    if (sig.special_slots >= 2) {
        Digest d = Sha256::of(sig.requirements);
        if (std::memcmp(d.data(), c + hash_off - 64, 32) != 0) {
            error = "signature: the requirements do not match slot -2";
            return false;
        }
    }
    return true;
}

} // namespace van::pack::sign

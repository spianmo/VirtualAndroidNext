// SPDX-License-Identifier: GPL-2.0-or-later
//
// RFC 5652 sections 3 (ContentInfo) and 5.1-5.2 (SignedData,
// EncapsulatedContentInfo); the property list's keys as TN3125 names them.
#include "profile.h"

#include <cstring>

#include "der.h"
#include "plist.h"

namespace van::pack {

bool Profile::has_certificate(const Digest &sha256) const
{
    for (const Digest &d : developer_certificate_sha256)
        if (d == sha256)
            return true;
    return false;
}

bool cms_content(const std::uint8_t *data, std::size_t len, Bytes &content, std::string &error)
{
    der::Reader top(data, len);
    der::Element ci, type, explicit0, sd, version, algs, encap, etype, econtent, octets;
    if (!top.expect(der::SEQUENCE, ci)) {
        error = "CMS: " + top.error();
        return false;
    }
    der::Reader r(ci);
    if (!r.expect(der::OID, type) || der::oid_to_string(type) != "1.2.840.113549.1.7.2") {
        error = "CMS: not SignedData";
        return false;
    }
    if (!r.expect(der::CONTEXT_0, explicit0)) {
        error = "CMS: " + r.error();
        return false;
    }
    der::Reader e0(explicit0);
    if (!e0.expect(der::SEQUENCE, sd)) {
        error = "CMS: " + e0.error();
        return false;
    }
    der::Reader s(sd);
    if (!s.expect(der::INTEGER, version) || !s.expect(der::SET, algs) || !s.expect(der::SEQUENCE, encap)) {
        error = "CMS: SignedData: " + s.error();
        return false;
    }
    der::Reader en(encap);
    if (!en.expect(der::OID, etype)) {
        error = "CMS: EncapsulatedContentInfo: " + en.error();
        return false;
    }
    if (!en.optional(der::CONTEXT_0, econtent)) {
        error = "CMS: no content (a detached signature)";
        return false;
    }
    der::Reader ec(econtent);
    if (!ec.next(octets) || !der::octet_string(octets, content)) {
        error = "CMS: malformed content";
        return false;
    }
    return true;
}

std::optional<Profile> parse_profile(const std::uint8_t *data, std::size_t len, std::string &error)
{
    Bytes content;
    if (!cms_content(data, len, content, error)) {
        error = "profile: " + error;
        return std::nullopt;
    }
    auto root = plist::parse(std::string_view(reinterpret_cast<const char *>(content.data()), content.size()), error);
    if (!root) {
        error = "profile: " + error;
        return std::nullopt;
    }
    if (root->type != plist::Value::Type::Dict) {
        error = "profile: the property list is not a dictionary";
        return std::nullopt;
    }
    using T = plist::Value::Type;
    Profile p;
    auto str = [&](const char *key, std::string &out) {
        if (const plist::Value *v = root->get(key); v && v->type == T::String)
            out = v->string;
    };
    str("Name", p.name);
    str("UUID", p.uuid);
    str("AppIDName", p.app_id_name);
    str("TeamName", p.team_name);
    if (const plist::Value *v = root->get("TeamIdentifier"); v && v->type == T::Array)
        for (const plist::Value &t : v->array)
            if (t.type == T::String)
                p.team_identifiers.push_back(t.string);
    if (const plist::Value *v = root->get("Platform"); v && v->type == T::Array)
        for (const plist::Value &t : v->array)
            if (t.type == T::String)
                p.platforms.push_back(t.string);
    if (const plist::Value *v = root->get("CreationDate"); v && v->type == T::Date)
        p.creation = v->integer;
    const plist::Value *exp = root->get("ExpirationDate");
    if (!exp || exp->type != T::Date) {
        error = "profile: no ExpirationDate";
        return std::nullopt;
    }
    p.expiration = exp->integer;
    if (const plist::Value *ent = root->get("Entitlements"); ent && ent->type == T::Dict) {
        if (const plist::Value *v = ent->get("application-identifier"); v && v->type == T::String)
            p.application_identifier = v->string;
        if (const plist::Value *v = ent->get("get-task-allow"); v && v->type == T::Bool)
            p.get_task_allow = v->integer != 0;
    }
    const plist::Value *certs = root->get("DeveloperCertificates");
    if (!certs || certs->type != T::Array) {
        error = "profile: no DeveloperCertificates";
        return std::nullopt;
    }
    for (const plist::Value &c : certs->array) {
        if (c.type != T::Data)
            continue;
        p.developer_certificates.push_back(c.data);
        p.developer_certificate_sha256.push_back(Sha256::of(c.data));
    }
    if (p.team_identifiers.empty()) {
        error = "profile: no TeamIdentifier";
        return std::nullopt;
    }
    return p;
}

} // namespace van::pack

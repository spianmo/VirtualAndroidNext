// SPDX-License-Identifier: GPL-2.0-or-later
//
// Native code's signing certificate and this app's provisioning profile
// (README.md, Native code): the facts of an X.509 certificate (DER: its
// SHA-256, validity, common name, the team in its organizational unit, its
// key's type and size) and of embedded.mobileprovision (CMS-wrapped plist:
// its team, expiry and developer certificates), and the check of one
// against the other that the Native code screen shows. iOS loads a pack
// only when its signing certificate is one of the profile's developer
// certificates and neither has expired. Foundation and CryptoKit only;
// written from RFC 5280 (X.509), RFC 5652 (CMS), X.690 (DER) and Apple's
// TN3125 (profiles).
import CryptoKit
import Foundation

/// A DER element: its tag and where its value is in the bytes it was read from
struct DERElement: Equatable, Sendable {
    var tag: UInt8
    /// the value's bytes (indices into the reader's bytes)
    var value: Range<Int>
    /// the whole element, header included
    var whole: Range<Int>

    var constructed: Bool { tag & 0x20 != 0 }
}

/// Reads DER (definite lengths only; BER's indefinite length is refused)
struct DERReader: Sendable {
    struct Malformed: Error, Equatable {}

    let bytes: [UInt8]

    init(_ data: Data) { bytes = [UInt8](data) }
    init(bytes: [UInt8]) { self.bytes = bytes }

    /// The element at `offset`, within `limit` (default: the end)
    func element(at offset: Int, limit: Int? = nil) throws -> DERElement {
        let end = limit ?? bytes.count
        guard offset >= 0, offset + 2 <= end else { throw Malformed() }
        let tag = bytes[offset]
        // multi-byte tags (low five bits all set) are not used here
        guard tag & 0x1f != 0x1f else { throw Malformed() }
        var p = offset + 1
        let first = bytes[p]
        p += 1
        var length = 0
        if first < 0x80 {
            length = Int(first)
        } else {
            let count = Int(first & 0x7f)
            // 0x80: indefinite (BER); more than 4 bytes: larger than any input here
            guard count >= 1, count <= 4, p + count <= end else { throw Malformed() }
            for _ in 0..<count {
                length = length << 8 | Int(bytes[p])
                p += 1
            }
        }
        guard length <= end - p else { throw Malformed() }
        return DERElement(tag: tag, value: p..<(p + length), whole: offset..<(p + length))
    }

    /// The elements inside a constructed one
    func children(of e: DERElement) throws -> [DERElement] {
        guard e.constructed else { throw Malformed() }
        var out: [DERElement] = []
        var p = e.value.lowerBound
        while p < e.value.upperBound {
            let c = try element(at: p, limit: e.value.upperBound)
            out.append(c)
            p = c.whole.upperBound
        }
        return out
    }

    func data(_ range: Range<Int>) -> Data { Data(bytes[range]) }

    /// An OBJECT IDENTIFIER's value as dotted text
    func oid(_ e: DERElement) throws -> String {
        guard e.tag == 0x06, !e.value.isEmpty else { throw Malformed() }
        var parts: [UInt64] = []
        var v: UInt64 = 0
        for i in e.value {
            v = v << 7 | UInt64(bytes[i] & 0x7f)
            if bytes[i] & 0x80 == 0 {
                parts.append(v)
                v = 0
            }
        }
        guard let head = parts.first else { throw Malformed() }
        let a: UInt64 = head < 40 ? 0 : head < 80 ? 1 : 2
        return ([a, head - a * 40] + parts.dropFirst()).map(String.init).joined(separator: ".")
    }

    /// A string attribute's value (UTF8String, PrintableString, IA5String,
    /// T61String as Latin-1, BMPString)
    func string(_ e: DERElement) -> String? {
        let raw = data(e.value)
        switch e.tag {
        case 0x0c, 0x13, 0x16: return String(data: raw, encoding: .utf8)
        case 0x14: return String(data: raw, encoding: .isoLatin1)
        case 0x1e: return String(data: raw, encoding: .utf16BigEndian)
        default: return nil
        }
    }

    /// UTCTime or GeneralizedTime (UTC, seconds; RFC 5280 §4.1.2.5)
    func time(_ e: DERElement) throws -> Date {
        guard let text = String(data: data(e.value), encoding: .ascii), text.hasSuffix("Z") else { throw Malformed() }
        let digits = Array(text.dropLast())
        guard digits.allSatisfy(\.isASCII), digits.allSatisfy(\.isNumber) else { throw Malformed() }
        func number(_ from: Int, _ count: Int) -> Int { Int(String(digits[from..<(from + count)]))! }
        var c = DateComponents()
        c.timeZone = TimeZone(identifier: "UTC")
        let p: Int
        switch (e.tag, digits.count) {
        case (0x17, 12):
            let yy = number(0, 2)
            c.year = yy >= 50 ? 1900 + yy : 2000 + yy
            p = 2
        case (0x18, 14):
            c.year = number(0, 4)
            p = 4
        default:
            throw Malformed()
        }
        c.month = number(p, 2)
        c.day = number(p + 2, 2)
        c.hour = number(p + 4, 2)
        c.minute = number(p + 6, 2)
        c.second = number(p + 8, 2)
        var calendar = Calendar(identifier: .gregorian)
        calendar.timeZone = TimeZone(identifier: "UTC")!
        guard c.isValidDate(in: calendar), let date = calendar.date(from: c) else { throw Malformed() }
        return date
    }
}

/// What a certificate says (none of it goes to a log: the screen only)
struct NativeCertificateInfo: Equatable, Sendable {
    /// SHA-256 of the DER: the packs' headers name the certificate by it
    var sha256: Data
    var notBefore: Date
    var notAfter: Date
    /// The subject's common name ("Apple Development: ...")
    var commonName: String?
    /// The subject's organizational unit: an Apple certificate's Team ID
    var team: String?
    /// The issuer's common name
    var issuer: String?
    /// The key is RSA (what the signer of packs takes), and its modulus' bits
    var rsa: Bool
    var keyBits: Int

    struct Unreadable: Error, Equatable {}

    private static let oidCommonName = "2.5.4.3"
    private static let oidUnit = "2.5.4.11"
    private static let oidRSA = "1.2.840.113549.1.1.1"

    init(sha256: Data, notBefore: Date, notAfter: Date, commonName: String?, team: String?, issuer: String?,
         rsa: Bool, keyBits: Int) {
        self.sha256 = sha256
        self.notBefore = notBefore
        self.notAfter = notAfter
        self.commonName = commonName
        self.team = team
        self.issuer = issuer
        self.rsa = rsa
        self.keyBits = keyBits
    }

    /// Reads a DER certificate (RFC 5280 §4.1); `Unreadable` for anything else
    init(der: Data) throws {
        let r = DERReader(der)
        do {
            let cert = try r.element(at: 0)
            guard cert.tag == 0x30, cert.whole.upperBound == r.bytes.count else { throw Unreadable() }
            let parts = try r.children(of: cert)
            guard parts.count == 3, parts[0].tag == 0x30 else { throw Unreadable() }
            var tbs = try r.children(of: parts[0])
            // version [0] EXPLICIT, optional
            if tbs.first?.tag == 0xa0 { tbs.removeFirst() }
            // serialNumber, signature, issuer, validity, subject, subjectPublicKeyInfo
            guard tbs.count >= 6, tbs[2].tag == 0x30, tbs[3].tag == 0x30, tbs[4].tag == 0x30, tbs[5].tag == 0x30
            else { throw Unreadable() }
            let validity = try r.children(of: tbs[3])
            guard validity.count == 2 else { throw Unreadable() }
            notBefore = try r.time(validity[0])
            notAfter = try r.time(validity[1])
            let subject = try Self.attributes(r, tbs[4])
            commonName = subject[Self.oidCommonName]
            team = subject[Self.oidUnit]
            issuer = try Self.attributes(r, tbs[2])[Self.oidCommonName]
            let spki = try r.children(of: tbs[5])
            guard spki.count == 2, spki[0].tag == 0x30, spki[1].tag == 0x03 else { throw Unreadable() }
            let algorithm = try r.children(of: spki[0])
            guard let oid = algorithm.first else { throw Unreadable() }
            rsa = try r.oid(oid) == Self.oidRSA
            keyBits = 0
            if rsa {
                // BIT STRING: the unused bits' count, then RSAPublicKey
                // SEQUENCE { modulus INTEGER, publicExponent INTEGER }
                let bits = spki[1].value
                guard bits.count > 1, r.bytes[bits.lowerBound] == 0 else { throw Unreadable() }
                let key = try r.element(at: bits.lowerBound + 1, limit: bits.upperBound)
                let fields = try r.children(of: key)
                guard fields.count == 2, fields[0].tag == 0x02 else { throw Unreadable() }
                let modulus = fields[0].value.drop { r.bytes[$0] == 0 }
                if let top = modulus.first {
                    keyBits = (modulus.count - 1) * 8 + (8 - r.bytes[top].leadingZeroBitCount)
                }
            }
            sha256 = Data(SHA256.hash(data: der))
        } catch {
            throw Unreadable()
        }
    }

    /// A Name's attributes (RFC 5280 §4.1.2.4), the first value of each type
    private static func attributes(_ r: DERReader, _ name: DERElement) throws -> [String: String] {
        var out: [String: String] = [:]
        for rdn in try r.children(of: name) {
            for atv in try r.children(of: rdn) {
                let pair = try r.children(of: atv)
                guard pair.count == 2 else { continue }
                let type = try r.oid(pair[0])
                if out[type] == nil, let value = r.string(pair[1]) { out[type] = value }
            }
        }
        return out
    }
}

/// What this app's provisioning profile says (TN3125): its team, its
/// expiry and the SHA-256 of each developer certificate it lists
struct NativeProvisioningProfile: Equatable, Sendable {
    var team: String
    var expiration: Date
    var certificates: Set<Data>

    struct Unreadable: Error, Equatable {}

    init(team: String, expiration: Date, certificates: Set<Data>) {
        self.team = team
        self.expiration = expiration
        self.certificates = certificates
    }

    /// embedded.mobileprovision's bytes: CMS SignedData whose content is the
    /// profile's plist (a profile the CMS walk cannot read is searched for
    /// its plist)
    init(data: Data) throws {
        guard let plist = Self.content(data) ?? Self.scan(data),
              let dict = try? PropertyListSerialization.propertyList(from: plist, format: nil) as? [String: Any],
              let team = (dict["TeamIdentifier"] as? [String])?.first,
              let expiration = dict["ExpirationDate"] as? Date,
              let certs = dict["DeveloperCertificates"] as? [Data] else {
            throw Unreadable()
        }
        self.team = team
        self.expiration = expiration
        certificates = Set(certs.map { Data(SHA256.hash(data: $0)) })
    }

    /// This application's profile (an iPhone build); nil without one (the
    /// Simulator, a Mac) or when it cannot be read
    static func embedded(in bundle: Bundle = .main) -> NativeProvisioningProfile? {
        guard let url = bundle.url(forResource: "embedded", withExtension: "mobileprovision"),
              let data = try? Data(contentsOf: url) else { return nil }
        return try? NativeProvisioningProfile(data: data)
    }

    /// ContentInfo { signedData, [0] SignedData { version, digestAlgorithms,
    /// encapContentInfo { eContentType, [0] OCTET STRING } ... } }
    private static func content(_ data: Data) -> Data? {
        let r = DERReader(data)
        guard let info = try? r.element(at: 0), info.tag == 0x30,
              let top = try? r.children(of: info), top.count == 2, top[1].tag == 0xa0,
              let wrapped = try? r.children(of: top[1]), let signed = wrapped.first, signed.tag == 0x30,
              let fields = try? r.children(of: signed), fields.count >= 3, fields[2].tag == 0x30,
              let encap = try? r.children(of: fields[2]), encap.count == 2, encap[1].tag == 0xa0,
              let octets = try? r.children(of: encap[1]), let content = octets.first else { return nil }
        switch content.tag {
        case 0x04:
            return r.data(content.value)
        case 0x24:
            // constructed OCTET STRING: its chunks joined
            guard let chunks = try? r.children(of: content), chunks.allSatisfy({ $0.tag == 0x04 }) else { return nil }
            return chunks.reduce(into: Data()) { $0.append(r.data($1.value)) }
        default:
            return nil
        }
    }

    /// The plist's bytes found in the file (`<?xml` to `</plist>`)
    private static func scan(_ data: Data) -> Data? {
        guard let start = data.range(of: Data("<?xml".utf8)) ?? data.range(of: Data("<plist".utf8)),
              let end = data.range(of: Data("</plist>".utf8), in: start.lowerBound..<data.endIndex) else { return nil }
        return data.subdata(in: start.lowerBound..<end.upperBound)
    }
}

/// Something the Native code screen says about the identity
enum NativeIdentityIssue: Equatable, Sendable {
    /// not RSA: the signer of packs takes RSA keys (Apple's development certificates)
    case notRSA
    case notYetValid(Date)
    case expired(Date)
    /// this app's profile has expired
    case profileExpired(Date)
    /// the profile does not list the certificate: iOS would refuse its packs
    case notInProfile
    /// the certificate's team is not the profile's
    case otherTeam
    /// signing stops within `NativeIdentityCheck.warningDays`
    case expiresSoon(Date)
    /// no profile to check against (the Simulator, a Mac, an unsigned build)
    case noProfile

    /// iOS would refuse what this identity signs
    var blocking: Bool {
        switch self {
        case .notRSA, .notYetValid, .expired, .profileExpired, .notInProfile, .otherTeam: return true
        case .expiresSoon, .noProfile: return false
        }
    }

    /// The words in the user's language (`bundle`'s catalog, `locale`'s
    /// language and dates)
    func message(bundle: Bundle = .main, locale: Locale = .current) -> String {
        func day(_ d: Date) -> String { NativeIdentityCheck.day(d, locale: locale) }
        switch self {
        case .notRSA:
            return String(localized: "The certificate's key is not RSA. Import an Apple Development identity: its key is RSA.",
                          bundle: bundle, locale: locale, comment: "Native code: certificate check")
        case .notYetValid(let d):
            return String(localized: "The certificate is valid only from \(day(d)).", bundle: bundle, locale: locale,
                          comment: "Native code: certificate check; a date")
        case .expired(let d):
            return String(localized: "The certificate expired on \(day(d)). Import the renewed one.", bundle: bundle,
                          locale: locale, comment: "Native code: certificate check; a date")
        case .profileExpired(let d):
            return String(localized: "This app's provisioning profile expired on \(day(d)). Refresh the app (SideStore, AltStore or Xcode).",
                          bundle: bundle, locale: locale, comment: "Native code: certificate check; a date")
        case .notInProfile:
            return String(localized: "This app's provisioning profile does not list this certificate, so iOS would refuse the code it signs. Import the certificate this app is signed with.",
                          bundle: bundle, locale: locale, comment: "Native code: certificate check")
        case .otherTeam:
            return String(localized: "The certificate belongs to another team than this app's provisioning profile.",
                          bundle: bundle, locale: locale, comment: "Native code: certificate check")
        case .expiresSoon(let d):
            return String(localized: "Native code can be signed until \(day(d)). Free developer accounts sign apps for 7 days: when the app is refreshed with a new certificate, import that one.",
                          bundle: bundle, locale: locale, comment: "Native code: certificate check; a date")
        case .noProfile:
            return String(localized: "This build has no provisioning profile to check the certificate against.",
                          bundle: bundle, locale: locale, comment: "Native code: certificate check (the Simulator, a Mac)")
        }
    }
}

/// The identity's certificate checked against this app's profile
struct NativeIdentityCheck: Equatable, Sendable {
    /// Days before the end of signing when the screen warns (free
    /// accounts' profiles last 7 days)
    static let warningDays = 7

    var issues: [NativeIdentityIssue]
    /// What it signs loads until then: the earlier of the certificate's
    /// and the profile's ends
    var usableUntil: Date

    /// iOS would load what it signs
    var usable: Bool { !issues.contains(where: \.blocking) }

    static func evaluate(_ c: NativeCertificateInfo, profile: NativeProvisioningProfile?,
                         now: Date = Date()) -> NativeIdentityCheck {
        var issues: [NativeIdentityIssue] = []
        if !c.rsa { issues.append(.notRSA) }
        if c.notBefore > now { issues.append(.notYetValid(c.notBefore)) }
        if c.notAfter <= now { issues.append(.expired(c.notAfter)) }
        var until = c.notAfter
        if let p = profile {
            until = min(until, p.expiration)
            if p.expiration <= now { issues.append(.profileExpired(p.expiration)) }
            if !p.certificates.contains(c.sha256) { issues.append(.notInProfile) }
            if c.team != p.team { issues.append(.otherTeam) }
        } else {
            issues.append(.noProfile)
        }
        if until > now, until.timeIntervalSince(now) < Double(warningDays) * 86400 {
            issues.append(.expiresSoon(until))
        }
        return NativeIdentityCheck(issues: issues, usableUntil: until)
    }

    /// A date as the screen shows it (the user's locale)
    static func day(_ d: Date, locale: Locale = .current) -> String {
        d.formatted(Date.FormatStyle(date: .abbreviated, time: .shortened).locale(locale))
    }

    /// Whole days from now until `d` (0 when past)
    static func days(until d: Date, now: Date = Date()) -> Int { max(0, Int(d.timeIntervalSince(now) / 86400)) }
}

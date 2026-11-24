// SPDX-License-Identifier: GPL-2.0-or-later
//
// Why the images library does not support an image, in the user's language.
// The library words its reason in English (images/src/catalog.cpp,
// classify()); the app recognises each kind by the start of that text and
// says it from its own catalog, with the image's fields. A reason of
// another kind (a profile's own note) is shown as the library has it.
import Foundation

enum SupportReason {
    /// The kinds of the library's reasons the app words itself
    enum Kind: Equatable, Sendable {
        case abi
        case pageSize
        case belowAPI28
        case noProfiles
        case noProfile(api: String)
        case formFactor(tag: String)
        case profileUnsupported(api: String)
    }

    /// The kind of the library's `reason`; nil for another (a profile's
    /// own note, a supported image's tier)
    static func kind(_ reason: String) -> Kind? {
        if reason.hasPrefix("ABI ") { return .abi }
        if reason.hasPrefix("16 KiB page-size image") { return .pageSize }  // i18n-verbatim: the library's text
        if reason.hasPrefix("API "), reason.contains(") is below 28") {  // i18n-verbatim: the library's text
            return .belowAPI28
        }
        if reason == "no profiles loaded" { return .noProfiles }  // i18n-verbatim: the library's text
        if let api = remainder(reason, after: "no profile for API ") {  // i18n-verbatim: the library's text
            return .noProfile(api: api)
        }
        // "form factor '<tag>' has no profile (phone images only)"
        let formFactor = "form factor '"  // i18n-verbatim: the library's text
        if let rest = remainder(reason, after: formFactor), let quote = rest.firstIndex(of: "'"),
           rest[quote...].hasPrefix("' has no profile") {  // i18n-verbatim: the library's text
            return .formFactor(tag: String(rest[..<quote]))
        }
        // "profile marks API <api> unsupported" (a profile of tier 0 without a note)
        let marks = "profile marks API "  // i18n-verbatim: the library's text
        if let rest = remainder(reason, after: marks), rest.hasSuffix(" unsupported") {
            return .profileUnsupported(api: String(rest.dropLast(" unsupported".count)))
        }
        return nil
    }

    /// The library's `reason` for an image of ABI `abi`, API level `apiMajor`
    /// (Android `android`), in the user's language
    static func text(_ reason: String, abi: String, apiMajor: Int, android: String) -> String {
        switch kind(reason) {
        case .abi:
            String(localized: "ABI \(abi) is not arm64-v8a", comment: "Unsupported image; its ABI")
        case .pageSize:
            String(localized: "16 KiB page-size image: the kernel offers 4 KiB guest pages only",
                   comment: "Unsupported image")
        case .belowAPI28:
            String(localized: "API \(apiMajor) (Android \(android)) is below 28 and not supported yet",
                   comment: "Unsupported image; its API level and Android version")
        case .noProfiles:
            String(localized: "The app's profiles are missing.")
        case .noProfile(let api):
            String(localized: "No profile for API \(api)", comment: "Unsupported image; its API level")
        case .formFactor(let tag):
            String(localized: "No profile for the form factor \(tag): phone images only",
                   comment: "Unsupported image; its tag (a form factor)")
        case .profileUnsupported(let api):
            String(localized: "The profile of API \(api) marks it unsupported",
                   comment: "Unsupported image; its API level")
        case nil:
            reason
        }
    }

    private static func remainder(_ text: String, after prefix: String) -> String? {
        text.hasPrefix(prefix) ? String(text.dropFirst(prefix.count)) : nil
    }
}

extension CatalogImage {
    /// supportReason in the user's language (SupportReason)
    var localizedSupportReason: String {
        SupportReason.text(supportReason, abi: abi, apiMajor: apiMajor, android: android)
    }
}

extension InstalledImage {
    /// supportReason in the user's language (SupportReason)
    var localizedSupportReason: String {
        SupportReason.text(supportReason, abi: abi, apiMajor: apiMajor, android: android)
    }
}

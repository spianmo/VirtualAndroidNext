// SPDX-License-Identifier: GPL-2.0-or-later
//
// The images library's errors in the user's language. The library words
// its errors in English (images/src: install.cpp, prepare.cpp, zip.cpp,
// store.cpp, fileio.cpp, capi.cpp); the app sorts each into a kind by its
// code and the start or the words of that text and says it from its own
// catalog, the library's text kept as a detail line (an error of no known
// kind under a general title). The words take a bundle and a locale so the
// model tests can say them in each language.
import Foundation

extension ImagesError {
    enum Kind: Equatable, Sendable {
        case cancelled
        /// a checksum, a size or the archive's own CRC does not match
        case damaged
        /// the file is not a zip archive (or one the library does not read)
        case notArchive
        /// the disk is full
        case noSpace
        /// the image is not supported (the library's support reason follows)
        case unsupported
        /// the image is installed already
        case installed
        /// the file or the image is not there
        case missing
        /// the app's profile for the image is missing or broken
        case profile
        /// a launch option or a device setting the image does not take
        case settings
        /// a file of the app's could not be read or written
        case files
        case memory
        /// another error of the library's
        case other
    }

    /// The kind of the library's error
    var kind: Kind {
        if isCancelled || message == "cancelled" { return .cancelled }  // i18n-verbatim: the library's words
        let m = message
        func has(_ words: String...) -> Bool { words.contains { m.contains($0) } }
        func starts(_ prefixes: String...) -> Bool { prefixes.contains { m.hasPrefix($0) } }
        // i18n-verbatim: the library's words, matched
        if has("No space left on device", "Disk quota exceeded") { return .noSpace }
        // i18n-verbatim: the library's words, matched
        if has("out of memory") { return .memory }
        // i18n-verbatim: the library's words, matched
        if starts("the image is not supported") { return .unsupported }
        // i18n-verbatim: the library's words, matched
        if has(": SHA-1 ", "CRC-32 mismatch", "size mismatch", "truncated", "corrupt", ": size ", "inflate failed",
               "more data than the declared size") { return .damaged }
        // i18n-verbatim: the library's words, matched
        if has("not a zip file", "zip files are not supported", "zip64", "central directory", "encrypted entry",
               "unsupported compression method", "no source.properties", "has no system.img",
               "unsafe path in archive", "symbolic link in archive") { return .notArchive }
        // i18n-verbatim: the library's words, matched
        if m.hasSuffix(" is already installed") { return .installed }
        // i18n-verbatim: the library's words, matched
        if m.hasSuffix(" does not exist") || m == "no such image" || has("is not an installed image") {
            return .missing
        }
        // i18n-verbatim: the library's words, matched
        if starts("profile ") || m == "no profiles loaded" { return .profile }
        // i18n-verbatim: the library's words, matched
        if starts("skin '", "LCD density must", "RAM must be at least", "vsync must be", "serial number must",
                  "SELinux mode '", "hw_timeout_multiplier must", "debug property '", "kernel command line") {
            return .settings
        }
        // i18n-verbatim: the library's words, matched
        if starts("cannot open", "cannot stat", "cannot read", "cannot write", "cannot create", "cannot resize",
                  "cannot sync", "cannot close") { return .files }
        return .other
    }

    /// What went wrong, in the user's language
    func title(bundle: Bundle = .main, locale: Locale = .current) -> String {
        switch kind {
        case .cancelled:
            String(localized: "Cancelled.", bundle: bundle, locale: locale)
        case .damaged:
            String(localized: "The file is damaged. Download it again.", bundle: bundle, locale: locale,
                   comment: "Images library error; its own words follow")
        case .notArchive:
            String(localized: "The file is not an Android system image.", bundle: bundle, locale: locale,
                   comment: "Images library error; its own words follow")
        case .noSpace:
            String(localized: "Not enough free storage on this device.", bundle: bundle, locale: locale,
                   comment: "Images library error; its own words follow")
        case .unsupported:
            String(localized: "This image is not supported.", bundle: bundle, locale: locale,
                   comment: "Images library error; its reason follows")
        case .installed:
            String(localized: "This image is installed already.", bundle: bundle, locale: locale,
                   comment: "Images library error; its own words follow")
        case .missing:
            String(localized: "The file is no longer there.", bundle: bundle, locale: locale,
                   comment: "Images library error; its own words follow")
        case .profile:
            String(localized: "The app's profile for this image is missing or not valid.", bundle: bundle,
                   locale: locale, comment: "Images library error; its own words follow")
        case .settings:
            String(localized: "A setting does not suit this image.", bundle: bundle, locale: locale,
                   comment: "Images library error (prepare); its own words follow")
        case .files:
            String(localized: "The app's files could not be read or written.", bundle: bundle, locale: locale,
                   comment: "Images library error; its own words follow")
        case .memory:
            String(localized: "Not enough memory.", bundle: bundle, locale: locale,
                   comment: "Images library error; its own words follow")
        case .other:
            String(localized: "The images library reported an error.", bundle: bundle, locale: locale,
                   comment: "Images library error; its own words (English) follow")
        }
    }

    /// The library's own words under the title (nil for a cancel)
    var detail: String? {
        kind == .cancelled || message.isEmpty ? nil : message
    }

    /// The title and, on a line of its own, the library's words
    func text(bundle: Bundle = .main, locale: Locale = .current) -> String {
        let title = title(bundle: bundle, locale: locale)
        return detail.map { title + "\n" + $0 } ?? title
    }
}

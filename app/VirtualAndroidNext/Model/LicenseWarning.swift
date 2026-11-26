// SPDX-License-Identifier: GPL-2.0-or-later
//
// The warning shown with an image's licence, in the user's language. The
// images library decides which licences get one (van_img_license_warning:
// the SDK licence with its Arm dynamic-binary-translation clause, a
// preview's licence, any licence other than the plain SDK licence) and
// words it in English; the app sorts the licence's id into those kinds as
// the library does (images/src/catalog.cpp, license_warning()) and says
// each from its own catalog.
import Foundation

enum LicenseWarning {
    enum Kind: Equatable, Sendable {
        /// the SDK licence with clause 4.7 (Arm dynamic binary translation)
        case armDBT
        /// a preview's licence (no phones or other devices)
        case preview
        /// a licence other than the plain SDK licence
        case other
    }

    /// The kind of the warning for `licenseID`; nil when the library gives none
    static func kind(_ licenseID: String) -> Kind? {
        guard Images.licenseWarning(licenseID) != nil else { return nil }
        if licenseID == "android-sdk-arm-dbt-license" { return .armDBT }
        if licenseID.contains("preview") { return .preview }
        return .other
    }

    /// The warning for `licenseID` in the user's language (`bundle`'s
    /// catalog, `locale`'s language); nil when there is none
    static func text(_ licenseID: String, bundle: Bundle = .main, locale: Locale = .current) -> String? {
        switch kind(licenseID) {
        case .armDBT:
            String(localized: """
                This image is licensed under the Android SDK licence with clause 4.7 (Arm dynamic binary \
                translation): ARM code may be run only for application development and debugging on x86 \
                desktops, laptops, on-premise servers and cloud environments. Running it on a phone or tablet \
                may fall outside these terms. The default-tag images use the plain SDK licence.
                """, bundle: bundle, locale: locale, comment: "Licence warning of the arm-dbt licence")
        case .preview:
            String(localized: """
                This is a preview image: its licence forbids loading the preview onto a mobile handset or any \
                hardware device other than a personal computer.
                """, bundle: bundle, locale: locale, comment: "Licence warning of a preview licence")
        case .other:
            String(localized: """
                This image uses the licence \(licenseID), not the plain Android SDK licence. Read it before you \
                accept it.
                """, bundle: bundle, locale: locale, comment: "Licence warning; the licence's id")
        case nil:
            nil
        }
    }
}

// SPDX-License-Identifier: GPL-2.0-or-later
//
// Native code of the in-process guest (van/vm.h, van_vm_native_*;
// runtime/README.md, Native code) as the app sees it: the choice a start
// takes (on or off, the disk budget), the runtime's status as values
// (van_vm_native_status), its words in the user's language for the Native
// code screen and in English for the session log. Shared by the iOS app
// and the macOS viewer; the status' mapping compiles with van/vm.h's types
// alone (module VanVMTypes: the model tests).
import Foundation
#if canImport(VanVM)
import VanVM
#elseif canImport(VanVMTypes)
import VanVMTypes
#endif

/// Native code for a start: van_vm_native_configure()'s
struct GuestNativeCodeChoice: Equatable, Sendable, Codable {
    /// The runtime's default disk budget per image
    static let defaultBudgetMiB: UInt64 = 256
    /// The budgets the screen offers
    static let budgetChoices: [UInt64] = [64, 128, 256, 512, 1024]

    var enabled = false
    /// MiB of packs per image (the least recently used deleted past it)
    var budgetMiB = GuestNativeCodeChoice.defaultBudgetMiB

    init(enabled: Bool = false, budgetMiB: UInt64 = GuestNativeCodeChoice.defaultBudgetMiB) {
        self.enabled = enabled
        self.budgetMiB = budgetMiB
    }

    private enum CodingKeys: String, CodingKey { case enabled, budgetMiB }

    /// A value of the wrong type, or a budget outside the choices, falls
    /// back to its default alone
    init(from decoder: Decoder) throws {
        let c = try decoder.container(keyedBy: CodingKeys.self)
        enabled = (try? c.decodeIfPresent(Bool.self, forKey: .enabled)) ?? false
        let budget = (try? c.decodeIfPresent(UInt64.self, forKey: .budgetMiB)) ?? Self.defaultBudgetMiB
        budgetMiB = Self.budgetChoices.contains(budget) ? budget : Self.defaultBudgetMiB
    }

    var logText: String {
        enabled ? "on, budget \(budgetMiB) MiB per image" : "off"  // i18n-verbatim: the session log
    }
}

/// van_vm_native_status.activity
enum GuestNativeActivity: Int32, Equatable, Sendable {
    case off = 0
    case idle = 1
    case profiling = 2
    case generating = 3
    case loading = 4

    func text(bundle: Bundle = .main, locale: Locale = .current) -> String {
        switch self {
        case .off:
            String(localized: "Off", bundle: bundle, locale: locale, comment: "Native code: activity")
        case .idle:
            String(localized: "On, Android is not running", bundle: bundle, locale: locale,
                   comment: "Native code: activity")
        case .profiling:
            String(localized: "Finding the hot code", bundle: bundle, locale: locale,
                   comment: "Native code: activity (profiling the running Android)")
        case .generating:
            String(localized: "Generating native code…", bundle: bundle, locale: locale,
                   comment: "Native code: activity")
        case .loading:
            String(localized: "Loading native code…", bundle: bundle, locale: locale, comment: "Native code: activity")
        }
    }

    var logName: String {
        switch self {
        case .off: "off"
        case .idle: "idle"
        case .profiling: "profiling"
        case .generating: "generating"
        case .loading: "loading"
        }
    }
}

/// van_vm_native_status.problem: the last failure (the guest stays on
/// the interpreter's code where it applies)
enum GuestNativeProblem: Int32, Equatable, Sendable {
    case none = 0
    case unsupported = 1
    case noIdentity = 2
    case identityExpired = 3
    case identityInvalid = 4
    case refused = 5
    case killed = 6
    case disk = 7
    case generator = 8
    case io = 9
    case noImage = 10

    /// The problem in the user's language; nil for none
    func text(bundle: Bundle = .main, locale: Locale = .current) -> String? {
        switch self {
        case .none:
            nil
        case .unsupported:
            String(localized: "This build cannot load native code.", bundle: bundle, locale: locale,
                   comment: "Native code: problem (the Simulator)")
        case .noIdentity:
            String(localized: "No certificate: import a development certificate (.p12) to make native code.",
                   bundle: bundle, locale: locale, comment: "Native code: problem")
        case .identityExpired:
            String(localized: "The certificate has expired: import the renewed one.", bundle: bundle, locale: locale,
                   comment: "Native code: problem")
        case .identityInvalid:
            String(localized: "The certificate cannot be used: its key must be RSA.", bundle: bundle, locale: locale,
                   comment: "Native code: problem")
        case .refused:
            String(localized: "iOS refused native code signed with this certificate; it was deleted. Import the certificate this app is signed with.",
                   bundle: bundle, locale: locale, comment: "Native code: problem")
        case .killed:
            String(localized: "Loading native code ended the app last time; that code was deleted.",
                   bundle: bundle, locale: locale, comment: "Native code: problem")
        case .disk:
            String(localized: "Not enough free storage for native code.", bundle: bundle, locale: locale,
                   comment: "Native code: problem")
        case .generator:
            String(localized: "Native code could not be generated.", bundle: bundle, locale: locale,
                   comment: "Native code: problem")
        case .io:
            String(localized: "Native code could not be read or written.", bundle: bundle, locale: locale,
                   comment: "Native code: problem")
        case .noImage:
            String(localized: "The device's image cannot be read.", bundle: bundle, locale: locale,
                   comment: "Native code: problem")
        }
    }

    var logName: String {
        switch self {
        case .none: "none"
        case .unsupported: "unsupported"
        case .noIdentity: "no identity"  // i18n-verbatim: the session log
        case .identityExpired: "identity expired"  // i18n-verbatim: the session log
        case .identityInvalid: "identity invalid"  // i18n-verbatim: the session log
        case .refused: "refused"
        case .killed: "killed"
        case .disk: "disk"
        case .generator: "generator"
        case .io: "io"
        case .noImage: "no image"  // i18n-verbatim: the session log
        }
    }
}

/// van_vm_native_status as values
struct GuestNativeStatus: Equatable, Sendable {
    var enabled = false
    var activity = GuestNativeActivity.off
    var problem = GuestNativeProblem.none
    /// The runtime's reason of the last failure (English; no name, no Team ID)
    var error = ""
    var packs: UInt32 = 0
    var packsLoaded: UInt32 = 0
    var units: UInt32 = 0
    var bytes: UInt64 = 0
    var budget: UInt64 = 0
    var lastGeneration: Date?
    var identityExpiry: Date?
    var samples: UInt64 = 0
    var samplesCovered: UInt64 = 0
    var hotPages: UInt32 = 0
    var regionEntries: UInt64 = 0
    /// The vCPUs' time taking profile samples, and the runtime's
    /// native-code thread's CPU time, in the run (ns): what profiling and
    /// generating cost
    var samplingNs: UInt64 = 0
    var pipelineNs: UInt64 = 0

    /// The share of the run's profile samples at code native code covers
    /// (0...1); nil before the first sample
    var coverage: Double? {
        samples == 0 ? nil : Double(samplesCovered) / Double(samples)
    }

#if canImport(VanVM) || canImport(VanVMTypes)
    /// The runtime's struct; an activity or problem this build does not
    /// know reads as off or as the generator's
    init(_ s: van_vm_native_status) {
        enabled = s.enabled != 0
        activity = GuestNativeActivity(rawValue: s.activity) ?? .off
        problem = GuestNativeProblem(rawValue: s.problem) ?? (s.problem == 0 ? .none : .generator)
        error = withUnsafeBytes(of: s.error) { raw in
            let bytes = raw.bindMemory(to: UInt8.self)
            let n = bytes.firstIndex(of: 0) ?? bytes.count
            return String(decoding: UnsafeBufferPointer(rebasing: bytes[..<n]), as: UTF8.self)
        }
        packs = s.packs
        packsLoaded = s.packs_loaded
        units = s.units
        bytes = s.bytes
        budget = s.budget
        lastGeneration = s.last_generation > 0 ? Date(timeIntervalSince1970: TimeInterval(s.last_generation)) : nil
        identityExpiry = s.identity_expiry > 0 ? Date(timeIntervalSince1970: TimeInterval(s.identity_expiry)) : nil
        samples = s.samples
        samplesCovered = s.samples_covered
        hotPages = s.hot_pages
        regionEntries = s.region_entries
        samplingNs = s.sampling_ns
        pipelineNs = s.pipeline_ns
    }

    /// An empty struct for van_vm_native_get_status()
    static func request() -> van_vm_native_status {
        var s = van_vm_native_status()
        s.size = UInt64(MemoryLayout<van_vm_native_status>.size)
        return s
    }

    /// van_vm_native_configure()'s struct of a choice
    static func config(_ choice: GuestNativeCodeChoice) -> van_vm_native_config {
        var c = van_vm_native_config()
        c.size = UInt64(MemoryLayout<van_vm_native_config>.size)
        c.enabled = choice.enabled ? 1 : 0
        c.budget = choice.budgetMiB << 20
        return c
    }
#endif

    init() {}

    /// One line of what native code does now, in the user's language
    func summary(bundle: Bundle = .main, locale: Locale = .current) -> String {
        guard enabled else { return GuestNativeActivity.off.text(bundle: bundle, locale: locale) }
        let what = activity.text(bundle: bundle, locale: locale)
        guard units > 0 else { return what }
        let pages = units.formatted(.number.locale(locale))
        return String(localized: "\(what) · \(pages) pages native", bundle: bundle, locale: locale,
                      comment: "Native code: the activity and the guest pages that have native code")
    }

    /// The session log's line (English)
    var logText: String {
        var line = "native code: \(enabled ? "on" : "off"), \(activity.logName), \(packs) packs on disk "  // i18n-verbatim: the session log
            + "(\(bytes) bytes), \(packsLoaded) loaded, \(units) pages, \(samples) samples (\(samplesCovered) "  // i18n-verbatim: the session log
            + "covered), \(hotPages) hot pages not covered, \(regionEntries) entries, sampling "  // i18n-verbatim: the session log
            + String(format: "%.1f ms, the pipeline %.1f ms", Double(samplingNs) / 1e6, Double(pipelineNs) / 1e6)  // i18n-verbatim: the session log
        if problem != .none { line += "; problem: \(problem.logName): \(error)" }
        return line
    }

    /// The same status but for what changes every round (samples, entries):
    /// a change of it is worth a session-log line
    var logKey: GuestNativeStatus {
        var s = self
        s.samples = 0
        s.samplesCovered = 0
        s.regionEntries = 0
        s.hotPages = 0
        s.samplingNs = 0
        s.pipelineNs = 0
        return s
    }
}

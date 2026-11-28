// SPDX-License-Identifier: GPL-2.0-or-later
//
// A guest session's state as values (GuestSession.status) and its words:
// the app's in the user's language from the String Catalog (text(), the
// failure's title()), the session log's in English (logText). A failure's
// reason, the runtime's or the prepare's words in English, is sorted into
// a kind the app words itself (by the start of the runtime's text, as
// van/vm.h's callers get it); the reason stays as the failure's detail
// line, and a reason of no known kind is shown under a general title.
// Shared by the iOS app, the macOS viewer and the model tests (Foundation
// only); the words take a bundle and a locale so the model tests can say
// them in each language.
import Foundation

/// What a guest session is doing
enum GuestStatus: Equatable, Sendable {
    case notStarted
    /// the caller's prepare of the instance (the images library)
    case preparing
    /// the host's permissions before the boot (GuestBridges.settle)
    case settlingPeripherals
    /// VAN_VM_STARTING: the kernel package is loaded
    case loadingKernel
    /// VAN_VM_BOOTING: the guest's run `run` boots (2 and later: after a
    /// reboot of the guest)
    case booting(run: Int64)
    case running
    case rebooting
    case stopping
    case stopped
    /// The kernel ended with a status other than a power-off's
    case halted(status: Int64)
    case failed(GuestFailure)

    /// A stable name of the state, for the UI tests (accessibility
    /// identifiers `guest.state.<id>`)
    var id: String {
        switch self {
        case .notStarted: "notStarted"
        case .preparing: "preparing"
        case .settlingPeripherals: "settlingPeripherals"
        case .loadingKernel: "loadingKernel"
        case .booting: "booting"
        case .running: "running"
        case .rebooting: "rebooting"
        case .stopping: "stopping"
        case .stopped: "stopped"
        case .halted: "halted"
        case .failed: "failed"
        }
    }

    /// The state in the user's language (`bundle`'s catalog, `locale`'s
    /// language and numbers; an exit status's digits as they are), as the
    /// guest screen shows it
    func text(bundle: Bundle = .main, locale: Locale = .current) -> String {
        switch self {
        case .notStarted:
            String(localized: "Not started", bundle: bundle, locale: locale, comment: "Android's state")
        case .preparing:
            String(localized: "Preparing the virtual device…", bundle: bundle, locale: locale,
                   comment: "Android's state before the boot")
        case .settlingPeripherals:
            String(localized: "Checking the permissions…", bundle: bundle, locale: locale,
                   comment: "Android's state before the boot: the camera's, the microphone's, the location's")
        case .loadingKernel:
            String(localized: "Loading the kernel…", bundle: bundle, locale: locale, comment: "Android's state")
        case .booting(let run):
            run > 1
                ? String(localized: "Booting (run \(run))…", bundle: bundle, locale: locale,
                         comment: "Android's state; the boot's number since the start")
                : String(localized: "Booting…", bundle: bundle, locale: locale)
        case .running:
            String(localized: "Running", bundle: bundle, locale: locale)
        case .rebooting:
            String(localized: "Rebooting…", bundle: bundle, locale: locale)
        case .stopping:
            String(localized: "Stopping…", bundle: bundle, locale: locale)
        case .stopped:
            String(localized: "Stopped", bundle: bundle, locale: locale)
        case .halted(let status):
            // a code, not a count: its digits without the locale's grouping
            String(localized: "Android stopped (status \(String(status)))", bundle: bundle, locale: locale,
                   comment: "Android's state; the kernel's exit status")
        case .failed(let failure):
            failure.title(bundle: bundle, locale: locale)
        }
    }

    /// The state in the session log (English)
    var logText: String {
        switch self {
        case .notStarted: "not started"  // i18n-verbatim: the session log
        case .preparing: "preparing the instance"  // i18n-verbatim: the session log
        case .settlingPeripherals: "settling the host's peripherals"  // i18n-verbatim: the session log
        case .loadingKernel: "loading the kernel"  // i18n-verbatim: the session log
        case .booting(let run): run > 1 ? "booting (run \(run))" : "booting"  // i18n-verbatim: the session log
        case .running: "running"
        case .rebooting: "rebooting in this process"  // i18n-verbatim: the session log
        case .stopping: "stopping"
        case .stopped: "stopped"
        case .halted(let status): "halted (\(status))"
        case .failed(let failure): "failed: \(failure.logText)"
        }
    }

    var failure: GuestFailure? {
        if case .failed(let f) = self { return f }
        return nil
    }
}

/// Why a guest could not start or run
struct GuestFailure: Error, Equatable, Sendable {
    enum Kind: Equatable, Sendable {
        // the app's own (no reason)
        /// a build without the guest (a core without its frameworks)
        case noGuest
        /// the app is closing
        case closing
        /// the image of the last start was deleted
        case imageRemoved
        // the prepare's
        /// the instance could not be prepared (the prepare's words)
        case prepare
        // the runtime's (van_vm_create, van_vm_set_host, van_vm_start,
        // van_vm_info.error)
        /// van_vm_set_host refused the host's peripherals
        case peripherals
        /// too little memory for a guest, or its RAM could not be mapped
        case memory
        /// the renderer cannot serve the display
        case display
        /// a guest runs in this process already
        case busy
        /// more vCPUs than the runtime runs
        case vcpus
        /// the instance's boot.json is missing or broken
        case instance
        /// the kernel package could not be loaded
        case kernelLoad
        /// the kernel panicked
        case kernelPanic
        /// the kernel's fatal end
        case kernelEnded
        /// a vCPU did not leave the kernel on the stop request (and no
        /// kernel runs again in this process)
        case stuck
        /// the renderer's GPU context was lost (iOS took the GPU from the
        /// app): nothing draws again in this process, the app must be
        /// opened again
        case gpuLost
        /// the runtime has no network (a build without libslirp)
        case network
        /// another reason of the runtime's
        case other
    }

    var kind: Kind
    /// The reason in English: the runtime's or the prepare's words (the
    /// session log; the detail line); empty for the app's own kinds
    var reason: String
    /// The detail line as the user sees it when it is not the reason (a
    /// prepare's message, already in the user's language)
    var shown: String?

    init(_ kind: Kind, _ reason: String = "", shown: String? = nil) {
        self.kind = kind
        self.reason = reason
        self.shown = shown
    }

    /// The runtime's reason (English), sorted into its kind
    init(runtime reason: String) {
        self.init(Self.kind(ofRuntime: reason), reason)
    }

    /// van_vm_set_host's reason (English): a build without a network is
    /// its own kind, any other refusal the host's peripherals'
    init(peripherals reason: String) {
        self.init(reason.hasPrefix("network: ") ? .network : .peripherals, reason)
    }

    /// The kind of a reason the runtime gave (runtime/src: vm.cpp,
    /// instance.cpp, kernel_host*.cpp, kernel_image.cpp)
    static func kind(ofRuntime reason: String) -> Kind {
        func starts(_ prefixes: String...) -> Bool { prefixes.contains { reason.hasPrefix($0) } }
        // a vCPU that did not stop (its reason also joined to a panic's or
        // a fatal end's), and every later start in the process, which the
        // kernel host refuses while that vCPU runs: the app reopened helps
        if reason.contains("a vCPU did not leave the kernel") || starts("a kernel runs in this process") {
            return .stuck
        }
        // the run a lost GPU context ended, and every later start in the
        // process (runtime/README.md, The in-process guest)
        if starts("the renderer's GPU context was lost") { return .gpuLost }
        if reason.contains("too little for a guest") || starts("cannot reserve the window", "mapping RAM failed",
                                                             "mem= leaves no RAM") { return .memory }
        if starts("the display "), reason.contains(" cannot start") { return .display }
        if starts("a guest exists in this process", "the guest runs") { return .busy }
        if starts("too many vCPUs") || (starts("at most ") && reason.hasSuffix(" vCPUs")) { return .vcpus }
        if starts("no boot.json in ", "boot.json: ") { return .instance }
        if starts("the kernel panicked") { return .kernelPanic }
        if starts("the kernel's fatal end") { return .kernelEnded }
        if starts("network: ") { return .network }
        // the kernel package's: dlopen's, and the image's own words after
        // its path ("<path>: not an aarch64 image", "<path>: bridge ABI 3,
        // this host's is 4"); a path the instance's options cannot carry
        // on the kernel's command line is not the kernel's
        if starts("loading the kernel package: ", "the runtime's device ABI does not match", "the kernel refused",
                  "the host page size ") {
            return .kernelLoad
        }
        if let words = afterPath(reason), !words.hasPrefix("the kernel's command line cannot carry") {
            return .kernelLoad
        }
        return .other
    }

    /// A reason's words after its leading absolute path ("<path>: <words>"),
    /// nil for a reason without one
    private static func afterPath(_ reason: String) -> String? {
        guard reason.hasPrefix("/"), let colon = reason.range(of: ": ") else { return nil }
        return String(reason[colon.upperBound...])
    }

    /// What went wrong, in the user's language
    func title(bundle: Bundle = .main, locale: Locale = .current) -> String {
        switch kind {
        case .noGuest:
            String(localized: "This build cannot run Android.", bundle: bundle, locale: locale)
        case .closing:
            String(localized: "The app is closing.", bundle: bundle, locale: locale, comment: "Android's start ended")
        case .imageRemoved:
            String(localized: "The image of the last start is no longer installed.", bundle: bundle, locale: locale)
        case .prepare:
            String(localized: "The virtual device could not be prepared.", bundle: bundle, locale: locale,
                   comment: "Android's start failed; the prepare's message follows")
        case .peripherals:
            String(localized: "The camera, microphone, sensors or network could not be given to Android.",
                   bundle: bundle, locale: locale, comment: "Android's start failed; the runtime's reason follows")
        case .memory:
            String(localized: "Not enough memory to start Android. Close other apps or choose less RAM in System, then start again.",
                   bundle: bundle, locale: locale, comment: "Android's start failed; the runtime's reason follows")
        case .display:
            String(localized: "Android cannot start with this resolution. Choose another one in Resolution.",
                   bundle: bundle, locale: locale, comment: "Android's start failed; the runtime's reason follows")
        case .busy:
            String(localized: "Android is already running in this app.", bundle: bundle, locale: locale,
                   comment: "Android's start failed")
        case .vcpus:
            String(localized: "This device cannot run so many vCPUs.", bundle: bundle, locale: locale,
                   comment: "Android's start failed; the runtime's reason follows")
        case .instance:
            String(localized: "The virtual device's boot files are missing or damaged. Start again to prepare them anew.",
                   bundle: bundle, locale: locale, comment: "Android's start failed; the runtime's reason follows")
        case .kernelLoad:
            String(localized: "The Android kernel could not be loaded.", bundle: bundle, locale: locale,
                   comment: "Android's start failed; the runtime's reason follows")
        case .kernelPanic:
            String(localized: "The Android kernel crashed.", bundle: bundle, locale: locale,
                   comment: "Android failed; the kernel's panic message follows")
        case .kernelEnded:
            String(localized: "The Android kernel stopped with an error.", bundle: bundle, locale: locale,
                   comment: "Android failed; the kernel's reason follows")
        case .stuck:
            String(localized: "Android did not stop. Close the app and open it again before the next start.",
                   bundle: bundle, locale: locale, comment: "Android failed; the runtime's reason follows")
        case .gpuLost:
            String(localized: "Android's graphics stopped working. Close the app and open it again to start Android.",
                   bundle: bundle, locale: locale,
                   comment: "Android failed: the renderer's GPU context was lost; the runtime's reason follows")
        case .network:
            String(localized: "This build has no network for Android. Turn off Wi-Fi network in Device features.",
                   bundle: bundle, locale: locale, comment: "Android's start failed; the runtime's reason follows")
        case .other:
            String(localized: "Android ran into an error.", bundle: bundle, locale: locale,
                   comment: "Android failed; the runtime's reason (English) follows")
        }
    }

    /// The runtime's or the prepare's words under the title, nil for the
    /// app's own kinds
    var detail: String? {
        if let shown, !shown.isEmpty { return shown }
        return reason.isEmpty ? nil : reason
    }

    /// The title and the detail, for an alert's message or one text
    func fullText(bundle: Bundle = .main, locale: Locale = .current) -> String {
        let title = title(bundle: bundle, locale: locale)
        return detail.map { title + "\n" + $0 } ?? title
    }

    /// The failure in the session log (English)
    var logText: String {
        switch kind {
        case .noGuest:
            reason.isEmpty
                ? "this build has no guest (a core without the guest's frameworks)"  // i18n-verbatim: the session log
                : "this build has no guest: " + reason  // i18n-verbatim: the session log
        case .closing: "the application is closing"  // i18n-verbatim: the session log
        case .imageRemoved: "the image of the last start is no longer installed"  // i18n-verbatim: the session log
        case .prepare: "prepare: " + reason
        case .peripherals: "the host's peripherals: " + reason  // i18n-verbatim: the session log
        default: reason
        }
    }
}

/// A prepare's failure as its caller words it: the message the user sees
/// (in the user's language) and its English words for the session log
struct GuestPrepareError: LocalizedError, Sendable {
    var shown: String
    var english: String
    var errorDescription: String? { shown }
}

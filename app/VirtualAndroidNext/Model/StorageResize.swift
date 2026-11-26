// SPDX-License-Identifier: GPL-2.0-or-later
//
// The Device tab's storage resize (the Storage sheet): the userdata disk of
// a device grows, never shrinks (images/README.md, Growing the userdata
// disk). The sheet's slider runs from the current size to the largest the
// iPhone's free space allows (the images library keeps 2 GiB of the
// volume free once Android wrote its whole storage), at most 256 GiB, in
// steps of whole GiB; the disk grows at Save while Android is stopped, and
// the runtime grows Android's filesystem at the next start
// (runtime/README.md, Growing the userdata filesystem). Images without
// root access for the runtime's resize2fs (the Play Store images) are not
// offered the resize; a pending grow can be cancelled. While a snapshot of
// the device is taken or restored the library refuses a grow, a retry and
// a cancel (busy: the instance's lock), and the sheet says why.
import Foundation

enum StorageResize {
    static let gib: UInt64 = 1 << 30
    /// The largest size the sheet offers
    static let cap: UInt64 = 256 << 30

    /// The largest size the slider offers: the images library's maximum
    /// (the allocated bytes plus the free space less its margin, whole
    /// MiB), at most `cap`, down to a whole GiB; never below the current
    /// size
    static func maximum(_ info: Images.UserdataInfo) -> UInt64 {
        guard info.exists, !info.fixed, !info.noRoot else { return info.size }
        let most = min(info.maxSize, cap) / gib * gib
        return max(most, info.size)
    }

    /// The slider's step: whole GiB, coarser for a larger range so the
    /// slider has at most 64 steps
    static func step(maximum: UInt64) -> UInt64 {
        for s: UInt64 in [1, 2, 4, 8] where maximum <= s * 64 * gib {
            return s * gib
        }
        return 8 * gib
    }

    /// The slider's sizes: the multiples of the step below the current size
    /// (hatched, not choosable), the current size, then the multiples above
    /// it up to the maximum (the maximum itself among them)
    struct Steps: Equatable, Sendable {
        var sizes: [UInt64]
        /// The current size's index: the sizes before it cannot be chosen
        var currentIndex: Int
        var step: UInt64

        /// A size's label under its tick (whole GiB, every fourth step):
        /// nil for a minor tick
        func label(_ i: Int) -> String? {
            let size = sizes[i]
            guard size % (step * 4) == 0 else { return nil }
            return "\(size / StorageResize.gib)"
        }
    }

    static func steps(current: UInt64, maximum: UInt64) -> Steps {
        let top = max(maximum, current)
        let step = step(maximum: top)
        var sizes: [UInt64] = []
        var s = step
        while s < current {
            sizes.append(s)
            s += step
        }
        let currentIndex = sizes.count
        sizes.append(current)
        s = (current / step + 1) * step
        while s <= top {
            sizes.append(s)
            s += step
        }
        if let last = sizes.last, last < top {
            sizes.append(top)
        }
        return Steps(sizes: sizes, currentIndex: currentIndex, step: step)
    }

    /// Why a try of the runtime failed (the record's reason), as the app
    /// says it
    enum Why: Equatable, Sendable {
        case noSu, noRoot, noAnswer, unsupported, interrupted, resizeFailed, other

        init(reason: String) {
            switch reason {
            case "no_su": self = .noSu
            case "no_root": self = .noRoot
            case "no_answer": self = .noAnswer
            case "unsupported": self = .unsupported
            case "interrupted": self = .interrupted
            case "resize_failed": self = .resizeFailed
            default: self = .other
            }
        }

        var text: String {
            switch self {
            case .noSu:
                String(localized: "This Android image has no root access, which growing its storage needs.",
                       comment: "Storage sheet: why the grow failed")
            case .noRoot:
                String(localized: "Android did not give the root access that growing its storage needs.",
                       comment: "Storage sheet: why the grow failed")
            case .noAnswer:
                String(localized: "Android did not answer in time.", comment: "Storage sheet: why the grow failed")
            case .unsupported:
                String(localized: "Android's storage is set up in a way that cannot grow.",
                       comment: "Storage sheet: why the grow failed")
            case .interrupted:
                String(localized: "Android stopped while its storage was growing.",
                       comment: "Storage sheet: why the grow failed")
            case .resizeFailed:
                String(localized: "Android's resize tool reported an error.",
                       comment: "Storage sheet: why the grow failed")
            case .other:
                String(localized: "The reason is in the device's log.", comment: "Storage sheet: why the grow failed")
            }
        }
    }

    /// What the Storage row says of the disk beside its use
    enum State: Equatable, Sendable {
        /// No disk yet (made at the first start)
        case none
        /// The image's encryption fixes its size
        case fixed
        /// The image has no root access for the runtime's resize2fs
        case noRoot
        case ready
        /// The disk grew; Android's filesystem grows at the next start
        case pending(to: UInt64)
        /// A try at a start failed; the next start tries again
        case retrying(to: UInt64, why: Why)
        /// The runtime gave up after its tries
        case failed(to: UInt64, why: Why)
    }

    static func state(_ info: Images.UserdataInfo?) -> State {
        guard let info, info.exists else { return .none }
        if let g = info.grow {
            let why = Why(reason: g.reason)
            if g.failed { return .failed(to: g.to, why: why) }
            if g.attempts > 0 { return .retrying(to: g.to, why: why) }
            return .pending(to: g.to)
        }
        if info.fixed { return .fixed }
        return info.noRoot ? .noRoot : .ready
    }

    /// The Storage row offers Resize (the Storage sheet): a disk that can
    /// grow, or a pending grow (the sheet can cancel it)
    static func offersResize(_ state: State) -> Bool {
        switch state {
        case .ready, .pending, .retrying, .failed: true
        case .none, .fixed, .noRoot: false
        }
    }

    /// While a started guest may still grow its filesystem: a pending or
    /// retried grow (a try in progress reads as retrying, its record
    /// counted before resize2fs runs)
    static func keepsWatching(_ state: State) -> Bool {
        switch state {
        case .pending, .retrying: true
        case .none, .fixed, .noRoot, .ready, .failed: false
        }
    }

    /// Why a grow to `size` cannot be saved now, nil when it can
    enum Refusal: Equatable, Sendable {
        case running, notLarger, noDisk, fixed, noRoot, tooLarge
    }

    static func refusal(_ info: Images.UserdataInfo?, size: UInt64, guestActive: Bool) -> Refusal? {
        guard let info, info.exists else { return .noDisk }
        if info.fixed { return .fixed }
        if info.noRoot { return .noRoot }
        if size <= info.size { return .notLarger }
        if size > maximum(info) { return .tooLarge }
        if guestActive { return .running }
        return nil
    }

    /// What the sheet changes
    enum Action: Sendable {
        case grow, retry, cancel
    }

    /// The sheet's sentence for a failed action: the images library's
    /// error by its code (ImagesError), in the app's language; `stuck`: the
    /// last run could not stop and still holds the disk until the app quits;
    /// `snapshotting`: a snapshot of the device was taken or restored
    /// meanwhile (DeviceSnapshots.holdsInstanceLock), whose hold on the
    /// instance's lock makes the library's busy
    static func message(for error: Error, action: Action, stuck: Bool, snapshotting: Bool = false) -> String {
        if let e = error as? ImagesError {
            if e.isBusy {
                if stuck {
                    return String(localized: "Android could not stop on this device. Quit and reopen the app to change its storage.",
                                  comment: "Storage sheet: a run that could not stop holds the disk")
                }
                if snapshotting {
                    return String(localized: "A snapshot of this device is being taken or restored. Try again once it has finished.",
                                  comment: "Storage sheet: a snapshot operation holds the instance's lock")
                }
                return String(localized: "Android is running on this device: stop it first.",
                              comment: "Storage sheet: the disk is in use")
            }
            if e.isNoSpace {
                return String(localized: "There is not enough free space for this size.",
                              comment: "Storage sheet: the volume would keep less than the margin free")
            }
            if e.isRefused {
                switch action {
                case .grow:
                    return String(localized: "The storage cannot grow to this size.",
                                  comment: "Storage sheet: the images library refused the size")
                case .retry, .cancel:
                    return String(localized: "No resize of the storage is pending.",
                                  comment: "Storage sheet: no grow record")
                }
            }
        }
        switch action {
        case .grow:
            return String(localized: "Cannot resize the storage: \(error.localizedDescription)",
                          comment: "Storage sheet; the system's reason")
        case .retry:
            return String(localized: "Cannot try the resize again: \(error.localizedDescription)",
                          comment: "Storage sheet; the system's reason")
        case .cancel:
            return String(localized: "Cannot cancel the resize: \(error.localizedDescription)",
                          comment: "Storage sheet; the system's reason")
        }
    }
}

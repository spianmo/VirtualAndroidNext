// SPDX-License-Identifier: GPL-2.0-or-later
//
// The Device tab's storage resize (the Storage sheet): the userdata disk of
// a device grows, never shrinks (images/README.md, Growing the userdata
// disk). The sheet's slider runs from the current size to the largest the
// iPhone's free space allows (the images library keeps 2 GiB of the
// volume free), at most 256 GiB, in steps of whole GiB; the disk grows at
// Save while Android is stopped, and the runtime grows Android's
// filesystem at the next start (runtime/README.md, Growing the userdata
// filesystem).
import Foundation

enum StorageResize {
    static let gib: UInt64 = 1 << 30
    /// The largest size the sheet offers
    static let cap: UInt64 = 256 << 30

    /// The largest size the slider offers: the images library's maximum
    /// (the free space less its margin, whole MiB), at most `cap`, down to
    /// a whole GiB; never below the current size
    static func maximum(_ info: Images.UserdataInfo) -> UInt64 {
        guard info.exists, !info.fixed else { return info.size }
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

    /// What the Storage row says of the disk beside its use
    enum State: Equatable, Sendable {
        /// No disk yet (made at the first start)
        case none
        /// The image's encryption fixes its size
        case fixed
        case ready
        /// The disk grew; Android's filesystem grows at the next start
        case pending(to: UInt64)
        /// A try at a start failed; the next start tries again
        case retrying(to: UInt64, error: String)
        /// The runtime gave up after its tries
        case failed(to: UInt64, error: String)
    }

    static func state(_ info: Images.UserdataInfo?) -> State {
        guard let info, info.exists else { return .none }
        if let g = info.grow {
            if g.failed { return .failed(to: g.to, error: g.error) }
            if g.attempts > 0 { return .retrying(to: g.to, error: g.error) }
            return .pending(to: g.to)
        }
        return info.fixed ? .fixed : .ready
    }

    /// Why a grow to `size` cannot be saved now, nil when it can
    enum Refusal: Equatable, Sendable {
        case running, notLarger, noDisk, fixed, tooLarge
    }

    static func refusal(_ info: Images.UserdataInfo?, size: UInt64, guestActive: Bool) -> Refusal? {
        guard let info, info.exists else { return .noDisk }
        if info.fixed { return .fixed }
        if size <= info.size { return .notLarger }
        if size > maximum(info) { return .tooLarge }
        if guestActive { return .running }
        return nil
    }
}

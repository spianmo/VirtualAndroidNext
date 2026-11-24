// SPDX-License-Identifier: GPL-2.0-or-later
//
// Which labels a stepped slider (UI/Components.swift, TickSlider) shows at
// accessibility text sizes, where all of them would crowd.
enum SliderLabels {
    /// Of the labelled ticks (indices, ascending): the first, the last and
    /// the selected one (when labelled), then from the first on each one
    /// whose labelled neighbours are not shown, so no two labels stand side
    /// by side except the selected one beside the first or the last
    static func shown(_ labelled: [Int], selected: Int) -> Set<Int> {
        guard let first = labelled.first, let last = labelled.last else { return [] }
        var shown: Set<Int> = [first, last]
        if labelled.contains(selected) { shown.insert(selected) }
        for (n, i) in labelled.enumerated() where !shown.contains(i) {
            let before = n > 0 ? labelled[n - 1] : nil
            let after = n + 1 < labelled.count ? labelled[n + 1] : nil
            if !(before.map(shown.contains) ?? false) && !(after.map(shown.contains) ?? false) {
                shown.insert(i)
            }
        }
        return shown
    }
}

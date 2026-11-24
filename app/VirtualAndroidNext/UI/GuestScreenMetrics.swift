// SPDX-License-Identifier: GPL-2.0-or-later
//
// The window's portrait metrics for the "Fit this screen" display
// (ScreenMetrics): a view without content in the background of a screen
// that reports its window's size, safe-area insets and the screen's
// portrait width in pixels whenever they change while the window is in
// portrait. The root view and the guest screen measure; the settings keep
// the last measurement (AppModel.measured).
import SwiftUI
import UIKit

final class ScreenMetricsView: UIView {
    var onMetrics: ((ScreenMetrics) -> Void)?
    private var last: ScreenMetrics?

    override init(frame: CGRect) {
        super.init(frame: frame)
        isUserInteractionEnabled = false
        isAccessibilityElement = false
    }

    @available(*, unavailable)
    required init?(coder: NSCoder) { fatalError("not from a nib") }

    override func didMoveToWindow() {
        super.didMoveToWindow()
        measure()
    }

    override func layoutSubviews() {
        super.layoutSubviews()
        measure()
    }

    override func safeAreaInsetsDidChange() {
        super.safeAreaInsetsDidChange()
        measure()
    }

    private func measure() {
        guard let window, let screen = window.windowScene?.screen else { return }
        let i = window.safeAreaInsets
        let hidden = window.windowScene?.statusBarManager?.isStatusBarHidden ?? false
        guard let m = ScreenMetrics.portrait(width: window.bounds.width, height: window.bounds.height,
                                             insets: (i.top, i.left, i.bottom, i.right),
                                             pixelWidth: Int(screen.nativeBounds.width.rounded()),
                                             statusBarShown: !hidden),
              m != last else { return }
        last = m
        let report = onMetrics
        // (not during the layout pass that measured)
        DispatchQueue.main.async { report?(m) }
    }
}

/// The measurement in SwiftUI: `.background(ScreenMetricsReader { ... })`
struct ScreenMetricsReader: UIViewRepresentable {
    var onMetrics: (ScreenMetrics) -> Void

    func makeUIView(context: Context) -> ScreenMetricsView {
        let view = ScreenMetricsView(frame: .zero)
        view.onMetrics = onMetrics
        return view
    }

    func updateUIView(_ view: ScreenMetricsView, context: Context) {
        view.onMetrics = onMetrics
    }
}

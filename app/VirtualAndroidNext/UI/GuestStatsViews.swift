// SPDX-License-Identifier: GPL-2.0-or-later
//
// The guest screen's statistics on screen: the monitor that samples the
// process once a second (ProcessSample, off the main thread) while the
// settings sheet's Statistics or the overlay on the display shows them
// and at no other time, the overlay (a small card at the display's top
// leading corner; it takes no touches) and the sparkline and the bar the
// sheet draws. The numbers are GuestStats (Guest/GuestStats.swift).
import SwiftUI

/// Samples the statistics once a second while anything shows them
@MainActor
final class GuestStatsMonitor: ObservableObject {
    @Published private(set) var stats = GuestStats()
    weak var session: GuestSession?
    private var users = 0
    private var sampler: Task<Void, Never>?

    /// A view shows the numbers (balanced by release())
    func acquire() {
        users += 1
        guard users == 1 else { return }
        sampler = Task { [weak self] in
            while !Task.isCancelled {
                let frames = self?.session?.frames ?? 0
                let sample = await Task.detached(priority: .utility) { ProcessSample.current(frames: frames) }.value
                guard let self, !Task.isCancelled else { return }
                if let sample { self.stats.add(sample) }
                try? await Task.sleep(for: .seconds(1))
            }
        }
    }

    func release() {
        users = max(users - 1, 0)
        guard users == 0 else { return }
        sampler?.cancel()
        sampler = nil
    }
}

/// The statistics over the display (the settings' "Show on screen")
struct GuestStatsOverlay: View {
    @EnvironmentObject private var monitor: GuestStatsMonitor

    var body: some View {
        let s = monitor.stats
        VStack(alignment: .leading, spacing: 2) {
            HStack(spacing: 6) {
                Text("CPU")
                Text(verbatim: s.cpuText())
                Sparkline(values: s.cpuHistory)
                    .frame(width: 40, height: 12)
            }
            HStack(spacing: 6) {
                Text("Memory")
                Text(verbatim: s.memoryText())
            }
            if let fps = s.framesPerSecond {
                Text("\(fps) fps")
            }
        }
        .font(.caption2.monospacedDigit())
        .foregroundStyle(.primary)
        .padding(.horizontal, 8)
        .padding(.vertical, 6)
        .background(.ultraThinMaterial, in: RoundedRectangle(cornerRadius: 10, style: .continuous))
        .onAppear { monitor.acquire() }
        .onDisappear { monitor.release() }
        .accessibilityElement(children: .combine)
        .accessibilityIdentifier("guest.stats")
    }
}

/// A history of shares (0...1, oldest first) as a line, in the tint
struct Sparkline: View {
    var values: [Double]

    var body: some View {
        Canvas { context, size in
            guard values.count > 1 else { return }
            let n = GuestStats.historyLength
            let step = size.width / CGFloat(max(n - 1, 1))
            let start = size.width - step * CGFloat(values.count - 1)
            var path = Path()
            for (i, v) in values.enumerated() {
                let p = CGPoint(x: start + step * CGFloat(i), y: size.height * (1 - CGFloat(min(max(v, 0), 1))))
                if i == 0 { path.move(to: p) } else { path.addLine(to: p) }
            }
            context.stroke(path, with: .style(.tint), lineWidth: 1.5)
        }
        .accessibilityHidden(true)
    }
}

/// A share (0...1) as a bar, in the tint
struct MeterBar: View {
    var share: Double

    var body: some View {
        GeometryReader { geo in
            ZStack(alignment: .leading) {
                Capsule().fill(.quaternary)
                Capsule().fill(.tint)
                    .frame(width: max(geo.size.width * CGFloat(min(max(share, 0), 1)), geo.size.height))
            }
        }
        .frame(height: 6)
        .accessibilityHidden(true)
    }
}

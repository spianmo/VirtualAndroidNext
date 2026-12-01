// SPDX-License-Identifier: GPL-2.0-or-later
//
// The running guest, full screen (README.md, Guest screen): its display
// (frames and touches, GuestDisplayUIView) fills the whole screen, edge to
// edge (behind the sensor housing, which the guest knows of as its display
// cutout, GuestCutout, and the home indicator), in portrait only
// (GuestOrientation), with the control panel floating at the safe area's
// trailing edge (GuestControlPanel: settings, power, Back, Home and
// Recents, volume, the keyboard's toggle), the settings sheet behind its
// gear (GuestSettingsSheet) and, when the settings turn it on, the
// statistics at the top leading corner of the display's part in the safe
// area (GuestStatsOverlay; GuestScreenRoom), and a banner at the top when a
// computer connects with ADB over the network (adbArrivalBanner), and the
// in-call state line while a call is handed to the iPhone
// (guestCallBanner). Text goes
// to the guest through the hidden
// GuestTextInput; the input method's composition is shown at the bottom of
// the display's part in the safe area until it is committed, or at its top
// (below the statistics and the ADB banner, drawn over the statistics)
// with the Android keyboard, whose keys fill the display's bottom
// (GuestCompositionPlace). While the guest starts, boots or has
// failed, its state is shown over the display; a failure offers the log
// bundle. Closing leaves a running guest running; the Device tab opens it
// again. While it is up with no sheet, alert or ADB approval prompt over it
// and the app is active, the guest's fingerprint requests may bring up
// Face ID (GuestFingerprintAuto); while it is up and the app is active,
// Android's notifications get no copies in iOS's Notification Centre
// (GuestNotifications).
import SwiftUI
import UIKit

struct GuestScreen: View {
    @EnvironmentObject private var session: GuestSession
    @EnvironmentObject private var model: AppModel
    @Environment(\.dismiss) private var dismiss
    @Environment(\.scenePhase) private var scenePhase
    @State private var shared: ShareItem?
    @State private var message: String?
    @State private var keyboard = false
    @State private var composition = ""
    @State private var settingsShown = false
    @State private var displayTouches = 0
    @State private var iconAngle = 0.0
    /// The statistics' card's height with its margin, as last laid out
    @State private var statsHeight: CGFloat = 0
    /// The ADB arrival banner's room at the safe area's top, 0 without it
    @State private var bannerHeight: CGFloat = 0
    @StateObject private var stats = GuestStatsMonitor()

    /// Where the input method's composition goes (`displayTop`: the
    /// display's top in the safe area, where the banner starts)
    private func compositionPlace(displayTop: CGFloat) -> GuestCompositionPlace {
        GuestCompositionPlace(keyboard: session.keyboard, statsHeight: model.settings.statsOverlay ? statsHeight : 0,
                              bannerBottom: bannerHeight > 0 ? bannerHeight - displayTop : 0)
    }

    var body: some View {
        // the safe area (the outer reader, inside it; also above the
        // keyboard) and the room (the inner one: the whole window above the
        // keyboard, edge to edge)
        GeometryReader { outer in
            let safeFrame = outer.frame(in: .global)
            GeometryReader { geo in
                screen(geo, room: GuestScreenRoom(size: geo.size, room: geo.frame(in: .global), safe: safeFrame))
            }
            .ignoresSafeArea(.container)
        }
        .background(Color.black.ignoresSafeArea())
        .background(ScreenMetricsReader { model.measured($0) })
        .preferredColorScheme(.dark)
        .statusBarHidden()
        .persistentSystemOverlays(.hidden)
        .defersSystemGestures(on: .all)
        .guestPortraitLock(iconAngle: $iconAngle, unlocked: settingsShown)
        .environmentObject(stats)
        .onAppear {
            stats.session = session
            session.guestScreen(up: true)
            presence()
        }
        .onDisappear {
            session.guestScreen(shown: false, phase: Self.phase(scenePhase))
            session.guestScreen(up: false)
        }
        .onChange(of: scenePhase) { _, _ in presence() }
        .onChange(of: settingsShown) { _, _ in presence() }
        .onChange(of: shared == nil) { _, _ in presence() }
        .onChange(of: message == nil) { _, _ in presence() }
        .onChange(of: session.phase) { _, phase in
            if phase != .running { keyboard = false }
        }
        .adbArrivalBanner(session.adbNetwork) { bannerHeight = $0 }
        // a call handed to the iPhone: its in-call state line (UI/GuestCallsViews.swift)
        .guestCallBanner(session.callStatus)
        .sheet(isPresented: $settingsShown) {
            GuestSettingsSheet(power: power)
                .environmentObject(session)
                .environmentObject(model)
                .environmentObject(stats)
        }
        .sheet(item: $shared) { item in ActivityView(items: [item.url]) }
        .alert("VirtualAndroidNext", isPresented: Binding(get: { message != nil }, set: { if !$0 { message = nil } })) {
            Button("OK", role: .cancel) { message = nil }
        } message: {
            Text(message ?? "")
        }
    }

    /// Where Face ID automatically may ask: this screen with no sheet or
    /// alert of its own over it (the session adds ADB over the network's
    /// approval prompt, which UIKit presents over it), and the
    /// application's phase
    private func presence() {
        session.guestScreen(shown: !settingsShown && shared == nil && message == nil, phase: Self.phase(scenePhase))
    }

    private static func phase(_ phase: ScenePhase) -> GuestAppPhase {
        switch phase {
        case .active: .active
        case .inactive: .inactive
        default: .background
        }
    }

    /// The guest screen in its room: the display edge to edge, the rest in
    /// the safe area
    private func screen(_ geo: GeometryProxy, room: GuestScreenRoom) -> some View {
        Group {
            let drawn = GuestDisplayGeometry(guest: session.guestSize, view: geo.size,
                                             fill: GuestDisplayGeometry.screenFill).displayRect
            let safe = room.safe
            let shown = room.safePart(of: drawn)
            let place = compositionPlace(displayTop: shown.minY - safe.minY)
            // the composition's room kept free in the panel's room (the safe
            // area)
            let reserved = place.reserved(composing: !composition.isEmpty, displayTop: shown.minY - safe.minY)
            ZStack(alignment: .topLeading) {
                GuestDisplay(onTouch: { displayTouches += 1 })
                    .background {
                        GuestTextInput(active: $keyboard, composition: $composition)
                            .frame(width: 1, height: 1)
                            .opacity(0.01)
                    }
                    .frame(width: geo.size.width, height: geo.size.height)
                stateOverlay
                    .frame(width: safe.width, height: safe.height)
                    .position(x: safe.midX, y: safe.midY)
                if model.settings.statsOverlay {
                    // the display's top leading corner in the safe area,
                    // under no control
                    GuestStatsOverlay()
                        .padding(8)
                        .onGeometryChange(for: CGFloat.self) { $0.size.height } action: { statsHeight = $0 }
                        .offset(x: shown.minX, y: shown.minY)
                        .allowsHitTesting(false)
                }
                // over the statistics (drawn after them), clear of them
                // and of the ADB banner once they are measured
                compositionOverlay(atTop: place.atTop)
                    .padding(.top, place.clearTop)
                    .frame(width: shown.width, height: shown.height, alignment: place.atTop ? .top : .bottom)
                    .offset(x: shown.minX, y: shown.minY)
                    .allowsHitTesting(false)
                // the panel in the safe area: clear of the sensor housing,
                // the screen's corners and the home indicator
                GuestControlPanel(position: $model.settings.panelPosition, container: safe.size,
                                  reserved: reserved.bottom, reservedTop: reserved.top,
                                  displayTouches: displayTouches, holding: settingsShown,
                                  idle: model.launchOptions.panelIdleSeconds ?? GuestPanelState.defaultIdle,
                                  iconAngle: iconAngle, accessories: accessories,
                                  openSettings: { settingsShown = true }, power: power)
                    .frame(width: safe.width, height: safe.height)
                    .position(x: safe.midX, y: safe.midY)
            }
            .frame(width: geo.size.width, height: geo.size.height)
            .accessibilityElement(children: .contain)
            .accessibilityIdentifier("guest.screen")
            // the safe area in the room, for the UI tests (-VANSafeAreaValue)
            .accessibilityValue(Text(verbatim: model.launchOptions.safeAreaValue ? room.safeAreaValue : ""))
        }
    }

    /// The panel's accessory row: the iOS keyboard's toggle (whichever
    /// keyboard the instance has: Keyboard) and the guest's fingerprint
    /// sensor (GuestFingerprint)
    private var accessories: [GuestPanelItem] {
        [GuestPanelItem(id: "guest.keyboard", symbol: keyboard ? "keyboard.chevron.compact.down" : "keyboard",
                        label: keyboard ? LocalizedStringKey("Hide the iOS keyboard")
                            : LocalizedStringKey("Show the iOS keyboard"),
                        enabled: session.phase == .running) { keyboard.toggle() },
         GuestPanelItem(id: "guest.fingerprint", symbol: GuestFingerprint.symbol,
                        label: "Touch the fingerprint sensor",
                        enabled: session.phase == .running) {
                            if let refused = GuestFingerprint.touch(session) { message = refused }
                        }]
    }

    /// The composition, at the display's bottom or (the Android keyboard)
    /// top
    @ViewBuilder
    private func compositionOverlay(atTop: Bool) -> some View {
        if !composition.isEmpty {
            Text(verbatim: composition)
                .font(.title3)
                .padding(.horizontal, 12)
                .padding(.vertical, 6)
                .background(.regularMaterial, in: RoundedRectangle(cornerRadius: 8))
                .padding(atTop ? .top : .bottom, 16)
                .accessibilityIdentifier("guest.composition")
        }
    }

    @ViewBuilder
    private var stateOverlay: some View {
        switch session.phase {
        case .running:
            EmptyView()
        case .failed:
            VStack(spacing: 12) {
                Image(systemName: "exclamationmark.triangle.fill").font(.largeTitle).foregroundStyle(.orange)
                Text(Self.phaseTitle(session.phase)).font(.headline)
                // what went wrong in the app's words, the runtime's or the
                // prepare's own under it (GuestFailure)
                if let failure = session.status.failure {
                    VStack(spacing: 6) {
                        Text(verbatim: failure.title()).font(.callout)
                        if let detail = failure.detail {
                            Text(verbatim: detail).font(.caption).foregroundStyle(.secondary)
                                .textSelection(.enabled)
                        }
                    }
                    .multilineTextAlignment(.center)
                    .accessibilityElement(children: .combine)
                    .accessibilityIdentifier("guest.error")
                }
                Button("Export log bundle") { exportLogs() }
                    .buttonStyle(.borderedProminent)
                    // white on the accent's fill shade (the root's tint is its
                    // text shade, light in dark mode)
                    .tint(Theme.accent)
                    .accessibilityIdentifier("guest.exportLogs")
            }
            // centred on the screen (the panel at its edge draws over it)
            .padding(24)
            .foregroundStyle(.white)
        case .stopped:
            Group {
                // the kernel's exit status when it was not a power-off's
                if case .halted = session.status {
                    Text(verbatim: session.status.text())
                } else {
                    Text(Self.phaseTitle(session.phase))
                }
            }
            .foregroundStyle(.secondary)
            .allowsHitTesting(false)
        default:
            if !session.presentedSinceStart {
                VStack(spacing: 12) {
                    ProgressView().tint(.white)
                    Text(verbatim: session.status.text()).font(.callout)
                        .accessibilityIdentifier("guest.state.\(session.status.id)")
                    Text("Android boots in this app; the first boot of a device takes longest.")
                        .font(.caption)
                        .foregroundStyle(.secondary)
                        .multilineTextAlignment(.center)
                }
                // centred on the screen, as the failure's
                .padding(24)
                .foregroundStyle(.white)
                .allowsHitTesting(false)
            }
        }
    }

    private func power(_ action: GuestPowerAction) {
        switch action {
        case .powerKey:
            session.press(GuestKeys.power)
        case .holdPowerKey:
            session.hold(GuestKeys.power, seconds: 1.2)
        case .restart:
            settingsShown = false
            // the session holds the restart: it goes on if this screen closes
            let model = self.model, session = self.session
            session.restart { [weak model, weak session] in
                guard let model, let session else { return }
                model.restartGuest(session)
            }
        case .stop:
            session.stop()
        case .close:
            if settingsShown {
                // the sheet goes first
                settingsShown = false
                Task { @MainActor in
                    try? await Task.sleep(for: .milliseconds(450))
                    dismiss()
                }
            } else {
                dismiss()
            }
        }
    }

    private func exportLogs() {
        do {
            shared = ShareItem(url: try GuestFiles.logBundle(session))
        } catch {
            message = String(localized: "Cannot export the logs: \(error.localizedDescription)")
        }
    }

    // ---- the guest's state, as the screen shows it ----

    /// The phase's name
    static func phaseTitle(_ phase: GuestSession.Phase) -> LocalizedStringKey {
        switch phase {
        case .stopped: "Stopped"
        case .starting: "Starting"
        case .booting: "Booting"
        case .running: "Running"
        case .rebooting: "Rebooting"
        case .stopping: "Stopping"
        case .failed: "Failed"
        }
    }

    /// The power button's status dot
    static func phaseColor(_ phase: GuestSession.Phase) -> Color {
        switch phase {
        case .running: .green
        case .starting, .booting, .rebooting: .yellow
        case .stopping: .orange
        case .failed: .red
        case .stopped: .secondary
        }
    }
}

/// The files the guest screen shares: the log bundle and the readback
enum GuestFiles {
    @MainActor
    static func logBundle(_ session: GuestSession) throws -> URL {
        let url = FileManager.default.temporaryDirectory.appendingPathComponent("VirtualAndroidNext-logs.zip")
        try session.exportLogs(to: url)
        return url
    }

    @MainActor
    static func screenshot(_ session: GuestSession) throws -> URL {
        let url = FileManager.default.temporaryDirectory.appendingPathComponent("Android-screen.png")
        try session.saveScreen(to: url)
        return url
    }
}

struct ShareItem: Identifiable {
    let url: URL
    var id: String { url.path }
}

/// The system's share sheet for files
struct ActivityView: UIViewControllerRepresentable {
    let items: [Any]

    func makeUIViewController(context: Context) -> UIActivityViewController {
        UIActivityViewController(activityItems: items, applicationActivities: nil)
    }

    func updateUIViewController(_ controller: UIActivityViewController, context: Context) {}
}

extension AppModel {
    /// Prepares the image's instance with the current settings (the Device
    /// screen's prepare: its data is kept) and boots it in this process;
    /// `growStorageMiB` (the auto start's -VANStorageSize) grows the
    /// device's storage to that size first, as the Storage sheet does
    func startGuest(_ image: InstalledImage, session: GuestSession, resetData: Bool = false,
                    growStorageMiB: UInt64 = 0) {
        guard let runtime = GuestConfiguration.bundledRuntime() else {
            alert = String(localized: "This build cannot run Android: it has no Android runtime for this device (app/scripts/build-core.sh --runtime).",
                           comment: "A developer's build without the guest's frameworks")
            return
        }
        selectVMImage(image)
        var config = GuestConfiguration(kernel: runtime.kernel, gfx: runtime.gfx, instance: paths.instance(for: image),
                                        logs: paths.logs(for: image), image: image.dir.lastPathComponent)
        config.vcpus = launchOptions.vcpus
        config.adbPort = launchOptions.adbPort
        config.readbackPeriod = launchOptions.readbackPeriod
        config.peripherals = peripherals(for: image)
        config.keyboard = keyboard(for: image.dir.lastPathComponent)
        config.outgoingCalls = outgoingCalls(for: image.dir.lastPathComponent)
        config.webGPUOffInWebViews = webGPUOffInWebViews(for: image)
        // native code with the app's identity (README.md, Native code)
        config.nativeCode = nativeCodeChoice
        native.refresh()
        session.nativeSigner = native.identity
        useAdbNetwork(of: image.dir.lastPathComponent, in: session)
        if let after = launchOptions.nativeGenerateAfter {
            // -VANNativeGenerateAfter (Debug builds): Generate now once
            // Android has run that long (an hour at most for the boot)
            Task { @MainActor [weak session] in
                for _ in 0..<3600 {
                    guard let s = session, s.isActive else { return }
                    if s.phase == .running {
                        try? await Task.sleep(nanoseconds: UInt64(after * 1_000_000_000))
                        guard let s = session, s.phase == .running else { return }
                        _ = s.generateNativeCode()
                        return
                    }
                    try? await Task.sleep(nanoseconds: 1_000_000_000)
                }
            }
        }
        if let number = launchOptions.incomingCall {
            // -VANIncomingCall (Debug builds): once Android runs (an hour
            // at most), after the delay
            let delay = launchOptions.incomingCallDelay
            Task { @MainActor [weak session] in
                for _ in 0..<3600 {
                    guard let s = session, s.isActive else { return }
                    if s.phase == .running {
                        try? await Task.sleep(nanoseconds: UInt64(delay * 1_000_000_000))
                        s.simulateIncomingCall(number)
                        return
                    }
                    try? await Task.sleep(nanoseconds: 1_000_000_000)
                }
            }
        }
        session.start(config) { [weak self, weak session] in
            guard let self else { throw GuestFailure(.closing) }
            if growStorageMiB > 0, let session { await self.growStorageForStart(image, mib: growStorageMiB, session) }
            try await self.prepareForGuest(image, resetData: resetData)
        }
    }

    /// The storage grown before a start's prepare (a size not larger, or a
    /// grow the library refuses, is logged and the start goes on)
    private func growStorageForStart(_ image: InstalledImage, mib: UInt64, _ session: GuestSession) async {
        do {
            let size = try await growStorage(image, to: mib << 20)
            session.log("storage: userdata grown to \(size) bytes (-VANStorageSize); Android's filesystem grows "
                        + "after the boot")
        } catch {
            session.log("storage: userdata not grown to \(mib) MiB (-VANStorageSize): \(error.localizedDescription)")
        }
    }

    /// The image the session last started, started again (prepared with the
    /// current settings: a new display applies)
    func restartGuest(_ session: GuestSession) {
        guard let name = session.configuration?.image,
              let image = installed.first(where: { $0.dir.lastPathComponent == name }) else {
            session.fail(GuestFailure(.imageRemoved))
            return
        }
        startGuest(image, session: session)
    }

    private func prepareForGuest(_ image: InstalledImage, resetData: Bool) async throws {
        await prepareBootPlan(for: image, resetData: resetData)
        guard bootPlanImage == image.id, case .ready = bootPlan else {
            // the prepare's message as the Device tab shows it, its English
            // words in the session log
            throw GuestPrepareError(
                shown: bootPlan.failureMessage ?? String(localized: "The boot inputs were not prepared."),
                english: bootPlanReason ?? "the boot inputs were not prepared")  // i18n-verbatim: the session log
        }
    }
}

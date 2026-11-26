// SPDX-License-Identifier: GPL-2.0-or-later
//
// APK files opened from other apps on iOS (README.md, Open in): the
// inbox's device (AppApkDevice: the device whose Android runs, else the
// Device tab's, and its guest session), the sheet that asks about each
// file and shows its install (ApkInstallSheet), presented over whatever is
// on screen, the guest screen and other sheets included
// (apkInstallPresenter, as the ADB approval prompt is).
import Combine
import SwiftUI
import UIKit

/// The inbox's device: the guest session's while Android runs, else the
/// Device tab's (the user's pick, else the last used)
@MainActor
final class AppApkDevice: ApkInstallDevice {
    private weak var model: AppModel?
    private weak var session: GuestSession?

    init(model: AppModel, session: GuestSession) {
        self.model = model
        self.session = session
    }

    private var image: InstalledImage? {
        guard let model, let session else { return nil }
        if session.isActive, let name = session.configuration?.image,
           let running = model.installed.first(where: { $0.dir.lastPathComponent == name }) {
            return running
        }
        return model.vmImage
    }

    var deviceName: String? { image?.versionLabel }

    var android: ApkAndroidState {
        guard let session else { return .stopped }
        switch session.phase {
        case .running: return .running
        case .starting, .booting, .rebooting, .stopping: return .busy
        case .stopped: return .stopped
        case .failed: return .failed(session.status.text())
        }
    }

    func startAndroid() -> String? {
        guard let model, let session, let image else {
            return String(localized: "No Android device is installed. Install an image on the Images tab first.",
                          comment: "Open in: no device")
        }
        guard GuestConfiguration.bundledRuntime() != nil else {
            return String(localized: "This build cannot run Android: it has no Android runtime for this device (app/scripts/build-core.sh --runtime).",
                          comment: "A developer's build without the guest's frameworks")
        }
        model.startGuest(image, session: session)
        return nil
    }

    var files: any GuestFileService { session?.files ?? GuestFilesUnavailable() }
    var onDevice: Bool { GuestApkInstaller.onDevice }
}

// ---- the sheet ----

struct ApkInstallSheet: View {
    @ObservedObject var inbox: ApkInbox
    /// Shows Android's screen (the sheet goes first)
    var openAndroid: () -> Void

    private var anyInstalled: Bool {
        inbox.items.contains { if case .installed = $0.state { true } else { false } }
    }

    var body: some View {
        NavigationStack {
            List {
                ForEach(inbox.items) { item in
                    ApkInboxRow(item: item, device: inbox.deviceName,
                                install: { inbox.install(item.id) }, cancel: { inbox.cancel(item.id) })
                }
                Section {
                } footer: {
                    Text("Apps opened in VirtualAndroid from other apps are installed on the device whose Android runs, else on the Device tab’s device. The file is deleted from VirtualAndroid afterwards.",
                         comment: "Open in: the sheet's footnote")
                }
            }
            .navigationTitle(Text("Install Android Apps", comment: "Open in: the sheet's title"))
            .navigationBarTitleDisplayMode(.inline)
            .toolbar {
                if inbox.asking.count > 1 {
                    ToolbarItem(placement: .confirmationAction) {
                        Button("Install All") { inbox.installAll() }
                            .accessibilityIdentifier("apk.inbox.installAll")
                    }
                }
                if !inbox.busy {
                    ToolbarItem(placement: .cancellationAction) {
                        Button("Done") { inbox.clearEnded() }
                            .accessibilityIdentifier("apk.inbox.done")
                    }
                    if anyInstalled {
                        ToolbarItem(placement: .confirmationAction) {
                            Button("Open Android") { openAndroid() }
                                .accessibilityIdentifier("apk.inbox.openAndroid")
                        }
                    }
                }
            }
        }
        .tint(Theme.accentText)
        .accessibilityIdentifier("apk.inbox.sheet")
    }
}

struct ApkInboxRow: View {
    let item: ApkInboxItem
    let device: String?
    let install: () -> Void
    let cancel: () -> Void

    private var working: Bool {
        switch item.state {
        case .receiving, .startingAndroid, .queued, .copying, .installing: true
        default: false
        }
    }

    private var symbol: (String, Color) {
        switch item.state {
        case .installed: ("checkmark.circle.fill", Theme.accentText)
        case .failed: ("exclamationmark.triangle.fill", Theme.danger)
        case .cancelled: ("xmark.circle", .secondary)
        default: ("shippingbox", Theme.accentText)
        }
    }

    var body: some View {
        VStack(alignment: .leading, spacing: 8) {
            HStack(alignment: .top, spacing: Theme.tileSpacing) {
                Image(systemName: symbol.0)
                    .foregroundStyle(symbol.1)
                    .font(.title3)
                    .frame(width: 28)
                    .accessibilityHidden(true)
                VStack(alignment: .leading, spacing: 3) {
                    if item.state == .asking, let device {
                        Text(verbatim: ApkInboxText.question(item, device: device))
                            .font(.body.weight(.semibold))
                    } else {
                        Text(verbatim: item.title)
                            .font(.body.weight(.semibold))
                    }
                    Text(verbatim: ApkInboxText.details(item))
                        .font(.footnote)
                        .foregroundStyle(.secondary)
                    Text(verbatim: ApkInboxText.state(item))
                        .font(.footnote)
                        .foregroundStyle(stateColor)
                        .fixedSize(horizontal: false, vertical: true)
                        .accessibilityIdentifier("apk.inbox.state")
                    // as Apps shows them: a slow start's note, the installer's code
                    if let note {
                        Text(verbatim: note)
                            .font(.footnote)
                            .foregroundStyle(.secondary)
                            .fixedSize(horizontal: false, vertical: true)
                    }
                }
                .frame(maxWidth: .infinity, alignment: .leading)
                .accessibilityElement(children: .combine)
            }
            if case .copying(let f) = item.state, let f {
                ProgressView(value: f)
            } else if working {
                ProgressView()
                    .frame(maxWidth: .infinity, alignment: .leading)
            }
            if item.state == .asking || working {
                HStack(spacing: 10) {
                    Spacer()
                    if item.state == .asking {
                        CapsuleButton("Cancel", role: .destructive) { cancel() }
                            .accessibilityIdentifier("apk.inbox.cancel")
                        CapsuleButton("Install") { install() }
                            .accessibilityIdentifier("apk.inbox.install")
                    } else {
                        CapsuleButton("Cancel", role: .destructive) { cancel() }
                            .accessibilityIdentifier("apk.inbox.cancel")
                    }
                }
            }
        }
        .padding(.vertical, 6)
        .accessibilityIdentifier("apk.inbox.item")
    }

    private var note: String? {
        switch item.state {
        case .installed(let r): r.slowStart ? GuestInstallStatusRow.slowStartText : nil
        case .failed(.installer(let r)): r.detail
        default: nil
        }
    }

    private var stateColor: Color {
        if case .failed = item.state { return Theme.danger }
        return .secondary
    }
}

// ---- the presenter ----

extension View {
    /// The inbox's sheet over whatever the app shows, while it has files
    func apkInstallPresenter(_ inbox: ApkInbox, openAndroid: @escaping () -> Void) -> some View {
        modifier(ApkInstallPresenterModifier(inbox: inbox, openAndroid: openAndroid))
    }
}

private struct ApkInstallPresenterModifier: ViewModifier {
    let inbox: ApkInbox
    let openAndroid: () -> Void
    @State private var presenter = ApkInstallPresenter()

    func body(content: Content) -> some View {
        content.onAppear { presenter.observe(inbox, openAndroid: openAndroid) }
    }
}

/// Presents the sheet with UIKit over the topmost presented view controller
/// of the active scene's key window, as long as the inbox has files (put
/// back when a presentation in progress or one the app dismissed under it
/// took it away); it can be swiped away only when no file waits or
/// installs, which clears the list
@MainActor
final class ApkInstallPresenter: NSObject, UIAdaptivePresentationControllerDelegate {
    private weak var inbox: ApkInbox?
    private var openAndroid: () -> Void = {}
    private var host: UIHostingController<ApkInstallSheet>?
    private var watch: AnyCancellable?
    private var keeper: Task<Void, Never>?

    func observe(_ inbox: ApkInbox, openAndroid: @escaping () -> Void) {
        guard self.inbox !== inbox else { return }
        self.inbox = inbox
        self.openAndroid = openAndroid
        // @Published sends before it sets: the main queue's next turn reads the set value
        watch = inbox.$items.receive(on: DispatchQueue.main).sink { [weak self] _ in
            MainActor.assumeIsolated { self?.changed() }
        }
    }

    private func changed() {
        host?.isModalInPresentation = inbox?.busy ?? false
        keeper?.cancel()
        keeper = Task { [weak self] in
            // bounded: re-armed at every change of the list
            for _ in 0..<7200 {
                guard let self, !Task.isCancelled else { return }
                if self.inbox?.shown == true {
                    self.ensurePresented()
                } else if self.dismissed() {
                    return
                }
                try? await Task.sleep(for: .milliseconds(500))
            }
        }
    }

    private func ensurePresented() {
        if let host, host.presentingViewController != nil, !host.isBeingDismissed { return }
        guard let inbox, let top = Self.topmost(), top !== host, !top.isBeingPresented, !top.isBeingDismissed
        else { return }
        let h = host ?? {
            let h = UIHostingController(rootView: ApkInstallSheet(inbox: inbox, openAndroid: { [weak self] in
                self?.openAndroidAfterDismiss()
            }))
            h.modalPresentationStyle = .pageSheet
            if let sheet = h.sheetPresentationController {
                sheet.detents = [.medium(), .large()]
                sheet.prefersGrabberVisible = true
            }
            return h
        }()
        h.isModalInPresentation = inbox.busy
        h.presentationController?.delegate = self
        host = h
        top.present(h, animated: true)
    }

    /// Dismisses the sheet; true once it is not up
    private func dismissed() -> Bool {
        guard let host, host.presentingViewController != nil else { return true }
        if host.isBeingPresented || host.isBeingDismissed { return false }
        host.dismiss(animated: true)
        return false
    }

    private func openAndroidAfterDismiss() {
        inbox?.clearEnded()
        Task { [weak self] in
            // the sheet goes first: SwiftUI presents the guest screen only then
            for _ in 0..<40 {
                guard let self else { return }
                if self.host?.presentingViewController == nil { break }
                try? await Task.sleep(for: .milliseconds(100))
            }
            self?.openAndroid()
        }
    }

    nonisolated func presentationControllerDidDismiss(_ presentationController: UIPresentationController) {
        // swiped away (only when nothing waits or installs)
        MainActor.assumeIsolated { inbox?.clearEnded() }
    }

    private static func topmost() -> UIViewController? {
        let scenes = UIApplication.shared.connectedScenes.compactMap { $0 as? UIWindowScene }
        let scene = scenes.first { $0.activationState == .foregroundActive } ?? scenes.first
        guard let window = scene?.windows.first(where: \.isKeyWindow) ?? scene?.windows.first else { return nil }
        var top = window.rootViewController
        while let next = top?.presentedViewController, !next.isBeingDismissed { top = next }
        return top
    }
}

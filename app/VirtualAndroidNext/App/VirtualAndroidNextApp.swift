// SPDX-License-Identifier: GPL-2.0-or-later
import SwiftUI
import UIKit

@main
struct VirtualAndroidNextApp: App {
    // the interface's orientations: portrait only under the guest screen
    // (GuestOrientation)
    @UIApplicationDelegateAdaptor(GuestAppDelegate.self) private var appDelegate
    // an iPhone's guest display fills its screen unless the user chose one
    @StateObject private var model = AppModel.live(
        defaultSkin: UIDevice.current.userInterfaceIdiom == .phone ? AppSettings.fitSkin : AppSettings.defaultSkin)
    @StateObject private var guest = GuestSession()
    // APK files opened from other apps (README.md, Open in)
    @StateObject private var inbox = ApkInbox()

    init() {
#if os(iOS) && DEBUG
        EmbeddedRuntimeCheck.runIfAsked()
        // -VANNativeProbe YES: native-code packs' check (README.md, Native-code probe)
        NativeProbe.runIfAsked()
#endif
        // taps of Android's notifications (before the launch ends, so a tap
        // that launched the app reaches it); an earlier process's copies
        // and its conversations' donations are stale (its Android is gone)
        GuestNotificationTaps.install()
        GuestSystemNotificationCenter.removeAll()
    }

    var body: some Scene {
        WindowGroup {
            RootView()
                .environmentObject(model)
                .environmentObject(model.downloads)
                .environmentObject(guest)
                .environmentObject(inbox)
        }
    }
}

enum AppTab: Hashable {
    case library
    case installed
    case device
    case settings
}

struct RootView: View {
    /// -VANAppearance dark|light (Debug builds): the app's colour scheme
    /// whatever the system's (the UI tests' screenshots); nil: the system's
    private static var forcedColorScheme: ColorScheme? {
#if DEBUG
        switch UserDefaults.standard.string(forKey: "VANAppearance") {
        case "dark": return .dark
        case "light": return .light
        default: return nil
        }
#else
        return nil
#endif
    }

    @EnvironmentObject private var model: AppModel
    @EnvironmentObject private var guest: GuestSession
    @EnvironmentObject private var inbox: ApkInbox
    @Environment(\.scenePhase) private var scenePhase
    @State private var tab: AppTab = .library
    @State private var showGuest = false

    var body: some View {
        TabView(selection: $tab) {
            LibraryView()
                .tabItem { Label("Images", systemImage: "square.stack.3d.up") }
                .tag(AppTab.library)
            InstalledView(openDevice: { tab = .device }, openImages: { tab = .library })
                .tabItem { Label("Installed", systemImage: "internaldrive") }
                .tag(AppTab.installed)
            DeviceView(openGuest: { showGuest = true }, openImages: { tab = .library })
                .tabItem { Label("Device", systemImage: "iphone") }
                .tag(AppTab.device)
            SettingsView()
                .tabItem { Label("Settings", systemImage: "gearshape") }
                .tag(AppTab.settings)
        }
        // every control in the accent's text shade (Theme)
        .tint(Theme.accentText)
        .preferredColorScheme(Self.forcedColorScheme)
        .task {
            // the opening tab as soon as the store is listed, while the
            // catalog is still fetched
            await model.start(opened: opened)
        }
        .onAppear {
            // APK files from other apps go to the device whose Android runs,
            // else the Device tab's
            inbox.device = AppApkDevice(model: model, session: guest)
            // a tap of one of Android's notifications: Android's screen, and
            // the notification opened in Android
            GuestNotificationTaps.shared.onOpen = { key in
                tab = .device
                if guest.isActive { showGuest = true }
                guest.openNotification(key)
            }
        }
        .onChange(of: scenePhase) { _, phase in
            // no frames presented in the background (iOS refuses a
            // background app's GPU work), and Android paused 2 s into it;
            // in the session log: the guest's time there
            if guest.isActive { guest.log("app \(phase)") }
            switch phase {
            case .active: guest.scenePhase(.active)
            case .inactive: guest.scenePhase(.inactive)
            default:
                guest.scenePhase(.background)
                // iOS's copies of APKs no launch took (Open in); the debug
                // launch's file may still wait for the images' list
                inbox.sweepSystemInbox(keeping: model.launchOptions.openURL.map { [$0] } ?? [])
                // and certificates' (Native code): read at once when opened
                NativeCodeModel.sweepSystemInbox()
            }
        }
        // the "Fit this screen" display's size, before the first start
        .background(ScreenMetricsReader { model.measured($0) })
        // a computer's question for ADB over the network, presented over
        // whatever is on screen
        .adbApprovalPresenter(guest.adbNetwork)
        // an APK another app opened in this one (Files, Safari, Mail, the
        // share sheet): asked about over whatever is on screen
        .onOpenURL { url in
            guard url.isFileURL else { return }
            // a certificate with its key (.p12): Settings > Native code's
            // import, its password asked for over the Settings tab
            if NativeCodeModel.isCertificateFile(url) {
                let covered = showGuest
                showGuest = false
                tab = .settings
                Task { @MainActor in
                    // after the guest screen's own dismissal
                    if covered { try? await Task.sleep(nanoseconds: 600_000_000) }
                    if !model.native.receive(url) {
                        model.alert = String(localized: "The certificate file cannot be read.",
                                             comment: "Native code: a .p12 opened in the app")
                    }
                }
                return
            }
            inbox.receive(url)
        }
        .sheet(item: Binding(get: { model.native.pendingFile }, set: { model.native.pendingFile = $0 })) { file in
            NativeCertificateImportSheet(file: file).environmentObject(model)
        }
        .apkInstallPresenter(inbox) {
            tab = .device
            if guest.isActive { showGuest = true }
        }
        // the question names the device the files go to (a file opened
        // at a cold start may come before the installed images are listed)
        .onChange(of: model.vmImage?.dir) { _, _ in inbox.deviceChanged() }
        .onChange(of: guest.isActive) { _, _ in inbox.deviceChanged() }
        .fullScreenCover(isPresented: $showGuest) {
            GuestScreen().environmentObject(guest).environmentObject(model)
        }
        .alert(Text(verbatim: AboutInfo.appName), isPresented: Binding(get: { model.alert != nil },
                                                                       set: { if !$0 { model.alert = nil } })) {
            Button("OK", role: .cancel) { model.alert = nil }
        } message: {
            Text(verbatim: model.alert ?? "")
        }
    }

    /// The installed images are listed: the home is the Device tab once an
    /// image is installed, the Images tab before
    private func opened() {
        if tab == .library, model.vmImage != nil {
            tab = .device
        }
        // -VANSnapshotTake/-Restore/-Delete (Debug): snapshot actions on the
        // Device tab's device first, then -VANAutoStart's start; with
        // -VANSnapshotWhileRunning once Android runs after that start (up to
        // 10 minutes), with the session (take and restore stop it)
        let o = model.launchOptions
        // -VANDeleteImage, -VANInstallImage (Debug): the deletion, then the
        // install through the library (the catalog, the download), whose
        // image is then the Device tab's; -VANAutoStart's start after it
        if o.hasLaunchImages {
            Task {
                let installed = await model.runLaunchImages()
                if installed || o.installImage == nil { autoStart() }
            }
            return
        }
        if o.hasSnapshotActions, let image = model.vmImage, o.snapshotsWhileRunning {
            tab = .device
            autoStart()
            Task {
                let deadline = Date().addingTimeInterval(600)
                while guest.phase != .running, Date() < deadline {
                    try? await Task.sleep(for: .seconds(1))
                }
                await model.snapshots.runLaunchActions(take: o.snapshotTake, restore: o.snapshotRestore,
                                                       delete: o.snapshotDelete, image: image, session: guest)
            }
            return
        }
        if o.hasSnapshotActions, let image = model.vmImage {
            tab = .device
            Task {
                await model.snapshots.runLaunchActions(take: o.snapshotTake, restore: o.snapshotRestore,
                                                       delete: o.snapshotDelete, image: image)
                autoStart()
            }
            return
        }
        autoStart()
        openLaunchFile()
    }

    /// -VANOpenURL <file> (Debug): the file as another app's open-in hands
    /// it over (a path relative to Documents, or absolute; a file in
    /// Documents/Inbox is moved, as iOS's copies are); -VANOpenURLInstall
    /// YES answers Install at once. A .p12 or .pfx goes to Settings > Native
    /// code's import (its password asked for; iOS's copy deleted as read)
    private func openLaunchFile() {
        guard let url = model.launchOptions.openURL else { return }
        // a certificate with its key: Native code's import, as onOpenURL
        if NativeCodeModel.isCertificateFile(url) {
            tab = .settings
            if !model.native.receive(url) {
                model.alert = String(localized: "The certificate file cannot be read.",
                                     comment: "Native code: a .p12 opened in the app")
            }
            return
        }
        inbox.receive(url, install: model.launchOptions.openURLInstall)
    }

    private func autoStart() {
        // -VANAutoStart YES (Debug): the Device tab's image boots at launch
        if model.launchOptions.autoStart, let image = model.vmImage {
            tab = .device
            model.startGuest(image, session: guest, resetData: model.launchOptions.resetData,
                             growStorageMiB: model.launchOptions.storageMiB)
            showGuest = true
        }
    }
}

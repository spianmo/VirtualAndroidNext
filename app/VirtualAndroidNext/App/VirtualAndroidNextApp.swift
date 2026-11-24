// SPDX-License-Identifier: GPL-2.0-or-later
import SwiftUI
import UIKit

/// The orientations the app's window takes: all, but portrait only while
/// the guest screen shows (GuestOrientation)
@MainActor
final class AppDelegate: NSObject, UIApplicationDelegate {
    static var orientations: UIInterfaceOrientationMask = .all

    func application(_ application: UIApplication,
                     supportedInterfaceOrientationsFor window: UIWindow?) -> UIInterfaceOrientationMask {
        Self.orientations
    }
}

@main
struct VirtualAndroidNextApp: App {
    @UIApplicationDelegateAdaptor(AppDelegate.self) private var delegate
    @StateObject private var model = AppModel.live()
    @StateObject private var guest = GuestSession()

    init() {
#if os(iOS) && DEBUG
        EmbeddedRuntimeCheck.runIfAsked()
#endif
    }

    var body: some Scene {
        WindowGroup {
            RootView()
                .environmentObject(model)
                .environmentObject(model.downloads)
                .environmentObject(guest)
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
    @EnvironmentObject private var model: AppModel
    @EnvironmentObject private var guest: GuestSession
    @Environment(\.scenePhase) private var scenePhase
    @State private var tab: AppTab = .library
    @State private var showGuest = false

    var body: some View {
        TabView(selection: $tab) {
            LibraryView()
                .tabItem { Label("Images", systemImage: "square.stack.3d.up") }
                .tag(AppTab.library)
            InstalledView(openDevice: { tab = .device })
                .tabItem { Label("Installed", systemImage: "internaldrive") }
                .tag(AppTab.installed)
            DeviceView(openGuest: { showGuest = true })
                .tabItem { Label("Device", systemImage: "iphone") }
                .tag(AppTab.device)
            SettingsView()
                .tabItem { Label("Settings", systemImage: "gearshape") }
                .tag(AppTab.settings)
        }
        .task {
            await model.start()
            // -VANAutoStart YES (Debug): the Device tab's image boots at launch
            if model.launchOptions.autoStart, let image = model.vmImage {
                tab = .device
                model.startGuest(image, session: guest, resetData: model.launchOptions.resetData)
                showGuest = true
            }
        }
        .onChange(of: scenePhase) { _, phase in
            // no frames presented in the background (iOS refuses a
            // background app's GPU work); in the session log: the guest's
            // time there
            guest.setForeground(phase != .background)
            if guest.isActive { guest.log("app \(phase)") }
        }
        .fullScreenCover(isPresented: $showGuest) {
            GuestScreen().environmentObject(guest)
        }
        .alert("VirtualAndroidNext", isPresented: Binding(get: { model.alert != nil },
                                                           set: { if !$0 { model.alert = nil } })) {
            Button("OK", role: .cancel) { model.alert = nil }
        } message: {
            Text(model.alert ?? "")
        }
    }
}

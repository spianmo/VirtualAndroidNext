// SPDX-License-Identifier: GPL-2.0-or-later
import SwiftUI

@main
struct VirtualAndroidNextApp: App {
    @StateObject private var model = AppModel.live()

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
    @State private var tab: AppTab = .library

    var body: some View {
        TabView(selection: $tab) {
            LibraryView()
                .tabItem { Label("Images", systemImage: "square.stack.3d.up") }
                .tag(AppTab.library)
            InstalledView(openDevice: { tab = .device })
                .tabItem { Label("Installed", systemImage: "internaldrive") }
                .tag(AppTab.installed)
            DeviceView()
                .tabItem { Label("Device", systemImage: "iphone") }
                .tag(AppTab.device)
            SettingsView()
                .tabItem { Label("Settings", systemImage: "gearshape") }
                .tag(AppTab.settings)
        }
        .task { await model.start() }
        .alert("VirtualAndroidNext", isPresented: Binding(get: { model.alert != nil },
                                                           set: { if !$0 { model.alert = nil } })) {
            Button("OK", role: .cancel) { model.alert = nil }
        } message: {
            Text(model.alert ?? "")
        }
    }
}

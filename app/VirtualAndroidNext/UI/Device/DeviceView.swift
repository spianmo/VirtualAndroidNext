// SPDX-License-Identifier: GPL-2.0-or-later
//
// The Device tab, the app's home: the virtual device of the installed
// image it boots, as cards (VirtualMachineCard; DeviceFeaturesCard, what
// of this iPhone Android uses; VideoCard where the guest's video decoders
// may use this iPhone's hardware; WebViewsCard where the guest's WebView
// reads its command-line file; BackupCard; EraseCard), the About sheet
// behind the info button, and the floating Start button (StartBar). A
// build without the guest's frameworks says so and cannot start; without
// an installed image the page points to the Images tab.
import SwiftUI

/// The sheets of the Device tab
enum DeviceSheet: String, Identifiable {
    case system, resolution, storage, about, snapshots

    var id: String { rawValue }
}

/// The boot plan details of an installed image (BootPlanView)
struct BootPlanRoute: Hashable {
    var image: InstalledImage.ID
}

struct DeviceView: View {
    @EnvironmentObject private var model: AppModel
    @EnvironmentObject private var guest: GuestSession
    /// Shows the running guest (GuestScreen)
    var openGuest: () -> Void = {}
    /// Shows the Images tab
    var openImages: () -> Void = {}
    @State private var sheet: DeviceSheet?

    /// The About button's symbol: iOS 26's toolbar draws a glass circle
    /// around it; before, the symbol has its own
    private static var aboutSymbol: String {
        if #available(iOS 26.0, *) { return "info" }
        return "info.circle"
    }

    var body: some View {
        NavigationStack {
            ScrollView {
                VStack(spacing: Theme.sectionSpacing) {
                    if GuestConfiguration.bundledRuntime() == nil {
                        EngineUnavailableCard()
                    }
                    if let image = model.vmImage {
                        VirtualMachineCard(image: image, open: { sheet = $0 })
                        DeviceFeaturesCard(image: image)
                        if model.offersHostVideoDecoding(image) {
                            VideoCard(image: image)
                        }
                        if model.offersVulkan(image) {
                            GraphicsCard(image: image)
                        }
                        if model.offersWebViewsSwitch(image) {
                            WebViewsCard(image: image)
                        }
                        BackupCard(image: image)
                        EraseCard(image: image)
                    } else {
                        NoImageCard(openImages: openImages)
                    }
                }
                .padding(.horizontal, 16)
                .padding(.top, 4)
                .padding(.bottom, 24)
                .frame(maxWidth: 720)
                .frame(maxWidth: .infinity)
            }
            .background(Theme.background)
            .navigationTitle(Text(verbatim: AboutInfo.appName))
            .navigationBarTitleDisplayMode(.large)
            .toolbar {
                ToolbarItem(placement: .topBarTrailing) {
                    Button {
                        sheet = .about
                    } label: {
                        Label("About", systemImage: Self.aboutSymbol)
                    }
                    .accessibilityIdentifier("device.about")
                }
            }
            .floatingBar {
                StartBar(image: model.vmImage, openGuest: openGuest)
            }
            // a start that grows the device's storage: measured until the
            // grow applied (AppModel.watchStorageGrow); a stop measured once
            .task(id: guest.phase) {
                guard let image = model.vmImage else { return }
                switch guest.phase {
                case .running: await model.watchStorageGrow(image)
                case .stopped, .failed: model.refreshStorage()
                default: break
                }
            }
            .navigationDestination(for: BootPlanRoute.self) { route in
                if let image = model.installed.first(where: { $0.id == route.image }) {
                    BootPlanView(image: image)
                }
            }
            .sheet(item: $sheet) { which in
                switch which {
                case .system:
                    if let image = model.vmImage { SystemSheet(image: image) }
                case .resolution:
                    ResolutionSheet()
                case .storage:
                    if let image = model.vmImage { StorageSheet(image: image) }
                case .about:
                    AboutSheet(image: model.vmImage)
                case .snapshots:
                    if let image = model.vmImage { SnapshotsSheet(image: image) }
                }
            }
        }
    }
}

/// A build without the guest's frameworks
struct EngineUnavailableCard: View {
    var body: some View {
        Card {
            ValueRow(systemImage: "cpu", title: "This build cannot run Android",
                     value: Text("It does not contain the kernel, the A64 engine and the renderer that run Android."),
                     tile: .warning)
#if DEBUG
            // a developer's build: how to add them
            Text(verbatim: "app/scripts/build-core.sh --runtime")  // i18n-verbatim: a command
                .font(.footnote.monospaced())
                .foregroundStyle(.secondary)
                .frame(maxWidth: .infinity, alignment: .leading)
                .padding(.horizontal, Theme.rowPadding)
                .padding(.bottom, 10)
#endif
        }
        .accessibilityElement(children: .combine)
        .accessibilityIdentifier("device.engineUnavailable")
    }
}

/// No installed image: the way to the Images tab
struct NoImageCard: View {
    let openImages: () -> Void

    var body: some View {
        EmptyStateCard(systemImage: "square.stack.3d.up.slash", title: "No image installed",
                       message: "Download an Android image on the Images tab; the device boots it.",
                       actionTitle: "Open Images", actionIdentifier: "device.openImages", action: openImages)
            .accessibilityElement(children: .contain)
            .accessibilityIdentifier("device.noImage")
    }
}

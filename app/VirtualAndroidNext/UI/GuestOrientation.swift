// SPDX-License-Identifier: GPL-2.0-or-later
//
// The guest screen stays in portrait, like a real phone's screen: the
// guest's framebuffer never turns with the device (Android turns its own
// content from the device's gravity), so iOS must not rotate the screen
// that shows it. While the guest screen is up the app supports portrait
// only (GuestOrientation.lockPortrait, the app delegate's
// supportedInterfaceOrientations through GuestAppDelegate); the device's
// orientation still turns the chrome: the control panel's icons and its
// menu get the angle that shows them upright (GuestDeviceOrientation).
// The settings sheet lifts the lock while it is up, so it is presented
// upright for the way the device is held; the guest screen under it then
// turns with the interface, and is in portrait again once it closed.
import SwiftUI
import UIKit

@MainActor
enum GuestOrientation {
    /// The guest screen holds the interface in portrait
    private(set) static var portraitLocked = false

    /// The interface orientations the app supports now
    static func supported(idiom: UIUserInterfaceIdiom) -> UIInterfaceOrientationMask {
        if portraitLocked { return .portrait }
        return idiom == .pad ? .all : .allButUpsideDown
    }

    /// Portrait only (on), or every orientation of the app again (off);
    /// the windows' controllers are asked again, and a locked scene turns
    /// to portrait. (An iPad with multitasking ignores the lock: its guest
    /// screen lays the display out in whatever shape it gets.)
    static func lockPortrait(_ on: Bool) {
        guard on != portraitLocked else { return }
        portraitLocked = on
        for scene in UIApplication.shared.connectedScenes.compactMap({ $0 as? UIWindowScene }) {
            for window in scene.windows {
                var controller = window.rootViewController
                while let c = controller {
                    c.setNeedsUpdateOfSupportedInterfaceOrientations()
                    controller = c.presentedViewController
                }
            }
            if on { scene.requestGeometryUpdate(.iOS(interfaceOrientations: .portrait)) { _ in } }
        }
    }
}

/// The application delegate's orientation hook (VirtualAndroidNextApp's
/// UIApplicationDelegateAdaptor)
final class GuestAppDelegate: NSObject, UIApplicationDelegate {
    func application(_ application: UIApplication,
                     supportedInterfaceOrientationsFor window: UIWindow?) -> UIInterfaceOrientationMask {
        GuestOrientation.supported(idiom: UIDevice.current.userInterfaceIdiom)
    }
}

extension View {
    /// Locks the interface in portrait while this view is up and `unlocked`
    /// is false, and keeps `iconAngle` at the angle that shows icons
    /// upright for the device's orientation
    func guestPortraitLock(iconAngle: Binding<Double>, unlocked: Bool = false) -> some View {
        modifier(GuestPortraitLock(iconAngle: iconAngle, unlocked: unlocked))
    }
}

private struct GuestPortraitLock: ViewModifier {
    @Binding var iconAngle: Double
    var unlocked: Bool

    func body(content: Content) -> some View {
        content
            .onAppear {
                UIDevice.current.beginGeneratingDeviceOrientationNotifications()
                turned()
                GuestOrientation.lockPortrait(!unlocked)
            }
            .onDisappear {
                GuestOrientation.lockPortrait(false)
                UIDevice.current.endGeneratingDeviceOrientationNotifications()
            }
            .onChange(of: unlocked) { _, unlocked in GuestOrientation.lockPortrait(!unlocked) }
            .onReceive(NotificationCenter.default.publisher(for: UIDevice.orientationDidChangeNotification)) { _ in
                turned()
            }
    }

    private func turned() {
        let angle = GuestDeviceOrientation.iconAngle(UIDevice.current.orientation.rawValue, previous: iconAngle)
        if angle != iconAngle {
            withAnimation(.spring(duration: 0.35)) { iconAngle = angle }
        }
    }
}

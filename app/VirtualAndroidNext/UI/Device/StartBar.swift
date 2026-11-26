// SPDX-License-Identifier: GPL-2.0-or-later
//
// The Device tab's floating bar: Start (prepares the instance with the
// current settings, the device's data kept, and boots it in this process);
// while Android runs, Show Android and Stop (a power cut); after a failure
// Start and Show Android (the reason and the log bundle). Start is disabled
// when there is nothing it could boot, with its reason above it unless a
// card of the page already gives it (no image, no guest in the build).
import SwiftUI

struct StartBar: View {
    @EnvironmentObject private var model: AppModel
    @EnvironmentObject private var guest: GuestSession
    let image: InstalledImage?
    let openGuest: () -> Void

    /// Why Start is disabled; nil when it is not
    private var disabledReason: LocalizedStringKey? {
        if GuestConfiguration.bundledRuntime() == nil { return LocalizedStringKey("This build cannot run Android.") }
        guard let image else { return LocalizedStringKey("Download an image on the Images tab first.") }
        if image.tier == 0 { return LocalizedStringKey("This image is not supported yet.") }
        if model.profiles == nil { return LocalizedStringKey("The app's profiles are missing.") }
        if model.bootPlanImage == image.id, case .preparing = model.bootPlan {
            return LocalizedStringKey("Preparing the boot inputs…")
        }
        if model.snapshots.isBusy(image) { return LocalizedStringKey("A snapshot of the device is being handled…") }
        return nil
    }

    /// The reason shown above Start: the page's cards say why there is no
    /// image or no guest in this build
    private var shownReason: LocalizedStringKey? {
        guard GuestConfiguration.bundledRuntime() != nil, image != nil else { return nil }
        return disabledReason
    }

    var body: some View {
        VStack(spacing: 8) {
            if !guest.isActive, let reason = shownReason {
                Text(reason)
                    .font(.footnote)
                    .foregroundStyle(.secondary)
                    .multilineTextAlignment(.center)
                    .accessibilityIdentifier("device.startReason")
            }
            HStack(spacing: 10) {
                if guest.isActive {
                    PrimaryCapsuleButton("Show Android", systemImage: "rectangle.portrait.on.rectangle.portrait.fill") {
                        openGuest()
                    }
                    .accessibilityIdentifier("device.show")
                    RoundIconButton(systemImage: "stop.fill", label: "Stop", role: .destructive) {
                        guest.stop()
                    }
                    .disabled(guest.phase == .stopping)
                    .accessibilityIdentifier("device.stop")
                } else {
                    PrimaryCapsuleButton("Start", systemImage: "play.fill") {
                        if let image {
                            model.startGuest(image, session: guest)
                            openGuest()
                        }
                    }
                    .disabled(disabledReason != nil)
                    .accessibilityIdentifier("device.start")
                    if guest.phase == .failed {
                        RoundIconButton(systemImage: "rectangle.portrait.on.rectangle.portrait", label: "Show Android") {
                            openGuest()
                        }
                        .accessibilityIdentifier("device.show")
                    }
                }
            }
        }
    }
}

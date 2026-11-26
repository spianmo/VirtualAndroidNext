// SPDX-License-Identifier: GPL-2.0-or-later
//
// The guest's calls in the UI (README.md, Host bridges: calls): the
// outgoing calls' choice (GuestOutgoingCallsPicker: Simulated or Call with
// the iPhone, the instance's, applied at once: AppModel.setOutgoingCalls)
// in the Device features card's Calls row (DeviceCallsRow) and the guest
// settings sheet's Calls section (GuestCallsSection, which also simulates
// an incoming call from a number typed there, empty for an unknown
// caller); and the in-call state line of a call handed to the iPhone
// (GuestCallStatusText): over the guest screen (guestCallBanner), in the
// sheet's section and in the card's row. The line says that hanging up in
// Android does not end the iPhone's call.
import SwiftUI
import UIKit

/// The outgoing calls' choice as a segmented control: Simulated, then Call
/// with the iPhone (GuestOutgoingCalls.allCases' order)
struct GuestOutgoingCallsPicker: View {
    @Binding var selection: GuestOutgoingCalls

    var body: some View {
        Picker(selection: $selection) {
            ForEach(GuestOutgoingCalls.allCases) { choice in
                Text(choice.title).tag(choice)
            }
        } label: {
            Text("Outgoing calls")
        }
        .pickerStyle(.segmented)
    }
}

/// The in-call state line of a call handed to the iPhone
enum GuestCallStatusText {
    /// Where the hand-off is (the number as Android dialled it)
    static func state(_ s: GuestCallStatus) -> String {
        switch (s.phase, s.emergency) {
        case (.confirming, false):
            return String(localized: "Calling \(s.number) with the iPhone: confirm in iOS's prompt",
                          comment: "In-call state line; the number Android dialled")
        case (.confirming, true):
            return String(localized: "Emergency call \(s.number) with the iPhone: confirm in iOS's prompt",
                          comment: "In-call state line; the emergency number Android dialled")
        case (.calling, _):
            return String(localized: "Calling \(s.number) with the iPhone",
                          comment: "In-call state line; the number Android dialled")
        case (.connected, _):
            return String(localized: "In a call with \(s.number) on the iPhone",
                          comment: "In-call state line; the number Android dialled")
        case (.androidEnded, _):
            return String(localized: "Android ended the call; the iPhone's call goes on: end it in the Phone app",
                          comment: "In-call state line")
        }
    }

    /// What Android's hang-up does not do
    static var note: String {
        String(localized: "Hanging up in Android does not end the iPhone's call.", comment: "In-call state line")
    }
}

extension View {
    /// The in-call state line at the top of the guest screen while a call
    /// is handed to the iPhone
    func guestCallBanner(_ status: GuestCallStatus?) -> some View {
        overlay(alignment: .top) { GuestCallBanner(status: status) }
    }
}

private struct GuestCallBanner: View {
    let status: GuestCallStatus?

    var body: some View {
        ZStack {
            if let status {
                Label {
                    VStack(alignment: .leading, spacing: 2) {
                        Text(verbatim: GuestCallStatusText.state(status))
                            .font(.footnote.weight(.semibold))
                        if status.phase != .androidEnded {
                            Text(verbatim: GuestCallStatusText.note)
                                .font(.caption)
                                .foregroundStyle(.secondary)
                        }
                    }
                    .lineLimit(3)
                } icon: {
                    Image(systemName: status.emergency ? "sos" : "phone.fill").foregroundStyle(.green)
                }
                .padding(.horizontal, 14)
                .padding(.vertical, 9)
                .background(.regularMaterial, in: RoundedRectangle(cornerRadius: 18, style: .continuous))
                .padding(.top, 8)
                .padding(.horizontal, 24)
                .transition(.move(edge: .top).combined(with: .opacity))
                .accessibilityElement(children: .combine)
                .accessibilityIdentifier("guest.call.state")
            }
        }
        .animation(.easeOut(duration: 0.25), value: status)
        .allowsHitTesting(false)
    }
}

/// The in-call state line in a row (as StatusLine draws one): the state,
/// then what Android's hang-up does not do
private struct GuestCallStateLine: View {
    let status: GuestCallStatus

    var body: some View {
        Label {
            VStack(alignment: .leading, spacing: 2) {
                Text(verbatim: GuestCallStatusText.state(status))
                if status.phase != .androidEnded {
                    Text(verbatim: GuestCallStatusText.note)
                }
            }
            .foregroundStyle(.secondary)
        } icon: {
            Image(systemName: status.emergency ? "sos" : "phone.fill").foregroundStyle(.green)
        }
        .font(.footnote)
        .accessibilityElement(children: .combine)
    }
}

/// The guest settings sheet's Calls section: the outgoing calls' choice,
/// a simulated incoming call, and the hand-off's state line
struct GuestCallsSection: View {
    @EnvironmentObject private var session: GuestSession
    @EnvironmentObject private var model: AppModel
    @State private var number = ""
    @State private var result: String?

    var body: some View {
        Section {
            GuestOutgoingCallsPicker(selection: Binding(
                get: { session.outgoingCalls },
                set: { choice in
                    if let instance = session.configuration?.image {
                        model.setOutgoingCalls(choice, for: instance, session: session)
                    } else {
                        session.setOutgoingCalls(choice)
                    }
                }))
                .accessibilityIdentifier("guest.settings.calls.outgoing")
            if let status = session.callStatus {
                GuestCallStateLine(status: status)
                    .accessibilityIdentifier("guest.settings.calls.state")
            }
            TextField("Caller's number (empty: unknown)", text: $number)
            .keyboardType(.phonePad)
            .textContentType(.telephoneNumber)
            .accessibilityIdentifier("guest.settings.calls.number")
            Button {
                result = session.simulateIncomingCall(number)
                    ? String(localized: "Android's phone rings.")
                    : String(localized: """
                        Android cannot take the call now: it needs to run with Virtual SIM on and its network \
                        shown, with no other call ringing or being set up, the number up to 20 digits.
                        """)
            } label: {
                Label("Simulate incoming call", systemImage: "phone.arrow.down.left")
            }
            .disabled(session.phase != .running)
            .accessibilityIdentifier("guest.settings.calls.incoming")
            if let result {
                Text(verbatim: result)
                    .font(.footnote)
                    .foregroundStyle(.secondary)
                    .accessibilityIdentifier("guest.settings.calls.result")
            }
        } header: {
            Text("Calls")
        } footer: {
            Text("""
                Simulated calls ring and connect on the virtual SIM's network; the other side is silent. With \
                the iPhone, iOS asks before it calls, the call's sound stays on the iPhone, and hanging up in \
                Android does not end it. Emergency numbers always go to the iPhone.
                """, comment: "The guest settings sheet's Calls section's footer")
        }
    }
}

/// The Device features card's Calls row: tile, title, the outgoing calls'
/// choice (the device's DeviceSettings.outgoingCalls), the hand-off's
/// state line while one runs, and the footnote
struct DeviceCallsRow: View {
    @EnvironmentObject private var guest: GuestSession
    let host: String
    /// Why the device's Android has no calls (DeviceFeatures.unavailableReason)
    var unavailable: LocalizedStringResource?
    @Binding var selection: GuestOutgoingCalls

    var body: some View {
        HStack(alignment: .firstTextBaseline, spacing: Theme.tileSpacing) {
            IconTile(systemImage: "phone.fill")
                .alignmentGuide(.firstTextBaseline) { $0[VerticalAlignment.center] + 6 }
            VStack(alignment: .leading, spacing: 8) {
                Text("Calls").font(.body)
                GuestOutgoingCallsPicker(selection: $selection)
                    .accessibilityIdentifier("device.calls")
                if let unavailable {
                    StatusLine(Text(unavailable), systemImage: "info.circle", tint: .secondary)
                        .accessibilityIdentifier("device.calls.unavailable")
                }
                if let status = guest.callStatus {
                    GuestCallStateLine(status: status)
                        .accessibilityIdentifier("device.calls.state")
                }
                Footnote(Text("""
                    Android's calls on the virtual SIM: simulated ones ring and connect, the other side silent; \
                    with the \(host), iOS asks, then this \(host) calls the number, and hanging up in Android does \
                    not end that call. Emergency numbers always go to this \(host). A change applies at once, \
                    while Android runs too.
                    """, comment: "Device features: the Calls row; the host device's model"))
            }
        }
        .padding(.horizontal, Theme.rowPadding)
        .padding(.vertical, 10)
        .frame(minHeight: Theme.rowMinHeight)
    }
}

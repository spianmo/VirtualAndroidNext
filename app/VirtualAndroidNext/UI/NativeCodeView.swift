// SPDX-License-Identifier: GPL-2.0-or-later
//
// Settings > Native code (README.md, Native code): the switch and the
// storage limit, what the running Android's native code does (its status,
// Generate now), Forget, and the signing certificate: imported from a .p12
// file (Files here, or opened in this app from another one) with its
// password, checked against this app's provisioning profile, removed. The
// password is never kept; the key stays in this device's keychain.
import SwiftUI
import UniformTypeIdentifiers

/// Settings' row: the switch's state and the certificate's warning
struct NativeCodeRow: View {
    @EnvironmentObject private var model: AppModel

    var body: some View {
        let on = model.settings.nativeCode.enabled
        let check = model.native.check
        let soon = check?.issues.contains { if case .expiresSoon = $0 { true } else { false } } ?? false
        let warn = on && (!(check?.usable ?? false) || soon)
        VStack(alignment: .leading, spacing: 2) {
            TileLabel("Native code", systemImage: "cpu", style: warn ? .warning : .accent)
            Group {
                if !on {
                    Text("Off")
                } else if model.native.certificate == nil {
                    Text("On, no certificate")
                } else if !(check?.usable ?? false) {
                    Text("On, the certificate needs attention")
                } else if soon, let until = check?.usableUntil {
                    Text("On, the certificate signs until \(NativeIdentityCheck.day(until))")
                } else {
                    Text("On")
                }
            }
            .font(.caption)
            .foregroundStyle(warn ? Theme.warning : Color.secondary)
        }
    }
}

struct NativeCodeView: View {
    @EnvironmentObject private var model: AppModel
    @EnvironmentObject private var guest: GuestSession
    @State private var picking = false
    @State private var picked: NativeCertificateFile?
    @State private var confirmRemove = false
    @State private var confirmForget = false
    @State private var notice: String?
    @State private var onDisk: UInt64 = 0

    private var choice: Binding<GuestNativeCodeChoice> {
        Binding(get: { model.settings.nativeCode },
                set: { model.setNativeCode($0, session: guest) })
    }

    var body: some View {
        Form {
            Section {
                Toggle(isOn: choice.enabled) {
                    TileLabel("Native code", systemImage: "cpu")
                }
                .accessibilityIdentifier("native.enabled")
                Picker(selection: choice.budgetMiB) {
                    ForEach(GuestNativeCodeChoice.budgetChoices, id: \.self) { mib in
                        Text(verbatim: ByteFormat.mib(mib)).tag(mib)
                    }
                } label: {
                    TileLabel("Storage limit", systemImage: "internaldrive.fill", style: .neutral)
                }
                .accessibilityIdentifier("native.budget")
                if model.arguments.nativeCode != nil {
                    Text("Set for this run by the -VANNativeCode launch argument.")
                        .font(.footnote)
                        .foregroundStyle(.secondary)
                }
            } footer: {
                Text("""
                    While Android runs, the app finds the code it runs most, makes native iPhone code for it in \
                    the background when Android is idle, signs it with your development certificate and uses it \
                    at once and at every start. Android itself is never changed: code without native code runs \
                    as before. The storage limit is per Android image; the least recently used code goes first.
                    """)
            }

            statusSection
            certificateSection
        }
        .navigationTitle("Native code")
        .onAppear {
            model.native.refresh()
            guest.refreshNativeStatus()
            onDisk = model.native.bytesOnDisk()
        }
        .fileImporter(isPresented: $picking, allowedContentTypes: [.pkcs12]) { result in
            guard case .success(let url) = result else { return }
            let scoped = url.startAccessingSecurityScopedResource()
            defer { if scoped { url.stopAccessingSecurityScopedResource() } }
            guard let data = try? Data(contentsOf: url), !data.isEmpty else {
                notice = String(localized: "The file cannot be read.", comment: "Native code: certificate import")
                return
            }
            let file = NativeCertificateFile(name: url.lastPathComponent, data: data)
            // after the picker's own dismissal
            Task { @MainActor in
                try? await Task.sleep(nanoseconds: 400_000_000)
                picked = file
            }
        }
        .sheet(item: $picked) { file in
            NativeCertificateImportSheet(file: file).environmentObject(model)
        }
        .confirmationDialog(Text("Remove the certificate?"), isPresented: $confirmRemove, titleVisibility: .visible) {
            Button("Remove", role: .destructive) {
                notice = model.native.removeIdentity()
                    ? String(localized: "The certificate and its key were removed from this device.",
                             comment: "Native code: certificate removed")
                    : String(localized: "The certificate could not be removed completely.",
                             comment: "Native code: certificate removal failed")
            }
            Button("Cancel", role: .cancel) {}
        } message: {
            Text("Native code already made keeps working until the certificate expires; new code needs a certificate.")
        }
        .confirmationDialog(Text("Forget all native code?"), isPresented: $confirmForget, titleVisibility: .visible) {
            Button("Forget", role: .destructive) {
                model.native.forget(session: guest)
                onDisk = model.native.bytesOnDisk()
            }
            Button("Cancel", role: .cancel) {}
        } message: {
            Text("Every device's native code is deleted; Android runs without it until new code is made.")
        }
        .alert(Text("Native code"), isPresented: Binding(get: { notice != nil }, set: { if !$0 { notice = nil } })) {
            Button("OK", role: .cancel) { notice = nil }
        } message: {
            Text(verbatim: notice ?? "")
        }
    }

    // ---- the running Android's native code ----

    @ViewBuilder private var statusSection: some View {
        Section {
            if let s = guest.nativeStatus {
                LabeledContent("Now") { Text(verbatim: s.summary()) }
                    .accessibilityIdentifier("native.status")
                if let problem = s.problem.text() {
                    VStack(alignment: .leading, spacing: 4) {
                        Text(verbatim: problem).foregroundStyle(Theme.warning)
                        if !s.error.isEmpty {
                            // the runtime's own words (English)
                            Text(verbatim: s.error).font(.caption.monospaced()).foregroundStyle(.secondary)
                                .textSelection(.enabled)
                        }
                    }
                    .accessibilityIdentifier("native.problem")
                }
                LabeledContent("Packs") {
                    Text(verbatim: "\(s.packsLoaded.formatted()) / \(s.packs.formatted()) · \(ByteFormat.string(s.bytes))")
                }
                LabeledContent("Pages with native code") { Text(verbatim: s.units.formatted()) }
                    .accessibilityIdentifier("native.units")
                if let c = s.coverage {
                    LabeledContent("Time in native code") {
                        Text(verbatim: c.formatted(.percent.precision(.fractionLength(0...1))))
                    }
                }
                LabeledContent("Entries") { Text(verbatim: s.regionEntries.formatted()) }
                    .accessibilityIdentifier("native.entries")
                if s.hotPages > 0 {
                    LabeledContent("Hot pages waiting") { Text(verbatim: s.hotPages.formatted()) }
                }
                if let last = s.lastGeneration {
                    LabeledContent("Last made") { Text(last, format: .dateTime) }
                }
                Button("Generate now") {
                    if let why = guest.generateNativeCode() {
                        notice = String(localized: "Native code cannot be made now: \(why)",
                                        comment: "Native code: Generate now refused; the runtime's reason")
                    }
                }
                .disabled(!s.enabled || guest.phase != .running)
                .accessibilityIdentifier("native.generate")
            } else {
                Text("Android is not running.").foregroundStyle(.secondary)
                LabeledContent("On this device") { Text(verbatim: ByteFormat.string(onDisk)) }
            }
            Button("Forget all native code", role: .destructive) { confirmForget = true }
                .accessibilityIdentifier("native.forget")
        } header: {
            Text("Status")
        } footer: {
            Text("Generate now makes native code from what Android ran so far, instead of waiting until it is idle.")
        }
    }

    // ---- the certificate ----

    @ViewBuilder private var certificateSection: some View {
        Section {
            if let c = model.native.certificate, let check = model.native.check {
                if let name = c.commonName {
                    LabeledContent("Certificate") { Text(verbatim: name).multilineTextAlignment(.trailing) }
                }
                LabeledContent("Signs until") { Text(check.usableUntil, format: .dateTime) }
                    .accessibilityIdentifier("native.until")
                if model.native.profile != nil {
                    LabeledContent("In this app's profile") {
                        check.issues.contains(.notInProfile) ? Text("No") : Text("Yes")
                    }
                }
                ForEach(Array(check.issues.enumerated()), id: \.offset) { _, issue in
                    Label {
                        Text(verbatim: issue.message())
                    } icon: {
                        Image(systemName: issue.blocking ? "xmark.octagon.fill" : "exclamationmark.triangle.fill")
                    }
                    .font(.footnote)
                    .foregroundStyle(issue.blocking ? Theme.danger : Theme.warning)
                }
                Button("Import another certificate…") { picking = true }
                    .disabled(model.native.importing)
                Button("Remove the certificate", role: .destructive) { confirmRemove = true }
                    .accessibilityIdentifier("native.remove")
            } else if model.native.keychainUnreadable {
                Label {
                    Text("The keychain cannot be read until this device is unlocked. Unlock it, then open this screen again.")
                } icon: {
                    Image(systemName: "lock.fill")
                }
                .font(.footnote)
                .foregroundStyle(Theme.warning)
                .accessibilityIdentifier("native.keychainLocked")
            } else {
                Text("No certificate").foregroundStyle(.secondary)
                    .accessibilityIdentifier("native.noCertificate")
                Button("Import a certificate (.p12)…") { picking = true }
                    .disabled(model.native.importing)
                    .accessibilityIdentifier("native.import")
            }
        } header: {
            Text("Signing certificate")
        } footer: {
            Text("""
                iOS runs native code only when it is signed with a development certificate of this app's \
                provisioning profile. On a Mac: Keychain Access, My Certificates, the "Apple Development" \
                certificate this app is signed with (with its private key), File > Export Items as a .p12 \
                file with a password. SideStore or AltStore: export the certificate in its settings. Then open \
                the file in this app from Files or the share sheet, or tap Import. The password is not kept; \
                the key stays in this device's keychain and never leaves it.
                """)
        }
    }
}

/// The password of a .p12 file, the import and its outcome
struct NativeCertificateImportSheet: View {
    let file: NativeCertificateFile
    @EnvironmentObject private var model: AppModel
    @Environment(\.dismiss) private var dismiss
    @State private var password = ""
    @State private var failure: String?
    @State private var done: NativeIdentityCheck?

    var body: some View {
        NavigationStack {
            Form {
                Section {
                    LabeledContent("File") { Text(verbatim: file.name).multilineTextAlignment(.trailing) }
                    if done == nil {
                        SecureField("Password", text: $password)
                            .textContentType(.password)
                            .submitLabel(.go)
                            .onSubmit(importNow)
                            .accessibilityIdentifier("native.password")
                    }
                } footer: {
                    Text("The password the certificate was exported with. It is used once and not kept.")
                }
                if file.copyLeft {
                    Section {
                        Label("A copy of this file could not be deleted from this app's storage. Import certificates from Files or the share sheet only.",
                              systemImage: "exclamationmark.triangle.fill")
                            .font(.footnote)
                            .foregroundStyle(Theme.warning)
                            .accessibilityIdentifier("native.copyLeft")
                    }
                }
                if let failure {
                    Section {
                        Text(verbatim: failure).foregroundStyle(Theme.danger)
                            .accessibilityIdentifier("native.importError")
                    }
                }
                if let done {
                    Section {
                        Group {
                            if done.usable {
                                Label("Imported: native code will be signed with it.", systemImage: "checkmark.seal.fill")
                            } else {
                                Label("Imported, but iOS would refuse native code signed with it.",
                                      systemImage: "exclamationmark.triangle.fill")
                                    .foregroundStyle(Theme.warning)
                            }
                        }
                        .accessibilityIdentifier("native.imported")
                        ForEach(Array(done.issues.enumerated()), id: \.offset) { _, issue in
                            Text(verbatim: issue.message()).font(.footnote)
                                .foregroundStyle(issue.blocking ? Theme.danger : Theme.warning)
                        }
                    }
                }
            }
            .navigationTitle("Import a certificate")
            .navigationBarTitleDisplayMode(.inline)
            .toolbar {
                if done == nil {
                    ToolbarItem(placement: .cancellationAction) {
                        Button("Cancel") { dismiss() }
                    }
                    ToolbarItem(placement: .confirmationAction) {
                        if model.native.importing {
                            ProgressView()
                        } else {
                            Button("Import", action: importNow).disabled(password.isEmpty)
                        }
                    }
                } else {
                    ToolbarItem(placement: .confirmationAction) {
                        Button("Done") { dismiss() }
                    }
                }
            }
        }
        .interactiveDismissDisabled(model.native.importing)
    }

    private func importNow() {
        guard !password.isEmpty, !model.native.importing else { return }
        let pass = password
        Task { @MainActor in
            if let e = await model.native.importIdentity(file.data, password: pass) {
                failure = e.message()
            } else {
                failure = nil
                password = ""
                done = model.native.check
            }
        }
    }
}

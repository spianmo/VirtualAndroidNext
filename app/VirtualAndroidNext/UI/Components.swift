// SPDX-License-Identifier: GPL-2.0-or-later
//
// Small views shared by the screens: badges, the download controls of an
// image and the licence sheet.
import SwiftUI

struct Badge: View {
    let text: String
    var color: Color = .secondary

    var body: some View {
        Text(text)
            .font(.caption2.weight(.semibold))
            .padding(.horizontal, 6)
            .padding(.vertical, 2)
            .background(color.opacity(0.15), in: Capsule())
            .foregroundStyle(color)
    }
}

struct SupportBadge: View {
    let tier: Int

    var body: some View {
        if tier > 0 {
            Badge(text: "Tier \(tier)", color: tier == 1 ? .green : (tier == 2 ? .teal : .blue))
        } else {
            Badge(text: "Unsupported", color: .orange)
        }
    }
}

/// Download, progress, pause/resume, retry and cancel for one catalog image.
struct DownloadControls: View {
    @EnvironmentObject private var model: AppModel
    @EnvironmentObject private var downloads: DownloadManager
    let image: CatalogImage
    /// Shows the licence sheet; the download starts once it is accepted.
    let requestDownload: () -> Void
    var idPrefix = "image"

    var body: some View {
        if model.installedImage(for: image) != nil {
            Label("Installed", systemImage: "checkmark.circle.fill")
                .foregroundStyle(.green)
                .accessibilityIdentifier("\(idPrefix).installed")
        } else if let job = downloads.jobs[image.id] {
            JobProgressView(job: job)
        } else if !image.supported {
            Label("Not supported yet: \(image.supportReason)", systemImage: "exclamationmark.triangle")
                .font(.footnote)
                .foregroundStyle(.orange)
        } else {
            Button {
                requestDownload()
            } label: {
                Label("Download \(ByteFormat.string(image.size))", systemImage: "arrow.down.circle")
            }
            .buttonStyle(.borderedProminent)
            .accessibilityIdentifier("\(idPrefix).download")
        }
    }
}

/// The state of one download job with its actions.
struct JobProgressView: View {
    @EnvironmentObject private var model: AppModel
    @EnvironmentObject private var downloads: DownloadManager
    let job: DownloadJob

    var body: some View {
        VStack(alignment: .leading, spacing: 6) {
            switch job.phase {
            case .downloading(let r, let e):
                progress("Downloading", detail: bytes(r, e))
                actions(pause: true)
            case .paused(let r, let e):
                progress("Paused", detail: r > 0 ? bytes(r, e) : nil)
                actions(resume: "Resume")
            case .verifying:
                progress("Verifying SHA-1", detail: nil)
                actions()
            case .installing:
                progress("Installing", detail: nil)
                actions()
            case .failed(let message, let retry):
                Text(message)
                    .font(.footnote)
                    .foregroundStyle(.red)
                    .accessibilityIdentifier("download.error")
                actions(resume: retry == .install ? "Retry install" : (retry == .resume ? "Resume" : "Retry"))
            }
        }
    }

    private func bytes(_ received: Int64, _ expected: Int64) -> String {
        let total = expected > 0 ? UInt64(expected) : job.image.size
        return "\(ByteFormat.string(UInt64(max(0, received)))) of \(ByteFormat.string(total))"
    }

    @ViewBuilder
    private func progress(_ title: String, detail: String?) -> some View {
        if let f = job.fraction {
            ProgressView(value: f) {
                Text(title).font(.footnote)
            } currentValueLabel: {
                Text(detail ?? "\(Int(f * 100)) %").font(.caption2)
            }
        } else {
            ProgressView { Text(title).font(.footnote) }
        }
    }

    private func actions(pause: Bool = false, resume: String? = nil) -> some View {
        HStack {
            if pause {
                Button("Pause") { downloads.pause(job.id) }
                    .accessibilityIdentifier("download.pause")
            }
            if let resume {
                Button(resume) { model.resumeDownload(job.id) }
                    .accessibilityIdentifier("download.resume")
            }
            Button("Cancel", role: .destructive) { downloads.cancel(job.id) }
                .accessibilityIdentifier("download.cancel")
        }
        .buttonStyle(.bordered)
        .font(.footnote)
    }
}

/// The licence of an image, in full, before its download. Licences that
/// restrict where ARM code may run (arm-dbt) or forbid devices (preview)
/// get the library's extra warning.
struct LicenseSheet: View {
    @EnvironmentObject private var model: AppModel
    @Environment(\.dismiss) private var dismiss
    let image: CatalogImage

    var body: some View {
        NavigationStack {
            let text = model.licenseText(for: image)
            ScrollView {
                VStack(alignment: .leading, spacing: 16) {
                    VStack(alignment: .leading, spacing: 4) {
                        Text(image.versionLabel).font(.headline)
                        Text("\(image.tagLabel) · revision \(image.revision) · \(ByteFormat.string(image.size))")
                            .font(.subheadline)
                            .foregroundStyle(.secondary)
                        Text("Licence: \(image.licenseID)")
                            .font(.footnote.monospaced())
                            .accessibilityIdentifier("license.id")
                    }
                    if let warning = Images.licenseWarning(image.licenseID) {
                        Label {
                            Text(warning).font(.callout)
                        } icon: {
                            Image(systemName: "exclamationmark.triangle.fill")
                        }
                        .foregroundStyle(.orange)
                        .padding(12)
                        .background(Color.orange.opacity(0.12), in: RoundedRectangle(cornerRadius: 10))
                        .accessibilityElement(children: .combine)
                        .accessibilityIdentifier("license.warning")
                    }
                    if image.preview {
                        Label("This is a preview build of Android. It may change or be withdrawn, and its "
                              + "licence can differ from the stable releases.", systemImage: "flask")
                            .font(.footnote)
                            .foregroundStyle(.purple)
                            .accessibilityIdentifier("license.preview")
                    }
                    Text("The image is downloaded from \(host(image.url)) under the terms below. "
                         + "VirtualAndroidNext does not distribute it.")
                        .font(.footnote)
                        .foregroundStyle(.secondary)
                    if let text {
                        Text(text)
                            .font(.footnote.monospaced())
                            .textSelection(.enabled)
                            .accessibilityIdentifier("license.text")
                    } else {
                        Text("The index has no text for this licence, so the image cannot be downloaded.")
                            .foregroundStyle(.red)
                    }
                }
                .padding()
            }
            .navigationTitle("Licence")
            .navigationBarTitleDisplayMode(.inline)
            .toolbar {
                ToolbarItem(placement: .cancellationAction) {
                    Button("Decline") { dismiss() }
                        .accessibilityIdentifier("license.decline")
                }
                ToolbarItem(placement: .confirmationAction) {
                    Button("Accept and download") {
                        if let text {
                            model.acceptLicenseAndDownload(image, licenseText: text)
                        }
                        dismiss()
                    }
                    .disabled(text == nil)
                    .accessibilityIdentifier("license.accept")
                }
            }
        }
    }

    private func host(_ url: String) -> String {
        URL(string: url)?.host ?? (url.hasPrefix("file:") ? "a local mirror" : url)
    }
}

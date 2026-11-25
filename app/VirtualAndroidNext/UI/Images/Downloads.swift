// SPDX-License-Identifier: GPL-2.0-or-later
//
// The download of one catalog image: its controls (download, progress,
// pause and resume, retry, cancel) and the licence sheet shown before it.
import SwiftUI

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
                .font(.subheadline.weight(.semibold))
                .foregroundStyle(.green)
                .accessibilityIdentifier("\(idPrefix).installed")
        } else if let job = downloads.jobs[image.id] {
            JobProgressView(job: job)
        } else if !image.supported {
            Label {
                Text("Not supported yet: \(image.localizedSupportReason)")
            } icon: {
                Image(systemName: "exclamationmark.triangle")
            }
            .font(.footnote)
            .foregroundStyle(Theme.warning)
        } else {
            Button {
                requestDownload()
            } label: {
                Label("Download \(ByteFormat.string(image.size))", systemImage: "arrow.down.circle.fill")
                    .font(.subheadline.weight(.semibold))
            }
            .buttonStyle(.borderedProminent)
            .buttonBorderShape(.capsule)
            // the fill shade behind its white text (the root's tint is the
            // text shade, light lavender in dark mode)
            .tint(Theme.accent)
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
                progress(Text("Downloading"), detail: bytes(r, e))
                actions(pause: true)
            case .paused(let r, let e):
                progress(Text("Paused"), detail: r > 0 ? bytes(r, e) : nil)
                actions(resume: "Resume")
            case .verifying:
                progress(Text("Verifying SHA-1"), detail: nil)
                actions()
            case .installing:
                progress(Text("Installing"), detail: nil)
                actions()
            case .failed(let message, let retry):
                Text(verbatim: message)
                    .font(.footnote)
                    .foregroundStyle(Theme.danger)
                    .accessibilityIdentifier("download.error")
                switch retry {
                case .install: actions(resume: "Retry install")
                case .resume: actions(resume: "Resume")
                default: actions(resume: "Retry")
                }
            }
        }
    }

    private func bytes(_ received: Int64, _ expected: Int64) -> Text {
        let total = expected > 0 ? UInt64(expected) : job.image.size
        return Text("\(ByteFormat.string(UInt64(max(0, received)))) of \(ByteFormat.string(total))",
                    comment: "Download progress: received of total")
    }

    @ViewBuilder
    private func progress(_ title: Text, detail: Text?) -> some View {
        if let f = job.fraction {
            ProgressView(value: f) {
                title.font(.footnote)
            } currentValueLabel: {
                (detail ?? Text(f.formatted(.percent.precision(.fractionLength(0))))).font(.caption2)
            }
        } else {
            ProgressView { title.font(.footnote) }
        }
    }

    private func actions(pause: Bool = false, resume: LocalizedStringKey? = nil) -> some View {
        HStack {
            if pause {
                CapsuleButton("Pause") { downloads.pause(job.id) }
                    .accessibilityIdentifier("download.pause")
            }
            if let resume {
                CapsuleButton(resume) { model.resumeDownload(job.id) }
                    .accessibilityIdentifier("download.resume")
            }
            CapsuleButton("Cancel", role: .destructive) { downloads.cancel(job.id) }
                .accessibilityIdentifier("download.cancel")
        }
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
                        Text(verbatim: image.versionLabel).font(.headline)
                        Text("\(image.tagLabel) · revision \(image.revision) · \(ByteFormat.string(image.size))",
                             comment: "Licence sheet: tag, revision, size")
                            .font(.subheadline)
                            .foregroundStyle(.secondary)
                        Text("Licence: \(image.licenseID)", comment: "Licence sheet: the licence's id")
                            .font(.footnote.monospaced())
                            .accessibilityIdentifier("license.id")
                    }
                    if let warning = Images.licenseWarning(image.licenseID) {
                        Label {
                            // the images library's text (English)
                            Text(verbatim: warning).font(.callout)
                        } icon: {
                            Image(systemName: "exclamationmark.triangle.fill")
                        }
                        .foregroundStyle(Theme.warning)
                        .padding(12)
                        .background(Theme.warning.opacity(0.12), in: RoundedRectangle(cornerRadius: 12))
                        .accessibilityElement(children: .combine)
                        .accessibilityIdentifier("license.warning")
                    }
                    if image.preview {
                        Label("""
                            This is a preview build of Android. It may change or be withdrawn, and its \
                            licence can differ from the stable releases.
                            """, systemImage: "flask")
                            .font(.footnote)
                            .foregroundStyle(.purple)
                            .accessibilityIdentifier("license.preview")
                    }
                    Text("""
                        The image is downloaded from \(host(image.url)) under the terms below. \
                        \(AboutInfo.appName) does not distribute it.
                        """, comment: "Licence sheet; the host the image comes from, the app's name")
                        .font(.footnote)
                        .foregroundStyle(.secondary)
                    if let text {
                        // Google's licence text, as published (English)
                        Text(verbatim: text)
                            .font(.footnote.monospaced())
                            .textSelection(.enabled)
                            .accessibilityIdentifier("license.text")
                    } else {
                        Text("The index has no text for this licence, so the image cannot be downloaded.")
                            .foregroundStyle(Theme.danger)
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
        .tint(Theme.accentText)
    }

    private func host(_ url: String) -> String {
        URL(string: url)?.host ?? (url.hasPrefix("file:") ? String(localized: "a local mirror",
                                                                   comment: "Where an image comes from") : url)
    }
}

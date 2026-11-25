// SPDX-License-Identifier: GPL-2.0-or-later
//
// The system's document picker for the guest's imports and APK installs
// (README.md, Guest screen: Apps and the file browser): the picked files
// opened in place (security-scoped URLs, no copy; its view identified as
// guest.documentPicker for the UI tests), and the UI tests' stand-in for it
// (Debug builds: -VANPickerDirectory, the files of a folder taken as
// picked; -VANPickerSystemFirst, the first pick of each kind asks all the
// same; README.md, Launch arguments).
import SwiftUI
import UIKit
import UniformTypeIdentifiers

struct GuestDocumentPicker: UIViewControllerRepresentable {
    let types: [UTType]
    var multiple = false
    let picked: ([URL]) -> Void

    /// What an APK is: Android's package type, else the .apk extension
    static var apkTypes: [UTType] {
        var types: [UTType] = []
        if let t = UTType("com.android.package-archive") { types.append(t) }
        if let t = UTType(filenameExtension: "apk"), !types.contains(t) { types.append(t) }
        return types.isEmpty ? [.data] : types
    }

    func makeCoordinator() -> Coordinator { Coordinator(picked) }

    func makeUIViewController(context: Context) -> UIDocumentPickerViewController {
        let picker = UIDocumentPickerViewController(forOpeningContentTypes: types, asCopy: false)
        picker.allowsMultipleSelection = multiple
        picker.delegate = context.coordinator
        picker.view.accessibilityIdentifier = "guest.documentPicker"
        return picker
    }

    func updateUIViewController(_ controller: UIDocumentPickerViewController, context: Context) {}

    @MainActor
    final class Coordinator: NSObject, UIDocumentPickerDelegate {
        private let picked: ([URL]) -> Void

        init(_ picked: @escaping ([URL]) -> Void) {
            self.picked = picked
        }

        func documentPicker(_ controller: UIDocumentPickerViewController, didPickDocumentsAt urls: [URL]) {
            if !urls.isEmpty { picked(urls) }
        }
    }
}

/// The UI tests' stand-in for the picker (Debug builds only)
enum GuestPickerHook {
    /// -VANPickerDirectory <path>: the folder whose files the picker's
    /// actions take instead of asking (a relative path is below the app's
    /// temporary directory); nil without it and in Release builds
    static var directory: URL? {
#if DEBUG
        guard let value = UserDefaults.standard.string(forKey: "VANPickerDirectory"), !value.isEmpty else { return nil }
        return value.hasPrefix("/") ? URL(fileURLWithPath: value, isDirectory: true)
            : FileManager.default.temporaryDirectory.appendingPathComponent(value, isDirectory: true)
#else
        return nil
#endif
    }

#if DEBUG
    /// The kinds (an APK's install, an import) whose first pick asked
    @MainActor private static var asked: Set<Bool> = []
#endif

    /// Whether this pick takes the folder's files: with -VANPickerDirectory,
    /// except the first of its kind under -VANPickerSystemFirst (the UI
    /// tests' check that the system's picker stays)
    @MainActor
    static func takesFolder(apk: Bool) -> Bool {
        guard directory != nil else { return false }
#if DEBUG
        if UserDefaults.standard.bool(forKey: "VANPickerSystemFirst"), !asked.contains(apk) {
            asked.insert(apk)
            return false
        }
#endif
        return true
    }

    /// The folder's files now, by name (only .apk files for an install)
    static func files(apk: Bool) -> [URL] {
        guard let dir = directory,
              let names = try? FileManager.default.contentsOfDirectory(atPath: dir.path) else { return [] }
        return names.sorted().filter { !$0.hasPrefix(".") && (!apk || $0.lowercased().hasSuffix(".apk")) }
            .map { dir.appendingPathComponent($0) }
    }
}

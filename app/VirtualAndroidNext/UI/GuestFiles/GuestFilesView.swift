// SPDX-License-Identifier: GPL-2.0-or-later
//
// The file browser of the guest's shared storage (README.md, Guest screen:
// the file browser), pushed in the settings sheet: a header with Back (a
// folder up; at the storage's root back to the sheet), the folder's name
// over "N items · X free", the … menu (Select, Select All, New Folder, Sort
// By name, date modified or size either way, hidden files) and Done (closes
// the sheet); the folder's entries as rows with icon tiles (the standard
// folders' symbols, files by type), their dates (and sizes) and a chevron
// for folders; a floating bar with the location (its menu jumps to any
// folder above) and Import, or the transfer's progress with Cancel, or in
// selection mode Share and Delete. A tap opens a folder, offers an APK's
// install, and shares any other file; each row's context menu has its
// actions. The model (GuestFolderModel) does the work off the main thread;
// its operations end with the view (its disappearance closes the model).
// While a copy or an install runs, the guest's files take nothing else: the
// rows, the menus and refresh wait for it, and Back and Done ask first. The
// document picker and the share sheet show from the sheet's root
// (GuestSheetPresenter).
import SwiftUI
import UniformTypeIdentifiers

struct GuestFilesView: View {
    @StateObject private var model: GuestFolderModel
    @StateObject private var installer: GuestApkInstaller
    @ObservedObject var presenter: GuestSheetPresenter
    @Environment(\.dismiss) private var pop
    /// Closes the settings sheet
    var done: () -> Void

    @State private var renaming: GuestFileEntry?
    @State private var newName = ""
    @State private var naming = false
    @State private var folderName = ""
    @State private var deleting: [GuestFileEntry] = []
    @State private var confirmDelete = false
    @State private var installing: GuestFileEntry?

    init(service: any GuestFileService, presenter: GuestSheetPresenter, folder: String = GuestPath.storageRoot,
         done: @escaping () -> Void) {
        _model = StateObject(wrappedValue: GuestFolderModel(service: service, folder: folder))
        _installer = StateObject(wrappedValue: GuestApkInstaller(service: service))
        self.presenter = presenter
        self.done = done
    }

    /// A copy (import, export) or an install runs
    private var busy: Bool { model.transfer != nil || installer.working }

    var body: some View {
        content
            .navigationBarBackButtonHidden(true)
            .navigationBarTitleDisplayMode(.inline)
            .toolbar { toolbar }
            .floatingBar { bar }
            .environment(\.editMode, .constant(model.selecting ? .active : .inactive))
            .task { model.load() }
            .onChange(of: busy, initial: true) { _, busy in presenter.setBusy("browser", busy) }
            .onDisappear {
                // popped or the sheet closed: the transfers end (an export too)
                model.close()
                installer.cancel()
                presenter.setBusy("browser", false)
            }
            .alert(Text("Rename"), isPresented: Binding(get: { renaming != nil }, set: { if !$0 { renaming = nil } })) {
                TextField(text: $newName) { Text("Name") }
                    .accessibilityIdentifier("guest.files.name")
                Button("Rename") {
                    guard let e = renaming else { return }
                    let name = newName
                    Task { _ = await model.rename(e, to: name) }
                }
                .accessibilityIdentifier("guest.files.rename.confirm")
                Button("Cancel", role: .cancel) {}
            }
            .alert(Text("New Folder"), isPresented: $naming) {
                TextField(text: $folderName) { Text("Name") }
                    .accessibilityIdentifier("guest.files.folderName")
                Button("Create") {
                    let name = folderName
                    Task { _ = await model.makeFolder(named: name) }
                }
                .accessibilityIdentifier("guest.files.newFolder.confirm")
                Button("Cancel", role: .cancel) {}
            }
            .confirmationDialog(deleteTitle, isPresented: $confirmDelete, titleVisibility: .visible) {
                Button("Delete", role: .destructive) {
                    let entries = deleting
                    Task { await model.delete(entries) }
                }
                .accessibilityIdentifier("guest.files.delete.confirm")
            } message: {
                Text("A folder is deleted with everything in it. This cannot be undone.")
            }
            .confirmationDialog(installTitle, isPresented: Binding(get: { installing != nil },
                                                                   set: { if !$0 { installing = nil } }),
                                titleVisibility: .visible) {
                Button("Install") {
                    if let e = installing { installer.install(guest: e) }
                }
                .accessibilityIdentifier("guest.files.install.confirm")
            } message: {
                Text("The app is installed in Android; an installed version of it is replaced.")
            }
            .alert(Text(verbatim: model.notice?.title ?? ""),
                   isPresented: Binding(get: { model.notice != nil }, set: { if !$0 { model.notice = nil } })) {
                Button("OK", role: .cancel) { model.notice = nil }
                    .accessibilityIdentifier("guest.files.notice.ok")
            } message: {
                Text(verbatim: model.notice?.text ?? "")
            }
            .alert(installResultTitle, isPresented: Binding(get: { installResult != nil }, set: { if !$0 { installer.clear() } })) {
                Button("OK", role: .cancel) { installer.clear() }
                    .accessibilityIdentifier(installed ? "guest.files.installed.ok" : "guest.files.notInstalled.ok")
            } message: {
                Text(verbatim: installResult ?? "")
            }
    }

    // ---- the content ----

    @ViewBuilder
    private var content: some View {
        if case .failed(let e) = model.state {
            failure(e)
        } else if model.state == .loading && model.listed.isEmpty {
            ProgressView()
                .frame(maxWidth: .infinity, maxHeight: .infinity)
                .background(Theme.background)
                .accessibilityIdentifier("guest.files.loading")
        } else if model.entries.isEmpty {
            refreshableState {
                ContentUnavailableView {
                    Label("This folder is empty", systemImage: "folder")
                } description: {
                    // not while the import's files are on their way
                    if !busy { Text("Import files from this device with Import.") }
                }
            }
            .accessibilityIdentifier("guest.files.empty")
        } else {
            List(selection: $model.selection) {
                ForEach(model.entries) { entry in
                    row(entry)
                }
            }
            .listStyle(.insetGrouped)
            .refreshable { if !busy { await model.reload() } }
            .accessibilityIdentifier("guest.files.list")
        }
    }

    private func failure(_ e: GuestFileError) -> some View {
        refreshableState {
            ContentUnavailableView {
                switch e.kind {
                case .notRunning: Label("Android is not running", systemImage: "power")
                case .noAccess: Label("No access", systemImage: "lock")
                default: Label("This folder cannot be shown", systemImage: "exclamationmark.triangle")
                }
            } description: {
                switch e.kind {
                case .notRunning: Text("Start Android to see its files.")
                case .noAccess: Text("Android does not let this app read this folder (another app's data).")
                default: Text(verbatim: e.fullText)
                }
            } actions: {
                if e.kind != .notRunning {
                    Button("Try Again") { model.load() }
                        .accessibilityIdentifier("guest.files.retry")
                }
            }
        }
        .accessibilityIdentifier("guest.files.error")
    }

    /// An empty or failed folder's state, which pull to refresh lists again
    /// (a scroll view the size of the screen)
    private func refreshableState(@ViewBuilder _ content: () -> some View) -> some View {
        ScrollView {
            content()
                .containerRelativeFrame([.horizontal, .vertical])
        }
        .scrollBounceBehavior(.always)
        .background(Theme.background)
        .refreshable { if !busy { await model.reload() } }
    }

    @ViewBuilder
    private func row(_ entry: GuestFileEntry) -> some View {
        let label = GuestFileRow(entry: entry, inRoot: model.atRoot)
        Group {
            if model.selecting {
                label
            } else {
                Button {
                    tap(entry)
                } label: {
                    label
                }
                .buttonStyle(.plain)
                .disabled(busy)
                .contextMenu { if !busy { actions(entry) } }
            }
        }
        .tag(entry.id)
        .accessibilityIdentifier("guest.files.item." + entry.name)
    }

    @ViewBuilder
    private func actions(_ entry: GuestFileEntry) -> some View {
        if entry.kind == .folder {
            Button {
                model.open(entry.path)
            } label: {
                Label("Open", systemImage: "folder")
            }
        }
        if entry.isAPK {
            Button {
                installing = entry
            } label: {
                Label("Install", systemImage: "arrow.down.app")
            }
            .accessibilityIdentifier("guest.files.install")
        }
        if entry.kind != .other {
            Button {
                share([entry])
            } label: {
                if entry.kind == .folder {
                    Label("Share as Archive", systemImage: "square.and.arrow.up")
                } else {
                    Label("Share", systemImage: "square.and.arrow.up")
                }
            }
            .accessibilityIdentifier("guest.files.share")
        }
        Button {
            newName = entry.name
            renaming = entry
        } label: {
            Label("Rename", systemImage: "pencil")
        }
        .disabled(!entry.exactName)
        .accessibilityIdentifier("guest.files.rename")
        Button(role: .destructive) {
            deleting = [entry]
            confirmDelete = true
        } label: {
            Label("Delete", systemImage: "trash")
        }
        .disabled(!entry.exactName)
        .accessibilityIdentifier("guest.files.delete")
    }

    private func tap(_ entry: GuestFileEntry) {
        switch entry.kind {
        case .folder:
            withAnimation(.easeInOut(duration: 0.2)) { model.open(entry.path) }
        case .file:
            if entry.isAPK {
                installing = entry
            } else {
                share([entry])
            }
        case .other:
            break
        }
    }

    private func share(_ entries: [GuestFileEntry]) {
        Task {
            guard let urls = await model.export(entries) else { return }
            if urls.isEmpty {
                GuestHostFiles.removeExports()
                return
            }
            // the copies go once the share sheet closed
            presenter.shared = GuestShareRequest(urls: urls) { GuestHostFiles.removeExports() }
        }
    }

    private func importFiles() {
        if GuestPickerHook.takesFolder(apk: false) {
            model.importFiles(GuestPickerHook.files(apk: false), scoped: false)
            return
        }
        let target = model
        presenter.picker = GuestPickRequest(types: [.item], multiple: true) { [weak target] urls in
            target?.importFiles(urls, scoped: true)
        }
    }

    /// Back: out of selection mode, else a folder up (at the storage's root
    /// back to the sheet), after the user's OK while a copy runs
    private func back() {
        if model.selecting {
            model.selecting = false
            return
        }
        presenter.leave {
            model.cancelTransfer()
            installer.cancel()
            if !model.up() { pop() }
        }
    }

    // ---- the header ----

    @ToolbarContentBuilder
    private var toolbar: some ToolbarContent {
        ToolbarItem(placement: .topBarLeading) {
            Button {
                back()
            } label: {
                Image(systemName: model.selecting ? "xmark" : "chevron.backward")
            }
            .accessibilityLabel(model.selecting ? Text("Cancel") : Text("Back"))
            .accessibilityIdentifier("guest.files.back")
        }
        ToolbarItem(placement: .principal) {
            VStack(spacing: 1) {
                Text(verbatim: title)
                    .font(.headline)
                    .lineLimit(1)
                    .truncationMode(.middle)
                subtitle
                    .font(.caption)
                    .foregroundStyle(.secondary)
                    .lineLimit(1)
            }
            .accessibilityElement(children: .combine)
            .accessibilityAddTraits(.isHeader)
            .accessibilityIdentifier("guest.files.title")
        }
        ToolbarItem(placement: .topBarTrailing) {
            menu
        }
        ToolbarItem(placement: .topBarTrailing) {
            doneButton
        }
    }

    private var title: String {
        model.atRoot ? String(localized: "Internal storage") : GuestPath.name(model.folder)
    }

    private var subtitle: Text {
        if model.selecting {
            return Text("\(model.selection.count) selected")
        }
        let items = Text("\(model.entries.count) items")
        guard let free = model.available else { return items }
        return items + Text(verbatim: " · ") + Text("\(GuestFileSize.text(free)) free")
    }

    private var menu: some View {
        Menu {
            Button {
                model.selecting = true
            } label: {
                Label("Select", systemImage: "checkmark.circle")
            }
            .accessibilityIdentifier("guest.files.select")
            Button {
                model.selecting = true
                model.selection = Set(model.entries.map(\.id))
            } label: {
                Label("Select All", systemImage: "checklist")
            }
            .accessibilityIdentifier("guest.files.selectAll")
            Button {
                folderName = ""
                naming = true
            } label: {
                Label("New Folder", systemImage: "folder.badge.plus")
            }
            .accessibilityIdentifier("guest.files.newFolder")
            Divider()
            Menu {
                Picker(selection: $model.sort.field) {
                    Text("Name").tag(GuestFileSort.Field.name)
                    Text("Date Modified").tag(GuestFileSort.Field.modified)
                    Text("Size").tag(GuestFileSort.Field.size)
                } label: {
                    Text("Sort By")
                }
                Picker(selection: $model.sort.ascending) {
                    Text("Ascending").tag(true)
                    Text("Descending").tag(false)
                } label: {
                    Text("Order")
                }
            } label: {
                Label("Sort By", systemImage: "arrow.up.arrow.down")
            }
            .accessibilityIdentifier("guest.files.sort")
            Toggle(isOn: $model.showHidden) {
                Label("Show Hidden Files", systemImage: "eye")
            }
        } label: {
            Image(systemName: "ellipsis")
        }
        .disabled(busy)
        .accessibilityLabel(Text("More"))
        .accessibilityIdentifier("guest.files.menu")
    }

    @ViewBuilder
    private var doneButton: some View {
        let button = Button {
            done()
        } label: {
            Image(systemName: "checkmark")
        }
        .accessibilityLabel(Text("Done"))
        .accessibilityIdentifier("guest.files.done")
        .tint(Theme.accent)
        if #available(iOS 26.0, *) {
            button.buttonStyle(.glassProminent)
        } else {
            button.buttonStyle(.borderedProminent).buttonBorderShape(.circle)
        }
    }

    private var deleteTitle: Text {
        deleting.count == 1 ? Text("Delete “\(deleting[0].name)”?") : Text("Delete \(deleting.count) items?")
    }

    private var installTitle: Text {
        Text("Install “\(installing?.name ?? "")”?")
    }

    private var installResult: String? {
        switch installer.state {
        case .done(let r):
            r.slowStart ? r.text + "\n" + GuestInstallStatusRow.slowStartText
                : r.text + (r.detail.map { "\n" + $0 } ?? "")
        case .failed(let e): e.fullText
        default: nil
        }
    }

    private var installed: Bool {
        if case .done(let r) = installer.state { return r.installed }
        return false
    }

    private var installResultTitle: Text {
        installed ? Text("Installed") : Text("Not installed")
    }

    // ---- the bar ----

    @ViewBuilder
    private var bar: some View {
        if let t = model.transfer {
            progressBar(t, cancel: model.cancelTransfer)
        } else if case .working(let t) = installer.state {
            progressBar(t, cancel: installer.cancel)
        } else if model.selecting {
            HStack(spacing: 12) {
                barButton("Share", systemImage: "square.and.arrow.up", id: "guest.files.shareSelected") {
                    share(selected)
                }
                .disabled(selected.isEmpty || selected.contains { $0.kind == .other })
                Spacer(minLength: 0)
                barButton("Delete", systemImage: "trash", role: .destructive, id: "guest.files.deleteSelected") {
                    deleting = selected
                    confirmDelete = true
                }
                .disabled(selected.isEmpty)
            }
        } else {
            HStack(spacing: 12) {
                location
                Spacer(minLength: 0)
                barButton("Import", systemImage: "square.and.arrow.down.on.square", id: "guest.files.import") {
                    importFiles()
                }
                .disabled(model.state != .loaded)
            }
        }
    }

    private var selected: [GuestFileEntry] {
        model.entries.filter { model.selection.contains($0.id) }
    }

    /// The location: the folder and, in its menu, every folder above it
    private var location: some View {
        Menu {
            ForEach(model.crumbs.reversed(), id: \.path) { c in
                Button {
                    withAnimation(.easeInOut(duration: 0.2)) { model.open(c.path) }
                } label: {
                    if let t = c.title {
                        Label { Text(verbatim: t) } icon: { Image(systemName: "folder") }
                    } else {
                        Label("Internal storage", systemImage: "internaldrive")
                    }
                }
                .disabled(c.path == model.folder)
            }
        } label: {
            Label {
                Text(verbatim: model.crumbs.count > 1 ? model.crumbs.compactMap(\.title).joined(separator: " › ") : title)
                    .lineLimit(1)
                    .truncationMode(.head)
            } icon: {
                Image(systemName: model.atRoot ? "internaldrive" : "folder")
            }
            .font(.subheadline.weight(.semibold))
            .padding(.horizontal, 16)
            .frame(minHeight: Theme.minimumTarget)
        }
        .modifier(GlassCapsule())
        .accessibilityIdentifier("guest.files.location")
    }

    private func barButton(_ title: LocalizedStringKey, systemImage: String, role: ButtonRole? = nil, id: String,
                           action: @escaping () -> Void) -> some View {
        Button(role: role, action: action) {
            Label(title, systemImage: systemImage)
                .font(.subheadline.weight(.semibold))
                .padding(.horizontal, 16)
                .frame(minHeight: Theme.minimumTarget)
        }
        .modifier(GlassCapsule(tint: role == .destructive ? Theme.destructive : Theme.accentText))
        .accessibilityIdentifier(id)
    }

    private func progressBar(_ t: GuestTransfer, cancel: @escaping () -> Void) -> some View {
        HStack(spacing: 12) {
            VStack(alignment: .leading, spacing: 4) {
                Text(verbatim: t.name)
                    .font(.subheadline.weight(.semibold))
                    .lineLimit(1)
                    .truncationMode(.middle)
                if let f = t.fraction {
                    ProgressView(value: f)
                } else {
                    ProgressView(value: 0.5).hidden().overlay(alignment: .leading) { ProgressView().controlSize(.small) }
                }
                Text(GuestTransferText.status(t))
                    .font(.caption)
                    .foregroundStyle(.secondary)
                    .monospacedDigit()
            }
            Button("Cancel", role: .cancel, action: cancel)
                .font(.subheadline.weight(.semibold))
                .accessibilityIdentifier("guest.files.cancel")
        }
        .padding(.horizontal, 16)
        .padding(.vertical, 10)
        .modifier(GlassPanel())
        .accessibilityElement(children: .contain)
        .accessibilityIdentifier("guest.files.progress")
    }
}

/// A row of the browser: the tile, the name, its size (a file's) and date,
/// a chevron for a folder; at accessibility text sizes the size and the
/// date on lines of their own (the size first: it is cut last)
struct GuestFileRow: View {
    let entry: GuestFileEntry
    let inRoot: Bool
    @Environment(\.dynamicTypeSize) private var typeSize

    var body: some View {
        HStack(spacing: Theme.tileSpacing) {
            GuestFileTile(entry: entry, inRoot: inRoot)
            VStack(alignment: .leading, spacing: 2) {
                Text(verbatim: entry.name)
                    .font(.body)
                    .foregroundStyle(entry.isHidden ? Color.secondary : Color.primary)
                    .lineLimit(typeSize.isAccessibilitySize ? 4 : 2)
                details
                    .font(.subheadline)
                    .foregroundStyle(.secondary)
            }
            .frame(maxWidth: .infinity, alignment: .leading)
            if entry.kind == .folder {
                Image(systemName: "chevron.right")
                    .font(.footnote.weight(.semibold))
                    .foregroundStyle(.tertiary)
                    .accessibilityHidden(true)
            }
        }
        .frame(minHeight: Theme.minimumTarget)
        .contentShape(Rectangle())
        .accessibilityElement(children: .combine)
        .accessibilityValue(kindText)
        .accessibilityHint(hint)
    }

    private var size: String? { entry.kind == .file ? GuestFileSize.text(entry.size) : nil }

    private var date: String? {
        entry.modified > Date(timeIntervalSince1970: 0) ? entry.modified.formatted(date: .long, time: .omitted) : nil
    }

    @ViewBuilder
    private var details: some View {
        if typeSize.isAccessibilitySize {
            VStack(alignment: .leading, spacing: 2) {
                if let size { Text(verbatim: size) }
                if let date { Text(verbatim: date) }
            }
        } else {
            Text(verbatim: [size, date].compactMap { $0 }.joined(separator: " · "))
                .lineLimit(1)
        }
    }

    private var kindText: Text {
        switch entry.kind {
        case .folder: Text("Folder")
        case .file: entry.isAPK ? Text("Android app") : Text("File")
        case .other: Text("Other item")
        }
    }

    private var hint: Text {
        switch entry.kind {
        case .folder: Text("Opens the folder.")
        case .file: entry.isAPK ? Text("Offers to install the app.") : Text("Shares the file.")
        case .other: Text("")
        }
    }
}

/// A folder's tile (the accent's, with the standard folder's symbol on it)
/// or a file's (by its type)
struct GuestFileTile: View {
    let entry: GuestFileEntry
    let inRoot: Bool
    @ScaledMetric(relativeTo: .body) private var scaled = Theme.tileSize
    private var size: CGFloat { min(scaled, Theme.tileSize * 1.5) }

    var body: some View {
        if entry.kind == .folder {
            ZStack {
                Image(systemName: "folder.fill")
                    .font(.system(size: size * 0.62, weight: .semibold))
                    .foregroundStyle(.white)
                if inRoot, let symbol = GuestFileSymbols.standardFolder(entry.name) {
                    // on the folder's face, below its tab
                    Image(systemName: symbol)
                        .font(.system(size: size * 0.27, weight: .bold))
                        .foregroundStyle(Theme.accent)
                        .offset(y: size * 0.05)
                }
            }
            .frame(width: size, height: size)
            .background(Theme.accent.gradient, in: RoundedRectangle(cornerRadius: size * 0.28, style: .continuous))
            .accessibilityHidden(true)
        } else {
            IconTile(systemImage: entry.kind == .file ? GuestFileSymbols.file(entry.name) : "questionmark.square.dashed",
                     style: entry.isAPK ? .accent : .neutral)
        }
    }
}

/// A capsule of the floating bar: Liquid Glass on iOS 26, a material before
private struct GlassCapsule: ViewModifier {
    var tint: Color = Theme.accentText

    func body(content: Content) -> some View {
        if #available(iOS 26.0, *) {
            content.foregroundStyle(tint).glassEffect(.regular.interactive(), in: Capsule())
        } else {
            content.foregroundStyle(tint).background(.regularMaterial, in: Capsule())
        }
    }
}

/// The progress panel of the floating bar
private struct GlassPanel: ViewModifier {
    func body(content: Content) -> some View {
        if #available(iOS 26.0, *) {
            content.glassEffect(.regular, in: RoundedRectangle(cornerRadius: 22, style: .continuous))
        } else {
            content.background(.regularMaterial, in: RoundedRectangle(cornerRadius: 22, style: .continuous))
        }
    }
}

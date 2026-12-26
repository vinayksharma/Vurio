import AppKit
import SwiftUI

/// CAT-3 (dedup_server/docs/todo_catalogue.md §5): the catalogues the app
/// knows, the one that is open, and the Catalogue menu's actions.
///
/// A server runs on one catalogue for its whole life, so anything that
/// changes which — opening another, or renaming, moving or deleting the open
/// one — makes the server start again. The app then starts again too
/// (`relaunch`): every view model was filled from the old catalogue, and a
/// fresh process is the one way to be sure none of it survives.
@MainActor
final class CatalogueModel: ObservableObject {
    static let shared = CatalogueModel()

    @Published private(set) var catalogues: [Vurio_Dedup_Catalogue] = []
    @Published private(set) var current: Vurio_Dedup_CurrentCatalogue?
    private var defaultParent = ""

    /// The open catalogue; nil while unpaired or when none could be opened.
    var open: Vurio_Dedup_Catalogue? {
        guard let current, current.open else { return nil }
        return current.catalogue
    }

    private init() {}

    /// Called once at launch: load the list and say so if the catalogue
    /// the app meant to open could not be.
    func start() {
        Task {
            await VurioGrpcClient.shared.waitUntilPaired()
            await refresh()
            presentLaunchState()
        }
    }

    func refresh() async {
        guard let client = VurioGrpcClient.shared.catalogue else { return }
        if let list = try? await client.listCatalogues(Vurio_Dedup_Empty()) {
            catalogues = list.catalogues
            defaultParent = list.defaultParent
        }
        if let now = try? await client.getCurrentCatalogue(Vurio_Dedup_Empty()) {
            current = now
        }
    }

    // MARK: Menu actions

    /// `asDefault`: the new catalogue also becomes the one a launch opens
    /// (the default's folder is gone and this one takes its place).
    func newCatalogue(asDefault: Bool = false) {
        let field = NSTextField(frame: NSRect(x: 0, y: 0, width: 300, height: 24))
        field.placeholderString = "Name"
        let alert = NSAlert()
        alert.messageText = "New Catalogue"
        alert.informativeText = "The name is also the name of the catalogue's folder. It is created in \(Self.tilde(defaultParent)) unless you choose another place."
        alert.accessoryView = field
        alert.addButton(withTitle: "Create")
        alert.addButton(withTitle: "Choose Location…")
        alert.addButton(withTitle: "Cancel")
        alert.window.initialFirstResponder = field
        let choice = alert.runModal()
        guard choice != .alertThirdButtonReturn else { return }
        let name = field.stringValue.trimmingCharacters(in: .whitespaces)
        var parent = ""
        if choice == .alertSecondButtonReturn {
            guard let chosen = Self.chooseFolder(title: "Where should “\(name)” be created?", prompt: "Create Here") else { return }
            parent = chosen
        }
        Task {
            guard let client = VurioGrpcClient.shared.catalogue else { return }
            let reply = try? await client.createCatalogue(.with {
                $0.name = name
                $0.parent = parent
            })
            guard let reply, reply.success else {
                Self.inform("The catalogue was not created", reply?.errorMessage ?? "The server did not answer.")
                return
            }
            if asDefault { await self.makeDefaultQuietly(id: reply.catalogue.id) }
            await self.openCatalogue(id: reply.catalogue.id)
        }
    }

    /// The default without the refresh or the alert of `setDefault`: used
    /// on the way to opening that catalogue, which restarts the app. A
    /// failure only means the next launch asks about the old default again.
    private func makeDefaultQuietly(id: String) async {
        guard let client = VurioGrpcClient.shared.catalogue else { return }
        _ = try? await client.setDefaultCatalogue(.with { $0.id = id })
    }

    func openCatalogue(id: String) async {
        guard let client = VurioGrpcClient.shared.catalogue else { return }
        let reply = try? await client.openCatalogue(.with { $0.id = id })
        guard let reply, reply.success else {
            Self.inform("The catalogue was not opened", reply?.errorMessage ?? "The server did not answer.")
            return
        }
        if reply.restarting { Self.relaunch() } else { await refresh() }
    }

    /// The catalogue a launch opens. Nothing restarts.
    func setDefault(id: String) async {
        guard let client = VurioGrpcClient.shared.catalogue else { return }
        let reply = try? await client.setDefaultCatalogue(.with { $0.id = id })
        guard let reply, reply.success else {
            Self.inform("The default catalogue was not changed", reply?.errorMessage ?? "The server did not answer.")
            return
        }
        await refresh()
    }

    func renameOpenCatalogue() {
        guard let open else { return }
        let field = NSTextField(frame: NSRect(x: 0, y: 0, width: 300, height: 24))
        field.stringValue = open.name
        let alert = NSAlert()
        alert.messageText = "Rename Catalogue"
        alert.informativeText = "Its folder is renamed with it."
        alert.accessoryView = field
        alert.addButton(withTitle: "Rename")
        alert.addButton(withTitle: "Cancel")
        alert.window.initialFirstResponder = field
        guard alert.runModal() == .alertFirstButtonReturn else { return }
        let name = field.stringValue.trimmingCharacters(in: .whitespaces)
        guard name != open.name else { return }
        Task {
            guard let client = VurioGrpcClient.shared.catalogue else { return }
            let reply = try? await client.renameCatalogue(.with {
                $0.id = open.id
                $0.name = name
            })
            guard let reply, reply.success else {
                Self.inform("The catalogue was not renamed", reply?.errorMessage ?? "The server did not answer.")
                return
            }
            if reply.restarting { Self.relaunch() } else { await self.refresh() }
        }
    }

    func moveOpenCatalogue() {
        guard let open else { return }
        guard let parent = Self.chooseFolder(title: "Move “\(open.name)” into which folder?", prompt: "Move Here") else { return }
        Task {
            guard let client = VurioGrpcClient.shared.catalogue else { return }
            let reply = try? await client.moveCatalogue(.with {
                $0.id = open.id
                $0.parent = parent
            })
            guard let reply, reply.success else {
                Self.inform("The catalogue was not moved", reply?.errorMessage ?? "The server did not answer.")
                return
            }
            // To another disk the server copies everything before it comes
            // back; give it the time.
            if reply.restarting { Self.relaunch(discoveryWindow: 1800) } else { await self.refresh() }
        }
    }

    func deleteOpenCatalogue() {
        guard let open else { return }
        let alert = NSAlert()
        alert.alertStyle = .warning
        alert.messageText = "Delete catalogue “\(open.name)”?"
        alert.informativeText = "Its database and caches are deleted and cannot be brought back. "
            + "Photos are never deleted: the ones imported into this catalogue stay in its folder, "
            + "and photos in your own folders are not touched."
        alert.addButton(withTitle: "Delete")
        alert.addButton(withTitle: "Cancel")
        alert.buttons.first?.hasDestructiveAction = true
        guard alert.runModal() == .alertFirstButtonReturn else { return }
        Task {
            guard let client = VurioGrpcClient.shared.catalogue else { return }
            let reply = try? await client.deleteCatalogue(.with { $0.id = open.id })
            guard let reply, reply.success else {
                Self.inform("The catalogue was not deleted", reply?.errorMessage ?? "The server did not answer.")
                return
            }
            if reply.restarting {
                // The server deletes it as it starts again. The word about
                // what is left is said by the app that comes back, when it
                // is true.
                if reply.keptFiles > 0 {
                    setenv(Self.deletedNoticeKey, "\(reply.keptFiles)\t\(reply.keptFolder)\t\(open.name)", 1)
                }
                Self.relaunch()
            } else {
                Self.presentKept(name: open.name, files: Int(reply.keptFiles), folder: reply.keptFolder)
                await self.refresh()
            }
        }
    }

    /// A catalogue whose folder is gone: it leaves the list. Nothing on
    /// disk is deleted, wherever the folder is now.
    func deleteMissingCatalogue(_ catalogue: Vurio_Dedup_Catalogue) {
        guard !catalogue.current, !catalogue.available else { return }
        let alert = NSAlert()
        alert.alertStyle = .warning
        alert.messageText = "Delete catalogue “\(catalogue.name)” from the list?"
        alert.informativeText = "Its folder is not at \(catalogue.path), so there is nothing to delete on disk: "
            + "the catalogue only leaves this list. If the folder turns up again, its files are still in it."
        alert.addButton(withTitle: "Delete")
        alert.addButton(withTitle: "Cancel")
        alert.buttons.first?.hasDestructiveAction = true
        guard alert.runModal() == .alertFirstButtonReturn else { return }
        Task {
            guard let client = VurioGrpcClient.shared.catalogue else { return }
            let reply = try? await client.deleteCatalogue(.with { $0.id = catalogue.id })
            guard let reply, reply.success else {
                Self.inform("The catalogue was not deleted", reply?.errorMessage ?? "The server did not answer.")
                return
            }
            await self.refresh()
        }
    }

    private static let deletedNoticeKey = "VURIO_DELETED_CATALOGUE"

    private static func presentKept(name: String, files: Int, folder: String) {
        guard files > 0 else { return }
        let kept = NSAlert()
        kept.messageText = "“\(name)” was deleted"
        kept.informativeText = "\(files) imported photo\(files == 1 ? "" : "s") "
            + "remain\(files == 1 ? "s" : "") in \(tilde(folder))."
        kept.addButton(withTitle: "Show in Finder")
        kept.addButton(withTitle: "OK")
        if kept.runModal() == .alertFirstButtonReturn {
            NSWorkspace.shared.selectFile(nil, inFileViewerRootedAtPath: folder)
        }
    }

    func showOpenCatalogueInFinder() {
        guard let open else { return }
        NSWorkspace.shared.selectFile(nil, inFileViewerRootedAtPath: open.path)
    }

    // MARK: Drops (CAT-5)

    /// "Imported photos" / "Linked photos" for the catalogue's own two
    /// locations, nil for any other folder.
    func builtInLocationName(_ location: String) -> String? {
        guard let open, !location.isEmpty else { return nil }
        let folder = URL(fileURLWithPath: location).standardizedFileURL.path
        let root = URL(fileURLWithPath: open.path).standardizedFileURL.path
        if folder == root + "/vurio" { return "Imported photos" }
        if folder == root + "/linked" { return "Linked photos" }
        return nil
    }

    /// Files and folders were dropped on the window: one question for the
    /// whole drop, then the server does it.
    func handleDrop(_ urls: [URL]) {
        guard !urls.isEmpty else { return }
        guard let open else {
            Self.inform("No catalogue is open", "Open or create a catalogue first.")
            return
        }
        let folders = urls.filter { $0.hasDirectoryPath }.count
        let files = urls.count - folders
        var what: [String] = []
        if files > 0 { what.append("\(files) file\(files == 1 ? "" : "s")") }
        if folders > 0 { what.append("\(folders) folder\(folders == 1 ? "" : "s")") }

        let alert = NSAlert()
        alert.messageText = "Add \(what.joined(separator: " and ")) to “\(open.name)”?"
        alert.informativeText = "Import copies the photos into the catalogue, sorted into one folder per day. "
            + "The originals stay where they are, untouched.\n\n"
            + "Link leaves the photos where they are and adds them to the catalogue from there"
            + (folders > 0 ? "; a folder is scanned as a location from now on." : ".")
        alert.addButton(withTitle: "Import")
        alert.addButton(withTitle: "Link")
        alert.addButton(withTitle: "Cancel")
        let choice = alert.runModal()
        guard choice != .alertThirdButtonReturn else { return }
        let link = choice == .alertSecondButtonReturn

        MessageCenter.shared.post(link ? "Linking…" : "Importing…", duration: 600)
        Task {
            guard let client = VurioGrpcClient.shared.catalogue else { return }
            // A large import copies for a while; the usual few seconds do
            // not apply.
            var options = client.defaultCallOptions
            options.timeLimit = .timeout(.hours(6))
            let reply = try? await client.addToCatalogue(.with {
                $0.paths = urls.map(\.path)
                $0.link = link
            }, callOptions: options)
            MessageCenter.shared.dismiss()
            guard let reply, reply.success else {
                Self.inform(link ? "Nothing was linked" : "Nothing was imported",
                            reply?.errorMessage ?? "The server did not answer.")
                return
            }
            self.report(reply, link: link)
            NotificationCenter.default.post(name: .catalogueContentsChanged, object: nil)
        }
    }

    private func report(_ reply: Vurio_Dedup_AddToCatalogueResponse, link: Bool) {
        func count(_ n: Int32, _ one: String, _ many: String) -> String { "\(n) \(n == 1 ? one : many)" }
        var done: [String] = []
        if reply.imported > 0 { done.append(count(reply.imported, "photo imported", "photos imported")) }
        if reply.linked > 0 { done.append(count(reply.linked, "photo linked", "photos linked")) }
        if reply.foldersLinked > 0 { done.append(count(reply.foldersLinked, "folder added", "folders added")) }
        if reply.alreadyPresent > 0 { done.append(count(reply.alreadyPresent, "was already there", "were already there")) }
        if done.isEmpty { done.append(link ? "Nothing was linked" : "Nothing was imported") }
        let summary = done.joined(separator: ", ")

        // Nothing left out: a line in the status bar is enough.
        if reply.skipped.isEmpty && reply.failed.isEmpty {
            MessageCenter.shared.post(summary)
            return
        }
        var lines: [String] = []
        if !reply.skipped.isEmpty {
            lines.append("Skipped, not photos the catalogue takes (\(reply.skipped.count)):")
            lines += reply.skipped.prefix(12).map { "  " + ($0 as NSString).lastPathComponent }
            if reply.skipped.count > 12 { lines.append("  … and \(reply.skipped.count - 12) more") }
        }
        if !reply.failed.isEmpty {
            if !lines.isEmpty { lines.append("") }
            lines.append("Failed (\(reply.failed.count)):")
            lines += reply.failed.prefix(12).map { "  " + $0 }
            if reply.failed.count > 12 { lines.append("  … and \(reply.failed.count - 12) more") }
        }
        Self.inform(summary, lines.joined(separator: "\n"))
    }

    // MARK: A catalogue that would not open

    private func presentLaunchState() {
        if let raw = ProcessInfo.processInfo.environment[Self.deletedNoticeKey] {
            unsetenv(Self.deletedNoticeKey)
            let parts = raw.components(separatedBy: "\t")
            if parts.count == 3, let files = Int(parts[0]) {
                Self.presentKept(name: parts[2], files: files, folder: parts[1])
            }
        }
        guard let current else { return }
        if current.open {
            if !current.notice.isEmpty {
                Self.inform("Something did not go through", current.notice)
            }
            return
        }
        presentProblem(current)
    }

    /// The server is running on an empty stand-in. Nothing else in the app
    /// is of use until a catalogue is open, so this stays up until one is
    /// chosen (or the user quits).
    private func presentProblem(_ state: Vurio_Dedup_CurrentCatalogue) {
        let wanted = state.catalogue
        let canLocate = !wanted.id.isEmpty && ["missing", "not_a_catalogue", "wrong_catalogue"].contains(state.problem)
        let others = catalogues.filter { $0.id != wanted.id && $0.available }
        // The default's folder is gone (deleted, or moved and not found).
        // The user is asked to locate it here, once: the catalogue they
        // open or create instead becomes the default, so the next launch
        // opens that one and does not ask about the lost folder again.
        // A default that is merely open elsewhere stays the default.
        let replacesDefault = wanted.isDefault && state.problem != "in_use"

        let alert = NSAlert()
        alert.alertStyle = .warning
        alert.messageText = state.problem == "in_use"
            ? "Catalogue “\(wanted.name)” is already open"
            : "Catalogue “\(wanted.name)” could not be opened"
        var text = state.detail
        if canLocate { text += "\n\nIf you moved its folder, locate it." }
        if replacesDefault {
            text += "\n\nIf you open or create another catalogue instead, it becomes the default and Vurio opens it from now on."
        }
        alert.informativeText = text

        var actions: [() -> Void] = []
        if canLocate {
            alert.addButton(withTitle: "Locate…")
            actions.append { [weak self] in self?.locate(wanted, then: state) }
        }
        if !others.isEmpty {
            alert.addButton(withTitle: "Open Another…")
            actions.append { [weak self] in self?.chooseAnother(others, then: state, asDefault: replacesDefault) }
        }
        alert.addButton(withTitle: "New Catalogue…")
        actions.append { [weak self] in self?.newCatalogue(asDefault: replacesDefault) }
        alert.addButton(withTitle: "Quit")
        actions.append { NSApplication.shared.terminate(nil) }

        let index = alert.runModal().rawValue - NSApplication.ModalResponse.alertFirstButtonReturn.rawValue
        if index >= 0 && index < actions.count { actions[index]() }
    }

    private func locate(_ wanted: Vurio_Dedup_Catalogue, then state: Vurio_Dedup_CurrentCatalogue) {
        guard let folder = Self.chooseFolder(title: "Where is the folder of “\(wanted.name)”?", prompt: "This Is It") else {
            presentProblem(state)
            return
        }
        Task {
            guard let client = VurioGrpcClient.shared.catalogue else { return }
            let reply = try? await client.locateCatalogue(.with {
                $0.id = wanted.id
                $0.folder = folder
            })
            guard let reply, reply.success else {
                Self.inform("That is not the catalogue's folder", reply?.errorMessage ?? "The server did not answer.")
                self.presentProblem(state)
                return
            }
            if reply.restarting { Self.relaunch() } else { await self.openCatalogue(id: wanted.id) }
        }
    }

    /// Settings: a catalogue in the list whose folder is gone, while another
    /// one is open. Nothing restarts; the list just gets its folder back.
    func locateCatalogue(_ wanted: Vurio_Dedup_Catalogue) {
        guard let folder = Self.chooseFolder(title: "Where is the folder of “\(wanted.name)”?", prompt: "This Is It") else { return }
        Task {
            guard let client = VurioGrpcClient.shared.catalogue else { return }
            let reply = try? await client.locateCatalogue(.with {
                $0.id = wanted.id
                $0.folder = folder
            })
            guard let reply, reply.success else {
                Self.inform("That is not the catalogue's folder", reply?.errorMessage ?? "The server did not answer.")
                return
            }
            if reply.restarting { Self.relaunch() } else { await self.refresh() }
        }
    }

    private func chooseAnother(_ others: [Vurio_Dedup_Catalogue], then state: Vurio_Dedup_CurrentCatalogue,
                               asDefault: Bool) {
        let popup = NSPopUpButton(frame: NSRect(x: 0, y: 0, width: 300, height: 26))
        popup.addItems(withTitles: others.map(\.name))
        let alert = NSAlert()
        alert.messageText = "Open Catalogue"
        alert.accessoryView = popup
        alert.addButton(withTitle: "Open")
        alert.addButton(withTitle: "Back")
        guard alert.runModal() == .alertFirstButtonReturn, popup.indexOfSelectedItem >= 0 else {
            presentProblem(state)
            return
        }
        let id = others[popup.indexOfSelectedItem].id
        Task {
            if asDefault { await self.makeDefaultQuietly(id: id) }
            await self.openCatalogue(id: id)
        }
    }

    // MARK: Helpers

    /// Start the app again in this same process slot. Whatever launched the
    /// app (the restart script, which takes the server down when the app
    /// exits) keeps seeing one app that never left.
    static func relaunch(discoveryWindow: Int? = nil) {
        if let discoveryWindow {
            setenv("VURIO_DISCOVERY_WINDOW", "\(discoveryWindow)", 1)
        } else {
            unsetenv("VURIO_DISCOVERY_WINDOW")
        }
        let path = Bundle.main.executablePath ?? CommandLine.arguments[0]
        var argv: [UnsafeMutablePointer<CChar>?] = CommandLine.arguments.map { strdup($0) }
        argv.append(nil)
        // Nothing of this run's connections may leak into the next.
        for fd in 3..<getdtablesize() { _ = fcntl(fd, F_SETFD, FD_CLOEXEC) }
        execv(path, &argv)
        // Only reached when the process could not be replaced.
        inform("Vurio could not restart", "Quit and open it again to use the other catalogue.")
        NSApplication.shared.terminate(nil)
    }

    private static func chooseFolder(title: String, prompt: String) -> String? {
        let panel = NSOpenPanel()
        panel.message = title
        panel.prompt = prompt
        panel.canChooseDirectories = true
        panel.canChooseFiles = false
        panel.canCreateDirectories = true
        panel.allowsMultipleSelection = false
        return panel.runModal() == .OK ? panel.url?.path : nil
    }

    private static func inform(_ title: String, _ text: String) {
        let alert = NSAlert()
        alert.messageText = title
        alert.informativeText = text
        alert.addButton(withTitle: "OK")
        alert.runModal()
    }

    static func tilde(_ path: String) -> String {
        (path as NSString).abbreviatingWithTildeInPath
    }
}

/// The Catalogue menu.
struct CatalogueCommands: Commands {
    @ObservedObject var model: CatalogueModel

    var body: some Commands {
        CommandMenu("Catalogue") {
            Button("New Catalogue…") { model.newCatalogue() }
            Menu("Open") {
                ForEach(model.catalogues, id: \.id) { catalogue in
                    Button((catalogue.current ? "✓ " : "") + catalogue.name + (catalogue.available ? "" : " (missing)")) {
                        Task { await model.openCatalogue(id: catalogue.id) }
                    }
                    .disabled(catalogue.current)
                }
            }
            Divider()
            Button("Rename…") { model.renameOpenCatalogue() }.disabled(model.open == nil)
            Button("Move…") { model.moveOpenCatalogue() }.disabled(model.open == nil)
            Button("Show in Finder") { model.showOpenCatalogueInFinder() }.disabled(model.open == nil)
            Divider()
            Button("Delete…") { model.deleteOpenCatalogue() }.disabled(model.open == nil)
        }
    }
}

extension Notification.Name {
    /// CAT-5: a drop added photos or locations; lists that show them reload.
    static let catalogueContentsChanged = Notification.Name("CatalogueContentsChanged")
}

/// CAT-5: files and folders dropped anywhere on the window go to the open
/// catalogue. The app's own drags carry text, not files, and pass through.
struct CatalogueDropTarget: ViewModifier {
    @State private var targeted = false

    func body(content: Content) -> some View {
        content
            .overlay {
                if targeted {
                    RoundedRectangle(cornerRadius: 10)
                        .strokeBorder(Theme.textAccent, style: StrokeStyle(lineWidth: 3, dash: [10, 6]))
                        .background(Theme.textAccent.opacity(0.08))
                        .padding(6)
                        .allowsHitTesting(false)
                }
            }
            .onDrop(of: [.fileURL], isTargeted: $targeted) { providers in
                let group = DispatchGroup()
                let lock = NSLock()
                var urls: [URL] = []
                for provider in providers where provider.canLoadObject(ofClass: URL.self) {
                    group.enter()
                    _ = provider.loadObject(ofClass: URL.self) { url, _ in
                        if let url, url.isFileURL {
                            lock.lock()
                            urls.append(url)
                            lock.unlock()
                        }
                        group.leave()
                    }
                }
                // After the drop has returned: the question is a modal
                // dialog and must not hold up the drag session.
                group.notify(queue: .main) {
                    let sorted = urls.sorted { $0.path < $1.path }
                    Task { @MainActor in CatalogueModel.shared.handleDrop(sorted) }
                }
                return !providers.isEmpty
            }
    }
}

import SwiftUI
import AppKit
import Combine

/// Owns the two duplicates-tab view models (BINNED groups, VU days) and every
/// cross-cutting reconciliation rule that used to live as `onReceive` blocks
/// on `VurioDuplicatesView`: config saves, cache clears, volume mount/unmount,
/// media-location deregistration, and the embedded viewer's eject broadcasts.
/// The view keeps only SwiftUI-lifecycle shims (`.task`, `.onChange`, the
/// confirmation alert) that call the named methods here.
@MainActor
final class DuplicatesCoordinator: ObservableObject {
    let binned = DuplicatesViewModel()
    let days = AllDaysViewModel()

    private weak var appState: AppState?
    /// Mirrors the view's `showAllMode` (VU = true, BINNED = false); kept in
    /// sync via `initialLoad`/`modeChanged` so notification handlers can make
    /// mode-dependent decisions.
    private(set) var isAllMode = false
    private var cancellables: Set<AnyCancellable> = []

    init() {
        // The view holds only the coordinator as a StateObject; re-emit the
        // children's invalidations so its reads of binned/days state stay live.
        binned.objectWillChange
            .sink { [weak self] _ in self?.objectWillChange.send() }
            .store(in: &cancellables)
        days.objectWillChange
            .sink { [weak self] _ in self?.objectWillChange.send() }
            .store(in: &cancellables)

        subscribe(NotificationCenter.default, .viewerEjectStatusChanged) { [weak self] note in
            guard let filePath = note.userInfo?["filePath"] as? String,
                  let isEjected = note.userInfo?["isEjected"] as? Bool else { return }
            self?.viewerChangedEjectState(filePath: filePath, isEjected: isEjected)
        }
        // ADJ-2: an edit landed (this client or a server-side import).
        subscribe(NotificationCenter.default, .adjustmentsChanged) { [weak self] note in
            guard let filePath = note.userInfo?["filePath"] as? String,
                  let revision = note.userInfo?["renderRevision"] as? Int else { return }
            let w = note.userInfo?["displayWidth"] as? Int ?? 0
            let h = note.userInfo?["displayHeight"] as? Int ?? 0
            self?.adjustmentsChanged(filePath: filePath, revision: Int32(revision),
                                     displayWidth: Int32(w), displayHeight: Int32(h))
        }
        // EJECT-FOLD-1: the fold setting changed, or the viewer restored a
        // day's folded photos: which tiles show is the server's to say.
        subscribe(NotificationCenter.default, .ejectFoldChanged) { [weak self] note in
            // Our own fold or unfold has taken the server's rows already.
            guard let self, (note.object as AnyObject?) !== self else { return }
            await self.days.reloadLoadedPages()
            await self.binned.reloadLoadedPages()
        }
        subscribe(NotificationCenter.default, .configSaved) { [weak self] _ in
            await self?.configSaved()
        }
        subscribe(NotificationCenter.default, .cachesCleared) { [weak self] _ in
            await self?.reloadLoadedPages()
        }
        subscribe(NotificationCenter.default, .mediaLocationDeregistered) { [weak self] _ in
            await self?.mediaLocationDeregistered()
        }
        // CAT-5: a drop added photos (imported or linked). VU lists its days
        // again, so they show without a trip to another tab.
        subscribe(NotificationCenter.default, .catalogueContentsChanged) { [weak self] _ in
            await self?.catalogueContentsChanged()
        }
        // Volume events: re-fetch loaded pages so files flip between connected
        // and disconnected (Locate mask) without waiting for a scroll, and
        // rescan the ejected bins (bins can live on the affected volume).
        subscribe(NSWorkspace.shared.notificationCenter, NSWorkspace.didMountNotification) { [weak self] _ in
            await self?.volumesChanged()
        }
        subscribe(NSWorkspace.shared.notificationCenter, NSWorkspace.didUnmountNotification) { [weak self] _ in
            await self?.volumesChanged()
        }
        // OFFLINE-1: the server's own watcher. The notifications above are
        // about this Mac's volumes; when the server runs on another machine
        // only it knows that one of its volumes came or went. With a local
        // server the two would say the same thing twice.
        subscribe(NotificationCenter.default, .mediaAvailabilityChanged) { [weak self] _ in
            guard !VurioGrpcClient.shared.isServerLocal else { return }
            await self?.volumesChanged()
        }
    }

    private func subscribe(_ center: NotificationCenter, _ name: Notification.Name,
                           handler: @escaping @MainActor (Notification) async -> Void) {
        center.publisher(for: name)
            .sink { note in
                Task { @MainActor in await handler(note) }
            }
            .store(in: &cancellables)
    }

    // MARK: - View lifecycle entry points

    /// STATE-1: each scroll of either list is remembered as the row at the
    /// top (its day or group, and its row as a hint) and how far into it.
    func rememberScrolls(vu: ScrollAnchorHandle) {
        vu.onScroll = { [weak self, weak vu] in
            guard let self, let top = vu?.anchor() else { return }
            let key = top.index < self.days.days.count ? (self.days.days[top.index].day?.day ?? "") : ""
            SessionState.shared.update {
                $0.vu.topKey = key
                $0.vu.topIndex = top.index
                $0.vu.offsetIntoRow = Double(top.offsetIntoRow)
            }
        }
        let handle = binned.anchorHandle
        handle.onScroll = { [weak self, weak handle] in
            guard let self, let top = handle?.anchor() else { return }
            let key = top.index < self.binned.groups.count ? (self.binned.groups[top.index].group?.groupID ?? "") : ""
            SessionState.shared.update {
                $0.binned.topKey = key
                $0.binned.topIndex = top.index
                $0.binned.offsetIntoRow = Double(top.offsetIntoRow)
            }
        }
    }

    /// The view's `.task`: wire up, fetch settings, load initial data, then
    /// stay on the streamed-updates subscription (runs until view teardown).
    func initialLoad(appState: AppState, isAllMode: Bool) async {
        self.appState = appState
        self.isAllMode = isAllMode
        binned.setup(appState: appState)
        await binned.fetchSettings()
        if binned.totalGroups != appState.duplicateGroupsCount {
            binned.totalGroups = appState.duplicateGroupsCount
        }
        if binned.groups.isEmpty || binned.groups.count != binned.totalGroups {
            await binned.refresh()
        }
        // Load the first binned page even in ALL mode so the global
        // Eject/Restore buttons reflect eligibility on the VU tab too (they
        // inspect loaded groups).
        binned.triggerLoadPage(0)
        if isAllMode && days.days.isEmpty {
            await days.refresh()
        }
        await binned.listenForUpdates()
    }

    /// Entering a mode reconciles its data: ALL loads (or reloads) its day
    /// pages; returning to BINNED re-fetches loaded pages so ejects done in
    /// ALL mode are reflected.
    func modeChanged(isAll: Bool) {
        isAllMode = isAll
        Task {
            if isAll {
                if days.days.isEmpty {
                    await days.refresh()
                } else {
                    await days.reloadLoadedPages()
                }
            } else {
                await binned.reloadLoadedPages()
            }
        }
    }

    /// The view's `.onChange(of: appState.duplicateGroupsCount)`: track the
    /// server's count in both directions.
    ///
    /// This used to resize only on the empty -> non-empty transition and leave
    /// every later change to the streamed `ADDED`/`DELETED` updates — but the
    /// server never emits them (`setGroupEventCallback` has no caller), so the
    /// list froze at whatever count arrived first. During a scan that is a
    /// handful of groups out of thousands.
    func duplicateGroupsCountChanged(to newCount: Int32) {
        binned.setTotalGroups(newCount)
    }

    /// Bulk eject confirmed in the alert; ALL mode reconciles its rows after.
    func performBulkEject() {
        Task {
            await binned.handleBulkEject()
            if isAllMode { await days.reloadLoadedPages() }
        }
    }

    /// VU: eject (or restore) the photos at `paths`, any photo, not only a
    /// duplicate. The loaded rows of both tabs follow at once.
    func setEjected(_ isEjected: Bool, paths: [String]) {
        guard !paths.isEmpty, !binned.isProcessing else { return }
        Task {
            guard let client = VurioGrpcClient.shared.duplicates else { return }
            let verb = isEjected ? "Eject" : "Restore"
            do {
                let ok: Bool, failed: Int32, skipped: Int32, message: String
                if isEjected {
                    let res = try await client.ejectDuplicates(.with { $0.filePaths = paths })
                    (ok, failed, skipped, message) = (res.success, res.failureCount, res.skippedUnavailable, res.errorMessage)
                } else {
                    let res = try await client.undoEjectDuplicates(.with { $0.filePaths = paths })
                    (ok, failed, skipped, message) = (res.success, res.failureCount, res.skippedUnavailable, res.errorMessage)
                }
                guard ok else {
                    MessageCenter.shared.post("\(verb) failed: \(message)")
                    return
                }
                if failed > 0 || skipped > 0 {
                    // Some did not move (a disconnected drive, a file in
                    // the way): show what the server now holds.
                    MessageCenter.shared.post("\(verb): \(failed + skipped) of \(paths.count) photos could not be moved\(message.isEmpty ? "" : " (\(message))")")
                    await days.reloadLoadedPages()
                    await binned.reloadLoadedPages()
                } else {
                    // Flip the tiles at once, then take the server's rows:
                    // an ejected file has a new path.
                    days.applyEjectionState(paths, isEjected: isEjected)
                    for path in paths { markBinned(path, isEjected: isEjected) }
                    await days.reloadLoadedPages()
                }
                NotificationCenter.default.post(name: .ejectedBinsChanged, object: nil)
                await appState?.fetchStatus()
            } catch {
                MessageCenter.shared.post("\(verb) error: \(error.localizedDescription)")
            }
        }
    }

    /// EJECT-FOLD-1: days whose folded ejected photos are being restored.
    @Published private(set) var restoringFoldedDays: Set<String> = []

    /// VU: restore every folded ejected photo of `day` (its tail tile).
    func restoreFolded(day: String) {
        guard !restoringFoldedDays.contains(day), !binned.isProcessing else { return }
        restoringFoldedDays.insert(day)
        Task {
            defer { restoringFoldedDays.remove(day) }
            guard let client = VurioGrpcClient.shared.duplicates else { return }
            do {
                let res = try await client.restoreDayEjected(.with { $0.day = day })
                if !res.success {
                    MessageCenter.shared.post("Restore failed: \(res.errorMessage)")
                } else if res.failureCount > 0 || res.skippedUnavailable > 0 {
                    MessageCenter.shared.post("Restore: \(res.failureCount + res.skippedUnavailable) photos could not be moved back\(res.errorMessage.isEmpty ? "" : " (\(res.errorMessage))")")
                }
                await days.reloadLoadedPages()
                await binned.reloadLoadedPages()
                NotificationCenter.default.post(name: .ejectedBinsChanged, object: nil)
                // A viewer holding this day takes the server's rows too.
                NotificationCenter.default.post(name: .ejectFoldChanged, object: self)
                await appState?.fetchStatus()
            } catch {
                MessageCenter.shared.post("Restore error: \(error.localizedDescription)")
            }
        }
    }

    /// EJECT-FOLD-2: days whose ejected photos are being folded or unfolded.
    @Published private(set) var foldingDays: Set<String> = []

    /// VU: fold the ejected photos of `day` into its tail tile, or put the
    /// folded ones back in the reel. Moves no file; BINNED is unchanged.
    func setFold(day: String, folded: Bool) {
        guard !foldingDays.contains(day), !restoringFoldedDays.contains(day) else { return }
        foldingDays.insert(day)
        Task {
            defer { foldingDays.remove(day) }
            guard let client = VurioGrpcClient.shared.duplicates else { return }
            do {
                let res = try await client.setDayEjectFold(.with { $0.day = day; $0.folded = folded })
                if let note = Self.unfoldDidNotHold(folded: folded, response: res) { MessageCenter.shared.post(note) }
                await days.reloadLoadedPages()
                // The viewer shows the same days.
                NotificationCenter.default.post(name: .ejectFoldChanged, object: self)
            } catch {
                MessageCenter.shared.post("\(folded ? "Fold" : "Unfold") error: \(error.localizedDescription)")
            }
        }
    }

    /// An unfold restarts the delay in Settings. With the delay at nothing
    /// the photos are folded again at once: say so, where the unfold would
    /// otherwise seem to do nothing.
    nonisolated static func unfoldDidNotHold(folded: Bool, response: Vurio_Dedup_SetDayEjectFoldResponse) -> String? {
        guard !folded, response.changed > 0, response.unfoldedEjected == 0, response.foldedEjected > 0 else { return nil }
        return "Ejected photos fold as soon as they are ejected, so they folded again. Set a delay in Settings › Ejected Photos to keep them in the reel."
    }

    private func markBinned(_ filePath: String, isEjected: Bool) {
        for groupIndex in binned.groups.indices {
            if let fileIndex = binned.groups[groupIndex].group?.files.firstIndex(where: { $0.filePath == filePath }) {
                binned.groups[groupIndex].group?.files[fileIndex].isEjected = isEjected
            }
        }
    }

    /// Prompt for the file's new on-disk location, then ask the server to
    /// remap it. The server infers the registered media-location root from the
    /// chosen file, so the user only points at the moved file itself.
    func locateMissingFile(memberPath: String) {
        let panel = NSOpenPanel()
        panel.canChooseFiles = true
        panel.canChooseDirectories = false
        panel.allowsMultipleSelection = false
        panel.message = "Locate \"\((memberPath as NSString).lastPathComponent)\" in its new location"
        panel.prompt = "Locate"

        if panel.runModal() == .OK, let locatedPath = panel.url?.path {
            Task {
                await binned.locateMissingFile(memberPath: memberPath, locatedPath: locatedPath)
                if isAllMode { await days.reloadLoadedPages() }
            }
        }
    }

    // MARK: - Notification reconciliation

    /// The embedded viewer (group mode) ejects/restores through its own gRPC
    /// calls; it broadcasts each change so the loaded rows here stay in sync
    /// without a reload.
    private func viewerChangedEjectState(filePath: String, isEjected: Bool) {
        markBinned(filePath, isEjected: isEjected)
        days.applyEjectionState([filePath], isEjected: isEjected)
        // Bin rescan not needed here: the viewer's own eject path posts
        // .ejectedBinsChanged, which AppState observes.
    }

    private func adjustmentsChanged(filePath: String, revision: Int32, displayWidth: Int32, displayHeight: Int32) {
        for groupIndex in binned.groups.indices {
            guard let fileIndex = binned.groups[groupIndex].group?.files.firstIndex(where: { $0.filePath == filePath }),
                  var file = binned.groups[groupIndex].group?.files[fileIndex] else { continue }
            guard file.renderRevision != revision || file.displayWidth != displayWidth else { continue }
            file.renderRevision = revision
            if displayWidth > 0, displayHeight > 0 {
                file.displayWidth = displayWidth
                file.displayHeight = displayHeight
            }
            file.cachedThumbnails = []
            file.cachedThumbnailPath = ""
            binned.groups[groupIndex].group?.files[fileIndex] = file
        }
        days.applyAdjustments(filePath: filePath, renderRevision: revision,
                              displayWidth: displayWidth, displayHeight: displayHeight)
    }

    private func configSaved() async {
        if let appState { binned.setup(appState: appState) }
        await binned.fetchSettings()
    }

    /// Server caches were wiped (or a volume event changed availability):
    /// re-fetch loaded rows so server-computed fields update in place.
    private func reloadLoadedPages() async {
        await binned.reloadLoadedPages()
        await days.reloadLoadedPages()
    }

    /// CAT-5: photos were added to the open catalogue by a drop. The day
    /// list is fetched again (a new day is a new row, which re-fetching the
    /// loaded pages would not add), now and once more shortly after, when
    /// the server has read the new files' dates and made their thumbnails.
    private func catalogueContentsChanged() async {
        await days.refresh()
        await binned.reloadLoadedPages()
        try? await Task.sleep(nanoseconds: 4_000_000_000)
        await days.reloadLoadedPages()
    }

    private func volumesChanged() async {
        await reloadLoadedPages()
        await appState?.rescanEjectedBins()
    }

    private func mediaLocationDeregistered() async {
        guard let appState else { return }
        await appState.fetchStatus()
        binned.totalGroups = appState.duplicateGroupsCount
        if binned.totalGroups == 0 {
            binned.groups = []
        } else {
            await binned.refresh()
        }
        if isAllMode {
            await days.refresh()
        } else {
            // Drop stale day data; it reloads on the next switch to ALL.
            days.days = []
            days.totalDays = 0
        }
    }
}

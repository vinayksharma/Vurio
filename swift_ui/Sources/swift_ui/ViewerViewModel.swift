import SwiftUI
import GRPC

extension Notification.Name {
    /// Posted by the embedded viewer after a successful eject/restore so the
    /// persistent VU/BINNED views reconcile their loaded rows without a reload.
    /// userInfo: ["filePath": String, "isEjected": Bool]
    static let viewerEjectStatusChanged = Notification.Name("ViewerEjectStatusChanged")
}

/// What an embedded viewer should display. Produced by a double-click in
/// VU/BINNED, which slides that tab's viewer in over the grid.
enum ViewerContent {
    /// Library timeline anchored at the double-clicked image's day. The anchor
    /// index is the day's global offset (0 = newest), i.e. its VU row index —
    /// so it only addresses the same day when the viewer pages the day list
    /// with the SAME search filter VU was showing. `searchQuery` carries it
    /// (empty = unfiltered library), and the ai/xf toggles ride along too —
    /// they reshape the server-filtered day list, so omitting them lands
    /// the anchor offset on a different day with unfiltered files.
    case timeline(anchorDayIndex: Int, file: Vurio_Dedup_DayFile, searchQuery: String,
                  searchIncludeAi: Bool, searchIncludeExif: Bool,
                  searchIncludeFace: Bool = true,
                  filterClusterId: Int32 = 0)
    /// A duplicate group from BINNED, opened at the double-clicked member.
    case group(Vurio_Dedup_DuplicateGroup, selectedIndex: Int)
}

struct ViewerRequest: Identifiable, Equatable {
    let id = UUID()
    let content: ViewerContent
    /// STATE-1: what to put back once the photograph is up (the strip's
    /// selection, zoom and pan, the adjustments panel); nil for a
    /// double-click.
    var restore: SessionSnapshot.Viewer? = nil
    static func == (lhs: ViewerRequest, rhs: ViewerRequest) -> Bool { lhs.id == rhs.id }
}

/// One image in the viewer strip, unified over DayFile (timeline) and
/// DuplicateFile (group) shapes.
struct ViewerImage: Identifiable, Equatable {
    let id: String
    let filePath: String
    var isEjected: Bool
    let isAvailable: Bool
    let isRepresentative: Bool
    // THUMB-1: server-supplied display geometry (0 = unknown -> square tile).
    // ADJ-2: post-edit; updated in place when the file's edits change.
    var displayWidth: Int32
    var displayHeight: Int32
    // ADJ-2: the file's render revision (0 = no edits); part of every
    // thumbnail cache key so an edited image never shows a pre-edit tile.
    var renderRevision: Int32
    // ADJ-2: the server's bucket list is for the revision the row was
    // fetched at; cleared when the revision changes so the tile goes
    // through GetThumbnail (which resolves the current one).
    var cachedThumbnails: [Vurio_Dedup_CachedThumbnail] // STRIP-2
    var cachedThumbnailPath: String
    // PLACE-1: "Fairy Falls · Yellowstone National Park · Wyoming"; empty
    // when the file has no GPS fix or no name resolved yet.
    let placeLabel: String

    init(_ file: Vurio_Dedup_DayFile) {
        id = file.id
        filePath = file.filePath
        cachedThumbnailPath = file.cachedThumbnailPath
        cachedThumbnails = file.cachedThumbnails
        isEjected = file.isEjected
        isAvailable = file.isAvailable
        isRepresentative = file.isRepresentative
        displayWidth = file.displayWidth
        displayHeight = file.displayHeight
        renderRevision = file.renderRevision
        placeLabel = file.placeLabel
    }

    init(_ file: Vurio_Dedup_DuplicateFile) {
        id = file.id
        filePath = file.filePath
        cachedThumbnailPath = file.cachedThumbnailPath
        cachedThumbnails = file.cachedThumbnails
        isEjected = file.isEjected
        isAvailable = file.isAvailable
        isRepresentative = file.isRepresentative
        displayWidth = file.displayWidth
        displayHeight = file.displayHeight
        renderRevision = file.renderRevision
        placeLabel = "" // DuplicateFile does not carry a place (BINNED view)
    }
}

/// Strip entries: image tiles interleaved (in timeline mode) with DSEG7 day
/// stamps at each day boundary.
enum ViewerItem: Identifiable, Equatable {
    case stamp(day: String)
    case image(ViewerImage)
    /// The end of a day's stretch of the strip: where the day's folded
    /// ejected photos and the control that folds the others are drawn.
    case tail(day: String)

    var id: String {
        switch self {
        case .stamp(let day): return "stamp-\(day)"
        case .tail(let day): return "tail-\(day)"
        case .image(let image): return image.id
        }
    }
}

/// Data model for an embedded viewer. Group mode holds a BINNED group verbatim;
/// timeline mode keeps a contiguous window of whole days (newest day first,
/// files ascending by taken time within a day — VU's reading order flattened
/// horizontally) and grows it at either end as the strip scrolls.
@MainActor
final class ViewerViewModel: ObservableObject {
    struct ScrollTarget: Equatable {
        let id: String
        let anchor: UnitPoint
        let animated: Bool
        // Distinguishes consecutive targets with the same id so onChange fires.
        private let token = UUID()
    }

    @Published var items: [ViewerItem] = []
    @Published var selectedID: String?

    /// Scroll the strip so the photo in view is at its centre.
    func revealSelected() {
        guard let id = selectedID else { return }
        scrollTarget = ScrollTarget(id: id, anchor: .center, animated: true)
    }
    /// CHAIN-7d: the strip's multi-selection (image ids), beside the
    /// current photo. ⌘-click toggles (the current photo joins the first
    /// time), ⇧-click extends from the current photo, ⌘A takes every tile,
    /// Esc clears. Recipes and exports act on it when it holds two or more.
    @Published var selection: Set<String> = []
    @Published private(set) var isGroupMode = false
    @Published private(set) var isLoading = false
    /// The last timeline load ended without producing anything because the
    /// FETCH failed, not because the library is empty. The two look identical
    /// on screen otherwise, and "nothing to display" is a lie when the server
    /// was merely busy — so the empty state reads as a failure and offers a
    /// retry instead. Cancellation (the viewer was closed mid-load) does not
    /// set it: nobody is left looking at that state.
    @Published private(set) var loadFailed = false
    /// Photos being restored; their tiles show progress.
    @Published private(set) var restoringIDs: Set<String> = []
    /// Ejected here, not yet confirmed by the server.
    private var pendingEjects: Set<String> = []
    private var ejectChain: Task<Void, Never>?
    /// Consumed by the strip's ScrollViewReader, then cleared.
    @Published var scrollTarget: ScrollTarget?

    // Timeline window: `days` is contiguous, days[0] is day index `windowStart`
    // (0 = newest day in the library).
    private var days: [Vurio_Dedup_DayGroup] = []
    /// Search filter the timeline is paging under; every day fetch repeats it so
    /// the viewer's day offsets stay aligned with VU's filtered day list.
    private var searchQuery = ""
    private var searchIncludeAi = true
    private var searchIncludeExif = true
    private var searchIncludeFace = true
    private var filterClusterId: Int32 = 0
    private var windowStart = 0
    private var totalDays: Int32 = 0
    private var loadingNewer = false
    private var loadingOlder = false
    private var handledRequestID: UUID?
    /// STATE-1: the group on show in group mode.
    private var groupID = ""

    /// STATE-1: what finds the photograph's place again: its day in the
    /// timeline, its group's id in a group.
    func sessionKey(ofFile filePath: String) -> String {
        if isGroupMode { return groupID }
        return days.first { day in day.files.contains { $0.filePath == filePath } }?.day ?? ""
    }

    /// STATE-1: the strip's selection as it was left; paths no longer in
    /// the strip are dropped.
    func restoreSelection(paths: [String]) {
        guard paths.count > 1 else { return }
        let wanted = Set(paths)
        let ids = Set(images.filter { wanted.contains($0.filePath) }.map(\.id))
        if ids.count > 1 { selection = ids }
    }
    /// The request currently on screen, so `retry()` can re-run it.
    private var lastRequest: ViewerRequest?
    /// Set by `fetchDays` when the failure was a cancellation rather than a
    /// real error, so `load` can tell the retry state from a teardown.
    private var lastFetchCancelled = false

    /// Days fetched per window-growth request. Whole days are fetched
    /// (filesPerDay = 0) so the strip is a gapless timeline.
    private let dayPage: Int32 = 3

    var images: [ViewerImage] {
        items.compactMap {
            if case .image(let image) = $0 { return image }
            return nil
        }
    }

    var selectedImage: ViewerImage? {
        images.first { $0.id == selectedID }
    }

    /// Unit counts driving the strip's virtual scrollbar: in group mode every
    /// image is loaded; in timeline mode the units are days, with unloaded
    /// days estimated at the average loaded-day width and `leading` counting
    /// the days that exist before the loaded window.
    var scrollbarUnits: (total: Int, loaded: Int, leading: Int) {
        if isGroupMode {
            let count = images.count
            return (count, count, 0)
        }
        return (Int(totalDays), days.count, windowStart)
    }

    var canLoadNewer: Bool { !isGroupMode && !items.isEmpty && windowStart > 0 }
    var canLoadOlder: Bool { !isGroupMode && !items.isEmpty && windowStart + days.count < Int(totalDays) }
    // Sentinel ids change with the window bounds so each growth re-arms onAppear.
    var newerSentinelID: String { "newer-\(windowStart)" }
    var olderSentinelID: String { "older-\(windowStart + days.count)" }

    func load(_ request: ViewerRequest) async {
        guard request.id != handledRequestID else { return }
        handledRequestID = request.id
        lastRequest = request
        loadFailed = false

        switch request.content {
        case .group(let group, let selectedIndex):
            isGroupMode = true
            groupID = group.groupID
            days = []
            searchQuery = ""
            searchIncludeAi = true
            searchIncludeExif = true
            searchIncludeFace = true
            filterClusterId = 0
            items = group.files.map { .image(ViewerImage($0)) }
            let selected = group.files.indices.contains(selectedIndex) ? group.files[selectedIndex] : group.files.first
            selectedID = selected?.id
            if let id = selectedID {
                scrollTarget = ScrollTarget(id: id, anchor: .center, animated: false)
            }

        case .timeline(let anchorDayIndex, let file, let query, let includeAi, let includeExif,
                       let includeFace, let clusterId):
            isGroupMode = false
            items = []
            days = []
            searchQuery = query
            searchIncludeAi = includeAi
            searchIncludeExif = includeExif
            searchIncludeFace = includeFace
            filterClusterId = clusterId
            selectedID = nil
            isLoading = true
            defer { isLoading = false }

            // One day of runway on each side of the anchor; the sentinels grow
            // the window from there.
            let start = max(0, anchorDayIndex - 1)
            guard let fetched = await fetchDays(offset: Int32(start), limit: dayPage) else {
                loadFailed = !lastFetchCancelled
                return
            }
            windowStart = start
            days = fetched
            rebuildItems()
            // Anchor on the double-clicked file; if the server's day layout
            // shifted since VU rendered (rescan), or the photograph is gone
            // (STATE-1: one remembered from the last start), fall back to
            // the first image of the day asked for, then to the first image.
            let anchorDay = fetched.indices.contains(anchorDayIndex - start) ? fetched[anchorDayIndex - start] : nil
            let firstOfDay = anchorDay?.files.first { !$0.ejectedFolded }.map(\.filePath)
            let target = images.first { $0.filePath == file.filePath }
                ?? images.first { $0.filePath == firstOfDay } ?? images.first
            selectedID = target?.id
            if let id = selectedID {
                scrollTarget = ScrollTarget(id: id, anchor: .center, animated: false)
            }
        }
    }

    /// Prepend newer days (lower day index) when the leading sentinel appears.
    func loadNewer() async {
        // The leading sentinel is trivially visible the instant the strip
        // mounts (it starts at scroll offset 0, before the initial
        // scroll-to-selection has had a chance to move it) — firing here
        // would prepend days and then re-anchor the viewport at the OLD
        // leading edge, stomping that still-pending center scroll once this
        // fetch resolves. Bailing out while a scroll is outstanding defers
        // the prefetch; the sentinel naturally re-fires onAppear once real
        // scrolling brings it back into view.
        guard canLoadNewer, !loadingNewer, scrollTarget == nil else { return }
        loadingNewer = true
        defer { loadingNewer = false }

        let count = min(Int(dayPage), windowStart)
        let offset = windowStart - count
        guard let fetched = await fetchDays(offset: Int32(offset), limit: Int32(count)) else { return }
        // Keep the viewport stable across the prepend: re-anchor the item that
        // was previously first at the leading edge.
        let previousFirstID = items.first?.id
        windowStart = offset
        days.insert(contentsOf: fetched, at: 0)
        rebuildItems()
        if let id = previousFirstID {
            scrollTarget = ScrollTarget(id: id, anchor: .leading, animated: false)
        }
    }

    /// Append older days (higher day index) when the trailing sentinel appears.
    func loadOlder() async {
        guard canLoadOlder, !loadingOlder else { return }
        loadingOlder = true
        defer { loadingOlder = false }

        let offset = windowStart + days.count
        guard let fetched = await fetchDays(offset: Int32(offset), limit: dayPage) else { return }
        days.append(contentsOf: fetched)
        rebuildItems()
    }

    /// Re-run the load that failed. `handledRequestID` is cleared first
    /// because `load` refuses a request it has already handled.
    func retry() async {
        guard let request = lastRequest, !isLoading else { return }
        handledRequestID = nil
        await load(request)
    }

    func select(_ id: String) {
        guard selectedID != id else { return }
        selectedID = id
    }

    // MARK: - CHAIN-7d: multi-selection

    /// The selection's file paths in strip order.
    var selectionPaths: [String] {
        images.filter { selection.contains($0.id) }.map(\.filePath)
    }

    /// Where a range starts: the tile last clicked plainly or with ⌘, or
    /// the photo that was open when ⇧ was first used. ⇧-click and ⇧-arrow
    /// select from here to where they land, as a list does on a Mac.
    private var selectionAnchor: String?

    private func anchorIndex(in all: [ViewerImage]) -> Int? {
        if let anchor = selectionAnchor, let i = all.firstIndex(where: { $0.id == anchor }) { return i }
        return all.firstIndex { $0.id == selectedID }
    }

    /// The tiles from `a` to `b`, without the ejected ones (there is
    /// nothing to do to one until it is restored).
    private func range(_ a: Int, _ b: Int, in all: [ViewerImage]) -> Set<String> {
        Set(all[min(a, b)...max(a, b)].filter { !$0.isEjected }.map(\.id))
    }

    /// A plain click: this photo alone.
    func selectOnly(_ id: String) {
        selection = []
        selectionAnchor = id
        select(id)
    }

    /// ⌘-click: this tile in or out of the selection.
    func toggleSelection(_ id: String) {
        if selection.isEmpty, let current = selectedID, current != id { selection.insert(current) }
        if selection.contains(id) { selection.remove(id) } else { selection.insert(id) }
        selectionAnchor = id
    }

    /// ⇧-click: the tiles from the anchor to `id` are the selection.
    /// `adding` (⇧⌘-click) keeps what was selected as well.
    func extendSelection(to id: String, adding: Bool = false) {
        let all = images
        guard let to = all.firstIndex(where: { $0.id == id }), let from = anchorIndex(in: all) else { return }
        if selectionAnchor == nil { selectionAnchor = all[from].id }
        selection = (adding ? selection : []).union(range(from, to, in: all))
    }

    func selectAll() { selection = Set(images.map(\.id)) }
    func clearSelection() { selection = [] }

    func selectNext() { step(1) }
    func selectPrevious() { step(-1) }
    /// ⇧-arrow: move to the next photo and select from the anchor to it.
    /// Going back towards the anchor lets tiles go again.
    func extendNext() { step(1, extending: true) }
    func extendPrevious() { step(-1, extending: true) }
    /// ⇧⌘-arrow: the same, all the way to the first or the last photo.
    func extendToStart() { step(-1, extending: true, toEnd: true) }
    func extendToEnd() { step(1, extending: true, toEnd: true) }

    /// Arrow keys pass over ejected photos: there is nothing to show for
    /// one until it is restored. A plain arrow leaves one photo selected.
    private func step(_ delta: Int, extending: Bool = false, toEnd: Bool = false) {
        let all = images
        guard !all.isEmpty else { return }
        let from = all.firstIndex { $0.id == selectedID } ?? 0
        var index = from + delta
        if toEnd {
            index = delta > 0 ? all.count - 1 : 0
            while all.indices.contains(index), all[index].isEjected, index != from { index -= delta }
        } else {
            while all.indices.contains(index), all[index].isEjected { index += delta }
        }
        guard all.indices.contains(index), all[index].id != selectedID else { return }
        if extending {
            let anchor = anchorIndex(in: all) ?? from
            if selectionAnchor == nil { selectionAnchor = all[anchor].id }
            let picked = range(anchor, index, in: all)
            selection = picked.count >= 2 ? picked : []
        } else {
            selection = []
            selectionAnchor = all[index].id
        }
        selectedID = all[index].id
        scrollTarget = ScrollTarget(id: all[index].id, anchor: .center, animated: true)
    }

    /// Eject the selected photo: any photo, opened from VU or from a
    /// group, the representative included. It is marked ejected and the
    /// viewer moves to the next photo that is not ejected (the one before
    /// when nothing follows) at once; the server moves the file in the
    /// background, which can take seconds on a network drive, and a
    /// failure puts the mark back. Returns false when no photo that is not
    /// ejected is left in the strip, so the caller can leave the viewer.
    @discardableResult
    func ejectSelected() -> Bool {
        guard let id = selectedID else { return true }
        return eject(id)
    }

    /// Eject any photo of the strip, the one in view or another (its
    /// tile's own button). The photo in view hands over as described above.
    @discardableResult
    func eject(_ id: String) -> Bool {
        guard let image = images.first(where: { $0.id == id }), !image.isEjected else { return true }
        let path = image.filePath
        selection.remove(id)
        pendingEjects.insert(id)
        applyEjectionState(id, isEjected: true)
        let someLeft = moveOffEjected(id)
        enqueue { [self] in
            var failure: String?
            do {
                if let client = VurioGrpcClient.shared.duplicates {
                    let response = try await client.ejectDuplicates(.with { $0.filePaths = [path] })
                    if !(response.success && response.successCount > 0) {
                        failure = response.errorMessage.isEmpty ? "the photo could not be moved" : response.errorMessage
                    }
                } else {
                    failure = "not connected to the server"
                }
            } catch {
                failure = error.localizedDescription
            }
            pendingEjects.remove(id)
            if let failure {
                applyEjectionState(id, isEjected: false)
                MessageCenter.shared.post("Eject failed: \(failure)")
            }
        }
        return someLeft
    }

    /// Restore an ejected photo, then show it: an ejected file is not at
    /// its place, so there is nothing to show until it is back. Runs after
    /// any eject still on its way.
    func restoreAndSelect(_ id: String) {
        guard let image = images.first(where: { $0.id == id }), image.isEjected, !restoringIDs.contains(id) else { return }
        restoringIDs.insert(id)
        enqueue { [self] in
            defer { restoringIDs.remove(id) }
            do {
                guard let client = VurioGrpcClient.shared.duplicates else { return }
                let response = try await client.undoEjectDuplicates(.with { $0.filePaths = [image.filePath] })
                guard response.success, response.successCount > 0 else {
                    MessageCenter.shared.post("Restore failed: \(response.errorMessage.isEmpty ? "the photo could not be moved back" : response.errorMessage)")
                    return
                }
                applyEjectionState(id, isEjected: false)
                // A photo that was already ejected when the strip was
                // fetched is listed at its place in the bin; take the
                // server's rows so it is shown from where it is now.
                if !isGroupMode, !days.isEmpty,
                   let fetched = await fetchDays(offset: Int32(windowStart), limit: Int32(days.count)), !fetched.isEmpty {
                    days = fetched
                    for pending in pendingEjects { markEjectedInDays(pending, isEjected: true) }
                    rebuildItems()
                }
                guard images.contains(where: { $0.id == id }) else { return }
                selection = []
                selectedID = id
                scrollTarget = ScrollTarget(id: id, anchor: .center, animated: true)
            } catch {
                MessageCenter.shared.post("Restore failed: \(error.localizedDescription)")
            }
        }
    }

    /// EJECT-FOLD-1/2: what the tail of a day's stretch of the strip
    /// shows: how many of the day's ejected photos are folded into the
    /// tile, and how many are still in the strip and a fold would put
    /// away. The second is counted here, not taken from the server: a
    /// photo ejected a moment ago in this strip counts before the server's
    /// rows are fetched again; it is 0 where a fold is not offered.
    func ejectTail(of dayKey: String) -> (folded: Int, unfolded: Int) {
        guard !isGroupMode, let day = days.first(where: { $0.day == dayKey }) else { return (0, 0) }
        let unfolded = canChangeFold ? day.files.filter { $0.isEjected && !$0.ejectedFolded }.count : 0
        return (Int(day.foldedEjected), unfolded)
    }

    /// Folding and unfolding are offered in the timeline, outside a search
    /// and a person filter.
    var canChangeFold: Bool { !isGroupMode && searchQuery.isEmpty && filterClusterId == 0 }

    @Published private(set) var isRestoringFolded = false
    /// The day a fold, unfold or restore-all is running for.
    @Published private(set) var foldBusyDay: String?

    @Published private(set) var isFolding = false

    /// Fold the ejected photos of a day into its tile (they leave the
    /// strip), or put the folded ones back in the strip.
    /// Runs after any eject still on its way, so that one is folded too.
    /// If the fold hides the photo in view, the nearest photo still shown
    /// is selected.
    func setFold(day dayKey: String, folded: Bool) {
        let tail = ejectTail(of: dayKey)
        guard !isFolding, !isRestoringFolded, canChangeFold,
              (folded ? tail.unfolded : tail.folded) > 0 else { return }
        isFolding = true
        foldBusyDay = dayKey
        enqueue { [self] in
            defer { isFolding = false; foldBusyDay = nil }
            do {
                guard let client = VurioGrpcClient.shared.duplicates else { return }
                let response = try await client.setDayEjectFold(.with { $0.day = dayKey; $0.folded = folded })
                if let note = DuplicatesCoordinator.unfoldDidNotHold(folded: folded, response: response) { MessageCenter.shared.post(note) }
                await refetchDaysKeepingSelection()
                NotificationCenter.default.post(name: .ejectFoldChanged, object: self)
            } catch {
                MessageCenter.shared.post("\(folded ? "Fold" : "Unfold") failed: \(error.localizedDescription)")
            }
        }
    }

    /// Take the server's rows for the days held. A selected photo that is
    /// no longer in the strip (folded away) hands the selection to the
    /// nearest photo that is: the next one first, then the one before.
    private func refetchDaysKeepingSelection() async {
        guard !isGroupMode, !days.isEmpty else { return }
        let before = images.map(\.id)
        guard let fetched = await fetchDays(offset: Int32(windowStart), limit: Int32(days.count)), !fetched.isEmpty else { return }
        days = fetched
        for pending in pendingEjects { markEjectedInDays(pending, isEjected: true) }
        rebuildItems()
        let shown = Set(images.map(\.id))
        selection = selection.intersection(shown)
        guard let id = selectedID, !shown.contains(id) else { return }
        let next = Self.nearestShown(to: id, in: before, shown: shown) ?? images.first?.id
        selectedID = next
        if let next {
            scrollTarget = ScrollTarget(id: next, anchor: .center, animated: true)
        }
    }

    /// The id nearest to `id` in `order` that is in `shown`: at equal
    /// distance the later one. nil when `id` is not in `order` or nothing
    /// of `order` is shown.
    nonisolated static func nearestShown(to id: String, in order: [String], shown: Set<String>) -> String? {
        guard let at = order.firstIndex(of: id) else { return nil }
        var distance = 1
        while at + distance < order.count || at - distance >= 0 {
            if at + distance < order.count, shown.contains(order[at + distance]) { return order[at + distance] }
            if at - distance >= 0, shown.contains(order[at - distance]) { return order[at - distance] }
            distance += 1
        }
        return nil
    }

    /// EJECT-FOLD-2: VU or Settings changed what is folded while this
    /// strip was held; take the server's rows. Our own changes are skipped.
    private var foldObserver: NSObjectProtocol?

    func observeFoldChanges() {
        guard foldObserver == nil else { return }
        foldObserver = NotificationCenter.default.addObserver(forName: .ejectFoldChanged, object: nil, queue: .main) { [weak self] note in
            let sender = note.object as AnyObject?
            Task { @MainActor [weak self] in
                guard let self, sender !== self else { return }
                self.enqueue { [weak self] in await self?.refetchDaysKeepingSelection() }
            }
        }
    }

    /// Restore every folded ejected photo of a day. They come back into
    /// the strip at their places; the selection stays.
    func restoreFolded(day dayKey: String) {
        let count = ejectTail(of: dayKey).folded
        guard count > 0, !isRestoringFolded, !isFolding else { return }
        let target = (day: dayKey, count: count)
        isRestoringFolded = true
        foldBusyDay = dayKey
        enqueue { [self] in
            defer { isRestoringFolded = false; foldBusyDay = nil }
            do {
                guard let client = VurioGrpcClient.shared.duplicates else { return }
                let response = try await client.restoreDayEjected(.with { $0.day = target.day })
                if !response.success {
                    MessageCenter.shared.post("Restore failed: \(response.errorMessage.isEmpty ? "the photos could not be moved back" : response.errorMessage)")
                } else if response.failureCount > 0 || response.skippedUnavailable > 0 {
                    MessageCenter.shared.post("Restore: \(response.failureCount + response.skippedUnavailable) of \(target.count) photos could not be moved back")
                }
                if !days.isEmpty,
                   let fetched = await fetchDays(offset: Int32(windowStart), limit: Int32(days.count)), !fetched.isEmpty {
                    days = fetched
                    for pending in pendingEjects { markEjectedInDays(pending, isEjected: true) }
                    rebuildItems()
                }
                NotificationCenter.default.post(name: .ejectFoldChanged, object: self)
            } catch {
                MessageCenter.shared.post("Restore failed: \(error.localizedDescription)")
            }
        }
    }

    /// Server calls for eject and restore run one after another, in the
    /// order they were asked for.
    private func enqueue(_ work: @escaping @MainActor () async -> Void) {
        let previous = ejectChain
        ejectChain = Task { @MainActor in
            await previous?.value
            await work()
        }
    }

    /// Select the nearest photo after `id` that is not ejected, else the
    /// nearest before it. False when the strip holds none.
    private func moveOffEjected(_ id: String) -> Bool {
        let all = images
        guard let current = all.firstIndex(where: { $0.id == id }) else { return all.contains { !$0.isEjected } }
        let next = all[(current + 1)...].first { !$0.isEjected }
            ?? all[..<current].last { !$0.isEjected }
        guard let next else { return false }
        if selectedID == id {
            selection = []
            selectedID = next.id
            scrollTarget = ScrollTarget(id: next.id, anchor: .center, animated: true)
        }
        return true
    }

    /// ADJ-2: the file's edits changed (committed in this viewer or pushed
    /// by the server): re-key its tile and reshape it. Idempotent.
    func applyAdjustments(filePath: String, renderRevision: Int32, displayWidth: Int32, displayHeight: Int32) {
        for index in items.indices {
            guard case .image(var image) = items[index], image.filePath == filePath else { continue }
            guard image.renderRevision != renderRevision
                || image.displayWidth != displayWidth || image.displayHeight != displayHeight else { continue }
            image.renderRevision = renderRevision
            if displayWidth > 0, displayHeight > 0 {
                image.displayWidth = displayWidth
                image.displayHeight = displayHeight
            }
            image.cachedThumbnails = []
            image.cachedThumbnailPath = ""
            items[index] = .image(image)
        }
    }

    /// The timeline's rows, which the strip is rebuilt from when it pages.
    private func markEjectedInDays(_ id: String, isEjected: Bool) {
        for di in days.indices {
            if let fi = days[di].files.firstIndex(where: { $0.id == id }) {
                days[di].files[fi].isEjected = isEjected
            }
        }
    }

    private func applyEjectionState(_ id: String, isEjected: Bool) {
        markEjectedInDays(id, isEjected: isEjected)
        for index in items.indices {
            guard case .image(var image) = items[index], image.id == id else { continue }
            image.isEjected = isEjected
            items[index] = .image(image)
            NotificationCenter.default.post(
                name: .viewerEjectStatusChanged,
                object: nil,
                userInfo: ["filePath": image.filePath, "isEjected": isEjected]
            )
            // Bin contents moved on disk; AppState rescans so the global
            // Restore affordances stay correct.
            NotificationCenter.default.post(name: .ejectedBinsChanged, object: nil)
            return
        }
    }

    private func rebuildItems() {
        var out: [ViewerItem] = []
        for day in days {
            // EJECT-FOLD-1: a folded ejected photo is not in the strip; the
            // day's tail holds the tile that stands for them. A day with
            // only folded photos keeps its stamp and that tile.
            let shown = day.files.filter { !$0.ejectedFolded }
            guard !shown.isEmpty || day.foldedEjected > 0 else { continue }
            out.append(.stamp(day: day.day))
            for file in shown {
                out.append(.image(ViewerImage(file)))
            }
            out.append(.tail(day: day.day))
        }
        items = out
    }

    /// Fetch whole days (all files each) with the same UNAVAILABLE retry the
    /// day view uses for DB pool contention.
    private func fetchDays(offset: Int32, limit: Int32) async -> [Vurio_Dedup_DayGroup]? {
        guard limit > 0 else { return [] }
        lastFetchCancelled = false
        do {
            guard let client = VurioGrpcClient.shared.duplicates else { return nil }
            let request = Vurio_Dedup_GetDayGroupsRequest.with {
                $0.limit = limit
                $0.offset = offset
                $0.filesPerDay = 0 // 0 = every file of each day
                // Must match the filter the day list was paged with, or the
                // offset addresses a different day than the one clicked.
                $0.searchQuery = searchQuery
                $0.searchIncludeAi = searchIncludeAi
                $0.searchIncludeExif = searchIncludeExif
                $0.searchIncludeFace = searchIncludeFace
                $0.filterClusterID = filterClusterId
            }
            let response = try await callWithBusyRetry { try await client.getDayGroups(request) }
            totalDays = response.totalDays
            return response.days
        } catch {
            // User-initiated (viewer open / strip growth) with no auto-retry,
            // so even transient failures surface — but never cancellations.
            if isGrpcCancellation(error) {
                lastFetchCancelled = true
            } else {
                MessageCenter.shared.post("Failed to load timeline days: \(error.localizedDescription)")
            }
            return nil
        }
    }

}

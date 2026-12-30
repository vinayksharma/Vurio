import SwiftUI
import AppKit

/// STATE-1: what the app looked like when it was last used, kept so the next
/// start comes back to it.
///
/// One snapshot per catalogue, in the app's defaults on this Mac (key
/// `state.v1.<catalogue id>`): nothing is written into the catalogue. The
/// snapshot is saved a moment after each change, so a crash or a forced quit
/// loses at most the last half second.
///
/// A place in a list is remembered as the thing at the top (a day, a
/// duplicate group) with its row as a hint, not as a distance: the row is
/// looked up again on the next start, so the place survives a resized window
/// and a library that gained or lost photographs.
struct SessionSnapshot: Codable, Equatable {
    /// "vu", "binned", "people" or "settings".
    var tab = "vu"
    /// The collapsible cards that are open (Settings' sections, the filters).
    var openSections: [String] = []
    var search = Search()
    var vu = ListPlace()
    var binned = ListPlace()
    /// VU: the tile selected by a single click.
    var vuSelectedFile: String?
    /// BINNED: the candidate selected in the selected group.
    var binnedCandidate = 0
    /// The photograph open in the viewer of the tab in front; nil when none.
    var viewer: Viewer?
    /// The window's frame on the screen (`NSStringFromRect`).
    var window: String?

    struct Search: Codable, Equatable {
        var text = ""
        var ai = true
        var exif = true
        var face = true
        /// FACE-3: the person the day list is narrowed to; 0 = none.
        var personID: Int32 = 0
        var personName = ""
        var isEmpty: Bool { text.isEmpty && personID == 0 }
    }

    struct ListPlace: Codable, Equatable {
        /// What stands at the top of the viewport: a day ("YYYY-MM-DD") on
        /// VU, a group id on BINNED. Empty when the row had not loaded.
        var topKey = ""
        /// Its row when saved: where the lookup starts, and the place taken
        /// when the key is gone.
        var topIndex = 0
        /// How far the top row is scrolled past the viewport's top, in points.
        var offsetIntoRow: Double = 0
        /// The selected row, the same way.
        var selectedKey = ""
        var selectedIndex: Int?
    }

    struct Viewer: Codable, Equatable {
        /// "vu" or "binned".
        var tab = "vu"
        var filePath = ""
        /// The photograph's day on VU, its group's id on BINNED.
        var key = ""
        /// The strip's multi-selection, as file paths.
        var selection: [String] = []
        var scale: Double = 1
        var panX: Double = 0
        var panY: Double = 0
        /// The adjustments panel: the step whose controls are open, and the
        /// recipes showing their steps.
        var selectedNode: String?
        var expandedGroups: [String] = []
    }
}

@MainActor
final class SessionState: ObservableObject {
    static let shared = SessionState()

    /// Published apart from the rest: the cards redraw when one opens, and
    /// nothing redraws for a scroll.
    @Published private(set) var openSections: Set<String> = []
    /// Set once, when the open catalogue's snapshot has been read. The views
    /// that restore watch it.
    @Published private(set) var restoring: SessionSnapshot?

    private(set) var snapshot = SessionSnapshot()
    private var key: String?
    /// False until the restore has been carried out: what the views report
    /// while they are still at their launch defaults must not replace what
    /// was saved.
    private(set) var isRecording = false
    private var pendingParts: Set<String> = []
    private var saveTask: Task<Void, Never>?
    private var loadWaiters: [CheckedContinuation<SessionSnapshot?, Never>] = []
    private var isLoaded = false
    private let defaults: UserDefaults
    private var terminationObserver: NSObjectProtocol?

    static let keyPrefix = "state.v1."
    /// How long after a change the snapshot is written.
    static let saveDelay: UInt64 = 500_000_000
    /// The parts that restore on their own time; recording starts when each
    /// has said it is done (or after `restoreTimeout`).
    static let restoreParts: Set<String> = ["tab", "lists"]
    static let restoreTimeout: UInt64 = 20_000_000_000

    init(defaults: UserDefaults = .standard) {
        self.defaults = defaults
    }

    /// Called once at launch. Waits for the server and its catalogue, then
    /// reads that catalogue's snapshot.
    func start() {
        terminationObserver = NotificationCenter.default.addObserver(
            forName: NSApplication.willTerminateNotification, object: nil, queue: .main
        ) { [weak self] _ in
            MainActor.assumeIsolated { self?.saveNow() }
        }
        Task {
            await VurioGrpcClient.shared.waitUntilPaired()
            var id: String?
            if let client = VurioGrpcClient.shared.catalogue,
               let now = try? await client.getCurrentCatalogue(Vurio_Dedup_Empty()),
               now.open, !now.catalogue.id.isEmpty {
                id = now.catalogue.id
            }
            load(catalogueID: id)
        }
    }

    /// Reads the snapshot kept for `catalogueID`; nil (no catalogue could be
    /// opened) leaves the app at its defaults and saves nothing.
    func load(catalogueID: String?) {
        guard !isLoaded else { return }
        isLoaded = true
        var saved: SessionSnapshot?
        if let catalogueID {
            key = Self.keyPrefix + catalogueID
            if let data = defaults.data(forKey: key!) {
                saved = try? JSONDecoder().decode(SessionSnapshot.self, from: data)
            }
        }
        if let saved {
            snapshot = saved
            openSections = Set(saved.openSections)
            // The window opened where this Mac last had it; this catalogue
            // may have been left somewhere else.
            if let frame = saved.window, let window, NSStringFromRect(window.frame) != frame {
                Self.place(window, at: frame)
            }
            pendingParts = Self.restoreParts
            restoring = saved
            Task {
                try? await Task.sleep(nanoseconds: Self.restoreTimeout)
                self.beginRecording()
            }
        } else {
            beginRecording()
        }
        let waiters = loadWaiters
        loadWaiters = []
        for waiter in waiters { waiter.resume(returning: saved) }
    }

    /// The snapshot to restore, once it has been read; nil when there is
    /// none. Gives up after `timeout` seconds (a server that never pairs),
    /// so a caller's own start is not held for ever.
    func saved(timeout: Double = 10) async -> SessionSnapshot? {
        if isLoaded { return restoring }
        return await withCheckedContinuation { continuation in
            loadWaiters.append(continuation)
            Task {
                try? await Task.sleep(nanoseconds: UInt64(timeout * 1_000_000_000))
                guard !self.isLoaded else { return }
                // Waiters are resumed together on load; on a timeout, all of
                // them give up together too.
                let waiters = self.loadWaiters
                self.loadWaiters = []
                for waiter in waiters { waiter.resume(returning: nil) }
            }
        }
    }

    /// A restoring part ("tab", "lists") is done. Recording starts with the
    /// last of them.
    func restored(_ part: String) {
        guard pendingParts.remove(part) != nil else { return }
        if pendingParts.isEmpty { beginRecording() }
    }

    private func beginRecording() {
        guard !isRecording else { return }
        pendingParts = []
        isRecording = true
    }

    /// Records a change; written `saveDelay` later, together with the
    /// changes that follow it closely.
    func update(_ change: (inout SessionSnapshot) -> Void) {
        guard isRecording else { return }
        var next = snapshot
        change(&next)
        guard next != snapshot else { return }
        snapshot = next
        scheduleSave()
    }

    // MARK: The collapsible cards

    func isOpen(_ section: String) -> Bool { openSections.contains(section) }

    /// A card may be opened and closed before the restore is done (it does
    /// not wait for a list to load), so this records at once.
    func setOpen(_ section: String, _ open: Bool) {
        if open { openSections.insert(section) } else { openSections.remove(section) }
        snapshot.openSections = openSections.sorted()
        scheduleSave()
    }

    // MARK: The window

    /// The window's frame is kept twice: in the catalogue's snapshot, and
    /// under this key for the Mac, because the window opens before the
    /// catalogue is known. A trial instance keeps its own, so that it does
    /// not move the owner's window.
    static var windowKey: String {
        let group = ProcessInfo.processInfo.environment["VURIO_INSTANCE_GROUP"] ?? ""
        return "state.v1.window" + (group.isEmpty ? "" : "." + group)
    }

    private weak var window: NSWindow?
    private var windowObservers: [NSObjectProtocol] = []
    /// False while the window is still being put up: the frames it passes
    /// through then are the system's, not the user's.
    private var windowSettled = false

    /// Called when the app's window exists. Puts it where it was left, and
    /// from then on remembers where it is moved and how it is resized.
    /// (The system keeps a frame of its own for the window, but was seen to
    /// open it on another display than the one it was left on.)
    func attach(window: NSWindow) {
        guard self.window !== window else { return }
        self.window = window
        let saved = defaults.string(forKey: Self.windowKey)
        if let saved { Self.place(window, at: saved) }
        for name in [NSWindow.didMoveNotification, NSWindow.didResizeNotification] {
            windowObservers.append(NotificationCenter.default.addObserver(
                forName: name, object: window, queue: .main
            ) { [weak self] _ in
                MainActor.assumeIsolated { self?.windowChanged() }
            })
        }
        Task {
            // Once more after the window is up: it is given a frame of the
            // system's choosing while it opens.
            try? await Task.sleep(nanoseconds: 700_000_000)
            if let frame = self.snapshot.window ?? saved, NSStringFromRect(window.frame) != frame {
                Self.place(window, at: frame)
            }
            self.windowSettled = true
        }
    }

    private func windowChanged() {
        guard windowSettled, let window, window.isVisible,
              !window.styleMask.contains(.fullScreen) else { return }
        let frame = NSStringFromRect(window.frame)
        defaults.set(frame, forKey: Self.windowKey)
        update { $0.window = frame }
    }

    /// Moves the window to a remembered frame, if a screen is still there to
    /// show enough of it to take hold of.
    static func place(_ window: NSWindow, at saved: String) {
        let frame = NSRectFromString(saved)
        guard frame.width >= 200, frame.height >= 200 else { return }
        let reachable = NSScreen.screens.contains { screen in
            let shown = screen.visibleFrame.intersection(frame)
            return shown.width >= 200 && shown.height >= 100
        }
        guard reachable else { return }
        window.setFrame(frame, display: true)
    }

    // MARK: Writing

    private func scheduleSave() {
        guard key != nil else { return }
        saveTask?.cancel()
        saveTask = Task { [weak self] in
            try? await Task.sleep(nanoseconds: Self.saveDelay)
            guard !Task.isCancelled else { return }
            self?.saveNow()
        }
    }

    func saveNow() {
        saveTask?.cancel()
        saveTask = nil
        guard let key, let data = try? JSONEncoder().encode(snapshot) else { return }
        if defaults.data(forKey: key) == data { return }
        defaults.set(data, forKey: key)
        // Handed to the preferences daemon now, so that a forced quit right
        // after does not lose it.
        defaults.synchronize()
    }
}

/// A card's "collapsed" flag, kept in the session: `@RememberedCollapsed("x")`
/// in place of `@State private var isCollapsed = true`.
@propertyWrapper
struct RememberedCollapsed: DynamicProperty {
    @ObservedObject private var session = SessionState.shared
    private let section: String

    init(_ section: String) { self.section = section }

    var wrappedValue: Bool {
        get { !session.isOpen(section) }
        nonmutating set { session.setOpen(section, !newValue) }
    }
}

/// Finds a day's row again. The day list is ordered newest first and a day's
/// key ("YYYY-MM-DD") orders the same way as its date, so the row is found by
/// halving, a handful of one-day requests for a library of any size.
enum DayLocator {
    /// The row of `key` among `count` days, or the row of the nearest day
    /// when it is gone. `hint` (its row when saved) is tried first: between
    /// two starts the list rarely moves at all. `probe` answers the day key
    /// at a row, or nil when it cannot be read.
    static func find(key: String, hint: Int, count: Int,
                     probe: (Int) async -> String?) async -> Int {
        guard count > 0 else { return 0 }
        let start = min(max(0, hint), count - 1)
        guard !key.isEmpty else { return start }
        guard let atHint = await probe(start) else { return start }
        if atHint == key { return start }
        // Newest first: a row whose day is later than the key lies above it.
        var low = 0, high = count - 1
        if atHint > key { low = start + 1 } else { high = start - 1 }
        var nearest = start
        while low <= high {
            let mid = (low + high) / 2
            guard let day = await probe(mid) else { break }
            if day == key { return mid }
            nearest = mid
            if day > key { low = mid + 1 } else { high = mid - 1 }
        }
        return min(max(0, nearest), count - 1)
    }
}

/// Hands the app's window to the session once it exists.
struct SessionWindowReader: NSViewRepresentable {
    final class Probe: NSView {
        override func viewDidMoveToWindow() {
            super.viewDidMoveToWindow()
            if let window { SessionState.shared.attach(window: window) }
        }
    }
    func makeNSView(context: Context) -> NSView { Probe() }
    func updateNSView(_ nsView: NSView, context: Context) {}
}

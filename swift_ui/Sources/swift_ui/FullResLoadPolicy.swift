import Foundation

/// FULLRES-1: which full-size loads are in flight, which one the user is
/// waiting on, and which go when there are too many.
///
/// A full-size load runs to the end once started, also after the user left
/// the photo (it is cached for the way back). Unbounded, paging through
/// edited photos would leave a native-resolution render queued behind every
/// one of them, and the photo on screen would wait its turn. So:
///  - the foreground load is the one asked for last for the photo on screen;
///    it polls the server often, which keeps its render at the front of the
///    server's queue;
///  - every other load is background: it only waits for the server's push
///    (a slow poll as fallback), and at most `maxBackground` are kept. The
///    one started first goes first.
struct FullResLoadPolicy {
    struct Load: Equatable {
        let key: String
        let filePath: String
        let revision: Int
    }

    static let maxBackground = 3

    /// The photo's full-resolution original is fetched on opening it, not on
    /// the first zoom: the chain runs on it, and a RAW is only ever shown
    /// developed from its sensor data (its preview is the camera's embedded
    /// JPEG, with the camera's own look).
    static func needsOriginal(hasChain: Bool, isRaw: Bool) -> Bool { hasChain || isRaw }

    /// Tools, adjustments and mutes wait for the full-resolution original
    /// the chain runs on — once per photo, and only when there is a chain.
    /// A load that failed unlocks them (the user is told, and works on the
    /// preview knowingly) rather than locking the photo for good.
    static func toolsLocked(hasChain: Bool, originalLoaded: Bool, originalFailed: Bool) -> Bool {
        hasChain && !originalLoaded && !originalFailed
    }

    /// How long the chain must rest after an edit before its full size is
    /// asked for. A run of small changes (a slider nudged three times, a
    /// value typed and corrected) then costs one native-resolution render,
    /// not one per change that nobody sees.
    static let editSettle: TimeInterval = 0.45

    /// Time still to wait before asking, given when the chain was last
    /// edited. Zero: ask now (no edit since the photo was opened, or the
    /// chain has rested long enough).
    static func settleRemaining(lastEdit: Date?, now: Date) -> TimeInterval {
        guard let lastEdit else { return 0 }
        let waited = now.timeIntervalSince(lastEdit)
        // A clock set back must not hold the render for ever.
        guard waited >= 0 else { return 0 }
        return max(0, editSettle - waited)
    }

    /// The photo the viewer shows.
    private(set) var focus: String?
    /// The load the user is waiting on.
    private(set) var foregroundKey: String?
    /// In flight, oldest first.
    private(set) var loads: [Load] = []

    func isForeground(_ key: String) -> Bool { key == foregroundKey }

    /// The viewer moved to another photo. Whatever was loading goes on in
    /// the background; the new photo's load becomes foreground when asked for.
    mutating func setFocus(_ filePath: String?) {
        guard filePath != focus else { return }
        focus = filePath
        foregroundKey = nil
    }

    /// A load was asked for (new, or joining one in flight). Returns the
    /// background loads to drop to stay within the limit.
    mutating func request(_ load: Load) -> [Load] {
        if !loads.contains(where: { $0.key == load.key }) { loads.append(load) }
        if focus == nil || load.filePath == focus { foregroundKey = load.key }
        var dropped: [Load] = []
        while loads.filter({ $0.key != foregroundKey }).count > Self.maxBackground,
              let index = loads.firstIndex(where: { $0.key != foregroundKey }) {
            dropped.append(loads.remove(at: index))
        }
        return dropped
    }

    /// The load ended (any outcome).
    mutating func finish(key: String) {
        loads.removeAll { $0.key == key }
        if foregroundKey == key { foregroundKey = nil }
    }
}

import XCTest
@testable import VURIO

/// STATE-1: the remembered state is kept per catalogue, is not replaced by
/// what the app reports before its restore is done, and a day's row is found
/// again after the list has moved.
@MainActor
final class SessionStateTests: XCTestCase {
    private var suite = ""
    private var defaults: UserDefaults!

    override func setUp() {
        suite = "vurio.session.tests.\(UUID().uuidString)"
        defaults = UserDefaults(suiteName: suite)
    }

    override func tearDown() {
        defaults.removePersistentDomain(forName: suite)
    }

    private func stored(_ id: String) -> SessionSnapshot? {
        defaults.data(forKey: SessionState.keyPrefix + id)
            .flatMap { try? JSONDecoder().decode(SessionSnapshot.self, from: $0) }
    }

    func testAFreshCatalogueRecordsAtOnceAndComesBack() {
        let first = SessionState(defaults: defaults)
        first.load(catalogueID: "a")
        XCTAssertNil(first.restoring)
        first.update {
            $0.tab = "settings"
            $0.vu.topKey = "2026-03-02"
            $0.vu.topIndex = 7
            $0.vu.offsetIntoRow = 41.5
            $0.viewer = SessionSnapshot.Viewer(tab: "vu", filePath: "/p/a.jpg", key: "2026-03-02",
                                               selection: ["/p/a.jpg", "/p/b.jpg"], scale: 2.5, panX: -30, panY: 12,
                                               selectedNode: "n1", expandedGroups: ["g1"])
        }
        first.setOpen("settings.export", true)
        first.saveNow()

        let second = SessionState(defaults: defaults)
        second.load(catalogueID: "a")
        XCTAssertEqual(second.restoring, first.snapshot)
        XCTAssertEqual(second.restoring?.viewer?.scale, 2.5)
        XCTAssertTrue(second.isOpen("settings.export"))
        XCTAssertFalse(second.isOpen("settings.audit"))
    }

    func testEachCatalogueKeepsItsOwn() {
        let a = SessionState(defaults: defaults)
        a.load(catalogueID: "a")
        a.update { $0.tab = "binned" }
        a.saveNow()

        let b = SessionState(defaults: defaults)
        b.load(catalogueID: "b")
        XCTAssertNil(b.restoring)
        b.update { $0.tab = "people" }
        b.saveNow()

        XCTAssertEqual(stored("a")?.tab, "binned")
        XCTAssertEqual(stored("b")?.tab, "people")
    }

    func testNothingReportedBeforeTheRestoreIsDoneReplacesWhatWasSaved() {
        let first = SessionState(defaults: defaults)
        first.load(catalogueID: "a")
        first.update { $0.tab = "binned"; $0.binned.topIndex = 30 }
        first.saveNow()

        let second = SessionState(defaults: defaults)
        second.load(catalogueID: "a")
        XCTAssertFalse(second.isRecording)
        // The views, still at their launch defaults.
        second.update { $0.tab = "vu"; $0.binned.topIndex = 0 }
        second.saveNow()
        XCTAssertEqual(stored("a")?.tab, "binned")
        XCTAssertEqual(stored("a")?.binned.topIndex, 30)

        second.restored("tab")
        XCTAssertFalse(second.isRecording)
        second.restored("lists")
        XCTAssertTrue(second.isRecording)
        second.update { $0.binned.topIndex = 31 }
        second.saveNow()
        XCTAssertEqual(stored("a")?.tab, "binned")
        XCTAssertEqual(stored("a")?.binned.topIndex, 31)
    }

    func testWithNoCatalogueNothingIsKept() {
        let state = SessionState(defaults: defaults)
        state.load(catalogueID: nil)
        state.update { $0.tab = "settings" }
        state.setOpen("filters", true)
        state.saveNow()
        XCTAssertTrue(defaults.dictionaryRepresentation().keys.filter { $0.hasPrefix(SessionState.keyPrefix) }.isEmpty)
    }

    func testSavedIsAnsweredToAWaiterOnceLoaded() async {
        let first = SessionState(defaults: defaults)
        first.load(catalogueID: "a")
        first.update { $0.tab = "people" }
        first.saveNow()

        let second = SessionState(defaults: defaults)
        async let waited = second.saved(timeout: 5)
        await Task.yield()
        second.load(catalogueID: "a")
        let saved = await waited
        XCTAssertEqual(saved?.tab, "people")
    }

    func testAStateWrittenByALaterVersionIsLeftAside() {
        defaults.set(Data("{\"tab\": 3}".utf8), forKey: SessionState.keyPrefix + "a")
        let state = SessionState(defaults: defaults)
        state.load(catalogueID: "a")
        XCTAssertNil(state.restoring)
        XCTAssertTrue(state.isRecording)
    }

    // MARK: A day's row

    /// Newest first, as the server lists them.
    private let days = (1...28).reversed().map { String(format: "2026-02-%02d", $0) }

    private func find(_ key: String, hint: Int, in list: [String]) async -> (row: Int, probes: Int) {
        var probes = 0
        let row = await DayLocator.find(key: key, hint: hint, count: list.count) { row in
            probes += 1
            return list.indices.contains(row) ? list[row] : nil
        }
        return (row, probes)
    }

    func testADayStillAtItsRowIsFoundInOneProbe() async {
        let found = await find("2026-02-20", hint: 8, in: days)
        XCTAssertEqual(found.row, 8)
        XCTAssertEqual(found.probes, 1)
    }

    func testADayThatMovedIsFoundByHalving() async {
        // Three newer days were imported since: every row moved down by 3.
        let grown = ["2026-03-03", "2026-03-02", "2026-03-01"] + days
        for (index, day) in days.enumerated() {
            let found = await find(day, hint: index, in: grown)
            XCTAssertEqual(found.row, index + 3, day)
            XCTAssertLessThanOrEqual(found.probes, 7, day)
        }
        // And every row when days above it were removed.
        let shrunk = Array(days.dropFirst(5))
        for (index, day) in days.enumerated().dropFirst(5) {
            let found = await find(day, hint: index, in: shrunk)
            XCTAssertEqual(found.row, index - 5, day)
        }
    }

    func testADayThatIsGoneGivesANeighbour() async {
        var list = days
        list.remove(at: 10) // 2026-02-18
        let found = await find("2026-02-18", hint: 10, in: list)
        XCTAssertTrue([9, 10].contains(found.row), "\(found.row)")
    }

    func testAnEmptyKeyOrListFallsBackToTheHint() async {
        let noKey = await find("", hint: 5, in: days)
        XCTAssertEqual(noKey.row, 5)
        let pastEnd = await find("", hint: 500, in: days)
        XCTAssertEqual(pastEnd.row, days.count - 1)
        let empty = await find("2026-02-18", hint: 5, in: [])
        XCTAssertEqual(empty.row, 0)
    }
}

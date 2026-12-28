import Testing
@testable import VURIO

/// The film strip's selection in the viewer: ⇧-arrow and ⇧-click select
/// from an anchor, as a list does on a Mac.
@MainActor
@Suite struct StripSelectionTests {
    private func model(ejected: Set<String> = []) -> ViewerViewModel {
        let m = ViewerViewModel()
        m.items = ["a", "b", "c", "d", "e", "f"].map { name in
            let file = Vurio_Dedup_DayFile.with {
                $0.id = name
                $0.filePath = "/p/\(name).jpg"
                $0.isEjected = ejected.contains(name)
            }
            return ViewerItem.image(ViewerImage(file))
        }
        m.selectOnly("c")
        return m
    }

    @Test func shiftArrowSelectsWhatItPassesAndLetsGoOnTheWayBack() {
        let m = model()
        m.extendNext()
        #expect(m.selectedID == "d" && m.selection == ["c", "d"])
        m.extendNext()
        #expect(m.selectedID == "e" && m.selection == ["c", "d", "e"])
        m.extendPrevious()
        #expect(m.selection == ["c", "d"])
        m.extendPrevious()
        #expect(m.selectedID == "c" && m.selection.isEmpty, "back at the anchor: one photo")
        m.extendPrevious()
        #expect(m.selectedID == "b" && m.selection == ["b", "c"], "and on, to the other side of it")
    }

    @Test func aPlainArrowLeavesOnePhotoAndMovesTheAnchor() {
        let m = model()
        m.extendNext()
        m.selectNext()
        #expect(m.selectedID == "e" && m.selection.isEmpty)
        m.extendPrevious()
        #expect(m.selection == ["d", "e"])
    }

    @Test func shiftCommandArrowGoesToTheEnd() {
        let m = model()
        m.extendToEnd()
        #expect(m.selectedID == "f" && m.selection == ["c", "d", "e", "f"])
        m.extendToStart()
        #expect(m.selectedID == "a" && m.selection == ["a", "b", "c"])
    }

    @Test func shiftClickIsTheRangeFromTheAnchorAndCommandAddsToIt() {
        let m = model()
        m.extendSelection(to: "e")
        #expect(m.selection == ["c", "d", "e"])
        m.extendSelection(to: "a")
        #expect(m.selection == ["a", "b", "c"], "a second ⇧-click replaces the range")
        m.toggleSelection("e")
        #expect(m.selection == ["a", "b", "c", "e"])
        m.extendSelection(to: "f", adding: true)
        #expect(m.selection == ["a", "b", "c", "e", "f"], "⇧⌘-click adds from the tile last clicked")
    }

    @Test func ejectedPhotosAreSteppedOverAndLeftOut() {
        let m = model(ejected: ["d"])
        m.extendNext()
        #expect(m.selectedID == "e" && m.selection == ["c", "e"])
    }
}

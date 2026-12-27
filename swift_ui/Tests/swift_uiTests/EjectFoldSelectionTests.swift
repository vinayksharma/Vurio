import Testing
@testable import VURIO

/// EJECT-FOLD-2: a fold in the viewer can hide the photo in view; the
/// selection then goes to the nearest photo still shown.
@Suite struct EjectFoldSelectionTests {
    private let order = ["a", "b", "c", "d", "e"]

    @Test func theNextPhotoIsTakenBeforeThePreviousOne() {
        #expect(ViewerViewModel.nearestShown(to: "c", in: order, shown: ["a", "b", "d", "e"]) == "d")
    }

    @Test func thePreviousPhotoIsTakenWhenNoneFollows() {
        #expect(ViewerViewModel.nearestShown(to: "e", in: order, shown: ["a", "b"]) == "b")
        #expect(ViewerViewModel.nearestShown(to: "c", in: order, shown: ["b"]) == "b")
    }

    @Test func theNearerPhotoWinsOverTheLaterOne() {
        // c, d and e are folded together: b is one step away, nothing after.
        #expect(ViewerViewModel.nearestShown(to: "d", in: order, shown: ["a", "b"]) == "b")
        // b is one step back, e two steps on.
        #expect(ViewerViewModel.nearestShown(to: "c", in: order, shown: ["b", "e"]) == "b")
    }

    @Test func nothingShownOrAnUnknownPhotoGivesNone() {
        #expect(ViewerViewModel.nearestShown(to: "c", in: order, shown: []) == nil)
        #expect(ViewerViewModel.nearestShown(to: "x", in: order, shown: ["a"]) == nil)
        #expect(ViewerViewModel.nearestShown(to: "a", in: ["a"], shown: []) == nil)
    }
}

/// EJECT-FOLD-2: with the delay at nothing an unfold folds again at once;
/// the app says so instead of seeming to do nothing.
@Suite struct UnfoldThatDoesNotHoldTests {
    private func response(changed: Int32, folded: Int32, unfolded: Int32) -> Vurio_Dedup_SetDayEjectFoldResponse {
        .with { $0.changed = changed; $0.foldedEjected = folded; $0.unfoldedEjected = unfolded }
    }

    @Test func anUnfoldThatFoldedAgainIsExplained() {
        #expect(DuplicatesCoordinator.unfoldDidNotHold(folded: false, response: response(changed: 3, folded: 3, unfolded: 0)) != nil)
    }

    @Test func anUnfoldThatHeldAFoldOrNothingToDoSaysNothing() {
        #expect(DuplicatesCoordinator.unfoldDidNotHold(folded: false, response: response(changed: 3, folded: 0, unfolded: 3)) == nil)
        #expect(DuplicatesCoordinator.unfoldDidNotHold(folded: true, response: response(changed: 3, folded: 3, unfolded: 0)) == nil)
        #expect(DuplicatesCoordinator.unfoldDidNotHold(folded: false, response: response(changed: 0, folded: 2, unfolded: 0)) == nil)
    }
}

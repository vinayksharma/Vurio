import Testing
@testable import VURIO

// OFFLINE-1, part 2: an offer is shown once and a refusal is remembered.

@MainActor @Test func aRelinkOfferIsShownOnceAndARefusalIsRemembered() {
    let model = RelinkOfferModel()
    model.received(oldPath: "/Volumes/Old/Photos", newPath: "/Volumes/New/Photos")
    #expect(model.offer == .init(oldPath: "/Volumes/Old/Photos", newPath: "/Volumes/New/Photos"))
    // A second offer does not replace the one on screen.
    model.received(oldPath: "/Volumes/Other", newPath: "/Volumes/New/Other")
    #expect(model.offer?.oldPath == "/Volumes/Old/Photos")
    model.decline(model.offer!)
    #expect(model.offer == nil)
    // The same offer again (the drive remounted): not asked twice.
    model.received(oldPath: "/Volumes/Old/Photos", newPath: "/Volumes/New/Photos")
    #expect(model.offer == nil)
    // Another path for the same location is a new question.
    model.received(oldPath: "/Volumes/Old/Photos", newPath: "/Volumes/Third/Photos")
    #expect(model.offer?.newPath == "/Volumes/Third/Photos")
}

@MainActor @Test func anEmptyOrUnchangedPathIsNoOffer() {
    let model = RelinkOfferModel()
    model.received(oldPath: "", newPath: "/Volumes/New")
    model.received(oldPath: "/Volumes/A", newPath: "")
    model.received(oldPath: "/Volumes/A", newPath: "/Volumes/A")
    #expect(model.offer == nil)
}

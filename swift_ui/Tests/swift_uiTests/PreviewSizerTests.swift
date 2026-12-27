import Testing
@testable import VURIO

// PIPE-OPT-1, step 6: the size of a dragged frame follows how long frames take.

@Test func slowFramesStepTheDragSizeDownAndFastOnesUp() {
    var s = PreviewSizer()
    #expect(s.dragSide == 1280)
    // Long round trips: down a rung, after enough of them to be sure.
    for _ in 0..<3 { s.observe(side: 1280, ms: 70) }
    #expect(s.dragSide == 1280, "not before it has settled")
    s.observe(side: 1280, ms: 70)
    #expect(s.dragSide == 960)
    for _ in 0..<4 { s.observe(side: 960, ms: 70) }
    #expect(s.dragSide == 640)
    // The bottom rung stays, however slow.
    for _ in 0..<8 { s.observe(side: 640, ms: 200) }
    #expect(s.dragSide == 640)
    // Time to spare: up again, one rung at a time, once the slow frames
    // have faded from the average.
    for _ in 0..<4 { s.observe(side: 640, ms: 5) }
    #expect(s.dragSide == 640, "four quick frames do not outweigh eight slow ones")
    for _ in 0..<8 { s.observe(side: 640, ms: 5) }
    #expect(s.dragSide == 960)
}

@Test func aComfortableFrameTimeLeavesTheSizeAlone() {
    var s = PreviewSizer()
    for _ in 0..<50 { s.observe(side: 1280, ms: 25) }
    #expect(s.dragSide == 1280)
}

@Test func framesAtAnotherSizeAndOneColdFrameDoNotMoveIt() {
    var s = PreviewSizer()
    // The full-size frame at rest is slow by nature.
    for _ in 0..<20 { s.observe(side: 2560, ms: 300) }
    #expect(s.dragSide == 1280)
    // One cold frame among quick ones.
    s.observe(side: 1280, ms: 400)
    for _ in 0..<6 { s.observe(side: 1280, ms: 20) }
    #expect(s.dragSide == 1280)
}

@Test func theSizeNeverLeavesTheLadder() {
    var s = PreviewSizer()
    for _ in 0..<60 { s.observe(side: s.dragSide, ms: 2) }
    #expect(s.dragSide == PreviewSizer.ladder.last)
    for _ in 0..<60 { s.observe(side: s.dragSide, ms: 500) }
    #expect(s.dragSide == PreviewSizer.ladder.first)
}

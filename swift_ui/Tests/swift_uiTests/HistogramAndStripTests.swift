import Testing
import Foundation
import CoreGraphics
import SwiftUI
@testable import VURIO

// HIST-1: the histogram's counting and clipping rules. LOOK-6: which photos
// a test strip shows. A lane's "When" presets and the ramp they are read
// back from.

private func bitmap(width: Int, height: Int, fill: (r: CGFloat, g: CGFloat, b: CGFloat)) -> CGImage {
    let ctx = CGContext(data: nil, width: width, height: height, bitsPerComponent: 8, bytesPerRow: width * 4,
                        space: CGColorSpace(name: CGColorSpace.sRGB)!,
                        bitmapInfo: CGImageAlphaInfo.noneSkipLast.rawValue)!
    ctx.setFillColor(red: fill.r, green: fill.g, blue: fill.b, alpha: 1)
    ctx.fill(CGRect(x: 0, y: 0, width: width, height: height))
    return ctx.makeImage()!
}

@Test func histogramCountsChannelsLumaAndEndPixels() {
    // black, white, pure red, a dark colour; the fourth byte is ignored.
    let bytes: [UInt8] = [0, 0, 0, 9, 255, 255, 255, 9, 255, 0, 0, 9, 10, 20, 30, 9]
    let data = bytes.withUnsafeBufferPointer { HistogramData.count(rgbx: $0, pixels: 4) }
    #expect(data.total == 4)
    #expect(data.count(.red, 255) == 2)
    #expect(data.count(.red, 0) == 1)
    #expect(data.count(.red, 10) == 1)
    #expect(data.count(.green, 0) == 2)
    #expect(data.count(.green, 20) == 1)
    #expect(data.count(.blue, 30) == 1)
    #expect(data.count(.luma, 0) == 1)
    #expect(data.count(.luma, 255) == 1)
    #expect(data.count(.luma, 54) == 1, "pure red reads 0.2126 of full scale")
    #expect(data.count(.luma, 19) == 1)
    #expect(data.shadowPixels == 2, "any channel at 0 counts once per pixel")
    #expect(data.highlightPixels == 2, "any channel at 255 counts once per pixel")
    #expect(HistogramData.Channel.allCases.allSatisfy { ch in data.bins[ch.rawValue].reduce(0, +) == 4 })
}

@Test func histogramClippingNeedsMoreThanAFewStrayPixels() {
    var bins = [[Int]](repeating: [Int](repeating: 0, count: 256), count: 4)
    bins[HistogramData.Channel.red.rawValue][0] = 2
    bins[HistogramData.Channel.green.rawValue][0] = 3
    bins[HistogramData.Channel.blue.rawValue][255] = 3
    bins[HistogramData.Channel.luma.rawValue][255] = 9000
    let data = HistogramData(bins: bins, total: 10_000, shadowPixels: 0, highlightPixels: 0)
    #expect(data.clippedLow == [.green], "exactly the threshold share is not a warning")
    #expect(data.clippedHigh == [.blue], "luminosity is never reported as a clipped channel")
    #expect(data.share(2) == 0.0002)

    let empty = HistogramData(bins: bins, total: 0, shadowPixels: 0, highlightPixels: 0)
    #expect(empty.share(5) == 0)
    #expect(empty.clippedLow.isEmpty)
    #expect(empty.clippedHigh.isEmpty)
}

@Test func histogramPeakLeavesOutTheEndBins() {
    var bins = [[Int]](repeating: [Int](repeating: 0, count: 256), count: 4)
    bins[HistogramData.Channel.red.rawValue][0] = 1000
    bins[HistogramData.Channel.red.rawValue][255] = 2000
    bins[HistogramData.Channel.red.rawValue][100] = 7
    bins[HistogramData.Channel.green.rawValue][1] = 9
    bins[HistogramData.Channel.blue.rawValue][254] = 4
    let data = HistogramData(bins: bins, total: 3020, shadowPixels: 0, highlightPixels: 0)
    #expect(data.peak([.red]) == 7)
    #expect(data.peak([.red, .green]) == 9)
    #expect(data.peak([.blue]) == 4)
    #expect(data.peak([.luma]) == 0)
    #expect(data.peak([]) == 0)
}

@Test func clippingIndicatorMixesTheClippedChannels() {
    #expect(HistogramData.indicatorColour([]) == nil)
    #expect(HistogramData.indicatorColour([.red, .green]) == Color(red: 1, green: 1, blue: 0.15))
    #expect(HistogramData.indicatorColour([.blue]) == Color(red: 0.15, green: 0.15, blue: 1))
    #expect(HistogramData.indicatorColour([.red, .green, .blue]) == Color(red: 1, green: 1, blue: 1))
}

@Test func analyseSamplesDownAndPaintsAnOverlayOnlyWhenAsked() {
    let white = bitmap(width: 1024, height: 512, fill: (1, 1, 1))
    let plain = HistogramData.analyse(white, shadows: false, highlights: false)!
    #expect(plain.data.total == 512 * 256, "sampled to 512 on the long side")
    #expect(plain.data.highlightPixels == plain.data.total)
    #expect(plain.data.shadowPixels == 0)
    #expect(plain.data.clippedHigh == [.red, .green, .blue])
    #expect(plain.overlay == nil)

    let marked = HistogramData.analyse(white, shadows: false, highlights: true)!
    #expect(marked.overlay?.width == 512)
    #expect(marked.overlay?.height == 256)

    let small = HistogramData.analyse(bitmap(width: 3, height: 2, fill: (0, 0, 0)), shadows: true, highlights: false)!
    #expect(small.data.total == 6, "a small picture is counted as it is, never enlarged")
    #expect(small.data.shadowPixels == 6)
    #expect(small.overlay?.width == 3)
}

@Test func laneWhenPresetsReadBackAsThemselves() {
    #expect(LaneWhen(driver: nil) == .always)
    #expect(LaneWhen.always.preset(softness: 0.2, onValue: 1) == nil)
    #expect(LaneWhen.custom.preset(softness: 0.2, onValue: 1) == nil)

    let dark = LaneWhen.dark.preset(softness: 0.2, onValue: 0.8)!
    #expect(dark.signal == LaneWhen.brightness)
    #expect(dark.points.count == 2)
    #expect(abs(dark.points[0].x - 0.35) < 1e-9 && dark.points[0].y == 0.8)
    #expect(abs(dark.points[1].x - 0.55) < 1e-9 && dark.points[1].y == 0)
    #expect(LaneWhen(driver: dark) == .dark)
    #expect(dark.evaluate(0.1) == 0.8, "on in a dark scene")
    #expect(dark.evaluate(0.9) == 0, "off in a bright one")

    let bright = LaneWhen.bright.preset(softness: 0.1, onValue: 0.5)!
    #expect(LaneWhen(driver: bright) == .bright)
    #expect(bright.evaluate(0.1) == 0)
    #expect(bright.evaluate(0.9) == 0.5)
    let ramp = bright.ramp!
    #expect(abs(ramp.centre - LaneWhen.brightCentre) < 1e-9)
    #expect(abs(ramp.width - 0.1) < 1e-9)
    #expect(ramp.onValue == 0.5)
    #expect(!ramp.activeLow)
}

@Test func laneWhenIsCustomForAnyOtherShape() {
    let moved = Driver(signal: LaneWhen.brightness, ramp: .init(centre: 0.3, width: 0.2, onValue: 1, activeLow: true))
    #expect(LaneWhen(driver: moved) == .custom, "a ramp somewhere else is the user's own")
    let noise = Driver(signal: "noise", ramp: .init(centre: LaneWhen.darkCentre, width: 0.2, onValue: 1, activeLow: true))
    #expect(LaneWhen(driver: noise) == .custom, "the presets are on scene brightness only")
    let wrongWay = Driver(signal: LaneWhen.brightness,
                          ramp: .init(centre: LaneWhen.darkCentre, width: 0.2, onValue: 1, activeLow: false))
    #expect(LaneWhen(driver: wrongWay) == .custom)
    let three = Driver(signal: LaneWhen.brightness, points: [.init(x: 0.2, y: 1), .init(x: 0.45, y: 0.5), .init(x: 0.7, y: 0)])
    #expect(LaneWhen(driver: three) == .custom)
}

@Test func aRampIsTwoPointsWithOneEndAtZero() {
    func ramp(_ points: [Driver.Point]) -> Driver.Ramp? { Driver(signal: "noise", points: points).ramp }
    #expect(ramp([.init(x: 0.2, y: 1)]) == nil)
    #expect(ramp([.init(x: 0.2, y: 1), .init(x: 0.6, y: 0.5)]) == nil, "neither end is off")
    #expect(ramp([.init(x: 0.2, y: 0), .init(x: 0.6, y: 0)]) == nil, "never on")
    #expect(ramp([.init(x: 0.6, y: 1), .init(x: 0.6, y: 0)]) == nil, "no width")
    let r = ramp([.init(x: 0.2, y: 1), .init(x: 0.6, y: 0)])!
    #expect(abs(r.centre - 0.4) < 1e-9 && abs(r.width - 0.4) < 1e-9)
    #expect(r.onValue == 1 && r.activeLow)

    // A zero-width ramp still makes two distinct points, in order.
    let step = Driver(signal: "noise", ramp: .init(centre: 0.5, width: 0, onValue: 1, activeLow: false))
    #expect(step.points[0].x < step.points[1].x)
    #expect(step.ramp?.activeLow == false)
}

@Test func testStripSpreadsItsPicksAcrossTheSignal() {
    let readings: [(path: String, value: Double)] = [("d", 0.9), ("a", 0.0), ("c", 0.5), ("e", 1.0), ("b", 0.1)]
    func paths(_ count: Int, keep: String? = nil) -> [String] {
        TestStripPicker.pick(readings, count: count, keep: keep).map(\.path)
    }
    #expect(paths(0).isEmpty)
    #expect(TestStripPicker.pick([], count: 3).isEmpty)
    #expect(paths(1) == ["a"])
    #expect(paths(3) == ["a", "c", "e"], "the ends and the middle, in signal order")
    #expect(paths(9) == ["a", "b", "c", "d", "e"], "never more than there are")
}

@Test func testStripAlwaysIncludesTheOpenPhoto() {
    let readings: [(path: String, value: Double)] = [("a", 0.0), ("b", 0.1), ("c", 0.5), ("d", 0.9), ("e", 1.0)]
    func paths(_ count: Int, keep: String?) -> [String] {
        TestStripPicker.pick(readings, count: count, keep: keep).map(\.path)
    }
    #expect(paths(3, keep: "b") == ["b", "c", "e"], "the kept photo takes the slot nearest its own reading")
    #expect(paths(1, keep: "d") == ["d"])
    #expect(paths(3, keep: "missing") == ["a", "c", "e"], "an unknown photo changes nothing")

    // Equal readings: still distinct photos, as many as asked for.
    let flat: [(path: String, value: Double)] = [("x", 0.4), ("y", 0.4), ("z", 0.4)]
    let picked = TestStripPicker.pick(flat, count: 2, keep: "z").map(\.path)
    #expect(picked.count == 2)
    #expect(Set(picked).count == 2)
    #expect(picked.contains("z"))
}

import Testing
import Foundation
@testable import VURIO

// CHAIN-2: the descriptor-driven tool — defaults are identity, params round
// trip within limits, and the chain-row summary template renders.

@MainActor
private func exposureDescriptor() -> ToolDescriptor {
    var d = Vurio_Dedup_ToolDescriptor()
    d.id = "exposure"; d.label = "Exposure"; d.version = 1; d.category = "layer"; d.summary = "{ev:+.2f} EV"
    var p = Vurio_Dedup_ParamSpec()
    p.id = "ev"; p.kind = "number"; p.min = -3; p.max = 3; p.step = 0.05
    d.params = [p]
    return ToolDescriptor(d)
}

@MainActor
private func monoDescriptor() -> ToolDescriptor {
    var d = Vurio_Dedup_ToolDescriptor()
    d.id = "monochrome"; d.label = "Monochrome"; d.version = 1; d.category = "layer"; d.summary = "{preset} · {tint_amount:.0%}"
    var preset = Vurio_Dedup_ParamSpec()
    preset.id = "preset"; preset.kind = "enum"; preset.options = ["neutral", "red_filter"]; preset.defaultOption = "neutral"
    var amount = Vurio_Dedup_ParamSpec()
    amount.id = "tint_amount"; amount.kind = "number"; amount.min = 0; amount.max = 1
    var on = Vurio_Dedup_ParamSpec()
    on.id = "enabled_mono"; on.kind = "bool"; on.defaultValue = 1
    d.params = [preset, amount, on]
    return ToolDescriptor(d)
}

@MainActor
@Test func genericToolDefaultsAreIdentityAndParamsRoundTrip() {
    let tool = GenericToolUI(descriptor: exposureDescriptor())
    #expect(tool.isIdentity)
    #expect(tool.encode()?["ev"] as? Double == 0)
    tool.load(params: ["version": 1, "ev": 7.0])
    #expect(tool.numbers["ev"] == 3, "clamped to the limit")
    tool.numbers["ev"] = 0.6
    #expect(!tool.isIdentity)
    #expect(tool.summary() == "+0.60 EV")
    let encoded = tool.encode()!
    #expect(encoded["version"] as? Int == 1)
    #expect(encoded["ev"] as? Double == 0.6)
    tool.reset()
    #expect(tool.isIdentity)
}

@MainActor
@Test func genericToolHandlesEnumsBoolsAndPercentTemplates() {
    let tool = GenericToolUI(descriptor: monoDescriptor())
    #expect(tool.summary() == "Neutral · 0%")
    tool.load(params: ["preset": "red_filter", "tint_amount": 0.25, "enabled_mono": false])
    #expect(tool.strings["preset"] == "red_filter")
    #expect(tool.numbers["enabled_mono"] == 0)
    #expect(tool.summary() == "Red filter · 25%")
    let encoded = tool.encode()!
    #expect(encoded["preset"] as? String == "red_filter")
    #expect(encoded["enabled_mono"] as? Bool == false)
    tool.load(params: ["preset": "sepia"])
    #expect(tool.strings["preset"] == "neutral", "an unknown option falls back to the default")
    #expect(GenericToolUI.format("{missing} x", numbers: [:], strings: [:]) == "? x")
}

// Monochrome's filters are shortcuts for its weights: picking a filter loads
// its weights, and editing a weight selects "custom" — otherwise the engine
// keeps using the filter's weights and the slider does nothing.
@MainActor
@Test func genericToolPresetsDriveTheParamsTheyGovern() {
    var d = Vurio_Dedup_ToolDescriptor()
    d.id = "monochrome"; d.label = "Monochrome"; d.version = 1; d.category = "layer"; d.summary = "{preset}"
    var preset = Vurio_Dedup_ParamSpec()
    preset.id = "preset"; preset.kind = "enum"; preset.options = ["neutral", "red_filter", "custom"]
    preset.defaultOption = "neutral"; preset.customOption = "custom"
    var neutral = Vurio_Dedup_ParamPreset()
    neutral.option = "neutral"; neutral.values = ["red": 0.2126, "green": 0.7152]
    var redFilter = Vurio_Dedup_ParamPreset()
    redFilter.option = "red_filter"; redFilter.values = ["red": 0.7, "green": 0.2]
    preset.presets = [neutral, redFilter]
    var red = Vurio_Dedup_ParamSpec()
    red.id = "red"; red.kind = "number"; red.max = 1; red.defaultValue = 0.2126
    var green = Vurio_Dedup_ParamSpec()
    green.id = "green"; green.kind = "number"; green.max = 1; green.defaultValue = 0.7152
    var tint = Vurio_Dedup_ParamSpec()
    tint.id = "tint_amount"; tint.kind = "number"; tint.max = 1
    d.params = [preset, red, green, tint]
    let tool = GenericToolUI(descriptor: ToolDescriptor(d))

    tool.setNumber("tint_amount", 0.3)
    #expect(tool.strings["preset"] == "neutral", "an ungoverned param leaves the filter alone")

    tool.setNumber("red", 0.46)
    #expect(tool.strings["preset"] == "custom")
    #expect(tool.encode()?["preset"] as? String == "custom")
    #expect(tool.numbers["green"] == 0.7152, "the other weights stay where the filter left them")

    tool.setOption("preset", "red_filter")
    #expect(tool.numbers["red"] == 0.7)
    #expect(tool.numbers["green"] == 0.2)

    tool.setOption("preset", "custom")
    #expect(tool.numbers["red"] == 0.7, "custom starts from the last filter's weights")

    // A stored named filter with stale weights shows the filter's weights.
    tool.load(params: ["preset": "red_filter", "red": 0.2126, "green": 0.7152])
    #expect(tool.numbers["red"] == 0.7)
    tool.load(params: ["preset": "custom", "red": 0.33, "green": 0.1])
    #expect(tool.numbers["red"] == 0.33)
}

/// FULLRES-1: a recipe stores only the params it sets. Muting and unmuting
/// must commit the same params back, or the same look gets a new render
/// revision and the viewer waits for a second full-size render.
@MainActor
@Test func anUntouchedToolCommitsTheParamsItCameWith() {
    let model = AdjustmentsViewModel()
    var doc = ChainDocument()
    doc.nodes = [ChainNode(id: "mono0001", tool: "monochrome", params: ["preset": "red_filter", "version": 1])]
    model.installForTesting(descriptors: [monoDescriptor()], document: doc, baseSize: CGSize(width: 100, height: 100))

    func sent() -> [String: Any] { model.committedDocumentForTesting().nodes[0].params }
    let original = sent()
    #expect(NSDictionary(dictionary: original).isEqual(to: ["preset": "red_filter", "version": 1]))

    model.toggleChainEnabled()
    #expect(model.chainIsMuted)
    #expect(NSDictionary(dictionary: sent()).isEqual(to: original), "a mute keeps the stored params")
    model.toggleChainEnabled()
    #expect(!model.chainIsMuted)
    #expect(NSDictionary(dictionary: sent()).isEqual(to: original), "so the unmute is the revision rendered before")

    // A moved value commits the editor's encoding.
    (model.tool(for: "mono0001") as? GenericToolUI)?.numbers["tint_amount"] = 0.5
    #expect(sent()["tint_amount"] as? Double == 0.5)
}

/// FULLRES-1: while the photo's full size is on its way nothing is muted or
/// unmuted, by button, menu or key.
@MainActor
@Test func mutingWaitsForTheFullSize() {
    let model = AdjustmentsViewModel()
    var doc = ChainDocument()
    doc.nodes = [ChainNode(id: "mono0001", tool: "monochrome", params: ["preset": "red_filter", "version": 1])]
    model.installForTesting(descriptors: [monoDescriptor()], document: doc, baseSize: CGSize(width: 100, height: 100))

    model.isFullResPending = true
    model.toggleChainEnabled()
    model.toggleNodeEnabled("mono0001")
    #expect(!model.chainIsMuted)
    #expect(model.document.nodes[0].enabled)

    model.isFullResPending = false
    model.toggleNodeEnabled("mono0001")
    #expect(model.chainIsMuted)
}

/// FULLRES-1: the photo on screen is the foreground load; the ones left
/// behind go on, at most three of them, oldest out first.
@Test func fullResLoadsKeepThePhotoOnScreenFirstAndTheRestBounded() {
    func load(_ path: String, _ revision: Int = 0) -> FullResLoadPolicy.Load {
        .init(key: "\(path)#\(revision)", filePath: path, revision: revision)
    }
    var policy = FullResLoadPolicy()
    policy.setFocus("/a")
    #expect(policy.request(load("/a", 7)).isEmpty)
    #expect(policy.isForeground("/a#7"))

    // The user pages on: /a keeps loading in the background.
    for path in ["/b", "/c", "/d"] {
        policy.setFocus(path)
        #expect(policy.request(load(path, 7)).isEmpty)
    }
    #expect(policy.isForeground("/d#7") && !policy.isForeground("/a#7"))
    #expect(policy.loads.count == 4)

    // A fifth: the oldest background load goes, never the one on screen.
    policy.setFocus("/e")
    #expect(policy.request(load("/e", 7)) == [load("/a", 7)])
    #expect(policy.isForeground("/e#7"))

    // Back on /b while it still loads: foreground again, nothing dropped.
    policy.setFocus("/b")
    #expect(policy.request(load("/b", 7)).isEmpty)
    #expect(policy.isForeground("/b#7"))

    // A newer look of the same photo (a slider moved again): it leads, and
    // the look it replaces is background, the oldest of which goes.
    #expect(policy.request(load("/b", 8)) == [load("/b", 7)])
    #expect(policy.isForeground("/b#8"))
    policy.finish(key: "/b#8")
    #expect(!policy.isForeground("/b#8") && policy.loads.count == 3)
}

/// FULLRES-1: a run of edits costs one full-size render, asked for once the
/// chain has rested.
@Test func theFullSizeWaitsForARunOfEditsToSettle() {
    let now = Date(timeIntervalSinceReferenceDate: 1_000)
    let settle = FullResLoadPolicy.editSettle
    #expect(FullResLoadPolicy.settleRemaining(lastEdit: nil, now: now) == 0, "a photo just opened: ask at once")
    #expect(abs(FullResLoadPolicy.settleRemaining(lastEdit: now, now: now) - settle) < 1e-9)
    #expect(abs(FullResLoadPolicy.settleRemaining(lastEdit: now.addingTimeInterval(-0.2), now: now) - (settle - 0.2)) < 1e-9)
    #expect(FullResLoadPolicy.settleRemaining(lastEdit: now.addingTimeInterval(-settle), now: now) == 0)
    #expect(FullResLoadPolicy.settleRemaining(lastEdit: now.addingTimeInterval(-60), now: now) == 0)
    #expect(FullResLoadPolicy.settleRemaining(lastEdit: now.addingTimeInterval(30), now: now) == 0, "a clock set back never holds the render")
}

/// FULLRES-1: the chain runs only on the full-resolution original; a RAW is
/// developed on opening it; the tools wait for it once and never lock for good.
@Test func toolsWaitForTheFullResolutionOriginalOncePerPhoto() {
    #expect(!FullResLoadPolicy.needsOriginal(hasChain: false, isRaw: false), "an unedited JPEG waits for a zoom")
    #expect(FullResLoadPolicy.needsOriginal(hasChain: true, isRaw: false))
    #expect(FullResLoadPolicy.needsOriginal(hasChain: false, isRaw: true), "a RAW is always developed from its sensor data")

    #expect(!FullResLoadPolicy.toolsLocked(hasChain: false, originalLoaded: false, originalFailed: false),
            "nothing in the chain: the first tool can always be added")
    #expect(FullResLoadPolicy.toolsLocked(hasChain: true, originalLoaded: false, originalFailed: false))
    #expect(!FullResLoadPolicy.toolsLocked(hasChain: true, originalLoaded: true, originalFailed: false))
    #expect(!FullResLoadPolicy.toolsLocked(hasChain: true, originalLoaded: false, originalFailed: true),
            "a failed load is announced, not a lock")

    #expect(ServerImageLoader.isRaw("/photos/_DSF7984.RAF"))
    #expect(ServerImageLoader.isRaw("/photos/a.dng"))
    #expect(!ServerImageLoader.isRaw("/photos/a.jpg"))
}

/// CATCHUP-7: the table menu of a `lut` step says which table the step
/// names, and says so when the library does not have it.
@Test func theLutMenuNamesTheTableOrSaysItIsMissing() {
    let names = ["abc": "Warm film"]
    #expect(LutChoice.title(id: "", names: names, loaded: true) == "None")
    #expect(LutChoice.title(id: "abc", names: names, loaded: true) == "Warm film")
    #expect(LutChoice.title(id: "gone", names: names, loaded: true) == "Missing table")
    #expect(LutChoice.title(id: "gone", names: [:], loaded: false) == "…", "not missing before the list has come")
    #expect(LutChoice.isMissing(id: "gone", names: names, loaded: true))
    #expect(!LutChoice.isMissing(id: "gone", names: names, loaded: false))
    #expect(!LutChoice.isMissing(id: "", names: names, loaded: true))
    #expect(!LutChoice.isMissing(id: "abc", names: names, loaded: true))
    #expect(LutChoice.name(forFile: URL(fileURLWithPath: "/tmp/Warm film.v2.cube")) == "Warm film.v2")
}

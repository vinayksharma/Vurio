import Testing
import Foundation
@testable import VURIO

// CAP-1b: the knobs of an applied recipe, read from the drivers that
// follow them, and the rule that a value moved by hand stops following.

private let appliedRecipe = """
[
 {"id":"wb","tool":"white_balance","params":{"version":2,"temperature":0.075,"tint":0},
  "group":{"id":"g1","name":"Parametric print"},
  "drivers":{"temperature":{"param":"warmth","points":[[-1,-0.3],[0,0],[1,0.3]],
             "declaration":{"label":"Warmth","min":-1,"max":1,"default":0.25,"description":"Cooler or warmer."}}}},
 {"id":"gr","tool":"grain","params":{"version":1,"amount":0.35,"size":0.0045},
  "group":{"id":"g1","name":"Parametric print"},
  "drivers":{"amount":{"param":"grain","points":[[0,0],[1,0.35]],"value":1,
             "declaration":{"min":0,"max":1,"default":0.3}},
             "size":{"param":"grain","points":[[0,0.003],[1,0.0045]],"value":1,
             "declaration":{"min":0,"max":1,"default":0.3}}}},
 {"id":"dn","tool":"denoise","params":{"version":1,"luminance":0.2},
  "drivers":{"luminance":{"signal":"noise","points":[[0.3,0.1],[0.8,0.5]]}}}
]
"""

@Test func aRecipesKnobsAreReadFromItsDrivers() {
    let doc = ChainDocument.parseChainText(appliedRecipe)!
    let knobs = doc.knobs(ofNodes: ["wb", "gr"])
    #expect(knobs.map(\.id) == ["warmth", "grain"])
    #expect(knobs[0].label == "Warmth")
    #expect(knobs[0].range == -1...1)
    #expect(knobs[0].value == 0.25)            // no value: the default
    #expect(knobs[0].description == "Cooler or warmer.")
    #expect(knobs[0].step == 0.02)
    #expect(knobs[1].label == "grain")         // no label: the id
    #expect(knobs[1].value == 1)
    #expect(knobs[1].defaultValue == 0.3)
    #expect(doc.knobs(ofNodes: ["dn"]).isEmpty) // a signal is not a knob
    // The drivers survive the client's own round trip untouched.
    let again = ChainDocument.parseChainText(doc.serialize())!
    #expect(again.knobs(ofNodes: ["wb", "gr"]) == knobs)
}

@Test func aValueMovedByHandStopsFollowingItsKnob() {
    let baseline = ChainDocument.parseChainText(appliedRecipe)!
    var doc = baseline
    doc.update("gr") { $0.params["amount"] = 0.2 }
    let changed = doc.reconcileDrivers(since: baseline, signals: [:])
    #expect(changed == 1)
    let grain = doc.node("gr")!
    #expect(!ChainDrivers.followsParameter(in: grain.extras, target: "amount"))
    #expect(ChainDrivers.followsParameter(in: grain.extras, target: "size")) // not moved: still follows
    #expect(doc.knobs(ofNodes: ["wb", "gr"]).map(\.id) == ["warmth", "grain"])
    // Nothing moved: nothing lost.
    var same = baseline
    #expect(same.reconcileDrivers(since: baseline, signals: [:]) == 0)
}

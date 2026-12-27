import Testing
import Foundation
@testable import VURIO

// SPEC-3: which recipes of a file the server cannot read, from the file's
// `requires` and the server's `features`.

private let features = ["tool.grain@2", "tool.exposure@1", "mask.luminance@1", "blend.normal", "field.scene.noise",
                        "spec.parameters"]

@Test func aRequirementIsHadAtEveryVersionUpToTheServers() {
    #expect(RecipeRequirements.has("tool.grain@1", in: features))
    #expect(RecipeRequirements.has("tool.grain@2", in: features))
    #expect(!RecipeRequirements.has("tool.grain@3", in: features))
    #expect(!RecipeRequirements.has("tool.halation@1", in: features))
    #expect(RecipeRequirements.has("blend.normal", in: features))
    #expect(!RecipeRequirements.has("spec.choose", in: features))
    #expect(!RecipeRequirements.has("mask.grain@1", in: features)) // a tool is not a mask
}

@Test func aFilesNeedsAreReadPerRecipe() {
    let file = """
    {"format":"vurio-pipeline","version":1,"minor":3,"pipelines":[
      {"name":"Plain","requires":["tool.grain@1","blend.normal"],"nodes":[],"edges":[]},
      {"name":"Newer","requires":["tool.grain@3","spec.choose","tool.recipe@1","field.scene.noise"],"nodes":[],"edges":[]},
      {"name":"Unlisted","nodes":[],"edges":[]}
    ]}
    """
    let needs = RecipeRequirements.needs(ofFile: file, features: features)
    #expect(needs.minor == 3)
    #expect(needs.missing == ["Newer": ["tool.grain@3", "spec.choose", "tool.recipe@1"]])
    #expect(RecipeRequirements.needs(ofFile: "not json", features: features) == RecipeRequirements.FileNeeds())
    #expect(RecipeRequirements.needs(ofFile: "[1,2]", features: features).missing.isEmpty)
}

@Test func aRequirementReadsInWords() {
    #expect(RecipeRequirements.phrase("tool.grain@3") == "the tool grain (version 3)")
    #expect(RecipeRequirements.phrase("tool.recipe@1") == "a step that runs another recipe")
    #expect(RecipeRequirements.phrase("spec.choose") == "branches of which one is chosen")
    #expect(RecipeRequirements.phrase("field.source.iso") == "the condition value source.iso")
    #expect(RecipeRequirements.phrase("something") == "something")
}

// CAP-1b: the knobs a condition reads are those of its own applied recipe.
@Test func aConditionReadsTheKnobsOfItsOwnRecipe() {
    let doc = ChainDocument.parseChainText("""
    [
     {"id":"a","tool":"grain","params":{"version":1,"amount":0.3},"group":{"id":"g1","name":"One"},
      "drivers":{"amount":{"param":"strength","points":[[0,0],[1,0.6]],"value":0.9,
                 "declaration":{"min":0,"max":1,"default":0.5}}}},
     {"id":"b","tool":"vignette","params":{"version":1,"amount":0.3},"group":{"id":"g1","name":"One"},
      "when":"params.strength > 0.7"},
     {"id":"c","tool":"grain","params":{"version":1,"amount":0.3},"group":{"id":"g2","name":"Two"},
      "drivers":{"amount":{"param":"strength","points":[[0,0],[1,0.6]],
                 "declaration":{"min":0,"max":1,"default":0.5}}}},
     {"id":"d","tool":"exposure","params":{"version":1,"ev":0.3}}
    ]
    """)!
    #expect(doc.knobValues(forItem: "b") == ["strength": 0.9])
    #expect(doc.knobValues(forItem: "c") == ["strength": 0.5])
    #expect(doc.knobValues(forItem: "d").isEmpty)
    #expect(doc.knobValues(forItem: "nowhere").isEmpty)
    #expect(ChainDrivers.knob(in: doc.node("a")!.extras, target: "amount")?.id == "strength")
    #expect(ChainDrivers.knob(in: doc.node("d")!.extras, target: "ev") == nil)
    #expect(ConditionField.knobs(["strength": 0.9]).map(\.path) == ["params.strength"])
}

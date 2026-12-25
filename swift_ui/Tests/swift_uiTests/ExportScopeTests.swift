import Testing
import Foundation
@testable import VURIO

// EXPORT-1: which photos of a duplicate group a day's or a search's export
// takes (ExportSettings.select). The threshold is a distance from the
// representative, as the IDENTICAL slider has it: at or under = duplicate.

private func file(_ name: String, group: String = "", rep: Bool = false, score: Double = 0,
                  ejected: Bool = false, available: Bool = true) -> Vurio_Dedup_DayFile {
    Vurio_Dedup_DayFile.with {
        $0.filePath = "/lib/\(name)"
        $0.groupID = group
        $0.isRepresentative = rep
        $0.similarityScore = score
        $0.isEjected = ejected
        $0.isAvailable = available
    }
}

private let day = [
    file("single.jpg"),
    file("a_rep.jpg", group: "a", rep: true, score: 1),
    file("a_exact.jpg", group: "a", score: 1.0),     // distance 0: a duplicate
    file("a_close.jpg", group: "a", score: 0.99),    // distance 0.01: a duplicate at 0.02
    file("a_other.jpg", group: "a", score: 0.93),    // distance 0.07: not a duplicate
    file("a_noscore.jpg", group: "a", score: 0),     // no score counts as exact
]

private func names(_ paths: [String]) -> [String] { paths.map { ($0 as NSString).lastPathComponent } }

@Test func representativesOnlyTakesOnePhotoPerGroup() {
    #expect(names(ExportSettings.select(day, scope: .representatives, tightness: 0.02)) == ["single.jpg", "a_rep.jpg"])
}

@Test func theDefaultTakesTheRepresentativeAndWhatIsNotADuplicate() {
    #expect(ExportSettings.Scope(rawValue: "") == nil && ExportSettings.Scope.distinct.rawValue == "distinct")
    #expect(names(ExportSettings.select(day, scope: .distinct, tightness: 0.02)) == ["single.jpg", "a_rep.jpg", "a_other.jpg"])
    // A wider threshold makes more of the group duplicates.
    #expect(names(ExportSettings.select(day, scope: .distinct, tightness: 0.10)) == ["single.jpg", "a_rep.jpg"])
    // At the threshold exactly is a duplicate, as for a bulk eject.
    let edge = [file("r.jpg", group: "e", rep: true, score: 1), file("m.jpg", group: "e", score: 0.75)]
    #expect(names(ExportSettings.select(edge, scope: .distinct, tightness: 0.25)) == ["r.jpg"])
}

@Test func allTakesEveryPhotoThatCanBeRead() {
    var files = day
    files.append(file("gone.jpg", ejected: true))
    files.append(file("offline.jpg", available: false))
    files.append(day[0]) // listed twice
    #expect(names(ExportSettings.select(files, scope: .all, tightness: 0.02)).count == day.count)
}

@Test func aGroupWithoutItsRepresentativeStillGivesOnePhoto() {
    // The representative was taken on another day, or is ejected.
    let orphans = [
        file("b_one.jpg", group: "b", score: 1.0),
        file("b_two.jpg", group: "b", score: 0.995),
        file("c_rep.jpg", group: "c", rep: true, score: 1, ejected: true),
        file("c_dup.jpg", group: "c", score: 1.0),
    ]
    #expect(names(ExportSettings.select(orphans, scope: .representatives, tightness: 0.02)) == ["b_one.jpg", "c_dup.jpg"])
    #expect(names(ExportSettings.select(orphans, scope: .distinct, tightness: 0.02)) == ["b_one.jpg", "c_dup.jpg"])
}

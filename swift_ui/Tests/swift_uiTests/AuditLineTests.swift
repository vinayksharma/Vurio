import Foundation
import Testing
@testable import VURIO

// AUDIT-1: the words the Settings list makes of a row of the trail.

@Test func anEjectSaysWhichFileAndWhereItWent() {
    let line = AuditLine.describe(event: "eject", path: "/Photos/2024/DSC001.JPG",
                                  detailJSON: #"{"to":"/Photos/ejected_ab/DSC001.JPG"}"#)
    #expect(line.what == "Ejected")
    #expect(line.subject == "DSC001.JPG")
    #expect(line.note == "to /Photos/ejected_ab")

    let errored = AuditLine.describe(event: "restore", path: "/Photos/errored_cd/bad.jpg",
                                     detailJSON: #"{"to":"/Photos/2024/bad.jpg","category":"errored"}"#)
    #expect(errored.what == "Restored (errored)")
    #expect(errored.note == "to /Photos/2024")
}

@Test func anEditSaysWhatKindOfChangeItWas() {
    func what(_ detail: String) -> String {
        AuditLine.describe(event: "edit", path: "/p/a.jpg", detailJSON: detail).what
    }
    #expect(what(#"{"step":"Exposure","revision":12,"nodes":1}"#) == "Edited: Exposure")
    #expect(what(#"{"history":1,"step":"Rotate right","revision":3}"#) == "Went back or forward to “Rotate right”")
    #expect(what(#"{"snapshot":"save","name":"Warm","revision":3}"#) == "Snapshot saved: “Warm”")
    #expect(what(#"{"snapshot":"delete","name":"","revision":3}"#) == "Snapshot deleted")
    #expect(what(#"{"step":"Reset","removed":true}"#) == "Edits removed")
    #expect(what(#"{"step":""}"#) == "Edited")
}

@Test func aDropACatalogueAndARecipeAreNamed() {
    let drop = AuditLine.describe(event: "catalogue.add", path: "/cat/vurio",
                                  detailJSON: #"{"how":"import","imported":3,"linked":0,"folders":0,"already":2,"skipped":1,"failed":0}"#)
    #expect(drop.what == "3 photos imported")
    #expect(drop.note == "2 already there, 1 skipped")

    let renamed = AuditLine.describe(event: "catalogue.rename", path: "/cats/Trips",
                                     detailJSON: #"{"id":"x","name":"Trips","to_name":"Journeys","to":"/cats/Journeys"}"#)
    #expect(renamed.what == "Catalogue renamed")
    #expect(renamed.subject == "Trips")
    #expect(renamed.note == "to “Journeys”")

    let deleted = AuditLine.describe(event: "catalogue.delete", path: "/cats/Trips",
                                     detailJSON: #"{"name":"Trips","kept_files":1,"kept_folder":"/cats/Trips/vurio"}"#)
    #expect(deleted.note == "1 photo kept in /cats/Trips/vurio")

    let recipe = AuditLine.describe(event: "recipe.update", path: "", detailJSON: #"{"name":"Mono red","was_name":"Mono"}"#)
    #expect(recipe.subject == "Mono red")
    #expect(recipe.note == "was “Mono”")
    let imported = AuditLine.describe(event: "recipe.import", path: "",
                                      detailJSON: #"{"imported":1,"replaced":1,"names":["A","B"]}"#)
    #expect(imported.what == "2 recipes imported")
    #expect(imported.subject == "A, B")
}

@Test func aKindThisBuildDoesNotKnowStillShows() {
    let line = AuditLine.describe(event: "something.new", path: "/p/a.jpg", detailJSON: "not json")
    #expect(line.what == "something.new")
    #expect(line.subject == "a.jpg")
    #expect(AuditLine.kindLabel("something.new") == "something.new")
    #expect(AuditLine.kindLabel("edit") == "Edits")
}

@Test func theAppOnThisMacIsNotShownAsARunOfZeroBytes() {
    #expect(AuditLine.actorLabel("unix-abstract:%00%00%00%00") == "this Mac")
    #expect(AuditLine.actorLabel("unix:/tmp/x.sock") == "this Mac")
    #expect(AuditLine.actorLabel("ipv4:127.0.0.1:51234") == "this Mac")
    #expect(AuditLine.actorLabel("ipv4:192.168.1.20:51234") == "ipv4:192.168.1.20:51234")
    #expect(AuditLine.actorLabel("") == "")
}

@Test func theServersTimeIsUTC() {
    let date = AuditLine.date("2026-12-27T14:05:09Z")
    #expect(date != nil)
    #expect(AuditLine.date("2026-12-27 14:05:09") == date)
    var utc = Calendar(identifier: .gregorian)
    utc.timeZone = TimeZone(identifier: "UTC")!
    #expect(utc.component(.hour, from: date!) == 14)
    #expect(AuditLine.date("yesterday") == nil)
}

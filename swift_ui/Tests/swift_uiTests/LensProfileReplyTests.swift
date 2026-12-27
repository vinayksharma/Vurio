import Testing
import Foundation
@testable import VURIO

// CATCHUP-3: what the app takes from a lens profile reply.

@Test func lensProfileReplyGivesNumbersAndTheProfilesName() {
    let text = #"{"distortion":-0.0123,"ca_red":0.0002,"vignetting":1,"fill":true,"profile":"XF35mmF1.4 R · 35 mm f/2"}"#
    let settings = LensProfileReply.settings(fromJSON: text)
    #expect(settings?.name == "XF35mmF1.4 R · 35 mm f/2")
    #expect(settings?.numbers["distortion"] == -0.0123)
    #expect(settings?.numbers["ca_red"] == 0.0002)
    #expect(settings?.numbers["vignetting"] == 1)
    // A switch is not a slider's number, and the name is not a setting.
    #expect(settings?.numbers["fill"] == nil)
    #expect(settings?.numbers["profile"] == nil)
}

@Test func lensProfileReplyRefusesWhatIsNotAnObject() {
    #expect(LensProfileReply.settings(fromJSON: "") == nil)
    #expect(LensProfileReply.settings(fromJSON: "[1, 2]") == nil)
    #expect(LensProfileReply.settings(fromJSON: "{}")?.numbers.isEmpty == true)
}

@Test func aFineSliderShowsTheDecimalsItMovesIn() {
    #expect(ParamSlider.text(0.0002, in: -0.02...0.02, step: 0.0001) == "+0.0002")
    #expect(ParamSlider.text(-0.069, in: -1...1, step: 0.001) == "-0.069")
    #expect(ParamSlider.decimals(for: -0.02...0.02, step: 0.0001) == 4)
    // Every other slider reads as before.
    #expect(ParamSlider.text(0.5, in: -1...1, step: 0.01) == "+0.50")
    #expect(ParamSlider.text(0.5, in: -1...1) == "+0.50")
    #expect(ParamSlider.decimals(for: 0...100, step: 1) == 0)
}

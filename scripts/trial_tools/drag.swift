// Drags the pointer from one screen point to another with real events.
// cliclick's dd/dm/du does not reliably start an AppKit drag session
// (SwiftUI List onMove, .onDrag rows); this does.
//   drag x1 y1 x2 y2 [steps=22] [stepMs=30] [holdMs=250]
import CoreGraphics
import Foundation

let a = CommandLine.arguments.dropFirst().compactMap { Double($0) }
guard a.count >= 4 else {
    FileHandle.standardError.write("usage: drag x1 y1 x2 y2 [steps stepMs holdMs]\n".data(using: .utf8)!)
    exit(2)
}
let from = CGPoint(x: a[0], y: a[1]), to = CGPoint(x: a[2], y: a[3])
let steps = a.count > 4 ? max(2, Int(a[4])) : 22
let stepMs = a.count > 5 ? a[5] : 30
let holdMs = a.count > 6 ? a[6] : 250
let source = CGEventSource(stateID: .hidSystemState)
func post(_ type: CGEventType, _ p: CGPoint) {
    CGEvent(mouseEventSource: source, mouseType: type, mouseCursorPosition: p, mouseButton: .left)?.post(tap: .cghidEventTap)
}
func pause(_ ms: Double) { usleep(useconds_t(ms * 1000)) }
post(.mouseMoved, from); pause(80)
post(.leftMouseDown, from); pause(holdMs)
for i in 1...steps {
    let t = Double(i) / Double(steps)
    post(.leftMouseDragged, CGPoint(x: from.x + (to.x - from.x) * t, y: from.y + (to.y - from.y) * t))
    pause(stepMs)
}
pause(300)
post(.leftMouseUp, to)

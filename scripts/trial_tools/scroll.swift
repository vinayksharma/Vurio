// Turns the mouse wheel at a screen point. cliclick cannot post scroll
// events. Line units make it a notched mouse wheel; negative lines roll
// toward the user (content moves up).
//   scroll lines x y [shift]
import CoreGraphics
import Foundation

let args = Array(CommandLine.arguments.dropFirst())
guard args.count >= 3, let lines = Int32(args[0]), let x = Double(args[1]), let y = Double(args[2]) else {
    FileHandle.standardError.write("usage: scroll lines x y [shift]\n".data(using: .utf8)!)
    exit(2)
}
CGWarpMouseCursorPosition(CGPoint(x: x, y: y))
usleep(60_000)
let step: Int32 = lines < 0 ? -1 : 1
for _ in 0..<abs(lines) {
    if let e = CGEvent(scrollWheelEvent2Source: nil, units: .line, wheelCount: 1, wheel1: step, wheel2: 0, wheel3: 0) {
        if args.count > 3, args[3] == "shift" { e.flags = .maskShift }
        e.post(tap: .cghidEventTap)
    }
    usleep(25_000)
}

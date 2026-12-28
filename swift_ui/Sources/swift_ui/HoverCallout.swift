import SwiftUI

/// Shows `text` in the app's own callout (the status bar's panel, hoisted
/// to window level by StatusCalloutHost) while the pointer is over the
/// view, rising from the view's top centre. Replaces the system tooltip on
/// controls that carry no label of their own, such as the catalogue chips.
private struct HoverCalloutModifier: ViewModifier {
    let text: String
    /// Seconds the pointer rests before the callout rises (0 = at once).
    var delay: Double = 0
    @State private var frame: CGRect = .zero
    @State private var hovering = false
    @State private var pending: Task<Void, Never>?

    func body(content: Content) -> some View {
        content
            .background(
                GeometryReader { geo in
                    Color.clear
                        .onAppear { frame = geo.frame(in: .global) }
                        .onChange(of: geo.frame(in: .global)) { _, newFrame in
                            frame = newFrame
                            if hovering { CalloutState.shared.show(text, at: anchor(newFrame)) }
                        }
                }
            )
            .onHover { inside in
                hovering = inside
                pending?.cancel()
                pending = nil
                if inside, !text.isEmpty {
                    if delay <= 0 {
                        CalloutState.shared.show(text, at: anchor(frame))
                    } else {
                        pending = Task { @MainActor in
                            try? await Task.sleep(nanoseconds: UInt64(delay * 1_000_000_000))
                            // Not over a control that is being dragged.
                            guard !Task.isCancelled, hovering, NSEvent.pressedMouseButtons == 0 else { return }
                            CalloutState.shared.show(text, at: anchor(frame))
                        }
                    }
                } else {
                    CalloutState.shared.hide(text)
                }
            }
            .onChange(of: text) { old, new in
                if hovering, delay <= 0 || CalloutState.shared.text == old {
                    CalloutState.shared.hide(old)
                    CalloutState.shared.show(new, at: anchor(frame))
                }
            }
            .onDisappear {
                pending?.cancel()
                if hovering { CalloutState.shared.hide(text) }
                hovering = false
            }
    }

    private func anchor(_ frame: CGRect) -> CGPoint {
        CGPoint(x: frame.midX, y: frame.minY)
    }
}

extension View {
    /// The app's hover callout with `text` (one line, or several joined by
    /// newlines), raised from this view's top edge while the pointer is over
    /// it. Empty text shows nothing.
    func hoverCallout(_ text: String) -> some View {
        modifier(HoverCalloutModifier(text: text))
    }

    /// TIP-1: what a control does, as the server describes it: a sentence
    /// or two, wrapped, raised after the pointer has rested on the control
    /// and taken down by a press. An optional `title` goes on a line above.
    func hoverTip(_ sentence: String, title: String = "") -> some View {
        modifier(HoverCalloutModifier(text: HoverTip.text(sentence, title: title), delay: 0.6))
    }
}

enum HoverTip {
    /// The callout does not wrap by itself: lines of at most `width` characters.
    static func wrap(_ sentence: String, width: Int = 46) -> String {
        var lines: [String] = []
        for paragraph in sentence.split(separator: "\n", omittingEmptySubsequences: false) {
            var line = ""
            for word in paragraph.split(separator: " ") {
                if line.isEmpty { line = String(word) }
                else if line.count + 1 + word.count <= width { line += " " + word }
                else { lines.append(line); line = String(word) }
            }
            lines.append(line)
        }
        return lines.joined(separator: "\n")
    }

    /// The first `count` sentences. The server's descriptions are written
    /// for an agent as much as for a person and go on into versions and
    /// neighbouring tools; a callout wants the part that says what it does.
    static func lead(_ text: String, sentences count: Int) -> String {
        var out = "", taken = 0
        let chars = Array(text.trimmingCharacters(in: .whitespacesAndNewlines))
        for (i, c) in chars.enumerated() {
            out.append(c)
            let last = i + 1 == chars.count
            if c == ".", last || chars[i + 1] == " ", !out.hasSuffix("e.g."), !out.hasSuffix("i.e.") {
                taken += 1
                if taken == count { break }
            }
        }
        return out
    }

    static func text(_ sentence: String, title: String = "") -> String {
        let body = wrap(sentence.trimmingCharacters(in: .whitespacesAndNewlines))
        if body.isEmpty { return "" }
        return title.isEmpty ? body : title.uppercased() + "\n" + body
    }
}

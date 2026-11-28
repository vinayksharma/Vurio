import AppKit

/// What the pasteboard holds for the chain's paste buttons: a chain (one
/// copied tool is a one-node chain) or nothing usable. The pasteboard
/// sends no change notification, so the panel polls its change count while
/// it is shown; the text is parsed again only when that count moves.
@MainActor
final class ChainClipboard: ObservableObject {
    static let shared = ChainClipboard()

    static let pasteboardType = NSPasteboard.PasteboardType("com.vurio.chain-json")

    /// The tools of the chain on the pasteboard, in order; nil when it
    /// holds no chain.
    @Published private(set) var tools: [String]?

    private var changeCount = -1

    /// Plain text larger than this is not a chain anyone copied by hand,
    /// and parsing it twice a second would be waste.
    private static let maxPlainTextBytes = 4 << 20

    /// Re-read the pasteboard if it changed since the last look.
    func refresh() {
        let pasteboard = NSPasteboard.general
        guard pasteboard.changeCount != changeCount else { return }
        changeCount = pasteboard.changeCount
        let next = Self.read(pasteboard)?.nodes.map(\.tool)
        if next != tools { tools = next }
    }

    /// Poll until the calling task is cancelled (the panel's `.task`).
    func watch() async {
        while !Task.isCancelled {
            refresh()
            try? await Task.sleep(nanoseconds: 500_000_000)
        }
    }

    /// The chain on the pasteboard: our own type first, then plain text
    /// (a chain pasted in from a file or a message).
    static func read(_ pasteboard: NSPasteboard = .general) -> ChainDocument? {
        let text: String
        if let own = pasteboard.string(forType: pasteboardType) {
            text = own
        } else if let plain = pasteboard.string(forType: .string), plain.utf8.count <= maxPlainTextBytes,
                  plain.first(where: { !$0.isWhitespace }).map({ $0 == "{" || $0 == "[" }) == true {
            text = plain
        } else {
            return nil
        }
        guard let doc = ChainDocument.parseChainText(text), !doc.nodes.isEmpty else { return nil }
        return doc
    }

    /// Put a chain on the pasteboard, as our own type and as plain text.
    func write(_ doc: ChainDocument) {
        let text = doc.serialize()
        let pasteboard = NSPasteboard.general
        pasteboard.clearContents()
        pasteboard.setString(text, forType: Self.pasteboardType)
        pasteboard.setString(text, forType: .string)
        refresh()
    }
}

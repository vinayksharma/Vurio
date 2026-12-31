import XCTest
import SwiftUI
import AppKit
@testable import VURIO

/// STRIP-1: the rows of the VU and BINNED lists (and so the film strips
/// inside them) take the list's width again whenever the window is resized.
///
/// The lists are a `VurioScroller`: an AppKit scroll view whose document
/// places pooled hosting views by hand. Nothing in AppKit resizes those for
/// us, which is how the strips once kept the width they were first laid out
/// with. These tests hold the behaviour in a window that is never shown, so
/// they need no screen.
@MainActor
final class StripFillWidthTests: XCTestCase {

    /// What a row's SwiftUI content was last laid out at, by row index.
    private final class WidthLog {
        var widths: [Int: CGFloat] = [:]
    }

    private struct Row: View {
        let index: Int
        let log: WidthLog
        var body: some View {
            // The same sizing a day card and a group card use.
            // Recorded on every layout pass, not in onAppear: a pooled row is
            // handed another index without appearing again.
            GeometryReader { geo in
                let _ = (log.widths[index] = geo.size.width)
                Color.clear
            }
            .frame(maxWidth: .infinity, alignment: .leading)
        }
    }

    private struct Harness: View {
        let log: WidthLog
        let rowHeight: CGFloat
        @State private var selection: Int? = nil
        var body: some View {
            VurioScroller(itemCount: 200, rowHeight: rowHeight, selection: $selection) { index in
                Row(index: index, log: log)
            }
        }
    }

    private func makeWindow(width: CGFloat, height: CGFloat, log: WidthLog,
                            rowHeight: CGFloat = 140) -> NSWindow {
        let window = NSWindow(contentRect: NSRect(x: 0, y: 0, width: width, height: height),
                              styleMask: [.titled, .resizable], backing: .buffered, defer: false)
        window.isReleasedWhenClosed = false
        window.contentView = NSHostingView(rootView: Harness(log: log, rowHeight: rowHeight))
        settle(window)
        return window
    }

    /// Lets AppKit lay out and SwiftUI run the passes it defers to the run loop.
    private func settle(_ window: NSWindow) {
        for _ in 0..<4 {
            window.contentView?.layoutSubtreeIfNeeded()
            RunLoop.main.run(until: Date().addingTimeInterval(0.03))
        }
    }

    private func resize(_ window: NSWindow, width: CGFloat, height: CGFloat) {
        window.setContentSize(NSSize(width: width, height: height))
        settle(window)
    }

    private func scrollView(in view: NSView?) -> VurioScrollView? {
        guard let view else { return nil }
        if let found = view as? VurioScrollView { return found }
        for sub in view.subviews {
            if let found = scrollView(in: sub) { return found }
        }
        return nil
    }

    /// The rows on screen: the document's hosting views that are not pooled.
    private func shownRows(_ scroll: VurioScrollView) -> [NSView] {
        (scroll.documentView?.subviews ?? []).filter { !$0.isHidden }
    }

    /// The width the list has in a window this wide. With a mouse attached
    /// (or "Show scroll bars: Always") macOS gives the scroll bar its own
    /// strip beside the content; with a trackpad it is drawn over it.
    private func listWidth(_ scroll: VurioScrollView, inWindow width: CGFloat) -> CGFloat {
        guard scroll.scrollerStyle == .legacy, let bar = scroll.verticalScroller, !bar.isHidden else { return width }
        return width - bar.frame.width
    }

    private func assertRowsFill(_ window: NSWindow, _ log: WidthLog, clipWidth expected: CGFloat? = nil,
                                file: StaticString = #filePath, line: UInt = #line) throws {
        let scroll = try XCTUnwrap(scrollView(in: window.contentView), "no list in the window", file: file, line: line)
        let document = try XCTUnwrap(scroll.documentView, file: file, line: line)
        let clip = scroll.contentView.bounds.width
        XCTAssertGreaterThan(clip, 0, file: file, line: line)
        if let expected {
            XCTAssertEqual(clip, listWidth(scroll, inWindow: expected), accuracy: 0.5, "the list did not take the window's width", file: file, line: line)
        }
        XCTAssertEqual(document.frame.width, clip, accuracy: 0.5, "the document kept a stale width", file: file, line: line)
        let rows = shownRows(scroll)
        XCTAssertFalse(rows.isEmpty, "no rows are shown", file: file, line: line)
        for row in rows {
            XCTAssertEqual(row.frame.minX, 0, accuracy: 0.5, file: file, line: line)
            XCTAssertEqual(row.frame.width, clip, accuracy: 0.5, "a row kept a stale width", file: file, line: line)
        }
        // And the SwiftUI content inside the rows was laid out at that width.
        let first = Int((scroll.contentView.bounds.minY / 140).rounded(.down))
        let laidOut = try XCTUnwrap(log.widths[first], "row \(first) was never laid out", file: file, line: line)
        XCTAssertEqual(laidOut, clip, accuracy: 0.5, "the row's content kept a stale width", file: file, line: line)
    }

    func testRowsTakeTheListWidthWhenFirstShown() throws {
        let log = WidthLog()
        let window = makeWindow(width: 900, height: 600, log: log)
        defer { window.close() }
        try assertRowsFill(window, log, clipWidth: 900)
    }

    func testRowsGrowWithTheWindow() throws {
        let log = WidthLog()
        let window = makeWindow(width: 900, height: 600, log: log)
        defer { window.close() }
        resize(window, width: 1500, height: 600)
        try assertRowsFill(window, log, clipWidth: 1500)
    }

    func testRowsShrinkWithTheWindow() throws {
        let log = WidthLog()
        let window = makeWindow(width: 1500, height: 600, log: log)
        defer { window.close() }
        resize(window, width: 700, height: 600)
        try assertRowsFill(window, log, clipWidth: 700)
    }

    /// A resize in many small steps, as a drag of the window's edge gives.
    func testRowsFollowEveryStepOfADrag() throws {
        let log = WidthLog()
        let window = makeWindow(width: 800, height: 600, log: log)
        defer { window.close() }
        for width in stride(from: CGFloat(820), through: 1400, by: 58) {
            window.setContentSize(NSSize(width: width, height: 600))
            window.contentView?.layoutSubtreeIfNeeded()
            let scroll = try XCTUnwrap(scrollView(in: window.contentView))
            let clip = scroll.contentView.bounds.width
            XCTAssertEqual(clip, listWidth(scroll, inWindow: width), accuracy: 0.5)
            // Synchronously, with no turn of the run loop: no frame is drawn
            // at the stale width.
            for row in shownRows(scroll) {
                XCTAssertEqual(row.frame.width, clip, accuracy: 0.5, "a row lagged behind at width \(width)")
            }
        }
        settle(window)
        try assertRowsFill(window, log)
    }

    /// Rows that come on screen after a resize (new from the pool, or reused)
    /// are placed at the new width, not the one the pool was made at.
    func testRowsScrolledInAfterAResizeHaveTheNewWidth() throws {
        let log = WidthLog()
        let window = makeWindow(width: 900, height: 600, log: log)
        defer { window.close() }
        let scroll = try XCTUnwrap(scrollView(in: window.contentView))
        // Fill the pool at the first width.
        scroll.contentView.scroll(to: NSPoint(x: 0, y: 140 * 20))
        scroll.reflectScrolledClipView(scroll.contentView)
        settle(window)
        resize(window, width: 1300, height: 600)
        scroll.contentView.scroll(to: NSPoint(x: 0, y: 140 * 60))
        scroll.reflectScrolledClipView(scroll.contentView)
        settle(window)
        try assertRowsFill(window, log, clipWidth: 1300)
        scroll.contentView.scroll(to: NSPoint(x: 0, y: 0))
        scroll.reflectScrolledClipView(scroll.contentView)
        settle(window)
        try assertRowsFill(window, log, clipWidth: 1300)
    }

    /// A taller window shows more rows; the added ones are there at once.
    func testATallerWindowShowsMoreRows() throws {
        let log = WidthLog()
        let window = makeWindow(width: 900, height: 420, log: log)
        defer { window.close() }
        let scroll = try XCTUnwrap(scrollView(in: window.contentView))
        let before = shownRows(scroll).count
        resize(window, width: 900, height: 980)
        let after = shownRows(scroll).count
        XCTAssertGreaterThan(after, before)
        XCTAssertGreaterThanOrEqual(after, Int((scroll.contentView.bounds.height / 140).rounded(.up)))
        try assertRowsFill(window, log, clipWidth: 900)
    }
}

import SwiftUI
import AppKit

/// MENUBAR-1: what the server's rings show, as plain values, so the status
/// bar and the menu bar draw the same thing from the same reading.
struct ServerRingsState: Equatable {
    var isOnline = true
    var isPaused = false
    /// Duplicate finding, 0...1; nil when no run is in flight.
    var finding: Double? = nil
    /// Face scan, 0...1; nil when caught up.
    var face: Double? = nil
}

extension AppState {
    var rings: ServerRingsState {
        var s = ServerRingsState(isOnline: isOnline, isPaused: isPaused)
        if !isPaused && duplicateFindingTotal > 0 && duplicateFindingCompleted < duplicateFindingTotal {
            s.finding = isOnline ? min(1.0, Double(duplicateFindingCompleted) / Double(duplicateFindingTotal)) : 0.0
        }
        if !isPaused && isFaceScanning {
            s.face = isOnline ? min(1.0, faceScanFraction) : 0.0
        }
        return s
    }
}

/// The server's dot and its concentric progress rings: the dot (green
/// online, red offline, a pause mark when paused), the duplicate finding
/// ring around it and the face scan ring outside that. The footprint is a
/// constant 14pt; the rings draw past it (the outer one is 19pt across).
struct ServerRings: View {
    let state: ServerRingsState
    /// The pause mark breathes in the app; a picture for the menu bar is
    /// still.
    var animated = true

    @State private var isBreathing = false

    var body: some View {
        ZStack {
            if state.isPaused {
                let lit = isBreathing || !animated
                Image(systemName: "pause.fill")
                    .font(.system(size: 10, weight: .bold))
                    .foregroundColor(Theme.error)
                    .shadow(color: Theme.error, radius: lit ? 6 : 2)
                    .opacity(lit ? 1.0 : 0.4)
                    .brightness(lit ? 0.2 : 0.0)
                    .frame(width: 14, height: 14)
                    .onAppear {
                        guard animated else { return }
                        withAnimation(.easeInOut(duration: 1.0).repeatForever(autoreverses: true)) {
                            isBreathing = true
                        }
                    }
                    .onDisappear { isBreathing = false }
            } else {
                Circle()
                    .fill(state.isOnline ? Theme.success : Theme.error)
                    .brightness(0.3)
                    .frame(width: 8, height: 8)
                    .shadow(color: state.isOnline ? Theme.success : Theme.error, radius: 6)
            }

            if let finding = state.finding {
                Circle()
                    .trim(from: 0, to: CGFloat(finding))
                    .stroke(Theme.similarityRing, lineWidth: 2)
                    .rotationEffect(.degrees(-90))
                    .frame(width: 14, height: 14)
                    .animation(animated ? .linear(duration: 0.5) : nil, value: finding)
            }

            // Face sweep: the outer ring, one ring outside the finder's.
            // Both are trailing sweeps over processed files, so they stack
            // concentric on the dot, in the pastel pair that keys the
            // details panel's splotches.
            if let face = state.face {
                Circle()
                    .trim(from: 0, to: CGFloat(face))
                    .stroke(Theme.faceRing, lineWidth: 2)
                    .rotationEffect(.degrees(-90))
                    .frame(width: 19, height: 19)
                    .animation(animated ? .linear(duration: 0.5) : nil, value: face)
            }
        }
        // Constant footprint no matter what's showing (bare dot, pause
        // icon, rings): the rings draw past these bounds instead of
        // resizing what holds them.
        .frame(width: 14, height: 14)
    }
}

/// The server's details: every pipeline stat, each with a splotch keyed to
/// its bar-segment or sweep-ring colour, and the raw (x/y) behind each
/// percentage. Sweeps stay listed while caught up so the panel keeps a
/// stable shape. Shown by the status dot's callout and by the menu bar.
struct ServerDetailsPanel: View {
    @ObservedObject var appState: AppState
    /// The callout's last line says what a click on the dot does; the menu
    /// bar has a button instead.
    var showsPauseHint = true

    @AppStorage("advancedOverlayEnabled") private var advancedOverlayEnabled = false

    /// "(x/y)": the raw numbers behind a stat, in the advanced-overlay
    /// font (Menlo 9, dimmed) so the user can see how each percentage is
    /// computed. Pure counts with no natural denominator show just "(x)".
    private func counts(_ x: Int32, _ y: Int32? = nil) -> String {
        if let y { return "(\(x.formatted(.number))/\(y.formatted(.number)))" }
        return "(\(x.formatted(.number)))"
    }

    private func pctText(_ x: Int32, _ y: Int32) -> String {
        guard y > 0 else { return "" }
        return min(1.0, Double(x) / Double(y)).formatted(.percent.precision(.fractionLength(0)))
    }

    var body: some View {
        VStack(alignment: .leading, spacing: 3) {
            statRow(Theme.surfaceElevated, "FILES SCANNED",
                    counts(appState.scannedFilesCount))
            statRow(Theme.accent,
                    "FILES PROCESSED \(pctText(appState.processedFilesCount, appState.scannedFilesCount))",
                    counts(appState.processedFilesCount, appState.scannedFilesCount))
            statRow(Theme.similarityRing,
                    appState.duplicateFindingTotal > 0
                        ? "SIMILARITY SCAN \(pctText(appState.duplicateFindingCompleted, appState.duplicateFindingTotal))"
                        : "SIMILARITY SCAN CAUGHT UP",
                    appState.duplicateFindingTotal > 0
                        ? counts(appState.duplicateFindingCompleted, appState.duplicateFindingTotal)
                        : nil)
            statRow(Theme.success, "SIMILAR IMAGES FOUND",
                    counts(appState.duplicateFilesCount))
            statRow(Theme.faceRing,
                    appState.faceScanTotal > 0
                        ? "FACE SCAN \(pctText(appState.faceScanCompleted, appState.faceScanTotal))"
                        : "FACE SCAN CAUGHT UP",
                    appState.faceScanTotal > 0
                        ? counts(appState.faceScanCompleted, appState.faceScanTotal)
                        : nil)
            statRow(Theme.error, "ERRORS",
                    counts(appState.errorFilesCount))
            if advancedOverlayEnabled {
                statRow(nil, "ACTIVE THREADS",
                        counts(appState.threadCount, appState.maxThreads))
            }
            statRow(nil, "REGISTERED PATHS",
                    counts(Int32(appState.registeredDirs.count)))
            if showsPauseHint {
                Text(appState.isPaused ? "CLICK THE CENTER TO RESUME ALL PROCESSING"
                                       : "CLICK THE CENTER TO PAUSE ALL PROCESSING")
                    .font(.custom("Menlo", size: 8))
                    .foregroundColor(Color.gray)
                    .padding(.top, 2)
            }
        }
    }

    /// One stat line: splotch (clear when the stat has no bar/ring colour,
    /// so labels stay aligned), label, and the raw counts dimmed beside it.
    @ViewBuilder
    private func statRow(_ splotch: Color?, _ label: String, _ detail: String?) -> some View {
        HStack(spacing: 5) {
            RoundedRectangle(cornerRadius: 1.5)
                .fill(splotch ?? Color.clear)
                .frame(width: 6, height: 6)
            Text(label)
                .font(.custom("Menlo", size: 10))
                .foregroundColor(.white)
            if let detail {
                Text(detail)
                    .font(.custom("Menlo", size: 9))
                    .foregroundColor(Color.gray)
            }
        }
    }
}

/// MENUBAR-1: the same reading drawn for the menu bar, where an icon is a
/// template: one colour with transparency, which macOS recolours for a
/// light or dark bar, the pressed state and an inactive display. So state
/// is told by shape, not colour: the logo's "V" online, dimmed and struck
/// through offline, the pause mark when paused; the two rings by their place, each over a
/// faint track of its full circle. No glow. 18pt square, the outer ring
/// 16pt across.
struct ServerRingsGlyph: View {
    let state: ServerRingsState

    var body: some View {
        ZStack {
            if state.isPaused {
                Image(systemName: "pause.fill")
                    .font(.system(size: 9, weight: .bold))
            } else {
                // The logo's "V" (the system font at its heaviest, as the
                // Dock icon draws it), not a dot: a lone dot in the menu
                // bar reads as a record button. It fills the icon while
                // nothing is running and steps inside the rings when one
                // is. Offline it is dimmed and struck through.
                Text("V")
                    .font(.system(size: hasRing ? 8 : 15, weight: .black))
                    .opacity(state.isOnline ? 1 : 0.4)
                if !state.isOnline {
                    Path { p in
                        p.move(to: CGPoint(x: 3, y: 15))
                        p.addLine(to: CGPoint(x: 15, y: 3))
                    }
                    .stroke(style: StrokeStyle(lineWidth: 1.5, lineCap: .round))
                    .frame(width: 18, height: 18)
                }
            }
            if let finding = state.finding {
                ring(finding, diameter: 10.5)
            }
            if let face = state.face {
                ring(face, diameter: 15.5)
            }
        }
        .foregroundColor(.black)
        .frame(width: 18, height: 18)
    }

    private var hasRing: Bool { state.finding != nil || state.face != nil }

    private func ring(_ fraction: Double, diameter: CGFloat) -> some View {
        ZStack {
            Circle().stroke(Color.black.opacity(0.3), lineWidth: 1.5)
            Circle()
                .trim(from: 0, to: CGFloat(fraction))
                .stroke(Color.black, style: StrokeStyle(lineWidth: 1.5, lineCap: .round))
                .rotationEffect(.degrees(-90))
        }
        .frame(width: diameter, height: diameter)
    }
}

/// MENUBAR-1: the menu bar item's picture. The menu bar draws a label as an
/// image, so the glyph is rendered to one each time its reading changes,
/// and marked as a template.
struct MenuBarServerLabel: View {
    /// The setting that shows or hides the item (Settings › Advanced).
    static let shownKey = "showMenuBarItem"

    @ObservedObject var appState: AppState

    var body: some View {
        Image(nsImage: Self.picture(appState.rings))
            .accessibilityLabel(appState.isPaused ? "Vurio server, paused"
                                : appState.isOnline ? "Vurio server" : "Vurio server, offline")
    }

    @MainActor
    static func picture(_ state: ServerRingsState) -> NSImage {
        let renderer = ImageRenderer(content: ServerRingsGlyph(state: state))
        renderer.scale = NSScreen.main?.backingScaleFactor ?? 2
        let image = renderer.nsImage ?? NSImage(size: NSSize(width: 18, height: 18))
        image.isTemplate = true
        return image
    }
}

/// MENUBAR-1: what a click on the menu bar item shows: the rings, the
/// server's state, the same details as the status dot's callout, and the
/// pause control.
struct MenuBarServerPanel: View {
    @ObservedObject var appState: AppState
    @ObservedObject private var catalogueModel = CatalogueModel.shared

    private var stateText: String {
        if !appState.isOnline { return "OFFLINE" }
        return appState.isPaused ? "BACKGROUND PROCESSING PAUSED" : "ONLINE"
    }

    var body: some View {
        VStack(alignment: .leading, spacing: 10) {
            HStack(spacing: 10) {
                ServerRings(state: appState.rings)
                    .frame(width: 22, height: 22)
                VStack(alignment: .leading, spacing: 2) {
                    Text("VURIO SERVER")
                        .font(.custom("Menlo", size: 11).weight(.bold))
                        .foregroundColor(.white)
                    Text(stateText)
                        .font(.custom("Menlo", size: 9))
                        .foregroundColor(appState.isOnline && !appState.isPaused ? Color.gray : Theme.error)
                }
            }
            if let catalogue = catalogueModel.open {
                Text(catalogue.name)
                    .font(.custom("Menlo", size: 9))
                    .foregroundColor(Color.gray)
                    .lineLimit(1)
                    .truncationMode(.middle)
            }
            if appState.isOnline {
                ServerDetailsPanel(appState: appState, showsPauseHint: false)
            } else {
                Text("SERVER OFFLINE")
                    .font(.custom("Menlo", size: 10))
                    .foregroundColor(.white)
            }
            Button(action: { Task { await appState.togglePause() } }) {
                Text(appState.isPaused ? "Resume Background Processing" : "Pause Background Processing")
                    .frame(maxWidth: .infinity)
            }
            .vurioButtonStyle()
            .disabled(!appState.isOnline)
        }
        .padding(12)
        .frame(minWidth: 260, alignment: .leading)
        .background(Color.black.opacity(0.85))
        .preferredColorScheme(.dark)
        // The item is shown whether or not a window is open.
        .task { appState.startPolling() }
    }
}

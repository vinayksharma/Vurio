import AppKit
import GRPC
import SwiftUI

/// EXPORT-1 (docs/TODO.md), on CHAIN-6 (docs/todo_tool_chain.md §8): export
/// in one click. The server renders each photo's chain at full resolution
/// and writes a NEW file into the export folder, or copies the source file
/// itself; the original is never moved or changed and an existing name is
/// never reused unless the user allows it. What a click does is decided
/// here, once, and remembered in the catalogue's database (the server's
/// user_settings table, through Get/SetExportSettings): the settings
/// belong to the catalogue, not to this computer's app preferences.
///
/// `ExportSettingsStore` is the app's copy. It starts from the app
/// preferences of before the settings moved (the same keys), is replaced
/// by what the catalogue has stored as soon as that is read, and every
/// change is sent back. A catalogue with nothing stored takes the app's
/// copy as its first settings.
final class ExportSettingsStore: @unchecked Sendable {
    static let shared = ExportSettingsStore()

    private let lock = NSLock()
    private var values: [String: Any] = [:]

    private init() {
        let d = UserDefaults.standard
        for key in ExportSettings.allKeys {
            if let value = d.object(forKey: key) { values[key] = value }
        }
    }

    func object(forKey key: String) -> Any? {
        lock.lock(); defer { lock.unlock() }
        return values[key]
    }
    /// nil for a string that is not set or is empty.
    func string(forKey key: String) -> String? {
        guard let value = object(forKey: key) as? String, !value.isEmpty else { return nil }
        return value
    }
    func integer(forKey key: String) -> Int { (object(forKey: key) as? NSNumber)?.intValue ?? 0 }
    func double(forKey key: String) -> Double { (object(forKey: key) as? NSNumber)?.doubleValue ?? 0 }
    func bool(forKey key: String) -> Bool { (object(forKey: key) as? NSNumber)?.boolValue ?? false }

    /// A change by the user: kept here, in the app preferences (what a
    /// catalogue with nothing stored starts from), and sent to the server.
    func set(_ value: Any?, forKey key: String) {
        lock.lock()
        values[key] = value
        lock.unlock()
        UserDefaults.standard.set(value, forKey: key)
        Task { @MainActor in ExportCenter.shared.settingsChanged() }
    }

    /// What the catalogue has stored replaces the app's copy.
    func apply(_ s: Vurio_Dedup_ExportSettings) {
        lock.lock(); defer { lock.unlock() }
        values[ExportSettings.folderKey] = s.folder
        values[ExportSettings.formatKey] = s.format
        values[ExportSettings.qualityKey] = Int(s.quality)
        values[ExportSettings.limitKey] = s.limitLongSide
        values[ExportSettings.maxSideKey] = Int(s.maxSide)
        values[ExportSettings.denoiseKey] = s.denoise
        values[ExportSettings.upscaleKey] = s.upscale
        values[ExportSettings.dpiKey] = Int(s.dpi)
        values[ExportSettings.originalKey] = s.original
        values[ExportSettings.allowQualityKey] = s.allowQualityAndDpi
        values[ExportSettings.allowSourceKey] = s.allowSourceFiles
        values[ExportSettings.overwriteKey] = s.overwrite
        values[ExportSettings.scopeKey] = s.scope
    }

    /// The app's copy, as the message the server stores.
    func message() -> Vurio_Dedup_ExportSettings {
        Vurio_Dedup_ExportSettings.with {
            $0.folder = ExportSettings.chosenFolder
            $0.format = string(forKey: ExportSettings.formatKey) ?? ""
            $0.quality = Int32(min(100, max(0, integer(forKey: ExportSettings.qualityKey))))
            $0.limitLongSide = ExportSettings.limitEnabled
            $0.maxSide = Int32(max(0, integer(forKey: ExportSettings.maxSideKey)))
            $0.denoise = min(1, max(0, ExportSettings.denoise))
            $0.upscale = ExportSettings.upscale
            $0.dpi = Int32(max(0, ExportSettings.dpi))
            $0.original = ExportSettings.original
            $0.allowQualityAndDpi = ExportSettings.allowQualityAndDpi
            $0.allowSourceFiles = ExportSettings.allowSourceFiles
            $0.overwrite = ExportSettings.overwrite
            $0.scope = ExportSettings.scope.rawValue
        }
    }
}

struct ExportSettings {
    static let folderKey = "exportFolder"
    static let formatKey = "exportFormat"
    static let qualityKey = "exportQuality"
    static let limitKey = "exportLimitEnabled"
    static let maxSideKey = "exportMaxSide"
    static let denoiseKey = "exportDenoise"
    static let upscaleKey = "exportUpscale"
    static let dpiKey = "exportDpi"
    static let originalKey = "exportOriginal"
    static let allowQualityKey = "exportAllowQualityAndDpi"
    static let allowSourceKey = "exportAllowSourceFiles"
    static let overwriteKey = "exportOverwrite"
    static let scopeKey = "exportScope"
    static let allKeys = [folderKey, formatKey, qualityKey, limitKey, maxSideKey, denoiseKey, upscaleKey,
                          dpiKey, originalKey, allowQualityKey, allowSourceKey, overwriteKey, scopeKey]

    /// Which photos of a duplicate group a day's or a search's export
    /// takes. A photo in no group is always exported; a photo picked by
    /// hand (the viewer) is exported whatever this says.
    enum Scope: String, CaseIterable {
        /// The representative, and the members that are not duplicates of
        /// it at the current duplicate threshold. The default.
        case distinct
        /// Only the group's representative.
        case representatives
        /// Every member.
        case all

        var label: String {
            switch self {
            case .representatives: return "Group representatives only"
            case .distinct: return "Representatives and non-duplicates"
            case .all: return "All photos"
            }
        }
    }
    static var scope: Scope {
        get { Scope(rawValue: ExportSettingsStore.shared.string(forKey: scopeKey) ?? "") ?? .distinct }
        set { ExportSettingsStore.shared.set(newValue.rawValue, forKey: scopeKey) }
    }

    /// The paths a day's or a search's export takes from `files`, in their
    /// order. `tightness` is the duplicate threshold as a distance from
    /// the representative (the IDENTICAL slider): a member at or under it
    /// is a duplicate. A group none of whose photos would be taken (its
    /// representative is on another day, outside the search, or ejected)
    /// gives its first photo, so no group goes missing from an export.
    static func select(_ files: [Vurio_Dedup_DayFile], scope: Scope, tightness: Double) -> [String] {
        var seen = Set<String>()
        let usable = files.filter { !$0.isEjected && $0.isAvailable && seen.insert($0.filePath).inserted }
        if scope == .all { return usable.map(\.filePath) }
        func taken(_ file: Vurio_Dedup_DayFile) -> Bool {
            if file.groupID.isEmpty || file.isRepresentative { return true }
            return scope == .distinct
                && DuplicateEligibility.distance(similarityScore: file.similarityScore) > tightness
        }
        let represented = Set(usable.filter { !$0.groupID.isEmpty && taken($0) }.map(\.groupID))
        var standIns = Set<String>()
        return usable.filter { file in
            if taken(file) { return true }
            // The first photo of a group that would otherwise give nothing.
            return !represented.contains(file.groupID) && standIns.insert(file.groupID).inserted
        }.map(\.filePath)
    }

    /// Pictures, unless the user chose another folder.
    static var defaultFolder: String {
        FileManager.default.urls(for: .picturesDirectory, in: .userDomainMask).first?.path ?? ""
    }
    /// The folder the user chose; "" when none was.
    static var chosenFolder: String {
        get { ExportSettingsStore.shared.string(forKey: folderKey) ?? "" }
        set { ExportSettingsStore.shared.set(newValue, forKey: folderKey) }
    }
    static var folder: String {
        get { chosenFolder.isEmpty ? defaultFolder : chosenFolder }
        set { chosenFolder = newValue }
    }
    /// The folder exists and can be written to. A drive that is not
    /// plugged in fails here, and the export button then asks for the
    /// settings instead of exporting.
    static var isFolderUsable: Bool {
        let path = folder
        guard !path.isEmpty else { return false }
        var isDirectory: ObjCBool = false
        return FileManager.default.fileExists(atPath: path, isDirectory: &isDirectory)
            && isDirectory.boolValue && FileManager.default.isWritableFile(atPath: path)
    }

    /// The remembered format, or the server's default on first use.
    static func format(fallback: String) -> String {
        ExportSettingsStore.shared.string(forKey: formatKey) ?? fallback
    }
    static func quality(fallback: Int) -> Int {
        let q = ExportSettingsStore.shared.integer(forKey: qualityKey)
        return (1...100).contains(q) ? q : fallback
    }
    static var limitEnabled: Bool { ExportSettingsStore.shared.bool(forKey: limitKey) }
    /// The long side the limit starts at: a web-size export.
    static let defaultMaxSide = 2048
    static var maxSide: Int {
        let v = ExportSettingsStore.shared.integer(forKey: maxSideKey)
        return v > 0 ? v : defaultMaxSide
    }

    static func remember(format: String, quality: Int, limitEnabled: Bool, maxSide: Int) {
        let d = ExportSettingsStore.shared
        d.set(format, forKey: formatKey)
        d.set(quality, forKey: qualityKey)
        d.set(limitEnabled, forKey: limitKey)
        d.set(maxSide, forKey: maxSideKey)
    }
    /// CHAIN-7h: the AI finishing choices (strength 0 = off; upscale on/off).
    static var denoise: Double { ExportSettingsStore.shared.double(forKey: denoiseKey) }
    static var upscale: Bool { ExportSettingsStore.shared.bool(forKey: upscaleKey) }
    static func remember(denoise: Double, upscale: Bool) {
        ExportSettingsStore.shared.set(denoise, forKey: denoiseKey)
        ExportSettingsStore.shared.set(upscale, forKey: upscaleKey)
    }

    /// The resolution written into the file, in pixels per inch; 0 leaves
    /// what the source says. It is a tag: nothing is resampled.
    static let defaultDpi = 300
    static let dpiRange: ClosedRange<Double> = 36...2400
    static var dpi: Int {
        get { ExportSettingsStore.shared.integer(forKey: dpiKey) }
        set { ExportSettingsStore.shared.set(newValue, forKey: dpiKey) }
    }
    /// Export the source file itself instead of the rendered picture.
    /// Counts only while `allowSourceFiles` is on.
    static var original: Bool {
        get { ExportSettingsStore.shared.bool(forKey: originalKey) }
        set { ExportSettingsStore.shared.set(newValue, forKey: originalKey) }
    }

    /// Replace a file of the same name in the export folder instead of
    /// adding " (2)". Off unless switched on. The server never replaces
    /// the source or a photograph of the catalogue, whatever this says.
    static var overwrite: Bool {
        get { ExportSettingsStore.shared.bool(forKey: overwriteKey) }
        set { ExportSettingsStore.shared.set(newValue, forKey: overwriteKey) }
    }

    // Export control (Settings › Advanced): what the export settings offer.
    /// Off: quality and resolution are not offered and every export uses
    /// the defaults. On unless switched off.
    static var allowQualityAndDpi: Bool {
        get { ExportSettingsStore.shared.object(forKey: allowQualityKey) as? Bool ?? true }
        set { ExportSettingsStore.shared.set(newValue, forKey: allowQualityKey) }
    }
    /// On: the source file may be exported in place of the rendered
    /// picture. Off unless switched on: only rendered pictures leave.
    static var allowSourceFiles: Bool {
        get { ExportSettingsStore.shared.bool(forKey: allowSourceKey) }
        set { ExportSettingsStore.shared.set(newValue, forKey: allowSourceKey) }
    }

    @MainActor
    static func chooseFolder(startingAt current: String) -> String? {
        let panel = NSOpenPanel()
        panel.canChooseDirectories = true
        panel.canChooseFiles = false
        panel.canCreateDirectories = true
        panel.allowsMultipleSelection = false
        panel.prompt = "Choose"
        panel.message = "Choose the folder exports are written to."
        if !current.isEmpty { panel.directoryURL = URL(fileURLWithPath: current, isDirectory: true) }
        guard panel.runModal() == .OK, let url = panel.url else { return nil }
        return url.path
    }

    static func label(forFormat id: String) -> String {
        switch id {
        case "jpeg": return "JPEG"
        case "png": return "PNG"
        case "tiff": return "TIFF 16-bit"
        case "heic": return "HEIC"
        case "webp": return "WebP"
        case "avif": return "AVIF"
        default: return id.uppercased()
        }
    }
    static func takesQuality(_ format: String) -> Bool {
        ["jpeg", "heic", "webp", "avif"].contains(format)
    }
}

/// The one export queue of the app. Every export button feeds it; photos
/// are exported one after another with the settings as they were when the
/// button was pressed.
@MainActor
final class ExportCenter: ObservableObject {
    static let shared = ExportCenter()

    struct Defaults: Equatable {
        var formats = ["jpeg", "png", "tiff"]
        var format = "jpeg"
        var quality = 92
        var denoiseAvailable = false
        var upscaleAvailable = false
    }
    @Published private(set) var defaults = Defaults()
    /// The export folder can be written to. False puts the settings icon on
    /// every export button, and a click then opens the settings.
    @Published private(set) var folderReady = ExportSettings.isFolderUsable
    /// Photos done and photos asked for in the run in progress.
    @Published private(set) var done = 0
    @Published private(set) var total = 0
    @Published private(set) var isRunning = false
    /// Of the photos done in this run: how many failed, how many replaced
    /// a file of the same name, and the photo being written now.
    @Published private(set) var failed = 0
    @Published private(set) var replaced = 0
    @Published private(set) var current = ""
    /// What the last run wrote, for "Show in Finder".
    @Published private(set) var lastWritten: [URL] = []

    /// More photos than this in one click asks first.
    static let confirmAbove = 20

    private var queue: [Vurio_Dedup_ExportRequest] = []
    private var failures: [(name: String, why: String)] = []
    private var writtenThisRun: [URL] = []
    /// Cancel was asked for; the photo being written is finished first.
    @Published private(set) var stopRequested = false
    private var defaultsLoaded = false
    /// The media location the export folder is in, "" when in none: an
    /// export there is found by that location's next scan and joins the
    /// catalogue. Anywhere else an export is only a file.
    @Published private(set) var watchedLocation = ""
    private var saveTask: Task<Void, Never>?
    private var unsaved = false
    private var lastSettingsLoad: Date?
    /// Counts the user's changes, to tell whether one came in while a
    /// read or a save was on its way.
    private var changes = 0

    private init() {}

    func refreshFolder() {
        let ready = ExportSettings.isFolderUsable
        if ready != folderReady { folderReady = ready }
    }

    /// Read the catalogue's stored settings into the app's copy. Asked
    /// each time a panel opens and before each export, so a catalogue
    /// opened since is not exported with another's settings.
    func loadSettings(maxAge: TimeInterval = 0) async {
        guard let client = VurioGrpcClient.shared.adjustments else { return }
        // Every export button asks when it appears; one answer serves them all.
        if maxAge > 0, let last = lastSettingsLoad, Date().timeIntervalSince(last) < maxAge { return }
        lastSettingsLoad = Date()
        if unsaved { await flushSettings() } // a change still on its way wins
        let before = changes
        let request = Vurio_Dedup_ExportSettingsRequest.with { $0.defaultFolder = ExportSettings.defaultFolder }
        guard let response = try? await client.getExportSettings(request) else { return }
        // A change made while the answer was on its way, or one that could
        // not be saved, is newer than the answer: the app's copy stands.
        guard changes == before, !unsaved else { return }
        if response.stored {
            ExportSettingsStore.shared.apply(response.settings)
            watchedLocation = response.watchedLocation
        } else {
            // Nothing stored yet: the catalogue starts from the app's copy.
            await sendSettings()
        }
        refreshFolder()
    }

    /// A setting changed: send the lot, shortly, so a dragged slider is
    /// one write and not fifty.
    func settingsChanged() {
        unsaved = true
        changes += 1
        refreshFolder()
        saveTask?.cancel()
        saveTask = Task {
            try? await Task.sleep(nanoseconds: 300_000_000)
            guard !Task.isCancelled else { return }
            // Not flushSettings(): that cancels the waiting save, which
            // here is this very task, and a cancelled task's call to the
            // server is dropped (2026-12-24: no change was ever saved).
            saveTask = nil
            await sendSettings()
        }
    }

    /// Send a waiting change now instead of when its delay runs out.
    private func flushSettings() async {
        saveTask?.cancel()
        saveTask = nil
        await sendSettings()
    }

    /// Store the app's copy in the catalogue. `unsaved` stays set when it
    /// could not be stored, so a later read does not put the old values back.
    private func sendSettings() async {
        guard let client = VurioGrpcClient.shared.adjustments else { return }
        let sending = changes
        let request = Vurio_Dedup_SetExportSettingsRequest.with {
            $0.settings = ExportSettingsStore.shared.message()
            $0.defaultFolder = ExportSettings.defaultFolder
        }
        do {
            // Detached from the caller's cancellation: a save that has
            // started is carried through.
            let location = try await Task { try await client.setExportSettings(request).watchedLocation }.value
            watchedLocation = location
            if changes == sending { unsaved = false }
        } catch {
            MessageCenter.shared.post("The export settings could not be saved: \(Self.text(of: error))")
        }
    }

    /// The server's formats and defaults; asked once.
    func loadDefaults() async {
        guard !defaultsLoaded, let client = VurioGrpcClient.shared.adjustments else { return }
        guard let response = try? await client.describeTools(Vurio_Dedup_Empty()) else { return }
        var d = Defaults()
        if !response.exportFormats.isEmpty { d.formats = response.exportFormats }
        if !response.exportDefaultFormat.isEmpty { d.format = response.exportDefaultFormat }
        if (1...100).contains(Int(response.exportDefaultQuality)) { d.quality = Int(response.exportDefaultQuality) }
        d.denoiseAvailable = response.exportDenoiseAvailable
        d.upscaleAvailable = response.exportUpscaleAvailable
        defaults = d
        defaultsLoaded = true
    }

    /// The request a click makes for one photo, from the saved settings.
    func request(for path: String) -> Vurio_Dedup_ExportRequest {
        let allowTuning = ExportSettings.allowQualityAndDpi
        var format = ExportSettings.format(fallback: defaults.format)
        if !defaults.formats.contains(format) { format = defaults.format }
        return Vurio_Dedup_ExportRequest.with {
            $0.filePath = path
            $0.folder = ExportSettings.folder
            if ExportSettings.allowSourceFiles && ExportSettings.original {
                $0.original = true
                $0.overwrite = ExportSettings.overwrite
                return
            }
            $0.overwrite = ExportSettings.overwrite
            $0.format = format
            // 0 is the server's default, which is what "not allowed to choose" means.
            $0.quality = Int32(allowTuning && ExportSettings.takesQuality(format)
                               ? ExportSettings.quality(fallback: defaults.quality) : 0)
            $0.dpi = Int32(allowTuning ? ExportSettings.dpi : 0)
            $0.maxSide = Int32(ExportSettings.limitEnabled ? ExportSettings.maxSide : 0)
            $0.denoise = defaults.denoiseAvailable ? ExportSettings.denoise : 0
            $0.upscale = ExportSettings.upscale && defaults.upscaleAvailable ? 2 : 1
        }
    }

    /// Export these photos now. `prepare` runs first (the viewer saves a
    /// pending edit). Returns false when nothing was started: no usable
    /// folder, nothing to export, or the user declined a large run.
    @discardableResult
    func export(_ paths: [String], prepare: (() async -> Void)? = nil) -> Bool {
        refreshFolder()
        guard folderReady, !paths.isEmpty else { return false }
        if paths.count > Self.confirmAbove && !confirm(count: paths.count) { return false }
        Task {
            await loadDefaults()
            await loadSettings()
            refreshFolder()
            guard folderReady else {
                MessageCenter.shared.post("The export folder is not available. Choose one in the export settings.")
                return
            }
            await prepare?()
            queue.append(contentsOf: paths.map { request(for: $0) })
            total += paths.count
            if !isRunning { await run() }
        }
        return true
    }

    func stop() {
        guard isRunning else { return }
        stopRequested = true
    }

    func showLastInFinder() {
        if lastWritten.isEmpty {
            NSWorkspace.shared.open(URL(fileURLWithPath: ExportSettings.folder, isDirectory: true))
        } else {
            NSWorkspace.shared.activateFileViewerSelecting(lastWritten)
        }
    }

    private func confirm(count: Int) -> Bool {
        let alert = NSAlert()
        alert.messageText = "Export \(count) photos?"
        let what = ExportSettings.allowSourceFiles && ExportSettings.original
            ? "A copy of each source file"
            : "A new \(ExportSettings.label(forFormat: ExportSettings.format(fallback: defaults.format))) file for each"
        alert.informativeText = "\(what) is written to \((ExportSettings.folder as NSString).abbreviatingWithTildeInPath). The originals are not moved or changed."
        alert.addButton(withTitle: "Export")
        alert.addButton(withTitle: "Cancel")
        return alert.runModal() == .alertFirstButtonReturn
    }

    private func run() async {
        isRunning = true
        stopRequested = false
        failures = []
        writtenThisRun = []
        failed = 0
        replaced = 0
        while !queue.isEmpty && !stopRequested {
            let request = queue.removeFirst()
            current = URL(fileURLWithPath: request.filePath).lastPathComponent
            switch await send(request) {
            case .success(let response):
                writtenThisRun.append(URL(fileURLWithPath: response.writtenPath))
                if response.replaced { replaced += 1 }
            case .failure(let error):
                failures.append((URL(fileURLWithPath: request.filePath).lastPathComponent, Self.text(of: error)))
                failed += 1
            }
            done += 1
        }
        current = ""
        let stopped = stopRequested
        let asked = total
        queue = []
        done = 0
        total = 0
        isRunning = false
        stopRequested = false
        lastWritten = writtenThisRun
        refreshFolder()

        let ok = writtenThisRun.count
        let folder = (ExportSettings.folder as NSString).abbreviatingWithTildeInPath
        if let failure = failures.first, ok == 0, asked == 1 {
            MessageCenter.shared.post("Export failed: \(failure.why)")
        } else if !failures.isEmpty {
            MessageCenter.shared.post("Exported \(ok) of \(ok + failures.count) photos to \(folder). \(failures[0].name): \(failures[0].why)")
        } else if stopped {
            MessageCenter.shared.post("Export stopped after \(ok) of \(asked) photos")
        } else if ok == 1, let url = writtenThisRun.first {
            MessageCenter.shared.post("Exported \(url.lastPathComponent) to \(folder)")
        } else {
            MessageCenter.shared.post("Exported \(ok) photos to \(folder)")
        }
    }

    /// Full-resolution render into a new file; may take seconds on a large
    /// RAW, so the call gets its own generous deadline.
    private func send(_ request: Vurio_Dedup_ExportRequest) async -> Result<Vurio_Dedup_ExportResponse, Error> {
        guard let client = VurioGrpcClient.shared.adjustments else {
            return .failure(GRPCStatus(code: .unavailable, message: "Not connected to the server"))
        }
        // The client's defaults carry the session token; only the deadline
        // changes. CHAIN-7h: an AI finishing step is minutes on a CPU.
        var options = client.defaultCallOptions
        let ai = request.denoise > 0 || request.upscale > 1
        options.timeLimit = .timeout(.seconds(ai ? 1800 : 300))
        do {
            return .success(try await client.exportRendered(request, callOptions: options))
        } catch {
            return .failure(error)
        }
    }

    private static func text(of error: Error) -> String {
        if let status = error as? GRPCStatus, let message = status.message, !message.isEmpty { return message }
        return error.localizedDescription
    }
}

/// What a click on an export button does: folder, format, quality,
/// resolution, size and finishing. Shown from the settings icon that
/// floats over the button; every change is saved as it is made.
struct ExportSettingsPanel: View {
    /// Inside Settings › Export instead of the popover: no title of its
    /// own, no popover padding, and the folder can be put back to Pictures.
    var embedded = false
    @Environment(\.dismiss) private var dismiss
    @ObservedObject private var center = ExportCenter.shared

    @State private var folder = ExportSettings.folder
    @State private var original = ExportSettings.original
    @State private var format = "jpeg"
    @State private var quality = 92
    @State private var dpiOn = ExportSettings.dpi > 0
    @State private var dpiValue = Double(ExportSettings.dpi > 0 ? ExportSettings.dpi : ExportSettings.defaultDpi)
    @State private var limitEnabled = ExportSettings.limitEnabled
    @State private var maxSideValue = Double(ExportSettings.maxSide)
    // CHAIN-7h
    @State private var denoiseOn = ExportSettings.denoise > 0
    @State private var denoiseStrength = ExportSettings.denoise > 0 ? ExportSettings.denoise : 0.7
    @State private var upscaleOn = ExportSettings.upscale
    @State private var overwrite = ExportSettings.overwrite
    @State private var scope = ExportSettings.scope
    @State private var loaded = false

    @State private var allowTuning = ExportSettings.allowQualityAndDpi
    @State private var allowSource = ExportSettings.allowSourceFiles
    private var copiesSource: Bool { allowSource && original }
    private var maxSide: Int { Int(maxSideValue.rounded()) }
    /// The long side the server accepts: a few pixels up to a size no
    /// camera reaches.
    private static let maxSideRange: ClosedRange<Double> = 16...30000
    private static let labelWidth: CGFloat = 64

    var body: some View {
        VStack(alignment: .leading, spacing: 10) {
            if !embedded {
                HStack {
                    Text("Export settings").font(.system(size: 13, weight: .semibold))
                    Spacer()
                    // Closes this panel. It does not cancel an export:
                    // that is Stop, below, and the × on the progress line.
                    Button(action: { dismiss() }) {
                        Image(systemName: "xmark.circle.fill")
                            .font(.system(size: 14, weight: .bold))
                            .foregroundColor(Theme.textSecondary)
                            .contentShape(Rectangle())
                    }
                    .buttonStyle(.plain)
                    .help("Close")
                    .keyboardShortcut(.cancelAction)
                }
            }
            folderRow
            if allowSource {
                row("Export") {
                    Picker("", selection: $original) {
                        Text("Edited picture").tag(false)
                        Text("Source file").tag(true)
                    }
                    .pickerStyle(.segmented)
                    .labelsHidden()
                }
            }
            if copiesSource {
                caption("A copy of the source file itself, under its own name: no edits, no conversion. The file in the library stays where it is.")
            } else {
                renderRows
            }
            row("Groups") {
                Picker("", selection: $scope) {
                    ForEach(ExportSettings.Scope.allCases, id: \.self) { Text($0.label).tag($0) }
                }
                .labelsHidden()
                .fixedSize()
                Spacer()
            }
            caption(scopeNote)
            row("") {
                Toggle("Replace files of the same name", isOn: $overwrite).toggleStyle(.checkbox)
                Spacer()
            }
            caption(overwrite
                    ? "A file of the same name in the folder is replaced. The original, and any photo of the catalogue, is never replaced: the export gets “ (2)” instead."
                    : "The original is never moved or changed, and an existing name gets “ (2)”, “ (3)”… instead of being replaced.")
            if !center.watchedLocation.isEmpty {
                caption("Vurio watches this folder (\((center.watchedLocation as NSString).abbreviatingWithTildeInPath)): exports written here join the catalogue at its next scan.")
            } else {
                caption("Exports are files only: they are not added to the catalogue.")
            }
            footer
        }
        .padding(embedded ? 0 : 16)
        .frame(width: embedded ? 460 : 400)
        .task {
            await center.loadDefaults()
            await center.loadSettings()
            // What the catalogue has stored, now that it is read.
            let d = center.defaults
            let saved = ExportSettings.format(fallback: d.format)
            format = d.formats.contains(saved) ? saved : d.format
            quality = ExportSettings.quality(fallback: d.quality)
            folder = ExportSettings.folder
            original = ExportSettings.original
            dpiOn = ExportSettings.dpi > 0
            if dpiOn { dpiValue = Double(ExportSettings.dpi) }
            limitEnabled = ExportSettings.limitEnabled
            maxSideValue = Double(ExportSettings.maxSide)
            denoiseOn = ExportSettings.denoise > 0
            if denoiseOn { denoiseStrength = ExportSettings.denoise }
            upscaleOn = ExportSettings.upscale
            overwrite = ExportSettings.overwrite
            scope = ExportSettings.scope
            allowTuning = ExportSettings.allowQualityAndDpi
            allowSource = ExportSettings.allowSourceFiles
            // The assignments above are not changes to save.
            await Task.yield()
            loaded = true
        }
        .onChange(of: original) { _, value in if loaded && value != ExportSettings.original { ExportSettings.original = value } }
        .onChange(of: overwrite) { _, value in if loaded && value != ExportSettings.overwrite { ExportSettings.overwrite = value } }
        .onChange(of: scope) { _, value in if loaded && value != ExportSettings.scope { ExportSettings.scope = value } }
        .onChange(of: format) { _, _ in save() }
        .onChange(of: quality) { _, _ in save() }
        .onChange(of: limitEnabled) { _, _ in save() }
        .onChange(of: maxSideValue) { _, _ in save() }
        .onChange(of: dpiOn) { _, _ in save() }
        .onChange(of: dpiValue) { _, _ in save() }
        .onChange(of: denoiseOn) { _, _ in save() }
        .onChange(of: denoiseStrength) { _, _ in save() }
        .onChange(of: upscaleOn) { _, _ in save() }
    }

    /// What the Groups choice means for a day's or a search's export.
    private var scopeNote: String {
        switch scope {
        case .representatives:
            return "From a day or a search: one photo for each group of duplicates, its representative. Photos in no group are always exported."
        case .distinct:
            return "From a day or a search: each group's representative and the photos in it that are not duplicates at the current duplicate threshold (the IDENTICAL slider). Duplicates are left out."
        case .all:
            return "From a day or a search: every photo, duplicates included."
        }
    }

    private func save() {
        guard loaded else { return }
        ExportSettings.remember(format: format, quality: quality, limitEnabled: limitEnabled, maxSide: max(16, maxSide))
        ExportSettings.dpi = dpiOn ? Int(dpiValue.rounded()) : 0
        ExportSettings.remember(denoise: denoiseOn ? denoiseStrength : 0, upscale: upscaleOn)
    }

    private func row<Content: View>(_ label: String, @ViewBuilder content: () -> Content) -> some View {
        HStack(spacing: 8) {
            Text(label).frame(width: Self.labelWidth, alignment: .trailing)
            content()
        }
    }

    private func caption(_ text: String) -> some View {
        Text(text)
            .font(.caption)
            .foregroundColor(Theme.textSecondary)
            .fixedSize(horizontal: false, vertical: true)
    }

    private var folderRow: some View {
        VStack(alignment: .leading, spacing: 4) {
            row("Folder") {
                Text(folder.isEmpty ? "Choose a folder…" : (folder as NSString).abbreviatingWithTildeInPath)
                    .lineLimit(1)
                    .truncationMode(.middle)
                    .foregroundColor(center.folderReady ? Theme.textPrimary : Theme.warning)
                    .frame(maxWidth: .infinity, alignment: .leading)
                Button("Choose…") {
                    if let picked = ExportSettings.chooseFolder(startingAt: folder) {
                        folder = picked
                        ExportSettings.folder = picked
                        center.refreshFolder()
                    }
                }
                .controlSize(.small)
                if embedded && !ExportSettings.chosenFolder.isEmpty {
                    Button("Use Pictures") {
                        ExportSettings.chosenFolder = ""
                        folder = ExportSettings.folder
                        center.refreshFolder()
                    }
                    .controlSize(.small)
                    .help("Go back to the default export folder, your Pictures folder")
                }
            }
            if !center.folderReady {
                row("") {
                    Text(folder.isEmpty ? "No export folder is set. Choose one to export."
                         : "This folder is not available or cannot be written to. Choose another, or reconnect its drive.")
                        .font(.caption)
                        .foregroundColor(Theme.warning)
                        .fixedSize(horizontal: false, vertical: true)
                }
            }
        }
    }

    @ViewBuilder
    private var renderRows: some View {
        row("Format") {
            Picker("", selection: $format) {
                ForEach(center.defaults.formats, id: \.self) { id in
                    Text(ExportSettings.label(forFormat: id)).tag(id)
                }
            }
            .labelsHidden()
            .frame(width: 140)
            Spacer()
        }
        if allowTuning {
            if ExportSettings.takesQuality(format) {
                row("Quality") {
                    NumericReadout(value: Binding(get: { Double(quality) }, set: { quality = Int($0.rounded()) }),
                                   range: 1...100, step: 1, defaultValue: Double(center.defaults.quality),
                                   format: { String(Int($0.rounded())) }, decimals: 0)
                    TickSlider(value: Binding(get: { Double(quality) }, set: { quality = Int($0.rounded()) }),
                               range: 1...100, step: 1, defaultValue: Double(center.defaults.quality))
                }
            }
            row("") {
                Toggle("Set resolution to", isOn: $dpiOn).toggleStyle(.checkbox)
                NumericReadout(value: $dpiValue, range: ExportSettings.dpiRange, step: 1,
                               defaultValue: Double(ExportSettings.defaultDpi),
                               format: { String(Int($0.rounded())) }, decimals: 0,
                               dragStep: 1, wheelStep: 10, width: 52, isEnabled: dpiOn)
                Text("dpi").foregroundColor(Theme.textSecondary)
                    .help("Written into the file as its print resolution. The pixels are not changed.")
                Spacer()
            }
        }
        row("") {
            Toggle("Limit long side to", isOn: $limitEnabled).toggleStyle(.checkbox)
            NumericReadout(value: $maxSideValue, range: Self.maxSideRange, step: 1,
                           defaultValue: Double(ExportSettings.defaultMaxSide),
                           format: { String(Int($0.rounded())) }, decimals: 0,
                           dragStep: 4, wheelStep: 16, width: 52, isEnabled: limitEnabled)
            Text("px").foregroundColor(Theme.textSecondary)
            Spacer()
        }
        // CHAIN-7h: AI finishing, shown only for installed models.
        if center.defaults.denoiseAvailable {
            row("Finish") {
                Toggle("AI denoise", isOn: $denoiseOn).toggleStyle(.checkbox).fixedSize()
                NumericReadout(value: $denoiseStrength, range: 0.1...1, step: 0.05, defaultValue: 0.7,
                               format: { String(format: "%.0f%%", $0 * 100) }, decimals: 0,
                               displayScale: 100, isEnabled: denoiseOn)
                TickSlider(value: $denoiseStrength, range: 0.1...1, step: 0.05, defaultValue: 0.7)
                    .frame(width: 110)
                    .disabled(!denoiseOn)
                Spacer()
            }
        }
        if center.defaults.upscaleAvailable {
            row(center.defaults.denoiseAvailable ? "" : "Finish") {
                Toggle("Upscale ×2 (Real-ESRGAN)", isOn: $upscaleOn).toggleStyle(.checkbox).fixedSize()
                Spacer()
            }
        }
        if (denoiseOn && center.defaults.denoiseAvailable) || (upscaleOn && center.defaults.upscaleAvailable) {
            caption("The AI finishing runs after the size limit. Allow about a minute per 24 megapixels for each step.")
        }
    }

    private var footer: some View {
        HStack(spacing: 8) {
            if center.isRunning {
                ProgressView().controlSize(.small)
                Text("Exporting \(min(center.done + 1, center.total)) of \(center.total)…")
                    .font(.caption)
                    .foregroundColor(Theme.textSecondary)
                Spacer()
                Button(center.stopRequested ? "Stopping…" : "Stop") { center.stop() }
                    .controlSize(.small)
                    .disabled(center.stopRequested)
            } else {
                Spacer()
                Button(center.lastWritten.isEmpty ? "Open folder" : "Show last export in Finder") { center.showLastInFinder() }
                    .controlSize(.small)
                    .disabled(!center.folderReady)
            }
        }
    }
}

/// The export button: Apple's send icon. One click exports `paths()` with
/// the saved settings. While the pointer is over it a small settings icon
/// floats above it. When there is no usable export folder the settings
/// icon sits on the button itself and the click opens the settings.
struct ExportButton: View {
    /// The photos a click exports, asked when it happens. A day or a
    /// search asks the server for its whole list, so this may take a moment.
    let paths: () async -> [String]
    /// What the button exports, for its tooltip: "this photo", "the day's 42 photos".
    var what: String = "this photo"
    var size: CGFloat = 28
    /// Which side of the button the settings icon floats on. Above by
    /// default; a button at the top edge of something that clips (a day
    /// card's header) floats it beside instead.
    var gearEdge: Edge = .top
    /// Show the settings icon all the time instead of on hover. For the
    /// search row, where hover does not reach the button (neither onHover
    /// nor onContinuousHover fired there, 2026-12-24; cause not found).
    var gearAlwaysShown = false
    /// Runs before the export starts (the viewer saves a pending edit).
    var prepare: (() async -> Void)? = nil

    @ObservedObject private var center = ExportCenter.shared
    @Environment(\.isEnabled) private var isEnabled
    @State private var overButton = false
    @State private var overGear = false
    @State private var showSettings = false
    @State private var hideTask: Task<Void, Never>?
    @State private var gearShown = false
    @State private var gathering = false

    private var help: String {
        if !center.folderReady { return "Choose an export folder first" }
        if center.isRunning { return "Exporting \(min(center.done + 1, center.total)) of \(center.total). Click to add \(what)." }
        return "Export \(what) to \((ExportSettings.folder as NSString).abbreviatingWithTildeInPath)"
    }

    var body: some View {
        Button(action: click) {
            ZStack {
                Image(systemName: "square.and.arrow.up")
                    .opacity(center.folderReady ? 1 : 0.45)
                if !center.folderReady {
                    Image(systemName: "gearshape.fill")
                        .font(.system(size: size * 0.42, weight: .semibold))
                        .foregroundColor(Theme.panelToggle)
                        .offset(x: size * 0.2, y: size * 0.2)
                } else if center.isRunning {
                    Circle()
                        .trim(from: 0, to: center.total > 0 ? CGFloat(center.done) / CGFloat(center.total) : 0)
                        .stroke(Theme.textAccent, style: StrokeStyle(lineWidth: 2, lineCap: .round))
                        .rotationEffect(.degrees(-90))
                        .frame(width: size - 6, height: size - 6)
                        .overlay(Circle().stroke(Theme.textAccent.opacity(0.25), lineWidth: 2).frame(width: size - 6, height: size - 6))
                }
            }
        }
        .buttonStyle(VurioIconButtonStyle(size: size))
        .help(help)
        .onContinuousHover { phase in
            let inside: Bool
            switch phase {
            case .active: inside = true
            case .ended: inside = false
            }
            guard inside != overButton else { return }
            overButton = inside
            updateGear()
        }
        .overlay(alignment: gearAlignment) {
            if (gearShown || gearAlwaysShown) && center.folderReady && isEnabled {
                Button(action: { showSettings = true }) {
                    Image(systemName: "gearshape.fill")
                        .font(.system(size: 10, weight: .semibold))
                        .foregroundColor(Theme.textPrimary)
                        .frame(width: 20, height: 20)
                        .background(Circle().fill(Theme.surfaceElevated))
                        .overlay(Circle().stroke(Theme.borderActive, lineWidth: 1))
                        .shadow(color: .black.opacity(0.4), radius: 3, y: 1)
                }
                .buttonStyle(.plain)
                .help("Export settings")
                .onHover { inside in
                    overGear = inside
                    updateGear()
                }
                // Floats just off the button, touching it, so the pointer
                // can travel from one to the other without losing either.
                .offset(gearOffset)
                .transition(.opacity)
            }
        }
        .popover(isPresented: $showSettings, arrowEdge: .top) { ExportSettingsPanel() }
        .onAppear { center.refreshFolder() }
        .task { await center.loadSettings(maxAge: 30) }
        .onChange(of: showSettings) { _, shown in
            if !shown {
                center.refreshFolder()
                updateGear()
            }
        }
    }

    private var gearAlignment: Alignment {
        switch gearEdge {
        case .top: return .top
        case .bottom: return .bottom
        case .leading: return .leading
        case .trailing: return .trailing
        }
    }
    private var gearOffset: CGSize {
        switch gearEdge {
        case .top: return CGSize(width: 0, height: -20)
        case .bottom: return CGSize(width: 0, height: 20)
        case .leading: return CGSize(width: -20, height: 0)
        case .trailing: return CGSize(width: 20, height: 0)
        }
    }

    private func click() {
        center.refreshFolder()
        guard center.folderReady else {
            showSettings = true
            return
        }
        guard !gathering else { return }
        gathering = true
        Task {
            let list = await paths()
            gathering = false
            if list.isEmpty {
                MessageCenter.shared.post("Nothing to export")
            } else {
                center.export(list, prepare: prepare)
            }
        }
    }

    /// The gear stays while the pointer is on the button, on the gear, or
    /// the settings are open; it leaves a moment after, so crossing the
    /// gap between the two does not drop it.
    private func updateGear() {
        hideTask?.cancel()
        if overButton || overGear || showSettings {
            center.refreshFolder()
            withAnimation(.easeOut(duration: 0.12)) { gearShown = true }
            return
        }
        hideTask = Task { @MainActor in
            try? await Task.sleep(for: .milliseconds(350))
            guard !Task.isCancelled, !overButton, !overGear, !showSettings else { return }
            withAnimation(.easeOut(duration: 0.15)) { gearShown = false }
        }
    }
}


/// The export's own progress, a thin line drawn just above the sidebar's
/// main progress bar while an export runs and gone otherwise. It fills by
/// photos finished; the photo being written has no measure of its own, so
/// the line breathes to show work is going on (a single photo shows a
/// short breathing stub until it is written).
struct ExportProgressLine: View {
    @ObservedObject private var center = ExportCenter.shared
    @State private var breathing = false
    /// The run in numbers, for the callout (the status bar's wording:
    /// capitals, one fact a line; a line whose count is zero is left out).
    private var counts: String {
        let exported = center.done - center.failed
        var lines = ["EXPORTING \(min(center.done + 1, center.total).formatted(.number)) OF \(center.total.formatted(.number))"]
        if !center.current.isEmpty { lines.append(center.current.uppercased()) }
        lines.append("EXPORTED: \(exported.formatted(.number))")
        if center.replaced > 0 { lines.append("OF THOSE, REPLACED A FILE: \(center.replaced.formatted(.number))") }
        if center.failed > 0 { lines.append("FAILED: \(center.failed.formatted(.number))") }
        lines.append("REMAINING: \(max(0, center.total - center.done).formatted(.number))")
        return lines.joined(separator: "\n")
    }

    var body: some View {
        if center.isRunning {
            // The line spans the main bar below it; the cancel button sits
            // over the status dot (same spacing and width as that row).
            HStack(spacing: 10) {
                line
                ExportCancelButton(size: 10)
                    .frame(width: 14, height: 10)
            }
            .onAppear {
                withAnimation(.easeInOut(duration: 0.8).repeatForever(autoreverses: true)) { breathing = true }
            }
            .onDisappear { breathing = false }
            .transition(.opacity)
        }
    }

    private var line: some View {
            GeometryReader { geo in
                let fraction = center.total > 0 ? CGFloat(center.done) / CGFloat(center.total) : 0
                ZStack(alignment: .leading) {
                    Capsule().fill(Theme.surfaceElevated)
                    Capsule()
                        .fill(Theme.textAccent)
                        .frame(width: max(8, geo.size.width * min(1, fraction)))
                        .opacity(breathing ? 1.0 : 0.55)
                        .animation(.easeInOut(duration: 0.3), value: fraction)
                }
            }
            .frame(height: 2)
            // A 2-point line is no target: the callout answers a band
            // around it, without the band taking room in the layout.
            .padding(.vertical, 5)
            .contentShape(Rectangle())
            .hoverCallout(counts)
            .padding(.vertical, -5)
    }
}

/// Cancels the export in progress: an × that is red under the pointer and
/// stays red from the click until the photo being written is done and the
/// export ends. On the progress line and in the export settings.
struct ExportCancelButton: View {
    var size: CGFloat = 10
    /// The app's callout is drawn in the main window; in a popover (its
    /// own window) the button explains itself with a system tooltip.
    var inMainWindow = true
    @ObservedObject private var center = ExportCenter.shared
    @State private var over = false

    private var explanation: String {
        center.stopRequested
            ? "CANCELLING\nFINISHING THE PHOTO BEING WRITTEN"
            : "CANCEL THE EXPORT"
    }

    var body: some View {
        Button(action: { center.stop() }) {
            Image(systemName: "xmark.circle.fill")
                .font(.system(size: size, weight: .bold))
                .foregroundColor(over || center.stopRequested ? Theme.error : Theme.textSecondary)
                .contentShape(Rectangle())
        }
        .buttonStyle(.plain)
        .onHover { over = $0 }
        .hoverCallout(inMainWindow ? explanation : "")
        .help(inMainWindow ? "" : (center.stopRequested
                                   ? "Cancelling: finishing the photo being written"
                                   : "Cancel the export"))
    }
}

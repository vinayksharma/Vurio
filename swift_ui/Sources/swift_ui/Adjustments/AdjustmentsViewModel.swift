import AppKit
import Combine
import Foundation
import GRPC
import SwiftUI

extension Notification.Name {
    /// ADJ-2: a file's edits changed — committed here, or imported by a scan
    /// and pushed by the server. Every surface holding that file re-keys
    /// its caches and reshapes its tile from the userInfo:
    /// ["filePath": String, "renderRevision": Int, "displayWidth": Int,
    ///  "displayHeight": Int].
    static let adjustmentsChanged = Notification.Name("AdjustmentsChanged")
    /// CHAIN-5: a detected mask for `filePath` finished on the server.
    static let maskReady = Notification.Name("MaskReady")
}

/// CHAIN-1 (docs/todo_tool_chain.md §9): the viewer's chain for the selected
/// file. Owns the ordered nodes, one tool-UI instance per node (built from
/// the server's descriptors), the selection, the photo's persisted undo
/// history, and the live preview. Every completed adjustment commits
/// (decision 6: no Save button); every change asks the server for a frame.
@MainActor
final class AdjustmentsViewModel: ObservableObject {
    /// The registry: the one place that names the tool-UI types with image
    /// overlays. Every other tool the server describes gets the generic,
    /// descriptor-driven inspector (CHAIN-2).
    static let toolTypes: [String: (ToolDescriptor) -> any AdjustmentToolUI] = [
        RotateToolUI.id: { RotateToolUI(descriptor: $0) },
        CropToolUI.id: { CropToolUI(descriptor: $0) },
    ]

    static func makeTool(_ descriptor: ToolDescriptor) -> any AdjustmentToolUI {
        (toolTypes[descriptor.id] ?? { GenericToolUI(descriptor: $0) })(descriptor)
    }

    @Published private(set) var descriptors: [ToolDescriptor] = []
    @Published private(set) var blendModes: [String] = []
    /// CHAIN-4: the lane mask sources the server describes.
    @Published private(set) var maskSources: [ToolDescriptor] = []
    /// CHAIN-7d: the strip's multi-selection as file paths (strip order),
    /// kept current by the viewer. Recipes, Auto, undo, redo and exports act
    /// on `batchTargets`.
    @Published var batchPaths: [String] = []
    /// The photos a recipe or an export acts on: the multi-selection when it
    /// holds two or more, else the open photo.
    var batchTargets: [String] {
        if batchPaths.count >= 2 { return batchPaths }
        return filePath.map { [$0] } ?? []
    }
    var isBatch: Bool { batchPaths.count >= 2 }
    /// LOOK-4: the open photo's scene readings; nil until measured.
    @Published private(set) var sceneSignals: [SceneSignal]?
    /// CHAIN-4 view modes (docs §9.2): a lane alone over grey, a lane's
    /// coverage tinted red. View-only, never committed.
    @Published private(set) var soloLaneID: String?
    @Published private(set) var overlayLaneID: String?
    @Published private(set) var document = ChainDocument()
    @Published var selectedNodeID: String? {
        didSet {
            if selectedNodeID != oldValue, isBrushMode { setBrushMode(false) }
            if renamingLaneID != nil, renamingLaneID != selectedNodeID { renamingLaneID = nil }
            // A gradient lane on a chain that renders nothing yet still
            // needs the server's frame to place its pins on; ask for it
            // (or let it go) when the selection enters or leaves the lane.
            if selectedNodeID != oldValue, filePath != nil, isIdentityChain { requestPreview() }
        }
    }
    /// A recipe applied to the photo is one row (ChainGroups.swift); the
    /// groups listed here show their steps. A group's id can be the
    /// selection, like a node's or a lane's.
    @Published var expandedGroups: Set<String> = []
    var visibleRows: [ChainRowItem] { document.visibleRows(expanded: expandedGroups) }
    var selectedGroup: ChainGroup? { selectedNodeID.flatMap { document.group($0) } }
    @Published private(set) var filePath: String?
    /// Pixel size of the full-resolution base (EXIF-oriented).
    @Published var baseSize: CGSize = .zero
    @Published private(set) var isCropEditing = false
    /// The crop node the editor is open on.
    @Published private(set) var editingCropID: String?
    @Published var isRulerMode = false
    /// The node whose eyedropper is armed: the next click on the image
    /// picks its params (White Balance's neutral point).
    @Published private(set) var pickingNodeID: String?
    /// What the last pick had to say (a refused spot, a cast beyond the
    /// sliders), shown beside the eyedropper of `node`.
    @Published private(set) var pickRemark: (node: String, text: String)?
    /// The param group a press-and-drag eyedropper adjusts (Color Mixer's
    /// open tab: Hue, Saturation or Luminance). The inspector keeps it.
    @Published var pickGroup: String = ""
    /// A press-and-drag eyedropper while the button is held: where it was
    /// pressed, the params it moves and how far the pointer has travelled.
    @Published private(set) var pickDrag: PickDrag?
    private var pickPress = 0

    struct PickDrag: Equatable {
        struct Share: Equatable {
            let id: String
            let label: String
            let weight: Double
            let start: Double
        }
        let nodeID: String
        let group: String
        /// Press point in the image area's coordinate space.
        let origin: CGPoint
        let shares: [Share]
        /// Vertical travel in points, up positive.
        var travel: CGFloat = 0
        /// Points of travel that move a full-share param across its range.
        static let fullTravel: CGFloat = 300
        /// The drag as a fraction of the range (−1…1 over ±fullTravel).
        var amount: Double { Double(max(-1, min(1, travel / Self.fullTravel))) }
    }
    /// Armed and still meaningful: the node is the selected one and the
    /// picture is not in the crop editor.
    var isPicking: Bool { pickingNodeID != nil && pickingNodeID == selectedNodeID && !isCropEditing }
    /// CHAIN-7c: painting the selected lane's brush component. Entered from
    /// the lane inspector, left with Esc, the button, or by selecting
    /// something else; the lane's mask tint is shown while painting (and
    /// only while painting) so the strokes read as coverage.
    @Published var isBrushMode = false
    @Published var brushRadius: Double = 0.03
    @Published var brushErase = false
    /// The Rotate readout is a text field right now (click, or F2). Lives
    /// here so the viewer's Esc can cancel it before anything else.
    @Published var isEditingReadout = false
    /// Before/after: hold `\` to see the base image.
    @Published var showBefore = false
    @Published private(set) var renderRevision = 0
    /// FULLRES-1: the chain runs on the photo's full-resolution image (a RAW
    /// developed from its sensor data), and that image is still being
    /// loaded. The viewer sets it, once per photo. Until it lands no tool,
    /// adjustment or mute can be used; after that nothing locks again (each
    /// look's own full-size render arrives in the background).
    @Published var isFullResPending = false
    static let fullResPendingHelp = "Developing the full-resolution image. Tools unlock when it is ready."
    static let fullResPendingNotice = "Developing the full-resolution image. Tools and adjustments unlock when it is ready."
    func muteHelp(_ usual: String) -> String { isFullResPending ? Self.fullResPendingHelp : usual }
    @Published private(set) var isSpooled = false
    @Published private(set) var sidecarPath = ""
    @Published private(set) var isCommitting = false
    @Published private(set) var lastError: String?
    @Published private(set) var historyIndex = -1
    /// CHAIN-7e: the photo's named snapshots.
    @Published private(set) var snapshots: [HistorySnapshot] = []
    @Published private(set) var historySteps: [HistoryStep] = []
    /// False once the server says adjustments are disabled; the panel then
    /// explains instead of offering controls.
    @Published private(set) var isAvailable = true
    @Published var isCollapsed: Bool {
        didSet { UserDefaults.standard.set(isCollapsed, forKey: Self.collapsedKey) }
    }
    @Published var panelWidth: CGFloat {
        didSet { UserDefaults.standard.set(Double(panelWidth), forKey: Self.widthKey) }
    }
    @Published var isCatalogueCollapsed: Bool {
        didSet { UserDefaults.standard.set(isCatalogueCollapsed, forKey: Self.catalogueKey) }
    }

    let preview = PreviewRenderer()

    static let collapsedKey = "adjustmentsPanelCollapsed"
    static let widthKey = "adjustmentsPanelWidth"
    static let catalogueKey = "adjustmentsCatalogueCollapsed"
    /// The narrowest the header's nine buttons fit in (about 414 pt, 436
    /// with its progress mark). Narrower, the panel's content is wider
    /// than the panel and spills over the photo.
    static let minWidth: CGFloat = 440
    static let maxWidth: CGFloat = 640
    /// Until the user drags the border: wide enough for a lane row to
    /// show its name, mask and merge without truncating.
    static let defaultWidth: CGFloat = 440
    static let railWidth: CGFloat = 28

    /// Node id → its tool UI (known tools only), trunk and lane steps alike.
    private var tools: [String: any AdjustmentToolUI] = [:]
    /// FULLRES-1: node id → the params the node came with and what its editor
    /// made of them. A recipe stores only the params it sets ({"preset": …});
    /// the editor encodes every param. The render revision hashes the params
    /// as sent, so a commit that re-encoded an untouched tool (a mute, then
    /// the unmute) gave the same look a new revision and a second full-size
    /// render. An untouched tool is committed with the params it came with.
    private struct LoadedParams { var stored: [String: Any]; var encoded: [String: Any]? }
    private var loadedParams: [String: LoadedParams] = [:]
    /// Lane id → one generic editor per mask component (CHAIN-7b), in
    /// component order.
    private var maskTools: [String: [GenericToolUI]] = [:]
    /// Lane id → the component the inspector and the pins edit (0 = first).
    @Published private(set) var selectedMaskComponent: [String: Int] = [:]
    private var commitTask: Task<Void, Never>?
    /// An edit made here is waiting to be saved (its commit is queued).
    var hasQueuedCommit: Bool { commitTask != nil }
    /// An edit made here is not saved yet: queued, or on its way. Until it
    /// is, `renderRevision` is still the look before the edit.
    var hasUnsavedEdit: Bool { commitTask != nil || isCommitting }
    private var loadGeneration = 0
    private var descriptorsLoaded = false
    /// The tools are nested observable objects; SwiftUI only watches THIS
    /// object, so their changes are re-emitted here or the viewer's overlay
    /// would not redraw during a drag.
    private var toolSubscriptions: [String: AnyCancellable] = [:]
    private var previewSubscription: AnyCancellable?
    /// True between a gesture's first change and its end: frames are asked
    /// at the drag size.
    @Published private(set) var isInteracting = false

    /// FULLRES-1: a change the user made to the chain, as against the photo
    /// loading the chain it already had. The viewer keeps what it shows
    /// until the full-resolution render of the new chain arrives.
    struct ChainEdit: Equatable {
        var generation = 0
        /// The chain rendered nothing before this change: the base image
        /// was on screen.
        var fromBase = true
        /// The end of a drag, whose look the live frame already shows.
        var afterGesture = false
    }
    @Published private(set) var lastEdit = ChainEdit()
    /// Whether the chain rendered nothing as of the last edit or load.
    private var editedFromIdentity = true

    /// Call after the document changed.
    private func noteEdit(afterGesture: Bool = false) {
        lastEdit = ChainEdit(generation: lastEdit.generation + 1, fromBase: editedFromIdentity,
                             afterGesture: afterGesture)
        editedFromIdentity = isIdentityChain
    }
    /// Perspective being dragged: the viewer lays the photo's own grid,
    /// warped as the frame is, over the picture.
    var showsPerspectiveGrid: Bool {
        isInteracting && !isCropEditing && selectedNode?.tool == "perspective" && selectedNode?.enabled == true
    }

    init() {
        isCollapsed = UserDefaults.standard.object(forKey: Self.collapsedKey) as? Bool ?? false
        let storedWidth = UserDefaults.standard.object(forKey: Self.widthKey) as? Double
        panelWidth = min(max(CGFloat(storedWidth ?? Double(Self.defaultWidth)), Self.minWidth), Self.maxWidth)
        isCatalogueCollapsed = UserDefaults.standard.object(forKey: Self.catalogueKey) as? Bool ?? false
        previewSubscription = preview.objectWillChange.sink { [weak self] _ in self?.objectWillChange.send() }
        thumbnailSubscription = laneThumbnails.objectWillChange.sink { [weak self] _ in self?.objectWillChange.send() }
        frameSubscription = preview.$frame.sink { [weak self] frame in
            // The server knows the true full-resolution base; the bitmap the
            // viewer decoded is only the preview.
            guard let self, let frame, frame.filePath == self.filePath, frame.baseSize.width > 0 else { return }
            if self.baseSize != frame.baseSize { self.baseSize = frame.baseSize }
        }
        maskSubscription = NotificationCenter.default.publisher(for: .maskReady)
            .compactMap { $0.userInfo?["filePath"] as? String }
            .sink { [weak self] path in
                guard let self, path == self.filePath else { return }
                self.laneThumbnails.invalidate()
                self.requestPreview()
            }
    }
    private var frameSubscription: AnyCancellable?
    private var thumbnailSubscription: AnyCancellable?
    /// A picture per lane of what it covers, for the chain rows.
    let laneThumbnails = LaneThumbnails()
    private var maskSubscription: AnyCancellable?

    /// CHAIN-5: lanes the last frame rendered as no-ops because their
    /// detected mask was still computing.
    var pendingLaneIDs: [String] {
        guard let frame = preview.frame, frame.filePath == filePath else { return [] }
        return frame.pendingLaneIDs
    }

    // MARK: - Derived state

    var hasEdits: Bool { !document.isEmpty }
    var canUndo: Bool { historyIndex > 0 }
    var canRedo: Bool { historyIndex >= 0 && historyIndex < historySteps.count - 1 }

    /// The chain renders nothing: every enabled known node is identity,
    /// every lane is quiet, and there is no unknown node.
    var isIdentityChain: Bool {
        // A lane's step may itself be a split, so this follows the tree.
        func quiet(_ nodes: [ChainNode]) -> Bool {
            for node in nodes where node.enabled {
                if node.isSplit {
                    for lane in node.lanes ?? [] where lane.enabled && lane.strength > 0 {
                        if lane.blend != "normal" { return false }
                        if !quiet(lane.steps) { return false }
                    }
                    continue
                }
                guard let tool = tools[node.id] else { return false }
                if !tool.isIdentity { return false }
            }
            return true
        }
        return quiet(document.nodes)
    }

    /// The viewer draws the server's frame instead of the base bitmap.
    var usesServerFrame: Bool {
        filePath != nil && (!isIdentityChain || isCropEditing || showBefore || soloLaneID != nil || shownOverlayLaneID != nil
                            || gradientLaneID != nil)
    }

    /// The lane whose linear or radial gradient is drawn on the picture:
    /// the selected lane, or the innermost lane around the selected tool.
    var gradientLaneID: String? {
        guard let id = selectedNodeID else { return nil }
        guard let laneID = document.lane(id) != nil ? id : document.enclosingLaneIDs(of: id).last,
              let kind = maskTool(for: laneID)?.descriptor.id, kind == "linear" || kind == "radial" else { return nil }
        return laneID
    }

    func tool(for nodeID: String) -> (any AdjustmentToolUI)? { tools[nodeID] }
    func rotateTool(for nodeID: String) -> RotateToolUI? { tools[nodeID] as? RotateToolUI }
    func cropTool(for nodeID: String) -> CropToolUI? { tools[nodeID] as? CropToolUI }
    func descriptor(for toolID: String) -> ToolDescriptor? { descriptors.first { $0.id == toolID } }
    func maskSource(_ id: String) -> ToolDescriptor? { maskSources.first { $0.id == id } }
    var selectedNode: ChainNode? { selectedNodeID.flatMap(document.node) }
    var selectedLane: Lane? { selectedNodeID.flatMap(document.lane)?.lane }
    /// The editor of the lane's selected mask component.
    func maskTool(for laneID: String) -> GenericToolUI? {
        let editors = maskTools[laneID] ?? []
        let i = min(selectedMaskComponent[laneID] ?? 0, max(editors.count - 1, 0))
        return editors.indices.contains(i) ? editors[i] : nil
    }
    /// Every component's editor, in component order (nil for a component
    /// whose source this build does not know).
    func maskTools(for laneID: String) -> [GenericToolUI?] {
        guard let lane = document.lane(laneID)?.lane else { return [] }
        let editors = maskTools[laneID] ?? []
        return lane.mask.components.indices.map { i in editors.indices.contains(i) ? editors[i] : nil }
    }
    func selectedMaskComponentIndex(_ laneID: String) -> Int {
        let n = document.lane(laneID)?.lane.mask.components.count ?? 0
        return min(selectedMaskComponent[laneID] ?? 0, max(n - 1, 0))
    }
    func selectMaskComponent(_ laneID: String, _ index: Int) {
        selectedMaskComponent[laneID] = index
        leaveBrushModeIfNotPainting()
    }

    /// The lane an "add" lands in: the selected lane, or the lane that
    /// holds the selected step.
    var targetLaneID: String? {
        guard let sel = selectedNodeID else { return nil }
        switch document.locate(sel) {
        case .lane: return sel
        case .laneStep(let splitID, let li, _): return document.node(splitID)?.lanes?[li].id
        default: return nil
        }
    }

    static let lanePalette: [Color] = [
        Color(hex: "#5AA9E6"), Color(hex: "#F4A261"), Color(hex: "#8AC926"), Color(hex: "#C77DFF"),
        Color(hex: "#FFCA3A"), Color(hex: "#FF6B6B"),
    ]
    static func laneColor(_ index: Int) -> Color { lanePalette[((index % lanePalette.count) + lanePalette.count) % lanePalette.count] }

    /// The Rotate node the control bar and the ruler act on: the selected
    /// one, else the first in the chain (docs §9.2).
    var activeRotateID: String? {
        if let sel = selectedNode, sel.tool == RotateToolUI.id { return sel.id }
        return document.first(tool: RotateToolUI.id)?.id
    }
    var rotate: RotateToolUI? { activeRotateID.flatMap(rotateTool) }

    /// The Crop node the editor and the aspect controls act on: the one
    /// being edited, the selected one, else the crop that follows the
    /// active rotate, else the first crop.
    var activeCropID: String? {
        if let editing = editingCropID, document.index(of: editing) != nil { return editing }
        if let sel = selectedNode, sel.tool == CropToolUI.id { return sel.id }
        if let r = activeRotateID, let following = cropFollowing(r) { return following }
        return document.first(tool: CropToolUI.id)?.id
    }
    var crop: CropToolUI? { activeCropID.flatMap(cropTool) }

    /// CHAIN-1 (docs §3.3): every node works on the previous node's output,
    /// so a Rotate and a Crop are paired only when they are neighbours in
    /// the geometry. The crop a straighten angle can be fitted into is the
    /// geometry node right AFTER the rotate, when that is a crop; the
    /// rotation a crop is constrained by is the geometry node right BEFORE
    /// it, when that is a rotate. Anything else is independent.
    func cropFollowing(_ rotateID: String) -> String? {
        guard let i = document.index(of: rotateID) else { return nil }
        for node in document.nodes.dropFirst(i + 1) where node.enabled {
            guard let tool = tools[node.id] else { continue }
            if tool is CropToolUI { return node.id }
            if tool is RotateToolUI { return nil }
        }
        return nil
    }

    func rotatePreceding(_ cropID: String) -> String? {
        guard let i = document.index(of: cropID) else { return nil }
        for node in document.nodes.prefix(i).reversed() where node.enabled {
            guard let tool = tools[node.id] else { continue }
            if tool is RotateToolUI { return node.id }
            if tool is CropToolUI { return nil }
        }
        return nil
    }

    /// The canvas a node receives: the base run through the geometry nodes
    /// before it (the client knows rotate and crop; docs §3.4).
    func canvasEntering(_ nodeID: String?) -> CGSize {
        var size = baseSize
        guard size.width > 0, size.height > 0 else { return size }
        for node in document.nodes {
            if node.id == nodeID { break }
            guard node.enabled, !node.isSplit, let tool = tools[node.id] else { continue }
            if let r = tool as? RotateToolUI {
                size = AdjustmentGeometry.rotatedCanvas(size, quarterTurns: r.quarterTurns, angle: r.angle)
            } else if let c = tool as? CropToolUI, !c.rect.isFull {
                size = AdjustmentGeometry.cropPixels(size, c.rect)
            }
        }
        return size
    }

    /// What the active crop's "original" aspect and its fit are measured
    /// against: the canvas entering the rotate before it, turned by that
    /// rotate's quarter turns; or simply the canvas the crop receives when
    /// no rotate precedes it.
    var turnedBase: CGSize {
        guard let cropID = activeCropID else { return canvasEntering(nil) }
        return turnedBase(forCropID: cropID)
    }

    func turnedBase(forCropID cropID: String) -> CGSize {
        if let rid = rotatePreceding(cropID), let r = rotateTool(for: rid) {
            return AdjustmentGeometry.afterQuarterTurns(canvasEntering(rid), r.quarterTurns)
        }
        return canvasEntering(cropID)
    }

    // MARK: - Loading

    /// Fetch the tool descriptors once per viewer; tools are built from them.
    func ensureDescriptors() async {
        guard !descriptorsLoaded, let client = VurioGrpcClient.shared.adjustments else { return }
        do {
            let response = try await client.describeTools(Vurio_Dedup_Empty())
            descriptors = response.tools.map(ToolDescriptor.init)
            blendModes = response.blendModes
            maskSources = response.maskSources.map(ToolDescriptor.init)
            descriptorsLoaded = true
            rebuildTools()
            driverBaseline = editedDocument()
        } catch {
            logDebug("DescribeTools failed: \(error)")
        }
    }

    /// Load the selected file's document. Any pending commit for the
    /// previous file is flushed first so a quick navigation loses nothing.
    func load(filePath newPath: String?) async {
        await flushPendingCommit()
        loadGeneration += 1
        let generation = loadGeneration
        filePath = newPath
        isCropEditing = false
        editingCropID = nil
        isRulerMode = false
        pickingNodeID = nil
        pickRemark = nil
        pickDrag = nil
        pickPress += 1
        isEditingReadout = false
        showBefore = false
        isInteracting = false
        lastError = nil
        document = ChainDocument()
        selectedNodeID = nil
        expandedGroups = []
        historyIndex = -1
        historySteps = []
        snapshots = []
        tools = [:]
        maskTools = [:]
        toolSubscriptions = [:]
        soloLaneID = nil
        overlayLaneID = nil
        renderRevision = 0
        editedFromIdentity = true
        isSpooled = false
        sidecarPath = ""
        preview.clear()
        sceneSignals = nil
        guard let newPath else { return }
        Task { [weak self] in
            let signals = await RecipesModel.shared.sceneSignals(filePath: newPath)
            guard let self, generation == self.loadGeneration, !signals.isEmpty else { return }
            self.sceneSignals = signals
        }
        await ensureDescriptors()
        guard let client = VurioGrpcClient.shared.adjustments else { return }
        do {
            let request = Vurio_Dedup_AdjustmentsFileRequest.with { $0.filePath = newPath }
            let response = try await client.getAdjustments(request)
            guard generation == loadGeneration else { return }
            apply(response: response)
            // The chain the photo already had: not an edit.
            editedFromIdentity = isIdentityChain
        } catch {
            if !isGrpcCancellation(error) {
                logDebug("GetAdjustments failed for \(newPath): \(error)")
            }
        }
    }

    /// STATE-1: the step whose controls were open and the recipes showing
    /// their steps, put back after the photograph's chain has loaded. A
    /// step or recipe no longer in the chain is left out.
    func restorePanel(selected: String?, expanded: [String]) {
        let groups = Set(expanded.filter { document.group($0) != nil })
        if !groups.isEmpty { expandedGroups = groups }
        if let selected, document.locate(selected) != nil || document.group(selected) != nil
            || document.lane(selected) != nil {
            selectedNodeID = selected
        }
    }

    private func apply(response: Vurio_Dedup_AdjustmentDocumentResponse) {
        renderRevision = Int(response.renderRevision)
        isSpooled = response.sidecarSpooled
        sidecarPath = response.sidecarPath
        historyIndex = Int(response.historyIndex)
        historySteps = response.historySteps.map { HistoryStep(label: $0.label, at: $0.at) }
        snapshots = response.snapshots.map(HistorySnapshot.init)
        if response.hasAdjustments_p, let doc = ChainDocument.parse(response.documentJson) {
            document = doc
        } else {
            document = ChainDocument()
        }
        rebuildTools()
        driverBaseline = editedDocument()
        unsavedAddID = nil
        if let sel = selectedNodeID, document.locate(sel) == nil, document.group(sel) == nil { selectedNodeID = nil }
        if let solo = soloLaneID, document.lane(solo) == nil { soloLaneID = nil }
        if let ov = overlayLaneID, document.lane(ov) == nil { overlayLaneID = nil }
        requestPreview()
    }

    /// One tool-UI instance per known node, loaded from the node's params.
    /// Instances whose node survived keep their object (and their
    /// subscription) so the inspector does not flicker.
    /// Tests: install descriptors without a server and load a chain.
    func installForTesting(descriptors: [ToolDescriptor], document: ChainDocument, baseSize: CGSize) {
        self.descriptors = descriptors
        descriptorsLoaded = true
        filePath = "/test.jpg"
        self.baseSize = baseSize
        self.document = document
        rebuildTools()
        driverBaseline = editedDocument()
        editedFromIdentity = isIdentityChain
    }

    /// Tests: the chain as the next commit would send it.
    func committedDocumentForTesting() -> ChainDocument { committable(currentDocument()) }

    private func rebuildTools() {
        guard descriptorsLoaded else { return }
        var next: [String: any AdjustmentToolUI] = [:]
        var subs: [String: AnyCancellable] = [:]
        // Lane masks: one generic editor per component (CHAIN-7b). An
        // unknown source gets a placeholder editor of the "full" descriptor
        // so indices stay aligned; `maskTools(for:)` hides it.
        var nextMasks: [String: [GenericToolUI]] = [:]
        for node in document.allNodes {
            for lane in node.lanes ?? [] {
                var editors: [GenericToolUI] = []
                let existing = maskTools[lane.id] ?? []
                for (i, component) in lane.mask.components.enumerated() {
                    guard let source = maskSource(component.source) else {
                        if let full = maskSource("full") { editors.append(GenericToolUI(descriptor: full)) }
                        continue
                    }
                    let editor: GenericToolUI
                    if existing.indices.contains(i), existing[i].descriptor.id == source.id {
                        editor = existing[i]
                    } else {
                        editor = GenericToolUI(descriptor: source)
                    }
                    editor.load(params: component.params)
                    editors.append(editor)
                    let key = "mask:" + lane.id + "#" + String(i)
                    subs[key] = (editor === (existing.indices.contains(i) ? existing[i] : nil) ? toolSubscriptions[key] : nil)
                        ?? editor.changes.sink { [weak self] _ in self?.objectWillChange.send() }
                }
                nextMasks[lane.id] = editors
            }
        }
        maskTools = nextMasks
        var nextLoaded: [String: LoadedParams] = [:]
        defer { loadedParams = nextLoaded }
        for node in document.allNodes where !node.isSplit {
            guard let descriptor = descriptor(for: node.tool) else { continue }
            let tool: any AdjustmentToolUI
            if let existing = tools[node.id] {
                tool = existing
            } else {
                tool = Self.makeTool(descriptor)
            }
            tool.load(params: node.params)
            let encoded = tool.encode()
            if let prior = loadedParams[node.id], Self.sameParams(prior.encoded, encoded) {
                // Reloaded from its own encoding: still what it came with.
                nextLoaded[node.id] = prior
            } else {
                nextLoaded[node.id] = LoadedParams(stored: node.params, encoded: encoded)
            }
            next[node.id] = tool
            subs[node.id] = toolSubscriptions[node.id] ?? tool.changes
                .sink { [weak self] _ in self?.objectWillChange.send() }
        }
        tools = next
        toolSubscriptions = subs
        // A crop remembers the rotation it was stored with (the rotate
        // right before it), for the stored-fit decision below.
        for node in document.nodes {
            guard let c = tools[node.id] as? CropToolUI else { continue }
            let r = rotatePreceding(node.id).flatMap(rotateTool)
            c.loadedQuarterTurns = r?.quarterTurns ?? 0
            c.loadedAngle = r?.angle ?? 0
        }
    }

    /// LOOK-5: the chain as the server last had it, read back through the
    /// editors, so a value that differs from it was moved by hand.
    private var driverBaseline = ChainDocument()

    /// The document with every known node's params (and every lane's mask
    /// params) refreshed from its editor. A value moved by hand loses its
    /// driver here, so no copy of the chain resolves it again.
    func currentDocument() -> ChainDocument {
        var doc = editedDocument()
        doc.reconcileDrivers(since: driverBaseline, signals: signalReadings, spans: signalSpans)
        return doc
    }

    // MARK: - Drivers (LOOK-6)

    /// This photo's readings by signal id; nil while they are being measured.
    private var signalReadings: [String: Double]? {
        sceneSignals.map { Dictionary($0.filter(\.available).map { ($0.id, $0.value) }, uniquingKeysWith: { a, _ in a }) }
    }

    private var signalSpans: [String: Double] {
        Dictionary((sceneSignals ?? []).map { ($0.id, $0.span) }, uniquingKeysWith: { a, _ in a })
    }

    func signal(_ id: String) -> SceneSignal? { sceneSignals?.first { $0.id == id } }

    /// Make a node's number follow a signal. The value it has on this photo
    /// is the first example; every photo it is set on afterwards adds one.
    func link(nodeID: String, target: String, signalID: String, value: Double, label: String) {
        guard let s = signal(signalID), s.available, document.node(nodeID) != nil else { return }
        let driver = Driver(signal: signalID, points: [.init(x: s.value, y: value)])
        document.update(nodeID) { $0.setDriver(driver, for: target) }
        chainChanged(label: "\(label) follows \(s.label)")
    }

    func unlink(nodeID: String, target: String, label: String) {
        guard let node = document.node(nodeID),
              node.driver(for: target) != nil || ChainDrivers.followsParameter(in: node.extras, target: target) else { return }
        document.update(nodeID) { $0.setDriver(nil, for: target) }
        chainChanged(label: "\(label) follows nothing")
    }

    // MARK: - Conditions (SPEC-1e)

    /// Set, change or remove the condition on a step or a branch. `answer`
    /// is the condition's answer for this photo when the server gave one:
    /// the step is switched on or off to match, as it would be had a
    /// recipe carrying the condition been applied. One history step.
    func setCondition(_ id: String, _ condition: String?, answer: Bool?) {
        guard !isFullResPending else { return }
        document = currentDocument()
        if document.lane(id) != nil {
            document.updateLane(id) {
                $0.setCondition(condition)
                if let answer { $0.enabled = answer }
            }
        } else if document.node(id) != nil {
            document.update(id) {
                $0.setCondition(condition)
                if let answer { $0.enabled = answer }
            }
        } else {
            return
        }
        chainChanged(label: condition == nil ? "Remove condition" : "Set condition")
    }

    /// Take the condition off a step or a branch. If the condition is what
    /// had it switched off (it is off and the answer for this photo is no),
    /// it comes back on; one muted by hand stays muted. `laneDriver`, for a
    /// branch whose "When" changes mode, sets what its strength follows in
    /// the same history step.
    func removeCondition(_ id: String, laneDriver: Driver?? = nil, label: String? = nil) {
        guard !isFullResPending else { return }
        let isLane = document.lane(id) != nil
        guard let condition = isLane ? document.lane(id)?.lane.condition : document.node(id)?.condition else { return }
        let path = filePath
        Task {
            let check = await RecipesModel.shared.checkCondition(condition, filePath: path,
                                                                 parameters: document.knobValues(forItem: id))
            guard filePath == path, !isFullResPending else { return }
            let heldOff = check.answer == false
            document = currentDocument()
            if isLane {
                guard let lane = document.lane(id)?.lane, lane.condition == condition else { return }
                let readings = signalReadings
                document.updateLane(id) { l in
                    l.setCondition(nil)
                    if heldOff { l.enabled = true }
                    if let driver = laneDriver { Self.follow(&l, driver, was: lane, readings: readings) }
                }
            } else {
                guard document.node(id)?.condition == condition else { return }
                document.update(id) {
                    $0.setCondition(nil)
                    if heldOff { $0.enabled = true }
                }
            }
            chainChanged(label: label ?? "Remove condition")
        }
    }

    /// Switch a step or branch to what its condition answers for this photo.
    func setConditionedEnabled(_ id: String, _ enabled: Bool) {
        if document.lane(id) != nil { setLaneEnabled(id, enabled) } else { setNodeEnabled(id, enabled) }
    }

    /// A lane's "When": what its merge strength follows. The strength takes
    /// the value the driver gives on this photo; without a driver it goes
    /// back to the strength the lane had when on.
    func setLaneDriver(_ laneID: String, _ driver: Driver?, label: String, interactive: Bool = false) {
        guard let lane = document.lane(laneID)?.lane else { return }
        let readings = signalReadings
        document.updateLane(laneID) { l in Self.follow(&l, driver, was: lane, readings: readings) }
        paramChanged(nodeID: laneID, label: label, interactive: interactive)
    }

    private static func follow(_ l: inout Lane, _ driver: Driver?, was lane: Lane, readings: [String: Double]?) {
        l.strengthDriver = driver
        if let driver {
            if let reading = readings?[driver.signal] { l.strength = min(max(driver.evaluate(reading), 0), 1) }
        } else if let on = lane.strengthDriver?.ramp?.onValue {
            l.strength = on
        }
    }

    private func editedDocument() -> ChainDocument {
        var doc = document
        for node in doc.allNodes where !node.isSplit {
            if let tool = tools[node.id], let params = tool.encode() {
                doc.update(node.id) { $0.params = params }
            }
        }
        for (laneID, editors) in maskTools {
            doc.updateLane(laneID) { lane in
                for (i, editor) in editors.enumerated() where lane.mask.components.indices.contains(i) {
                    // A placeholder editor (unknown source) keeps the stored params.
                    guard editor.descriptor.id == lane.mask.components[i].source, let params = editor.encode() else { continue }
                    lane.mask.components[i].params = params
                }
            }
        }
        return doc
    }

    // MARK: - Chain structure (each operation commits as one history step)

    /// Add a tool after the selection (or at the end) and select it. With a
    /// lane or a lane step selected the tool goes into that lane; geometry
    /// is refused there (docs §3.2).
    ///
    /// Clicking through the catalogue is also how the tools are explored:
    /// when the tool added by the previous click is still exactly as it was
    /// added, the new one takes its place instead of piling up behind it,
    /// and a click on a tool that is already there untouched only selects
    /// it. A second node of the same tool is made with Duplicate (⌘D).
    @discardableResult
    func addTool(_ toolID: String) -> ChainNode? {
        if let existing = untouchedInstance(of: toolID) {
            selectedNodeID = existing.id
            return existing
        }
        let added = replaceUntouchedAdd(with: toolID) ?? appendTool(toolID)
        // Read back after the rebuild, so the comparison on the next click
        // sees the params as the tool's own UI encodes them.
        untouchedAdd = added.flatMap { currentDocument().node($0.id) }
        return added
    }

    /// The node the last catalogue click added, as it was added.
    private var untouchedAdd: ChainNode?
    /// That node while it has not been saved: a tool that does nothing at
    /// its defaults joins the saved chain only once something about it is
    /// changed (`committable`). Leaving the photo before then leaves no
    /// trace of it.
    private var unsavedAddID: String?

    /// A node of `toolID`, where a click would add one, that is still as a
    /// click makes it: the one the last click added, or any other with
    /// every setting at its default.
    private func untouchedInstance(of toolID: String) -> ChainNode? {
        guard let descriptor = descriptor(for: toolID) else { return nil }
        let current = currentDocument()
        if let previous = untouchedAdd, previous.tool == toolID, current.node(previous.id) == previous { return previous }
        guard toolID != ChainNode.splitTool else { return nil }
        let siblings: [ChainNode]
        if let laneID = targetLaneID {
            siblings = current.lane(laneID)?.lane.steps ?? []
        } else {
            siblings = current.nodes
        }
        var fresh = freshNode(descriptor)
        return siblings.first { node in
            guard node.tool == toolID else { return false }
            fresh.id = node.id
            // Being a step of a recipe is not a setting.
            var plain = node
            plain.setGroup(nil)
            return plain == fresh
        }
    }

    /// An add is saved at once when the tool changes the picture as it
    /// stands (Monochrome, Luma Key, a Split); otherwise it waits for its
    /// first change.
    private func finishAdd(_ node: ChainNode, label: String) {
        if tools[node.id]?.isIdentity == true {
            unsavedAddID = node.id
            document = currentDocument()
            document.normalizeGroups()
            requestPreview()
        } else {
            chainChanged(label: label)
        }
    }

    /// The chain as it is saved: without the node a click added that has
    /// not been touched since.
    private static func sameParams(_ a: [String: Any]?, _ b: [String: Any]?) -> Bool {
        switch (a, b) {
        case (nil, nil): return true
        case let (a?, b?): return NSDictionary(dictionary: a).isEqual(to: b)
        default: return false
        }
    }

    /// Every tool its editor has not moved keeps the params it came with,
    /// so the same look commits to the same render revision.
    private func withStoredParams(_ doc: ChainDocument) -> ChainDocument {
        var out = doc
        for node in doc.allNodes where !node.isSplit {
            guard let loaded = loadedParams[node.id], let tool = tools[node.id],
                  Self.sameParams(loaded.encoded, tool.encode()) else { continue }
            out.update(node.id) { $0.params = loaded.stored }
        }
        return out
    }

    private func committable(_ doc: ChainDocument) -> ChainDocument {
        let doc = withStoredParams(doc)
        guard let id = unsavedAddID else { return doc }
        guard let node = doc.node(id), let added = untouchedAdd, added.id == id else {
            unsavedAddID = nil
            return doc
        }
        var plain = node, reference = added
        plain.setGroup(nil)
        reference.setGroup(nil)
        guard plain == reference else {
            // Adjusted: it is part of the chain from here on.
            unsavedAddID = nil
            return doc
        }
        var saved = doc
        saved.removeAny(id: id)
        return saved
    }

    /// Swap the previous click's node for `toolID` in place, when it has not
    /// been adjusted since. Nil when there is nothing to replace (the caller
    /// then adds normally): no such node, it was edited, it is the same tool
    /// (a second click on a chip adds a second node), or the new tool may
    /// not stand where it is.
    private func replaceUntouchedAdd(with toolID: String) -> ChainNode? {
        guard let previous = untouchedAdd, previous.tool != toolID,
              let descriptor = descriptor(for: toolID) else { return nil }
        let current = currentDocument()
        guard current.node(previous.id) == previous else { return nil }
        let location = current.locate(previous.id)
        var laneID: String?
        if case .laneStep(let splitID, let li, _) = location {
            guard descriptor.category != .geometry else { return nil }
            laneID = current.node(splitID)?.lanes?[li].id
        }
        if editingCropID == previous.id { exitCropEditing() }
        document = current
        let node = freshNode(descriptor)
        switch location {
        case .trunk(let i):
            document.removeAny(id: previous.id)
            document.insert(node, at: i)
        case .laneStep(_, _, let si):
            guard let laneID else { return nil }
            document.removeAny(id: previous.id)
            document.insert(node, inLane: laneID, at: si)
        default:
            return nil
        }
        rebuildTools()
        selectedNodeID = node.id
        let old = self.descriptor(for: previous.tool)?.label ?? previous.tool
        // The tool it replaces was never saved: this is a plain add.
        let label = unsavedAddID == previous.id ? "Add \(descriptor.label)" : "Replace \(old) with \(descriptor.label)"
        if unsavedAddID == previous.id, tools[node.id]?.isIdentity == true {
            unsavedAddID = node.id
            document = currentDocument()
            requestPreview()
        } else {
            unsavedAddID = nil
            chainChanged(label: label)
        }
        return node
    }

    private func appendTool(_ toolID: String) -> ChainNode? {
        if let laneID = targetLaneID {
            guard let descriptor = descriptor(for: toolID) else { return nil }
            if descriptor.category == .geometry {
                MessageCenter.shared.post("\(descriptor.label) changes the canvas and cannot go in a lane")
                return nil
            }
            guard splitFits(inLane: laneID, toolID: toolID) else { return nil }
            let index: Int
            if let sel = selectedNodeID, case .laneStep(_, _, let si) = document.locate(sel) {
                index = si + 1
            } else {
                index = document.lane(laneID)?.lane.steps.count ?? 0
            }
            return insertTool(toolID, inLane: laneID, at: index)
        }
        // After the selection; after the whole recipe when one is selected.
        let index = selectedGroup?.range.upperBound
            ?? selectedNodeID.flatMap(document.index(of:)).map { $0 + 1 } ?? document.nodes.count
        return insertTool(toolID, at: index)
    }

    /// A split may go in a lane until lanes sit three deep, the server's
    /// limit. Says why when it may not.
    private func splitFits(inLane laneID: String, toolID: String) -> Bool {
        guard toolID == ChainNode.splitTool else { return true }
        guard document.laneDepth(of: laneID) < ChainDocument.maxLaneDepth else {
            MessageCenter.shared.post("A split cannot go here: lanes nest at most \(ChainDocument.maxLaneDepth) deep")
            return false
        }
        return true
    }

    private func freshNode(_ descriptor: ToolDescriptor) -> ChainNode {
        if descriptor.id == ChainNode.splitTool { return ChainNode.split() }
        var node = ChainNode(tool: descriptor.id, version: descriptor.version)
        node.params = Self.makeTool(descriptor).encode() ?? [:]
        return node
    }

    @discardableResult
    func insertTool(_ toolID: String, at index: Int) -> ChainNode? {
        guard let descriptor = descriptor(for: toolID) else { return nil }
        document = currentDocument()
        let node = freshNode(descriptor)
        document.insert(node, at: index)
        // Dropped between two steps of a recipe it becomes one of them.
        document.regroupTrunkNode(node.id)
        rebuildTools()
        selectedNodeID = node.id
        finishAdd(node, label: "Add \(descriptor.label)")
        return node
    }

    @discardableResult
    func insertTool(_ toolID: String, inLane laneID: String, at index: Int) -> ChainNode? {
        guard let descriptor = descriptor(for: toolID), descriptor.category != .geometry else { return nil }
        document = currentDocument()
        guard splitFits(inLane: laneID, toolID: toolID) else { return nil }
        let node = freshNode(descriptor)
        document.insert(node, inLane: laneID, at: index)
        rebuildTools()
        selectedNodeID = node.id
        finishAdd(node, label: "Add \(descriptor.label)")
        return node
    }

    // MARK: - Lanes (CHAIN-4, docs §9.2)

    /// A new lane on the split; with `source`, one whose mask is that
    /// source at its defaults and which is named after it ("Sky").
    func addLane(toSplit splitID: String, source sourceID: String? = nil) {
        document = currentDocument()
        guard let split = document.node(splitID), split.isSplit else { return }
        var lane = Lane(name: "Lane \((split.lanes?.count ?? 0) + 1)")
        var label = "Add lane"
        if let sourceID, let source = maskSource(sourceID), !lane.mask.components.isEmpty {
            let taken = Set((split.lanes ?? []).map(\.name))
            lane.name = taken.contains(source.label) ? "\(source.label) \((split.lanes?.count ?? 0) + 1)" : source.label
            lane.mask.components[0] = MaskComponent(source: sourceID, params: GenericToolUI(descriptor: source).encode() ?? [:],
                                                    op: lane.mask.components[0].op)
            label = "Add \(source.label.lowercased()) lane"
        }
        document.update(splitID) { $0.lanes?.append(lane) }
        rebuildTools()
        selectedNodeID = lane.id
        chainChanged(label: label)
    }

    func removeLane(_ laneID: String) {
        guard document.lane(laneID) != nil else { return }
        document = currentDocument()
        document.removeAny(id: laneID)
        if soloLaneID == laneID { soloLaneID = nil }
        if overlayLaneID == laneID { overlayLaneID = nil }
        if selectedNodeID == laneID { selectedNodeID = nil }
        rebuildTools()
        chainChanged(label: "Remove lane")
    }

    /// The lane whose name is being typed in its inspector.
    @Published var renamingLaneID: String?

    /// Selects the lane and opens its name for typing.
    func beginRenamingLane(_ laneID: String) {
        guard document.lane(laneID) != nil else { return }
        selectedNodeID = laneID
        renamingLaneID = laneID
    }

    func renameLane(_ laneID: String, to name: String) {
        let trimmed = name.trimmingCharacters(in: .whitespaces)
        guard !trimmed.isEmpty, document.lane(laneID)?.lane.name != trimmed else { return }
        document.updateLane(laneID) { $0.name = trimmed }
        chainChanged(label: "Rename lane")
    }

    func setLaneEnabled(_ laneID: String, _ enabled: Bool) {
        guard !isFullResPending else { return }
        guard let found = document.lane(laneID), found.lane.enabled != enabled else { return }
        document.updateLane(laneID) { $0.enabled = enabled }
        chainChanged(label: enabled ? "Unmute lane" : "Mute lane")
    }

    /// Change the source of one mask component (defaults for the new source).
    func setLaneMaskSource(_ laneID: String, _ sourceID: String, component index: Int = 0) {
        guard let source = maskSource(sourceID), let lane = document.lane(laneID)?.lane,
              lane.mask.components.indices.contains(index), lane.mask.components[index].source != sourceID else { return }
        document = currentDocument()
        let defaults = GenericToolUI(descriptor: source).encode() ?? [:]
        document.updateLane(laneID) {
            let op = $0.mask.components[index].op
            $0.mask.components[index] = MaskComponent(source: sourceID, params: defaults, op: op)
        }
        rebuildTools()
        chainChanged(label: "Mask: \(source.label)")
    }

    // CHAIN-7b: mask components combine left to right (add = union,
    // subtract, intersect); the first component's op is ignored by the
    // engine.
    func addMaskComponent(_ laneID: String, source sourceID: String, op: String) {
        guard let source = maskSource(sourceID), document.lane(laneID) != nil else { return }
        document = currentDocument()
        let defaults = GenericToolUI(descriptor: source).encode() ?? [:]
        var count = 0
        document.updateLane(laneID) {
            $0.mask.components.append(MaskComponent(source: sourceID, params: defaults, op: op))
            count = $0.mask.components.count
        }
        selectedMaskComponent[laneID] = count - 1
        rebuildTools()
        chainChanged(label: "Mask \(GenericToolUI.readable(op)) \(source.label)")
    }

    func removeMaskComponent(_ laneID: String, at index: Int) {
        guard let lane = document.lane(laneID)?.lane, lane.mask.components.count > 1,
              lane.mask.components.indices.contains(index) else { return }
        document = currentDocument()
        document.updateLane(laneID) {
            $0.mask.components.remove(at: index)
            $0.mask.components[0].op = "add"
        }
        selectedMaskComponent[laneID] = min(index, lane.mask.components.count - 2)
        rebuildTools()
        chainChanged(label: "Remove mask component")
    }

    func setMaskComponentOp(_ laneID: String, at index: Int, _ op: String) {
        guard index > 0, let lane = document.lane(laneID)?.lane, lane.mask.components.indices.contains(index),
              lane.mask.components[index].op != op else { return }
        document.updateLane(laneID) { $0.mask.components[index].op = op }
        chainChanged(label: "Mask \(GenericToolUI.readable(op))")
    }

    /// The lane's mask editor changed (a slider or a pin on the image).
    func laneMaskChanged(_ laneID: String, label: String, interactive: Bool) {
        paramChanged(nodeID: laneID, label: label, interactive: interactive)
    }

    func setLaneInvert(_ laneID: String, _ invert: Bool) {
        document.updateLane(laneID) { $0.mask.invert = invert }
        chainChanged(label: invert ? "Invert mask" : "Mask not inverted")
    }

    func setLaneFeather(_ laneID: String, _ value: Double, interactive: Bool) {
        document.updateLane(laneID) { $0.mask.feather = min(max(value, 0), 0.5) }
        paramChanged(nodeID: laneID, label: String(format: "Feather %.0f%%", value * 100), interactive: interactive)
    }

    func setLaneBlend(_ laneID: String, _ mode: String) {
        guard document.lane(laneID)?.lane.blend != mode else { return }
        document.updateLane(laneID) { $0.blend = mode }
        chainChanged(label: "Merge \(GenericToolUI.readable(mode))")
    }

    func setLaneStrength(_ laneID: String, _ value: Double, interactive: Bool) {
        document.updateLane(laneID) { $0.strength = min(max(value, 0), 1) }
        paramChanged(nodeID: laneID, label: String(format: "Merge strength %.0f%%", value * 100), interactive: interactive)
    }

    func setSolo(_ laneID: String?) {
        guard soloLaneID != laneID else { return }
        soloLaneID = laneID
        requestPreview()
    }

    /// CHAIN-7c: the lane whose brush component is being painted, when the
    /// selection is a lane with a brush as its selected component.
    var brushLaneID: String? {
        guard isBrushMode, let lane = selectedLane, maskTool(for: lane.id)?.descriptor.id == "brush" else { return nil }
        return lane.id
    }

    func setBrushMode(_ on: Bool) {
        guard isBrushMode != on else { return }
        isBrushMode = on
        requestPreview()
    }

    /// The lane whose coverage the picture shows tinted red: the one being
    /// painted, else the one the M toggle chose. The painting tint ends
    /// with the painting, so it never sits over the lane's adjustments.
    var shownOverlayLaneID: String? { brushLaneID ?? overlayLaneID }

    /// Paint mode belongs to the brush it was entered on: a different mask
    /// component selected on the lane ends it (a different node selected
    /// ends it in `selectedNodeID`).
    private func leaveBrushModeIfNotPainting() {
        guard isBrushMode, brushLaneID == nil else { return }
        isBrushMode = false
        requestPreview()
    }

    static let brushRadiusRange = 0.005...0.2

    /// The wheel over the picture while painting: a mouse notch is one
    /// step of the Brush size slider, a trackpad scroll glides.
    func scrollBrushRadius(_ deltaY: CGFloat, isPrecise: Bool) {
        guard deltaY != 0 else { return }
        let range = Self.brushRadiusRange
        var r = brushRadius
        if isPrecise {
            r += Double(deltaY) * 0.0004
        } else {
            r = ((r / 0.005).rounded() + (deltaY > 0 ? 1 : -1)) * 0.005
        }
        brushRadius = min(max(r, range.lowerBound), range.upperBound)
    }

    func clearBrushStrokes(_ laneID: String) {
        guard let editor = maskTool(for: laneID), editor.descriptor.id == "brush" else { return }
        editor.strokes["strokes"] = []
        laneMaskChanged(laneID, label: "Clear brush strokes", interactive: false)
    }

    func setOverlay(_ laneID: String?) {
        guard overlayLaneID != laneID else { return }
        overlayLaneID = laneID
        requestPreview()
    }

    /// Rows of the chain list reordered by drag: only a move inside one
    /// container (the trunk, a split's lanes, a lane's steps) is honoured.
    /// List.onMove: `source` is the dragged row, `destination` the row it
    /// is dropped before, counted with the dragged row still in place.
    /// Dropped among the rows of its own container the node just shifts;
    /// dropped among another's (the trunk, or a lane's steps) it moves
    /// there — the recompose a drag is for. A lane stays in its split and
    /// a split on the trunk; a tool the server keeps off lanes (geometry)
    /// is refused with a message.
    func moveRows(fromOffsets source: IndexSet, toOffset destination: Int) {
        guard let from = source.first else { return }
        moveRow(at: from, before: destination)
    }

    /// A chain row dragged (as "vurio-node:<id>") and dropped before
    /// `destination`, the index List.onInsert reports — counted with the
    /// dragged row still in place, as List.onMove counts it.
    func moveRow(id movedID: String, before destination: Int) {
        guard let from = document.rows.firstIndex(where: { $0.id == movedID }) else { return }
        moveRow(at: from, before: destination)
    }

    // MARK: - Opening a row's controls

    /// The last row a click opened or closed, and when. One click on a
    /// row can arrive twice: through the row's own tap and through the
    /// list's selection. The second is dropped.
    private var lastRowClick: (id: String, at: Date)?

    private func isRepeatOfRowClick(_ id: String) -> Bool {
        guard let last = lastRowClick else { return false }
        return last.id == id && Date().timeIntervalSince(last.at) < 0.3
    }

    /// A click on a chain row: its controls open under it; a click on the
    /// row whose controls are open closes them.
    func rowClicked(_ id: String) {
        guard !isRepeatOfRowClick(id) else { return }
        lastRowClick = (id, Date())
        selectedNodeID = selectedNodeID == id ? nil : id
    }

    /// The list's own selection (a click it took itself, the arrow keys):
    /// it opens a row and never closes the open one.
    func listSelected(_ id: String?) {
        guard let id else { return }
        guard id != selectedNodeID, !isRepeatOfRowClick(id) else { return }
        lastRowClick = (id, Date())
        selectedNodeID = id
    }

    // MARK: - Recipe knobs (CAP-1b)

    /// Where a knob is being dragged to, by "group/knob", until the server
    /// has written the chain for it.
    @Published private(set) var knobDrafts: [String: Double] = [:]
    private var knobPending: (groupID: String, knobID: String, value: Double, commit: String?)?
    private var knobBusy = false

    /// The knobs of an applied recipe, each where it stands on this photo
    /// (or where it is being dragged to).
    func knobs(for group: ChainGroup) -> [RecipeKnob] { document.knobs(ofNodes: group.nodeIDs) }

    func knobValue(_ knob: RecipeKnob, in group: ChainGroup) -> Double {
        knobDrafts[group.id + "/" + knob.id] ?? knob.value
    }

    /// Move a recipe's knob. The server writes every value that follows it;
    /// the newest position wins while one is on its way. `interactive`
    /// (mid-drag) previews only; the end of the gesture commits.
    func setKnob(_ knob: RecipeKnob, in group: ChainGroup, to value: Double, interactive: Bool) {
        let clamped = min(max(value, knob.min), knob.max)
        knobDrafts[group.id + "/" + knob.id] = clamped
        knobPending = (group.id, knob.id, clamped, interactive ? nil : "\(group.name): \(knob.label)")
        // The picture follows a recipe's slider as it follows a tool's. It
        // counts as moving until the server has answered its last position:
        // only then is there an edit to hold the preview up for.
        isInteracting = true
        guard !knobBusy else { return }
        knobBusy = true
        Task { await sendKnobs() }
    }

    private func sendKnobs() async {
        defer { knobBusy = false }
        while let next = knobPending {
            knobPending = nil
            let path = filePath
            let result = await RecipesModel.shared.setChainParameters(
                chainJSON: currentDocument().serialize(), groupID: next.groupID, values: [next.knobID: next.value],
                filePath: path)
            guard filePath == path else {
                knobDrafts = [:]
                knobPending = nil
                isInteracting = false
                return
            }
            guard let chain = result.chain, chain.nodes.count == document.nodes.count else {
                knobDrafts = [:]
                lastError = result.error
                if next.commit != nil { endInteraction() }
                MessageCenter.shared.post("The recipe's \(next.knobID) could not be changed: \(result.error)")
                continue
            }
            document.nodes = chain.nodes
            rebuildTools()
            // The server moved these values, not a hand: they keep following.
            driverBaseline = editedDocument()
            if knobPending == nil { knobDrafts = [:] }
            if next.commit != nil, knobPending == nil { isInteracting = false }
            requestPreview()
            if let label = next.commit {
                noteEdit(afterGesture: true)
                scheduleCommit(label: label)
            }
        }
    }

    // MARK: - Recipe groups

    /// The trunk index a drop before visible row `index` lands at: before
    /// the trunk node (or recipe) that row belongs to, or at the end.
    func trunkIndex(forVisibleRow index: Int) -> Int {
        let rows = visibleRows
        var i = index
        while i < rows.count, rows[i].depth > 0 { i += 1 }
        guard i < rows.count else { return document.nodes.count }
        if case .group(let group) = rows[i].kind { return group.range.lowerBound }
        return document.index(of: rows[i].id) ?? document.nodes.count
    }

    /// A row of the list as shown (recipes folded) dragged and dropped
    /// before visible row `destination`. A recipe moves whole.
    func moveVisibleRow(id movedID: String, before destination: Int) {
        if document.group(movedID) != nil {
            if document.moveGroup(movedID, before: trunkIndex(forVisibleRow: destination)) { chainChanged(label: "Reorder") }
            return
        }
        // The same drop in the unfolded list's own row numbers.
        let visible = visibleRows
        let flat = document.rows
        let flatDestination: Int
        if destination >= visible.count {
            flatDestination = flat.count
        } else if case .group(let group) = visible[destination].kind {
            flatDestination = flat.firstIndex { $0.id == group.nodeIDs[0] } ?? flat.count
        } else {
            flatDestination = flat.firstIndex { $0.id == visible[destination].id } ?? flat.count
        }
        moveRow(id: movedID, before: flatDestination)
        if case .trunk = document.locate(movedID) {
            let before = document
            document.regroupTrunkNode(movedID)
            if document != before { chainChanged(label: "Reorder") }
        }
    }

    func toggleGroupExpanded(_ id: String) {
        if expandedGroups.contains(id) {
            expandedGroups.remove(id)
            // A step that is no longer on show hands the selection to its recipe.
            if let sel = selectedNodeID, document.group(id)?.nodeIDs.contains(where: { nodeID in
                nodeID == sel || document.node(nodeID).map { n in
                    n.descendantNodes.contains { $0.id == sel } || n.descendantLanes.contains { $0.id == sel }
                } == true
            }) == true {
                selectedNodeID = id
            }
        } else {
            expandedGroups.insert(id)
        }
    }

    /// The recipe's steps become ordinary nodes of the chain.
    func ungroup(_ id: String) {
        guard let group = document.group(id) else { return }
        document.ungroup(id)
        expandedGroups.remove(id)
        if selectedNodeID == id { selectedNodeID = group.nodeIDs.first }
        chainChanged(label: "Ungroup \(group.name)")
    }

    private func moveRow(at from: Int, before destination: Int) {
        let rows = document.rows
        guard from < rows.count else { return }
        let movedID = rows[from].id
        guard let origin = document.locate(movedID) else { return }
        // The row index the node lands at once it is taken out.
        let targetIndex = destination > from ? destination - 1 : destination
        var remaining = rows
        remaining.remove(at: from)
        let prev: ChainRowItem? = targetIndex > 0 ? remaining[targetIndex - 1] : nil
        let next: ChainRowItem? = targetIndex < remaining.count ? remaining[targetIndex] : nil

        let isSplit = document.node(movedID)?.isSplit ?? false
        if case .lane = origin {
            // Lanes and splits keep their container: shift by the rows of
            // that container the drag passed over.
            moveWithinContainer(movedID, from: from, to: targetIndex, rows: rows)
            return
        }
        if isSplit {
            moveWithinContainer(movedID, from: from, to: targetIndex, rows: rows)
            return
        }
        let target = dropTarget(prev: prev, next: next, origin: origin, targetIndex: targetIndex, remaining: remaining)
        if sameContainer(origin, target) {
            moveWithinContainer(movedID, from: from, to: targetIndex, rows: rows)
        } else {
            moveAcross(movedID, to: target)
        }
    }

    private func moveWithinContainer(_ id: String, from: Int, to targetIndex: Int, rows: [ChainRowItem]) {
        let container = document.locate(id)
        var delta = 0
        var i = from
        while i != targetIndex {
            let step = targetIndex > i ? 1 : -1
            i += step
            guard i >= 0, i < rows.count else { break }
            if sameContainer(container, document.locate(rows[i].id)) { delta += step }
        }
        guard delta != 0 else { return }
        document.moveAny(id: id, by: delta)
        chainChanged(label: "Reorder")
    }

    /// Where a node dropped between `prev` and `next` lands. Right under a
    /// lane's name is that lane's first step; between two steps of a lane
    /// is that lane; after a lane's last step is the lane when the node
    /// already lives there and the trunk (after the split) otherwise, since
    /// the two read the same on screen. Anywhere else is the trunk, before
    /// the next trunk node.
    private func dropTarget(prev: ChainRowItem?, next: ChainRowItem?, origin: ChainLocation,
                            targetIndex: Int, remaining: [ChainRowItem]) -> ChainLocation {
        if let prev, case .lane(_, let splitID, let li) = prev.kind {
            return .laneStep(splitID: splitID, laneIndex: li, index: 0)
        }
        if let prev, case .laneStep(let s, let li, let si) = document.locate(prev.id) {
            var nextInLane = false
            if let next, case .laneStep(let s2, let li2, _) = document.locate(next.id) {
                nextInLane = s2 == s && li2 == li
            }
            var originInLane = false
            if case .laneStep(let s2, let li2, _) = origin { originInLane = s2 == s && li2 == li }
            if nextInLane || originInLane {
                return .laneStep(splitID: s, laneIndex: li, index: si + 1)
            }
        }
        var i = targetIndex
        while i < remaining.count, remaining[i].depth > 0 { i += 1 }
        guard i < remaining.count, let index = document.index(of: remaining[i].id) else {
            return .trunk(index: document.nodes.count)
        }
        return .trunk(index: index)
    }

    /// Take a node out of its container and put it into another at
    /// `target`. Indices in the target are unaffected by the removal, since
    /// the two containers are different.
    private func moveAcross(_ id: String, to target: ChainLocation) {
        document = currentDocument()
        guard let node = document.node(id), !node.isSplit else { return }
        let label = descriptor(for: node.tool)?.label ?? node.tool
        switch target {
        case .trunk(let index):
            document.removeAny(id: id)
            document.insert(node, at: index)
            rebuildTools()
            selectedNodeID = id
            chainChanged(label: "Move \(label) to the trunk")
        case .laneStep(let splitID, let li, let index):
            guard descriptor(for: node.tool)?.laneAllowed ?? false else {
                MessageCenter.shared.post("\(label) changes the canvas and cannot go in a lane")
                return
            }
            guard let lanes = document.node(splitID)?.lanes, li < lanes.count else { return }
            let lane = lanes[li]
            document.removeAny(id: id)
            document.insert(node, inLane: lane.id, at: index)
            rebuildTools()
            selectedNodeID = id
            chainChanged(label: "Move \(label) to \(lane.name)")
        case .lane:
            return
        }
    }

    private func sameContainer(_ a: ChainLocation?, _ b: ChainLocation?) -> Bool {
        switch (a, b) {
        case (.trunk, .trunk): return true
        case (.lane(let s1, _), .lane(let s2, _)): return s1 == s2
        case (.laneStep(let s1, let l1, _), .laneStep(let s2, let l2, _)): return s1 == s2 && l1 == l2
        default: return false
        }
    }

    // MARK: - Generic parameters, blend and strength (CHAIN-2)

    /// A generic inspector control changed. `interactive` is true while a
    /// slider is being dragged (drag-size frames, no commit yet) and false
    /// when it rests or a discrete control changed.
    func paramChanged(nodeID: String, label: String, interactive: Bool) {
        if interactive {
            isInteracting = true
            chainChanged(label: "", interactive: true)
            return
        }
        // A value changed, by a drag let go, a click on the track, the
        // wheel or a typed number: the picture follows at once at preview
        // quality and gives way to the full size when that lands.
        let wasInteracting = isInteracting
        isInteracting = false
        chainChanged(label: label, afterGesture: true)
        if wasInteracting { requestPreview() }
    }

    // MARK: - Eyedropper

    func togglePick(_ nodeID: String) {
        pickRemark = nil
        if pickingNodeID == nodeID {
            pickingNodeID = nil
        } else {
            isRulerMode = false
            pickingNodeID = nodeID
        }
    }

    func cancelPick() {
        endPickDrag()
        pickingNodeID = nil
    }

    /// The armed eyedropper is the press-and-drag kind.
    var isPickDragTool: Bool {
        guard let id = pickingNodeID, let tool = tools[id] as? GenericToolUI else { return false }
        return tool.descriptor.pickDrag
    }

    /// The button went down on the picture with a press-and-drag eyedropper
    /// (`base` normalised base coordinates, `origin` the same point in the
    /// image area). The server reads the colour entering the node there and
    /// answers with a share per param; the ones in `pickGroup` then follow
    /// the pointer until the button comes up.
    func beginPickDrag(at base: CGPoint, origin: CGPoint) async {
        guard isPicking, pickDrag == nil, let nodeID = pickingNodeID, let path = filePath,
              let tool = tools[nodeID] as? GenericToolUI,
              let client = VurioGrpcClient.shared.preview else { return }
        pickPress += 1
        let press = pickPress
        pickRemark = nil
        let group = pickGroup
        let request = Vurio_Dedup_PickParamsRequest.with {
            $0.filePath = path
            $0.documentJson = currentDocument().serialize()
            $0.nodeID = nodeID
            $0.x = Double(base.x)
            $0.y = Double(base.y)
        }
        do {
            let response = try await client.pickParams(request)
            // The button may be up again, or the photo gone, by now.
            guard press == pickPress, filePath == path, pickingNodeID == nodeID, tools[nodeID] === tool else { return }
            let shares = tool.descriptor.params.compactMap { p -> PickDrag.Share? in
                guard p.kind == .number, p.group == group, let w = response.values[p.id], w > 0 else { return nil }
                return PickDrag.Share(id: p.id, label: p.label, weight: w, start: tool.numbers[p.id] ?? p.defaultValue)
            }.sorted { $0.weight > $1.weight }
            guard !shares.isEmpty else { return }
            pickDrag = PickDrag(nodeID: nodeID, group: group, origin: origin, shares: shares, travel: pendingPickTravel)
            paramChanged(nodeID: nodeID, label: "", interactive: true)
            applyPickDrag()
        } catch {
            guard press == pickPress, !isGrpcCancellation(error) else { return }
            pickRemark = (nodeID, (error as? GRPCStatus)?.message ?? "The eyedropper could not read that spot")
        }
    }
    /// Travel that arrived before the server answered the press.
    private var pendingPickTravel: CGFloat = 0

    /// The pointer moved with the button held (`travel` points, up positive).
    func updatePickDrag(travel: CGFloat) {
        pendingPickTravel = travel
        guard pickDrag != nil else { return }
        pickDrag?.travel = travel
        applyPickDrag()
    }

    private func applyPickDrag() {
        guard let drag = pickDrag, let tool = tools[drag.nodeID] as? GenericToolUI else { return }
        var changed = false
        for share in drag.shares {
            guard let p = tool.descriptor.param(share.id) else { continue }
            let value = TickSlider.snap(share.start + share.weight * drag.amount * (p.max - p.min),
                                        in: p.min...p.max, step: p.step)
            if value != (tool.numbers[p.id] ?? p.defaultValue) {
                tool.setNumber(p.id, value)
                changed = true
            }
        }
        if changed { paramDragged() }
    }

    /// The button came up: the drag is one history step, and the eyedropper
    /// stays armed for the next colour.
    func endPickDrag() {
        pickPress += 1
        pendingPickTravel = 0
        guard let drag = pickDrag else { return }
        pickDrag = nil
        let name = (tools[drag.nodeID] as? GenericToolUI)?.descriptor.label ?? "Eyedropper"
        paramChanged(nodeID: drag.nodeID, label: "\(name) \(drag.group) eyedropper", interactive: false)
    }

    /// A point of the image was clicked with the eyedropper armed (`base`
    /// in normalised base coordinates). The server reads the colour
    /// entering the node there and its tool answers with the params; a
    /// refusal (too dark, clipped) leaves the eyedropper armed for another
    /// spot.
    func pick(at base: CGPoint) async {
        guard isPicking, let nodeID = pickingNodeID, let path = filePath,
              let tool = tools[nodeID] as? GenericToolUI,
              let client = VurioGrpcClient.shared.preview else { return }
        let request = Vurio_Dedup_PickParamsRequest.with {
            $0.filePath = path
            $0.documentJson = currentDocument().serialize()
            $0.nodeID = nodeID
            $0.x = Double(base.x)
            $0.y = Double(base.y)
        }
        do {
            let response = try await client.pickParams(request)
            guard filePath == path, pickingNodeID == nodeID, tools[nodeID] === tool else { return }
            for (id, value) in response.values { tool.setNumber(id, value) }
            pickingNodeID = nil
            pickRemark = response.note.isEmpty ? nil : (nodeID, response.note)
            paramChanged(nodeID: nodeID, label: "\(tool.descriptor.label) eyedropper", interactive: false)
        } catch {
            if isGrpcCancellation(error) { return }
            pickRemark = (nodeID, (error as? GRPCStatus)?.message ?? "The eyedropper could not read that spot")
        }
    }

    /// CHAIN-7: a slider moved while its drag is in progress. The frame
    /// follows every tick (docs §13.2: live update on every change); the
    /// commit still waits for the release (`paramChanged(interactive:
    /// false)`). Outside a drag this is a no-op, so a programmatic set
    /// never leaves an uncommitted change behind.
    func paramDragged() {
        guard isInteracting else { return }
        chainChanged(label: "", interactive: true)
    }

    func setBlend(_ mode: String, nodeID: String) {
        guard let node = document.node(nodeID), node.blend ?? "normal" != mode else { return }
        document.update(nodeID) { $0.blend = mode == "normal" ? nil : mode }
        chainChanged(label: "Blend \(GenericToolUI.readable(mode))")
    }

    func setStrength(_ value: Double, nodeID: String, interactive: Bool) {
        guard document.node(nodeID) != nil else { return }
        let clamped = min(max(value, 0), 1)
        document.update(nodeID) { $0.strength = abs(clamped - 1) < 1e-9 ? nil : clamped }
        paramChanged(nodeID: nodeID, label: String(format: "Strength %.0f%%", clamped * 100), interactive: interactive)
    }

    func nodeHasBlend(_ node: ChainNode) -> Bool { descriptor(for: node.tool)?.category == .layer }
    func nodeHasStrength(_ node: ChainNode) -> Bool {
        let c = descriptor(for: node.tool)?.category
        return c == .layer || c == .raster
    }

    func removeNode(_ id: String) {
        if document.lane(id) != nil { removeLane(id); return }
        if let group = document.group(id) {
            if let crop = editingCropID, group.nodeIDs.contains(crop) { exitCropEditing() }
            document = currentDocument()
            for nodeID in group.nodeIDs { document.removeAny(id: nodeID) }
            rebuildTools()
            expandedGroups.remove(id)
            if selectedNodeID == id { selectedNodeID = nil }
            chainChanged(label: "Remove \(group.name)")
            return
        }
        guard let node = document.node(id) else { return }
        if editingCropID == id { exitCropEditing() }
        document = currentDocument()
        // Never saved (added by a click and not touched): nothing to undo.
        let neverSaved = unsavedAddID == id && committable(document).node(id) == nil
        document.removeAny(id: id)
        rebuildTools()
        if selectedNodeID == id { selectedNodeID = nil }
        if neverSaved {
            unsavedAddID = nil
            requestPreview()
            return
        }
        chainChanged(label: "Remove \(descriptor(for: node.tool)?.label ?? node.tool)")
    }

    func duplicateNode(_ id: String) {
        document = currentDocument()
        guard let original = document.node(id) else { return }
        let copy = original.withFreshIDs()
        switch document.locate(id) {
        case .trunk(let i): document.insert(copy, at: i + 1)
        case .laneStep(let splitID, let li, let si):
            guard let laneID = document.node(splitID)?.lanes?[li].id else { return }
            document.insert(copy, inLane: laneID, at: si + 1)
        default: return
        }
        rebuildTools()
        selectedNodeID = copy.id
        chainChanged(label: "Duplicate \(descriptor(for: copy.tool)?.label ?? copy.tool)")
    }

    func moveNodes(fromOffsets source: IndexSet, toOffset destination: Int) {
        document.move(fromOffsets: source, toOffset: destination)
        chainChanged(label: "Reorder")
    }

    func moveNode(_ id: String, by delta: Int) {
        if document.group(id) != nil {
            if document.moveGroup(id, by: delta) { chainChanged(label: "Reorder") }
            return
        }
        // A trunk node at the edge of a recipe: one step takes it out of
        // the recipe (or into an open one) without changing the order; a
        // closed recipe is stepped over whole.
        if case .trunk(let i) = document.locate(id), delta != 0 {
            let j = i + (delta > 0 ? 1 : -1)
            let own = document.nodes[i].groupID
            let other = document.nodes.indices.contains(j) ? document.nodes[j].group : nil
            if own != nil, other?.id != own {
                document.update(id) { $0.setGroup(nil) }
                chainChanged(label: "Reorder")
                return
            }
            if own == nil, let other, let group = document.group(other.id) {
                if expandedGroups.contains(other.id) {
                    document.update(id) { $0.setGroup(other) }
                } else {
                    document.moveAny(id: id, by: delta > 0 ? group.count : -group.count)
                }
                chainChanged(label: "Reorder")
                return
            }
        }
        let before = document.rows.map(\.id)
        document.moveAny(id: id, by: delta)
        guard document.rows.map(\.id) != before else { return }
        chainChanged(label: "Reorder")
    }

    /// The steps the chain's eye muted, so the same press brings back
    /// exactly those and leaves the ones muted by hand alone.
    private var chainMutedIDs: Set<String> = []

    func setNodeEnabled(_ id: String, _ enabled: Bool) {
        // Also the keyboard (⌘E) and the menus, not only the buttons.
        guard !isFullResPending else { return }
        if document.lane(id) != nil { setLaneEnabled(id, enabled); return }
        if let group = document.group(id) {
            guard group.enabled != enabled else { return }
            for nodeID in group.nodeIDs { document.update(nodeID) { $0.enabled = enabled } }
            if !enabled, let crop = editingCropID, group.nodeIDs.contains(crop) { exitCropEditing() }
            chainChanged(label: enabled ? "Unmute \(group.name)" : "Mute \(group.name)")
            return
        }
        guard let node = document.node(id), node.enabled != enabled else { return }
        document.update(id) { $0.enabled = enabled }
        if !enabled, editingCropID == id { exitCropEditing() }
        let label = descriptor(for: node.tool)?.label ?? node.tool
        chainChanged(label: enabled ? "Unmute \(label)" : "Mute \(label)")
    }

    func toggleNodeEnabled(_ id: String) {
        if let found = document.lane(id) { setLaneEnabled(id, !found.lane.enabled); return }
        if let group = document.group(id) { setNodeEnabled(id, !group.enabled); return }
        guard let node = document.node(id) else { return }
        setNodeEnabled(id, !node.enabled)
    }

    /// Every step of the chain is muted (and there is at least one).
    var chainIsMuted: Bool { !document.nodes.isEmpty && document.nodes.allSatisfy { !$0.enabled } }

    /// The whole chain's eye: mute every step that is on, or bring back the
    /// ones that were on before it was pressed (all of them when that is
    /// no longer known). One history step either way.
    func toggleChainEnabled() {
        let ids = document.nodes.map(\.id)
        guard !ids.isEmpty, !isFullResPending else { return }
        if chainIsMuted {
            let remembered = chainMutedIDs.intersection(ids)
            for id in remembered.isEmpty ? Set(ids) : remembered { document.update(id) { $0.enabled = true } }
            chainMutedIDs = []
            chainChanged(label: "Unmute chain")
        } else {
            chainMutedIDs = Set(document.nodes.filter(\.enabled).map(\.id))
            if editingCropID != nil { exitCropEditing() }
            for id in chainMutedIDs { document.update(id) { $0.enabled = false } }
            chainChanged(label: "Mute chain")
        }
    }

    /// Remove every step. One history step, so undo brings the chain back.
    func removeAllNodes() {
        guard !document.nodes.isEmpty, !isFullResPending else { return }
        if editingCropID != nil { exitCropEditing() }
        selectedNodeID = nil
        document = currentDocument()
        for id in document.nodes.map(\.id) { document.removeAny(id: id) }
        rebuildTools()
        chainMutedIDs = []
        chainChanged(label: "Clear chain")
    }

    /// Reset a node's parameters to their defaults (the node stays).
    func resetNode(_ id: String) {
        guard let node = document.node(id), let tool = tools[id] else { return }
        if tool is RotateToolUI {
            resetRotate(id)
        } else if let c = tool as? CropToolUI {
            c.reset()
            if let rid = rotatePreceding(id) { refitCrop(c, after: rid) }
        } else {
            tool.reset()
        }
        chainChanged(label: "Reset \(descriptor(for: node.tool)?.label ?? node.tool)")
    }

    /// Everything a structural or parameter edit shares: refresh the
    /// document, ask for a frame and commit.
    private func chainChanged(label: String, interactive: Bool = false, afterGesture: Bool = false) {
        document = currentDocument()
        if !interactive { document.normalizeGroups() }
        requestPreview()
        if !interactive {
            noteEdit(afterGesture: afterGesture)
            scheduleCommit(label: label)
        }
    }

    // MARK: - Rotate (quarter turns, straighten, ruler)

    /// The Rotate node the quarter-turn buttons drive; inserted at the head
    /// of the chain when there is none (the order ADJ-1 rendered in).
    private func ensureRotate() -> (String, RotateToolUI)? {
        if let id = activeRotateID, let r = rotateTool(for: id) { return (id, r) }
        guard let node = insertToolSilently(RotateToolUI.id, at: 0), let r = rotateTool(for: node.id) else { return nil }
        return (node.id, r)
    }

    /// A straighten angle exposes empty corners that only a crop directly
    /// after the rotate can remove (docs §3.3), so one is inserted there
    /// when the rotate has none, fitted to the content as Lightroom does.
    private func ensureCropFollowing(_ rotateID: String) -> CropToolUI? {
        if let id = cropFollowing(rotateID), let c = cropTool(for: id) { return c }
        guard let at = document.index(of: rotateID),
              let node = insertToolSilently(CropToolUI.id, at: at + 1) else { return nil }
        return cropTool(for: node.id)
    }

    /// Insert without committing: the caller's edit commits right after.
    /// The live tool params are written back first: the rebuild reloads
    /// every tool from the document, and a value the caller just set (a
    /// typed angle) must not be lost to the stale copy.
    private func insertToolSilently(_ toolID: String, at index: Int) -> ChainNode? {
        guard let descriptor = descriptor(for: toolID) else { return nil }
        document = currentDocument()
        var node = ChainNode(tool: toolID, version: descriptor.version)
        node.params = Self.makeTool(descriptor).encode() ?? [:]
        document.insert(node, at: index)
        rebuildTools()
        return node
    }

    func turn(by delta: Int) {
        guard let (id, rotate) = ensureRotate() else { return }
        // A quarter turn swaps the canvas axes; the crop that follows this
        // rotate turns with the image (normalized coordinates turn too).
        let crop = cropFollowing(id).flatMap(cropTool)
        resolveLoadedCrop(crop, rotateID: id)
        rotate.turn(by: delta)
        if let crop {
            crop.rect = Self.turned(crop.rect, by: delta)
            crop.userRect = Self.turned(crop.userRect, by: delta)
        }
        refitCrop(crop, after: id)
        chainChanged(label: String(format: "Rotate %+d°", delta * 90))
    }

    /// A scroll over the readout: the straighten angle moves by `delta`.
    /// Interactive: the frame is asked at the drag size and the commit
    /// waits for the burst to end.
    func nudgeAngle(by delta: Double) {
        guard delta != 0, let (id, rotate) = ensureRotate() else { return }
        rotate.setAngle(rotate.angle + delta)
        let crop = abs(rotate.angle) >= 1e-9 ? ensureCropFollowing(id) : cropFollowing(id).flatMap(cropTool)
        refitCrop(crop, after: id)
        isInteracting = true
        chainChanged(label: "", interactive: true)
        scheduleCommit(label: String(format: "Straighten %+.1f°", rotate.angle), after: .milliseconds(400)) { [weak self] in
            self?.endInteraction()
        }
    }

    /// A value typed into the readout: the total rotation. Split into the
    /// nearest quarter turns and the straighten remainder (always within
    /// ±45°), so 93 is one turn plus 3° and -2 is just -2°.
    func setTotalDegrees(_ total: Double) {
        guard total.isFinite, let (id, rotate) = ensureRotate() else { return }
        let wrapped = total.truncatingRemainder(dividingBy: 360)
        let turns = Int((wrapped / 90).rounded())
        let remainder = wrapped - Double(turns) * 90
        let delta = ((turns - rotate.quarterTurns) % 4 + 4) % 4
        var crop = cropFollowing(id).flatMap(cropTool)
        if delta != 0 {
            resolveLoadedCrop(crop, rotateID: id)
            rotate.turn(by: delta)
            if let crop {
                crop.rect = Self.turned(crop.rect, by: delta)
                crop.userRect = Self.turned(crop.userRect, by: delta)
            }
        }
        rotate.setAngle(remainder)
        if abs(rotate.angle) >= 1e-9 { crop = ensureCropFollowing(id) }
        refitCrop(crop, after: id)
        chainChanged(label: String(format: "Rotate to %+.1f°", rotate.totalDegrees))
    }

    /// The ruler: a line dragged across the image becomes level (or plumb,
    /// whichever is nearer).
    func applyRuler(from start: CGPoint, to end: CGPoint) {
        guard let (id, rotate) = ensureRotate() else { return }
        let delta = AdjustmentGeometry.levelingAngle(from: start, to: end)
        rotate.setAngle(rotate.angle + delta)
        let crop = abs(rotate.angle) >= 1e-9 ? ensureCropFollowing(id) : cropFollowing(id).flatMap(cropTool)
        refitCrop(crop, after: id)
        isRulerMode = false
        chainChanged(label: String(format: "Straighten %+.1f°", rotate.angle))
    }

    private func resetRotate(_ id: String) {
        guard let r = rotateTool(for: id) else { return }
        let crop = cropFollowing(id).flatMap(cropTool)
        resolveLoadedCrop(crop, rotateID: id)
        // Undo the quarter turns on the following crop too: its rect is
        // normalized to the turned canvas, so the same region of the photo
        // has to be re-expressed on the unturned one. The refit then brings
        // back the user's rect, since at angle zero nothing needs to shrink.
        let turns = r.quarterTurns
        r.reset()
        if let crop, turns != 0 {
            crop.rect = Self.turned(crop.rect, by: -turns)
            crop.userRect = Self.turned(crop.userRect, by: -turns)
        }
        refitCrop(crop, after: id)
    }

    // MARK: - Crop

    /// Enter the editor on the active crop, inserting one after the active
    /// rotate (or at the end) when the chain has none; leave it with the
    /// chain committed.
    func toggleCropEditing() {
        if isCropEditing {
            exitCropEditing()
            return
        }
        if activeCropID == nil {
            let after = activeRotateID.flatMap(document.index(of:)).map { $0 + 1 } ?? document.nodes.count
            guard insertToolSilently(CropToolUI.id, at: after) != nil else { return }
        }
        guard let id = activeCropID else { return }
        editingCropID = id
        selectedNodeID = id
        isCropEditing = true
        document = currentDocument()
        requestPreview()
    }

    func exitCropEditing() {
        guard isCropEditing else { return }
        isCropEditing = false
        editingCropID = nil
        document = currentDocument()
        requestPreview()
    }

    /// Live during a handle drag. A candidate that would expose an empty
    /// corner of the rotate before this crop is ignored and the last valid
    /// rectangle stays. No frame is asked: the canvas does not change while
    /// the rectangle moves.
    func setCropRect(_ rect: AdjustmentGeometry.NormRect) {
        guard let cropID = activeCropID, let crop = cropTool(for: cropID) else { return }
        let candidate = CropToolUI.sanitized(rect)
        if let rid = rotatePreceding(cropID), let rotate = rotateTool(for: rid), abs(rotate.angle) >= 1e-9 {
            let entering = canvasEntering(rid)
            if entering.width > 0,
               !AdjustmentGeometry.cropInsideContent(base: entering, quarterTurns: rotate.quarterTurns,
                                                     angle: rotate.angle, crop: candidate) {
                return
            }
        }
        crop.rect = candidate
        crop.userRect = candidate
        crop.userRectResolved = true
    }

    /// The drag ended: commit whatever the model holds now.
    func commitCrop() {
        document = currentDocument()
        scheduleCommit(label: "Crop")
    }

    func setAspect(_ aspect: String) {
        guard let cropID = activeCropID, let crop = cropTool(for: cropID) else { return }
        crop.aspect = aspect
        crop.flipped = false
        refitCropToAspect(crop, cropID: cropID)
        chainChanged(label: "Crop aspect \(CropToolUI.aspectLabel(aspect))")
    }

    func setCustomAspect(_ value: Double) {
        guard let cropID = activeCropID, let crop = cropTool(for: cropID) else { return }
        crop.customAspect = min(max(value, crop.customRange.lowerBound), crop.customRange.upperBound)
        if crop.aspect == "custom" {
            refitCropToAspect(crop, cropID: cropID)
            chainChanged(label: "Crop aspect")
        }
    }

    func flipAspect() {
        guard let cropID = activeCropID, let crop = cropTool(for: cropID), crop.aspect != "free" else { return }
        crop.flipped.toggle()
        refitCropToAspect(crop, cropID: cropID)
        chainChanged(label: "Flip crop aspect")
    }

    // MARK: - Geometry helpers

    private static func turned(_ r: AdjustmentGeometry.NormRect, by delta: Int) -> AdjustmentGeometry.NormRect {
        var out = r
        let q = ((delta % 4) + 4) % 4
        for _ in 0..<q {
            // Clockwise quarter turn of normalized coords: (x, y) -> (1 - y, x).
            let left = 1 - out.bottom
            let top = out.left
            out = AdjustmentGeometry.NormRect(left: left, top: top, width: out.height, height: out.width)
        }
        return out
    }

    /// Re-fit the crop that follows `rotateID` after that rotate changed:
    /// the user's rect, shrunk to the rotated content when the angle needs
    /// it, measured on the canvas the rotate receives.
    private func refitCrop(_ crop: CropToolUI?, after rotateID: String) {
        guard let crop, let rotate = rotateTool(for: rotateID) else { return }
        let entering = canvasEntering(rotateID)
        guard entering.width > 0, entering.height > 0 else { return }
        resolveLoadedCrop(crop, rotateID: rotateID)
        let turned = AdjustmentGeometry.afterQuarterTurns(entering, rotate.quarterTurns)
        crop.rect = AdjustmentGeometry.refitCrop(crop.userRect, base: entering, quarterTurns: rotate.quarterTurns,
                                                 angle: rotate.angle, lockedAspect: crop.lockedAspect(turnedBase: turned))
    }

    /// A stored crop is either the user's or the automatic fit a straighten
    /// left behind; the sidecar does not say which. Decide once, when the
    /// canvas is first known: a rect that matches the largest inscribed
    /// rectangle for the stored angle (to sidecar precision) was the fit,
    /// and the user's rect behind it is the full frame.
    private func resolveLoadedCrop(_ crop: CropToolUI?, rotateID: String) {
        guard let crop, !crop.userRectResolved else { return }
        let entering = canvasEntering(rotateID)
        guard entering.width > 0, entering.height > 0 else { return }
        crop.userRectResolved = true
        let turns = crop.loadedQuarterTurns
        let angle = crop.loadedAngle
        guard abs(angle) >= 1e-9, !crop.userRect.isFull else { return }
        let loadedBase = AdjustmentGeometry.afterQuarterTurns(entering, turns)
        let fit = AdjustmentGeometry.refitCrop(.full, base: entering, quarterTurns: turns, angle: angle,
                                               lockedAspect: crop.lockedAspect(turnedBase: loadedBase))
        let tolerance = 2e-3
        let r = crop.userRect
        if abs(r.left - fit.left) < tolerance, abs(r.top - fit.top) < tolerance,
           abs(r.width - fit.width) < tolerance, abs(r.height - fit.height) < tolerance {
            crop.userRect = .full
        }
    }

    /// The crop's aspect lock changed: keep its centre and area where the
    /// canvas allows, fall back to the inscribed fit when the rotate before
    /// it constrains the rectangle.
    private func refitCropToAspect(_ crop: CropToolUI, cropID: String) {
        let rotateID = rotatePreceding(cropID)
        let rotate = rotateID.flatMap(rotateTool)
        let entering = canvasEntering(rotateID ?? cropID)
        guard entering.width > 0, entering.height > 0 else { return }
        let turns = rotate?.quarterTurns ?? 0
        let angle = rotate?.angle ?? 0
        guard let aspect = crop.lockedAspect(turnedBase: AdjustmentGeometry.afterQuarterTurns(entering, turns)) else { return }
        let canvas = rotate == nil ? entering : AdjustmentGeometry.rotatedCanvas(entering, quarterTurns: turns, angle: angle)
        let current = crop.rect
        let areaPx = current.width * canvas.width * current.height * canvas.height
        var wPx = (areaPx * aspect).squareRoot()
        var hPx = wPx / aspect
        if wPx > canvas.width { wPx = canvas.width; hPx = wPx / aspect }
        if hPx > canvas.height { hPx = canvas.height; wPx = hPx * aspect }
        var fitted = AdjustmentGeometry.NormRect()
        fitted.width = wPx / canvas.width
        fitted.height = hPx / canvas.height
        fitted.left = min(max(current.center.x - fitted.width / 2, 0), 1 - fitted.width)
        fitted.top = min(max(current.center.y - fitted.height / 2, 0), 1 - fitted.height)
        if rotate != nil, abs(angle) >= 1e-9,
           !AdjustmentGeometry.cropInsideContent(base: entering, quarterTurns: turns, angle: angle, crop: fitted) {
            fitted = AdjustmentGeometry.largestInscribedRect(base: entering, quarterTurns: turns, angle: angle, aspect: aspect)
        }
        crop.rect = fitted
        crop.userRect = fitted
        crop.userRectResolved = true
    }

    // MARK: - Recipes (CHAIN-3, docs §7)

    /// Save the committed chain under a name; the server drops geometry
    /// unless asked to keep it.
    func saveChainAsRecipe(name: String, description: String, includeGeometry: Bool) async -> Bool {
        await flushPendingCommit()
        guard let path = filePath else { return false }
        return await RecipesModel.shared.save(name: name, description: description, chainJSON: nil,
                                             fromFilePath: path, includeGeometry: includeGeometry) != nil
    }

    /// Apply a recipe onto the photo (replace, append, or insert at
    /// `index`), then reload the chain the server committed.
    func applyRecipe(_ recipeID: String, mode: String, index: Int = 0) {
        if isBatch && index == 0 {
            Task { await applyRecipeToBatch(recipeID, mode: mode) }
        } else {
            Task { await applyRecipeNow(recipeID, mode: mode, index: index) }
        }
    }

    /// CHAIN-7d: the recipe onto every photo of the strip selection, one
    /// commit (one history step) per photo; the open photo reloads, every
    /// other re-keys its tiles through the usual notification.
    private func applyRecipeToBatch(_ recipeID: String, mode: String) async {
        await flushPendingCommit()
        if isCropEditing { exitCropEditing() }
        let targets = batchTargets
        var failed: [String] = []
        for path in targets {
            guard let response = await RecipesModel.shared.apply(recipeID, to: path, mode: mode, index: 0) else {
                failed.append(URL(fileURLWithPath: path).lastPathComponent)
                continue
            }
            if path == filePath { await reloadDocument() }
            NotificationCenter.default.post(name: .adjustmentsChanged, object: nil, userInfo: [
                "filePath": path,
                "renderRevision": Int(response.renderRevision),
                "displayWidth": Int(response.displayWidth),
                "displayHeight": Int(response.displayHeight),
            ])
        }
        let name = RecipesModel.shared.recipes.first { $0.id == recipeID }?.name ?? "recipe"
        let done = targets.count - failed.count
        if failed.isEmpty {
            MessageCenter.shared.post("Applied \(name) to \(done) photos")
        } else {
            MessageCenter.shared.post("Applied \(name) to \(done) of \(targets.count) photos; failed: \(failed.prefix(3).joined(separator: ", "))")
        }
    }

    /// The recipe the last click added, as it arrived: clicking the same
    /// recipe again only selects it, and clicking another swaps it, the
    /// way the catalogue's tools behave.
    private var untouchedRecipe: (recipeID: String, groupID: String, nodes: [ChainNode])?

    private func applyRecipeNow(_ recipeID: String, mode requestedMode: String, index requestedIndex: Int) async {
        await flushPendingCommit()
        guard let path = filePath else { return }
        if isCropEditing { exitCropEditing() }
        var mode = requestedMode, index = requestedIndex
        if mode == "append", let last = untouchedRecipe, let group = document.group(last.groupID),
           Array(currentDocument().nodes[group.range]) == last.nodes {
            if last.recipeID == recipeID {
                selectedNodeID = group.id
                return
            }
            // Another recipe takes the untouched one's place.
            mode = "insert"
            index = group.range.lowerBound
            removeNode(group.id)
            await flushPendingCommit()
            guard filePath == path else { return }
        }
        untouchedRecipe = nil
        let known = Set(document.groups.map(\.id))
        guard let response = await RecipesModel.shared.apply(recipeID, to: path, mode: mode, index: index) else { return }
        guard filePath == path else { return }
        await reloadDocument()
        // The recipe arrives as one row: select it.
        if let added = document.groups.first(where: { !known.contains($0.id) }) {
            selectedNodeID = added.id
            untouchedRecipe = (recipeID, added.id, Array(currentDocument().nodes[added.range]))
        }
        NotificationCenter.default.post(name: .adjustmentsChanged, object: nil, userInfo: [
            "filePath": path,
            "renderRevision": Int(response.renderRevision),
            "displayWidth": Int(response.displayWidth),
            "displayHeight": Int(response.displayHeight),
        ])
    }

    // MARK: - AUTO-1: one-click enhance

    @Published private(set) var isAutoRunning = false

    /// Auto's reasons (the note under each of its steps and lanes, and
    /// "What Auto saw") are kept in the document and hidden: Auto reads as
    /// a recipe made for the photograph. To see them while debugging:
    /// `defaults write <app> autoShowsReasons -bool YES`.
    static let showsAutoReasons = UserDefaults.standard.bool(forKey: "autoShowsReasons")

    /// Auto: the server measures the photo as it looks now and adds the
    /// tools that correct it, as one "Auto" row. Pressing it again replaces
    /// that row. With a strip selection, every selected photo gets its own.
    func applyAuto() {
        guard !isFullResPending, !isAutoRunning else { return }
        Task {
            isAutoRunning = true
            defer { isAutoRunning = false }
            await flushPendingCommit()
            if isCropEditing { exitCropEditing() }
            guard let open = filePath else { return }
            let targets = isBatch ? batchTargets : [open]
            var failed: [String] = []
            for path in targets {
                guard let response = await RecipesModel.shared.autoEnhance(path) else {
                    failed.append(URL(fileURLWithPath: path).lastPathComponent)
                    continue
                }
                if path == filePath {
                    // Its look goes up at once on the picture on screen, as
                    // a slider's does, and the full size takes its place
                    // when it is rendered.
                    await reloadDocument(showsLookNow: true)
                    if let row = document.groups.first(where: { $0.id.hasPrefix(ChainGroup.autoPrefix) }) {
                        selectedNodeID = row.id
                    }
                }
                NotificationCenter.default.post(name: .adjustmentsChanged, object: nil, userInfo: [
                    "filePath": path,
                    "renderRevision": Int(response.renderRevision),
                    "displayWidth": Int(response.displayWidth),
                    "displayHeight": Int(response.displayHeight),
                ])
            }
            if targets.count == 1 {
                if failed.isEmpty {
                    // (Its own lens and straighten steps count too: on a
                    // good photograph they can be all it adds.)
                    let steps = (document.groups.first { $0.id.hasPrefix(ChainGroup.autoPrefix) }?.count ?? 0)
                        + document.nodes.filter { $0.isAutoGeometry }.count
                    MessageCenter.shared.post("Auto added \(steps) step\(steps == 1 ? "" : "s")")
                } else {
                    MessageCenter.shared.post(RecipesModel.shared.lastError ?? "Auto could not be applied")
                }
            } else if failed.isEmpty {
                MessageCenter.shared.post("Auto applied to \(targets.count) photos")
            } else {
                MessageCenter.shared.post("Auto applied to \(targets.count - failed.count) of \(targets.count) photos; failed: \(failed.prefix(3).joined(separator: ", "))")
            }
        }
    }

    /// Fetch the committed document again (after a server-side change such
    /// as a recipe apply) without dropping the panel state.
    private func reloadDocument(showsLookNow: Bool = false) async {
        guard let path = filePath, let client = VurioGrpcClient.shared.adjustments else { return }
        do {
            let response = try await client.getAdjustments(Vurio_Dedup_AdjustmentsFileRequest.with { $0.filePath = path })
            guard filePath == path else { return }
            apply(response: response)
            noteEdit(afterGesture: showsLookNow)
        } catch {
            if !isGrpcCancellation(error) { logDebug("GetAdjustments failed for \(path): \(error)") }
        }
    }

    /// The chain to the pasteboard, as our own type and as plain text.
    func copyChain() {
        document = currentDocument()
        ChainClipboard.shared.write(document)
        MessageCenter.shared.post("Chain copied (\(document.nodes.count) node\(document.nodes.count == 1 ? "" : "s"))")
    }

    /// A chain from the pasteboard, validated by the server first, then
    /// committed as a replacement or appended.
    func pasteChain(append: Bool) {
        guard !isFullResPending else { return }
        guard let pasted = ChainClipboard.read() else {
            MessageCenter.shared.post("The clipboard holds no chain")
            return
        }
        Task { await pasteChainNow(pasted, append: append) }
    }

    private func pasteChainNow(_ pasted: ChainDocument, append: Bool) async {
        await flushPendingCommit()
        guard let path = filePath else { return }
        // Fresh ids: a pasted chain must never collide with the photo's own.
        var incoming = pasted
        incoming.nodes = incoming.nodes.map { $0.withFreshIDs() }
        incoming.renewGroupIDs()
        guard let resolved = await resolvedForThisPhoto(incoming, path: path) else { return }
        incoming = resolved
        var merged = append ? currentDocument() : ChainDocument()
        merged.nodes.append(contentsOf: incoming.nodes)
        let (ok, error) = await RecipesModel.shared.validate(chainJSON: merged.serialize(), filePath: path)
        guard filePath == path else { return }
        guard ok else {
            lastError = error
            MessageCenter.shared.post("Paste refused: \(error)")
            return
        }
        if isCropEditing { exitCropEditing() }
        document = merged
        rebuildTools()
        selectedNodeID = incoming.nodes.first?.id
        chainChanged(label: append ? "Paste chain (append)" : "Paste chain")
    }

    /// LOOK-5: what a pasted chain follows is worked out again for this
    /// photo; the copied numbers belong to the scene they came from.
    /// SPEC-1: so do its conditions' answers. Nil
    /// (with the reason posted) when refused or the photo changed meanwhile.
    private func resolvedForThisPhoto(_ incoming: ChainDocument, path: String) async -> ChainDocument? {
        guard incoming.hasDrivers || incoming.hasConditions else { return incoming }
        let resolved = await RecipesModel.shared.resolveForPhoto(chainJSON: incoming.serialize(), filePath: path)
        guard filePath == path else { return nil }
        guard let chain = resolved.chain, chain.nodes.count == incoming.nodes.count else {
            lastError = resolved.error
            MessageCenter.shared.post("Paste refused: \(resolved.error)")
            return nil
        }
        if let first = resolved.unanswered.first {
            let more = resolved.unanswered.count > 1 ? " (and \(resolved.unanswered.count - 1) more)" : ""
            MessageCenter.shared.post("A condition has no answer for this photo, so its step is as copied: \(first)\(more)")
        }
        return chain
    }

    /// One tool to the pasteboard, as a one-node chain: the tool's paste
    /// takes it, and so does a chain paste (appending adds the tool).
    func copyNode(_ id: String) {
        document = currentDocument()
        guard var node = document.node(id), !node.isSplit else { return }
        node.setGroup(nil)
        var single = ChainDocument()
        single.nodes = [node]
        ChainClipboard.shared.write(single)
        MessageCenter.shared.post("\(descriptor(for: node.tool)?.label ?? node.tool) copied")
    }

    /// Paste onto the tool `id`: a copied tool of the same kind gives it its
    /// settings (values, blend, strength, what it follows) and keeps its
    /// place, mute and recipe; anything else goes in right after it.
    func pasteNode(onto id: String) {
        guard let pasted = ChainClipboard.read() else {
            MessageCenter.shared.post("The clipboard holds no tool")
            return
        }
        Task { await pasteNodeNow(pasted, onto: id) }
    }

    private func pasteNodeNow(_ pasted: ChainDocument, onto id: String) async {
        await flushPendingCommit()
        guard let path = filePath, let target = document.node(id) else { return }
        var incoming = pasted
        incoming.nodes = incoming.nodes.map { $0.withFreshIDs() }
        incoming.renewGroupIDs()
        guard let resolved = await resolvedForThisPhoto(incoming, path: path) else { return }
        incoming = resolved
        var merged = currentDocument()
        guard merged.node(id) != nil else { return }
        let label: String
        let select: String?
        if incoming.nodes.count == 1, incoming.nodes[0].tool == target.tool {
            let source = incoming.nodes[0]
            merged.update(id) { node in
                let group = node.group
                node.version = source.version
                node.params = source.params
                node.blend = source.blend
                node.strength = source.strength
                node.lanes = source.lanes
                node.extras = source.extras
                // SPEC-1: a condition decides on/off; without one the
                // tool keeps its own mute.
                if source.condition != nil { node.enabled = source.enabled }
                node.setGroup(group)
            }
            label = "Paste \(descriptor(for: target.tool)?.label ?? target.tool) settings"
            select = id
        } else {
            switch merged.locate(id) {
            case .trunk(let i):
                // Inside a recipe the pasted steps join it, so it stays one run.
                let group = merged.nodes[i].group
                for (k, var node) in incoming.nodes.enumerated() {
                    if group != nil { node.setGroup(group) }
                    merged.insert(node, at: i + 1 + k)
                }
            case .laneStep(let splitID, let li, let si):
                guard let laneID = merged.node(splitID)?.lanes?[li].id else { return }
                for (k, node) in incoming.nodes.enumerated() {
                    merged.insert(node, inLane: laneID, at: si + 1 + k)
                }
            default: return
            }
            let names = incoming.nodes.map { descriptor(for: $0.tool)?.label ?? $0.tool }
            label = "Paste " + (names.count == 1 ? names[0] : "\(names.count) tools")
            select = incoming.nodes.first?.id
        }
        let (ok, error) = await RecipesModel.shared.validate(chainJSON: merged.serialize(), filePath: path)
        guard filePath == path else { return }
        guard ok else {
            lastError = error
            MessageCenter.shared.post("Paste refused: \(error)")
            return
        }
        if isCropEditing { exitCropEditing() }
        document = merged
        rebuildTools()
        selectedNodeID = select
        chainChanged(label: label)
    }

    // MARK: - Preview

    /// The lane rows' pictures follow the chain once a drag has ended.
    private func refreshLaneThumbnails() {
        guard !isInteracting, !isCropEditing else { return }
        let lanes = document.allLanes.map(\.id)
        laneThumbnails.update(filePath: filePath, documentJSON: lanes.isEmpty ? "" : document.serialize(), laneIDs: lanes)
    }

    /// Ask the server for the frame the viewer should show now (docs §5.4).
    func requestPreview() {
        refreshLaneThumbnails()
        guard let path = filePath, usesServerFrame else {
            preview.clear()
            return
        }
        var req = PreviewFrameRequest(filePath: path, documentJSON: document.serialize(),
                                      maxSide: isInteracting ? preview.dragMaxSide : PreviewRenderer.restMaxSide)
        if isCropEditing, let id = editingCropID { req.truncateAtNodeID = id }
        req.before = showBefore
        req.soloLaneID = soloLaneID ?? ""
        req.overlayLaneID = shownOverlayLaneID ?? ""
        preview.request(req)
    }

    /// The server gave the open photo's chain another revision without a
    /// commit from here (a LUT its step names was added or removed, so the
    /// same chain renders differently): the full size to show at rest is
    /// that revision's. A revision this view model already has, or one
    /// that arrives while its own commit is on the way, changes nothing.
    func serverRevisionChanged(filePath path: String, revision: Int) {
        guard path == filePath, !isCommitting, revision != renderRevision else { return }
        renderRevision = revision
    }

    /// Something a step reads that is not in the document changed (a LUT
    /// added to or removed from the library): the same document renders
    /// differently, so the frame is asked for again.
    func renderInputsChanged() {
        preview.forgetLastRequest()
        requestPreview()
    }

    func setShowBefore(_ on: Bool) {
        guard showBefore != on else { return }
        showBefore = on
        requestPreview()
    }

    private func endInteraction() {
        guard isInteracting else { return }
        isInteracting = false
        requestPreview()
    }

    // MARK: - History

    // MARK: - Snapshots (CHAIN-7e)

    /// Save, restore, rename or delete a named snapshot. Restoring commits
    /// the snapshot's chain as a new history step; the rest only persist.
    func snapshot(_ action: String, name: String = "", id: String = "") {
        Task { await snapshotNow(action, name: name, id: id) }
    }

    private func snapshotNow(_ action: String, name: String, id: String) async {
        await flushPendingCommit()
        guard let path = filePath, let client = VurioGrpcClient.shared.adjustments else { return }
        if action == "restore", isCropEditing { exitCropEditing() }
        do {
            let response = try await client.snapshotHistory(Vurio_Dedup_SnapshotRequest.with {
                $0.filePath = path
                $0.action = action
                $0.name = name
                $0.snapshotID = id
            })
            guard filePath == path else { return }
            apply(response: response)
            if action == "restore" { noteEdit() }
            lastError = nil
            if action == "restore" {
                NotificationCenter.default.post(name: .adjustmentsChanged, object: nil, userInfo: [
                    "filePath": path,
                    "renderRevision": Int(response.renderRevision),
                    "displayWidth": Int(response.displayWidth),
                    "displayHeight": Int(response.displayHeight),
                ])
            }
        } catch {
            if isGrpcCancellation(error) { return }
            lastError = "Snapshot: \((error as? GRPCStatus)?.message ?? error.localizedDescription)"
            MessageCenter.shared.post(lastError ?? "The snapshot could not be saved")
        }
    }

    /// With two or more strip tiles selected, each selected photo steps
    /// through its own history.
    func undo() { Task { await (isBatch ? stepHistoryOfBatch(delta: -1) : stepHistory(delta: -1)) } }
    func redo() { Task { await (isBatch ? stepHistoryOfBatch(delta: 1) : stepHistory(delta: 1)) } }
    func jumpHistory(to index: Int) { Task { await stepHistory(index: index) } }

    /// One step back or forward on every selected photo, each in its own
    /// history. A photo with no such step (nothing to undo, nothing to
    /// redo) is left as it is; that is not a failure.
    private func stepHistoryOfBatch(delta: Int) async {
        await flushPendingCommit()
        guard let client = VurioGrpcClient.shared.adjustments else { return }
        if isCropEditing { exitCropEditing() }
        let targets = batchTargets
        var moved = 0
        var failed: [String] = []
        for path in targets {
            do {
                let response = try await client.stepHistory(Vurio_Dedup_StepHistoryRequest.with {
                    $0.filePath = path
                    $0.delta = Int32(delta)
                })
                moved += 1
                if path == filePath {
                    apply(response: response)
                    noteEdit()
                    lastError = nil
                }
                NotificationCenter.default.post(name: .adjustmentsChanged, object: nil, userInfo: [
                    "filePath": path,
                    "renderRevision": Int(response.renderRevision),
                    "displayWidth": Int(response.displayWidth),
                    "displayHeight": Int(response.displayHeight),
                ])
            } catch {
                if isGrpcCancellation(error) { return }
                if grpcStatusCode(of: error) == .outOfRange { continue }
                failed.append(URL(fileURLWithPath: path).lastPathComponent)
            }
        }
        let what = delta < 0 ? "Undo" : "Redo"
        if !failed.isEmpty {
            MessageCenter.shared.post("\(what) on \(moved) of \(targets.count) photos; failed: \(failed.prefix(3).joined(separator: ", "))")
        } else if moved == 0 {
            MessageCenter.shared.post("Nothing to \(what.lowercased()) on the \(targets.count) selected photos")
        } else {
            MessageCenter.shared.post("\(what) on \(moved) of \(targets.count) photos")
        }
    }

    private func stepHistory(delta: Int = 0, index: Int? = nil) async {
        await flushPendingCommit()
        guard let path = filePath, let client = VurioGrpcClient.shared.adjustments else { return }
        if isCropEditing { exitCropEditing() }
        do {
            let request = Vurio_Dedup_StepHistoryRequest.with {
                $0.filePath = path
                $0.delta = Int32(delta)
                if let index {
                    $0.useIndex = true
                    $0.index = Int32(index)
                }
            }
            let response = try await client.stepHistory(request)
            guard filePath == path else { return }
            apply(response: response)
            noteEdit()
            lastError = nil
            NotificationCenter.default.post(name: .adjustmentsChanged, object: nil, userInfo: [
                "filePath": path,
                "renderRevision": Int(response.renderRevision),
                "displayWidth": Int(response.displayWidth),
                "displayHeight": Int(response.displayHeight),
            ])
        } catch {
            if isGrpcCancellation(error) { return }
            if grpcStatusCode(of: error) == .outOfRange { return }
            lastError = "Could not step the history: \((error as? GRPCStatus)?.message ?? error.localizedDescription)"
        }
    }

    // MARK: - Commit

    /// Coalesces a burst of completed adjustments (a click right after a
    /// slider release) into one round trip.
    func scheduleCommit(label: String, after delay: Duration = .milliseconds(150),
                        then completion: (() -> Void)? = nil) {
        commitTask?.cancel()
        let path = filePath
        pendingLabel = label
        commitTask = Task { [weak self] in
            try? await Task.sleep(for: delay)
            guard !Task.isCancelled, let self, self.filePath == path else { return }
            // Done waiting: a flush arriving from here on must not treat the
            // finished commit as still pending and send it twice.
            self.commitTask = nil
            completion?()
            await self.commitNow()
        }
    }

    private var pendingLabel = ""

    func flushPendingCommit() async {
        guard let task = commitTask else { return }
        commitTask = nil
        task.cancel()
        endInteraction()
        await commitNow()
    }

    func commitNow() async {
        guard let path = filePath, let client = VurioGrpcClient.shared.adjustments, isAvailable else { return }
        document = currentDocument()
        let json = committable(document).serialize()
        let label = pendingLabel
        isCommitting = true
        defer { isCommitting = false }
        do {
            let request = Vurio_Dedup_SetAdjustmentsRequest.with {
                $0.filePath = path
                $0.documentJson = json
                $0.stepLabel = label
            }
            let response = try await client.setAdjustments(request)
            guard filePath == path else { return }
            if response.success { driverBaseline = document }
            renderRevision = Int(response.renderRevision)
            isSpooled = response.sidecarSpooled
            sidecarPath = response.sidecarPath
            historyIndex = Int(response.historyIndex)
            historySteps = response.historySteps.map { HistoryStep(label: $0.label, at: $0.at) }
        snapshots = response.snapshots.map(HistorySnapshot.init)
            lastError = response.success ? nil : response.errorMessage
            NotificationCenter.default.post(name: .adjustmentsChanged, object: nil, userInfo: [
                "filePath": path,
                "renderRevision": Int(response.renderRevision),
                "displayWidth": Int(response.displayWidth),
                "displayHeight": Int(response.displayHeight),
            ])
        } catch {
            if isGrpcCancellation(error) { return }
            let code = grpcStatusCode(of: error)
            if code == .failedPrecondition {
                isAvailable = false
                lastError = "Adjustments are disabled on the server"
            } else if code == .invalidArgument {
                lastError = (error as? GRPCStatus)?.message ?? "The edit was refused"
            } else {
                lastError = "Could not save the edit: \(error.localizedDescription)"
            }
            MessageCenter.shared.post(lastError ?? "Adjustment failed")
        }
    }
}

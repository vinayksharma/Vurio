import SwiftUI
import UniformTypeIdentifiers

/// ADJ-2 / CHAIN-1 (docs/todo_tool_chain.md §9.1): the viewer's right-hand
/// panel. Collapses to a 28 pt rail of node icons and expands to three
/// regions: the chain (ordered nodes), the inspector for the selected node,
/// and the catalogue of tools. Every control edits the view model, which
/// asks the server for a frame and commits.
struct AdjustmentsPanel: View {
    @ObservedObject var model: AdjustmentsViewModel
    let hasImage: Bool

    @State private var customAspectText = ""
    @State private var historyShown = false
    // CHAIN-7e: snapshot naming inside the History popover.
    @State private var snapshotNameDraft = ""
    @State private var namingSnapshot = false
    @State private var renamingSnapshotID: String?
    @FocusState private var snapshotFieldFocused: Bool
    @State private var deletingSnapshot: ChainSnapshotRef?
    @ObservedObject private var recipes = RecipesModel.shared
    /// The paste buttons follow what the clipboard holds.
    @ObservedObject private var clipboard = ChainClipboard.shared
    @State private var saveRecipeShown = false
    @State private var testStripShown = false
    @State private var recipeName = ""
    @State private var recipeDescription = ""
    @State private var recipeIncludeGeometry = false

    var body: some View {
        Group {
            if model.isCollapsed {
                rail
            } else {
                expanded
            }
        }
        // Leading: content that is ever wider than the panel runs off the
        // window's edge, not back over the photo.
        .frame(width: model.isCollapsed ? AdjustmentsViewModel.railWidth : model.panelWidth, alignment: .leading)
        .frame(maxHeight: .infinity)
        .background(Theme.surface.opacity(0.5))
        .overlay(alignment: .leading) {
            Rectangle().fill(Theme.border).frame(width: 1)
        }
        // CHAIN-1 (docs §9.1): drag the left edge to resize, 440–640 pt.
        .overlay(alignment: .leading) {
            if !model.isCollapsed {
                PanelResizeGrip(width: { model.panelWidth }) { startWidth, travel in
                    model.panelWidth = min(max(startWidth - travel, AdjustmentsViewModel.minWidth), AdjustmentsViewModel.maxWidth)
                }
                .frame(width: PanelResizeGrip.thickness)
                .help("Drag to resize the panel")
            }
        }
        .animation(.spring(response: 0.4, dampingFraction: 0.8), value: model.isCollapsed)
    }

    // MARK: - Rail

    private var rail: some View {
        VStack(spacing: 6) {
            PanelFoldButton(symbol: "chevron.left", help: "Show adjustments (⌘⌥A)") { model.isCollapsed = false }
            // The whole chain on or off, as in the header: the before and
            // after of the edit without unfolding the panel.
            Button(action: { model.toggleChainEnabled() }) {
                MuteGlyph(muted: model.chainIsMuted, waiting: model.isFullResPending && !model.document.nodes.isEmpty)
            }
            .buttonStyle(.vurioIcon(tint: model.chainIsMuted ? Theme.warning : Theme.textPrimary))
            .disabled(!hasImage || model.document.nodes.isEmpty || model.isFullResPending)
            .help(model.muteHelp(model.chainIsMuted ? "Unmute the whole chain" : "Mute the whole chain (show the original)"))
            if !model.document.nodes.isEmpty {
                Rectangle().fill(Theme.border).frame(width: 16, height: 1)
            }
            ForEach(model.document.nodes) { node in
                railIcon(model.descriptor(for: node.tool)?.icon ?? "questionmark",
                         help: model.descriptor(for: node.tool)?.label ?? node.tool,
                         active: node.enabled && !(model.tool(for: node.id)?.isIdentity ?? true)) {
                    model.isCollapsed = false
                    model.selectedNodeID = node.id
                }
            }
            if model.isSpooled { spooledGlyph }
            Spacer()
        }
        .padding(.top, 6)
    }

    private func railIcon(_ symbol: String, help: String, active: Bool, action: @escaping () -> Void) -> some View {
        Button(action: action) {
            Image(systemName: symbol)
        }
        .buttonStyle(.vurioIcon(tint: active ? Theme.textAccent : Theme.textPrimary))
        .help(help)
    }

    // MARK: - Expanded

    /// The paste button's help on the tool `node`, from the clipboard.
    private func pasteNodeHelp(_ node: ChainNode) -> String {
        guard let tools = clipboard.tools, let first = tools.first else { return "Nothing to paste: copy a tool or a chain first" }
        func name(_ tool: String) -> String { model.descriptor(for: tool)?.label ?? tool }
        if tools.count == 1, first == node.tool { return "Paste the copied \(name(first)) settings onto this one" }
        return tools.count == 1 ? "Insert the copied \(name(first)) after this tool"
                                : "Insert the copied \(tools.count) tools after this one"
    }

    private var pasteChainHelp: String {
        guard let tools = clipboard.tools else { return "Nothing to paste: copy a chain or a tool first" }
        let what = tools.count == 1 ? (model.descriptor(for: tools[0])?.label ?? tools[0]) : "\(tools.count) tools"
        return "Paste the copied chain (\(what)), replacing this one (⇧⌘V); hold for appending (⌥⇧⌘V)"
    }

    private var expanded: some View {
        VStack(alignment: .leading, spacing: 0) {
            header
            Divider().background(Theme.border)
            if !model.isAvailable {
                Text("Adjustments are disabled on the server (media.adjustments.enabled).")
                    .font(.caption)
                    .foregroundColor(Theme.textSecondary)
                    .padding(12)
                Spacer()
            } else if model.descriptors.isEmpty {
                HStack {
                    ProgressView().controlSize(.small)
                    Text("Loading tools…").font(.caption).foregroundColor(Theme.textSecondary)
                }
                .padding(12)
                Spacer()
            } else {
                // The chain takes the height of its rows and the inspector
                // everything below it, so a tool with many controls (Color
                // Mixer, a lane) is not squeezed under an empty list. With
                // nothing selected the chain keeps the room.
                // FULLRES-1: the chain runs on the photo's full-resolution
                // image (a RAW developed from its sensor data). Until that
                // is loaded, once per photo, nothing here can be used.
                if model.isFullResPending {
                    HStack(spacing: 6) {
                        ProgressView().controlSize(.small)
                        Text(AdjustmentsViewModel.fullResPendingNotice)
                            .font(.caption)
                            .foregroundColor(Theme.textSecondary)
                            .fixedSize(horizontal: false, vertical: true)
                    }
                    .padding(.horizontal, 12)
                    .padding(.vertical, 8)
                    Divider().background(Theme.border)
                }
                Group {
                    // One scrolling list: the controls of the row that was
                    // clicked open right under it and push the rows below
                    // down; clicking the row again closes them.
                    ChainListView(model: model, hasImage: hasImage) { inspector }
                        .frame(maxHeight: .infinity)
                    if let error = model.lastError ?? model.preview.lastError {
                        Text(error)
                            .font(.caption)
                            .foregroundColor(Theme.warning)
                            .padding(.horizontal, 12)
                            .padding(.vertical, 6)
                            .frame(maxWidth: .infinity, alignment: .leading)
                    } else if !model.document.isEmpty, model.selectedNodeID == nil {
                        Text("Click a tool or a recipe to show its controls; click it again to hide them.")
                            .font(.caption)
                            .foregroundColor(Theme.textSecondary)
                            .fixedSize(horizontal: false, vertical: true)
                            .padding(.horizontal, 12)
                            .padding(.vertical, 6)
                    }
                    Divider().background(Theme.border)
                    CatalogueView(model: model, hasImage: hasImage)
                }
                .disabled(model.isFullResPending)
                .opacity(model.isFullResPending ? 0.55 : 1)
            }
        }
        // Polls only while the panel is unfolded; ends when it folds.
        .task { await clipboard.watch() }
    }

    private var header: some View {
        HStack(spacing: 6) {
            // Fold and unfold are the one control drawn in the panel
            // colour (Theme.panelToggle), on both viewer panels, and sit
            // on the edge the panel folds away from.
            PanelFoldButton(symbol: "chevron.right", help: "Hide adjustments (⌘⌥A)") { model.isCollapsed = true }
            Image(systemName: "slider.horizontal.3")
                .foregroundColor(Theme.textPrimary)
            Text("Chain")
                .font(.system(size: 11, weight: .semibold))
                .textCase(.uppercase)
                .foregroundColor(Theme.textPrimary)
                .lineLimit(1)
                .fixedSize()
            if model.isCommitting || model.preview.isRendering {
                ProgressView().controlSize(.mini)
            }
            if model.isSpooled { spooledGlyph }
            Spacer()
            // AUTO-1: one-click enhance.
            Button(action: { model.applyAuto() }) {
                if model.isAutoRunning {
                    ProgressView().controlSize(.mini)
                } else {
                    Image(systemName: "wand.and.stars")
                }
            }
            .buttonStyle(.vurioIcon(tint: Theme.textAccent))
            .disabled(!hasImage || model.isFullResPending || model.isAutoRunning)
            .help(model.muteHelp("Auto: measure this photo and add the tools that correct its noise, colour cast, tones, colour and sharpness. Press again to redo it."))
            .accessibilityLabel("Auto")
            Button(action: { model.toggleChainEnabled() }) {
                MuteGlyph(muted: model.chainIsMuted, waiting: model.isFullResPending && !model.document.nodes.isEmpty)
            }
            .buttonStyle(.vurioIcon(tint: model.chainIsMuted ? Theme.warning : Theme.textPrimary))
            .disabled(!hasImage || model.document.nodes.isEmpty || model.isFullResPending)
            .help(model.muteHelp(model.chainIsMuted ? "Unmute the whole chain" : "Mute the whole chain (show the original)"))
            Button(action: { model.removeAllNodes() }) { Image(systemName: "trash") }
                .buttonStyle(.vurioIcon)
                .disabled(!hasImage || model.document.nodes.isEmpty)
                .help("Remove every step (undo brings them back)")
            Button(action: { model.copyChain() }) { Image(systemName: "doc.on.doc") }
                .buttonStyle(.vurioIcon)
                .keyboardShortcut("c", modifiers: [.command, .shift])
                .disabled(!hasImage || !model.hasEdits)
                .help("Copy the whole chain (⇧⌘C)")
            pasteChainMenu
            recipesMenu
            Button(action: { model.undo() }) { Image(systemName: "arrow.uturn.backward") }
                .buttonStyle(.vurioIcon)
                .disabled(!hasImage || !model.canUndo)
                .help("Undo (⌘Z)")
            Button(action: { model.redo() }) { Image(systemName: "arrow.uturn.forward") }
                .buttonStyle(.vurioIcon)
                .disabled(!hasImage || !model.canRedo)
                .help("Redo (⇧⌘Z)")
            Button(action: { historyShown.toggle() }) { Image(systemName: "clock.arrow.circlepath") }
                .buttonStyle(.vurioIcon(tint: historyShown ? Theme.textAccent : Theme.textPrimary))
                .disabled(!hasImage || (model.historySteps.isEmpty && model.snapshots.isEmpty))
                .help("History and snapshots")
                .popover(isPresented: $historyShown, arrowEdge: .bottom) { historyList }
        }
        .padding(.horizontal, 10)
        .padding(.vertical, 6)
    }

    /// Paste a copied chain: a click replaces this photo's chain; the menu
    /// (hold or right-click) offers appending as well.
    private var pasteChainMenu: some View {
        Menu {
            Button("Paste chain, replacing") { model.pasteChain(append: false) }
                .keyboardShortcut("v", modifiers: [.command, .shift])
            Button("Paste chain, appending") { model.pasteChain(append: true) }
                .keyboardShortcut("v", modifiers: [.command, .shift, .option])
        } label: {
            Image(systemName: "doc.on.clipboard")
        } primaryAction: {
            model.pasteChain(append: false)
        }
        .menuStyle(.borderlessButton)
        .menuIndicator(.hidden)
        .frame(width: 22)
        .disabled(!hasImage || clipboard.tools == nil)
        .help(pasteChainHelp)
    }

    /// CHAIN-3 (docs §9.2): save and apply recipes.
    private var recipesMenu: some View {
        Menu {
            Button("Save chain as recipe…") {
                recipeName = ""
                recipeDescription = ""
                recipeIncludeGeometry = false
                saveRecipeShown = true
            }
            .disabled(!hasImage || !model.hasEdits)
            // CHAIN-7d: with two or more strip tiles selected the recipe
            // goes onto every one of them.
            let batch = model.isBatch ? " (\(model.batchPaths.count) photos)" : ""
            Menu("Replace with recipe" + batch) {
                if recipes.recipes.isEmpty { Text("No recipes yet") }
                ForEach(recipes.recipes) { recipe in
                    Button(recipe.name) { model.applyRecipe(recipe.id, mode: "replace") }
                }
            }
            .disabled(!hasImage)
            Menu("Add recipe to chain" + batch) {
                if recipes.recipes.isEmpty { Text("No recipes yet") }
                ForEach(recipes.recipes) { recipe in
                    Button(recipe.name) { model.applyRecipe(recipe.id, mode: "append") }
                }
            }
            .disabled(!hasImage)
            Divider()
            // LOOK-6: the chain on photos across the range it follows.
            Button("Test strip…") { testStripShown = true }
                .disabled(!hasImage || !model.document.hasDrivers)
            Divider()
            // EXPORT-1: the same one-click export as the viewer's button and ⇧⌘E.
            Button("Export" + (model.isBatch ? " (\(model.batchPaths.count) photos)" : "")) { model.exportRequested = true }
                .disabled(!hasImage)
        } label: {
            Image(systemName: "book.closed")
        }
        .menuStyle(.borderlessButton)
        .menuIndicator(.hidden)
        .frame(width: 22)
        .help("Recipes")
        .task { await recipes.ensureLoaded() }
        .sheet(isPresented: $saveRecipeShown) { saveRecipeSheet }
        .popover(isPresented: $testStripShown, arrowEdge: .bottom) {
            TestStripView(model: model, strip: model.testStrip)
        }
    }

    private var saveRecipeSheet: some View {
        VStack(alignment: .leading, spacing: 12) {
            Text("Save chain as recipe")
                .font(.system(size: 13, weight: .semibold))
            TextField("Name", text: $recipeName)
                .textFieldStyle(.roundedBorder)
            TextField("Description (optional)", text: $recipeDescription)
                .textFieldStyle(.roundedBorder)
            Toggle("Include crop and rotation", isOn: $recipeIncludeGeometry)
                .toggleStyle(.switch)
                .controlSize(.small)
            Text(recipeIncludeGeometry
                 ? "The crop and rotation of this photo will be applied to every photo the recipe is used on."
                 : "Crop and rotation are left out, so the recipe fits any photo.")
                .font(.caption)
                .foregroundColor(Theme.textSecondary)
            HStack {
                Spacer()
                Button("Cancel") { saveRecipeShown = false }
                    .keyboardShortcut(.cancelAction)
                Button("Save") {
                    let name = recipeName.trimmingCharacters(in: .whitespaces)
                    let description = recipeDescription
                    let geometry = recipeIncludeGeometry
                    Task {
                        if await model.saveChainAsRecipe(name: name, description: description, includeGeometry: geometry) {
                            MessageCenter.shared.post("Recipe \"\(name)\" saved")
                            saveRecipeShown = false
                        }
                    }
                }
                .keyboardShortcut(.defaultAction)
                .disabled(recipeName.trimmingCharacters(in: .whitespaces).isEmpty)
            }
        }
        .padding(16)
        .frame(width: 360)
    }

    /// CHAIN-1 (docs §9.2): the photo's persisted steps; click one to jump.
    private var historyList: some View {
        VStack(alignment: .leading, spacing: 2) {
            Text("History")
                .font(.system(size: 11, weight: .semibold))
                .textCase(.uppercase)
                .foregroundColor(Theme.textSecondary)
                .padding(.bottom, 4)
            ScrollView {
                VStack(alignment: .leading, spacing: 0) {
                    ForEach(Array(model.historySteps.enumerated().reversed()), id: \.offset) { index, step in
                        Button(action: { model.jumpHistory(to: index); historyShown = false }) {
                            HStack {
                                Image(systemName: index == model.historyIndex ? "checkmark.circle.fill" : "circle")
                                    .font(.system(size: 9))
                                    .foregroundColor(index == model.historyIndex ? Theme.textAccent : Theme.textSecondary)
                                Text(step.label)
                                    .font(.system(size: 11))
                                    .foregroundColor(index > model.historyIndex ? Theme.textSecondary : Theme.textPrimary)
                                Spacer()
                                Text(Self.shortTime(step.at))
                                    .font(.custom("Menlo", size: 9))
                                    .foregroundColor(Theme.textSecondary)
                            }
                            .padding(.vertical, 3)
                            .contentShape(Rectangle())
                        }
                        .buttonStyle(.plain)
                    }
                }
            }
            .frame(maxHeight: 220)
            snapshotsSection
        }
        .padding(10)
        .frame(width: 260)
        .background(Theme.surfaceElevated)
    }

    /// CHAIN-7e: named snapshots of the chain. Click one to restore it (a
    /// new history step); rename or delete from the context menu.
    private var snapshotsSection: some View {
        VStack(alignment: .leading, spacing: 2) {
            Divider().padding(.vertical, 4)
            HStack {
                Text("Snapshots")
                    .font(.system(size: 11, weight: .semibold))
                    .textCase(.uppercase)
                    .foregroundColor(Theme.textSecondary)
                Spacer()
                Button(action: {
                    snapshotNameDraft = "Snapshot \(model.snapshots.count + 1)"
                    renamingSnapshotID = nil
                    namingSnapshot = true
                }) {
                    Label("Save new", systemImage: "camera.badge.clock")
                        .font(.system(size: 10))
                }
                .buttonStyle(.plain)
                .foregroundColor(model.hasEdits ? Theme.textAccent : Theme.textSecondary)
                .disabled(!model.hasEdits)
                .help("Keep the current chain under a name")
            }
            if namingSnapshot {
                HStack(spacing: 6) {
                    TextField("Name", text: $snapshotNameDraft, onCommit: commitSnapshotName)
                        .textFieldStyle(.roundedBorder)
                        .font(.system(size: 11))
                        .focused($snapshotFieldFocused)
                        .onAppear { snapshotFieldFocused = true }
                        .onExitCommand { namingSnapshot = false }
                    snapshotButton("checkmark", tint: Theme.success,
                                   help: renamingSnapshotID == nil ? "Save this snapshot" : "Keep the new name",
                                   action: commitSnapshotName)
                        .disabled(snapshotNameDraft.trimmingCharacters(in: .whitespaces).isEmpty)
                    // Nothing to delete until it is saved. Esc leaves the box.
                    snapshotButton("xmark", tint: Theme.error, help: "", action: {})
                        .disabled(true)
                }
                .padding(.vertical, 2)
            }
            ForEach(model.snapshots.reversed()) { snap in
                HStack(spacing: 6) {
                    Image(systemName: "camera.on.rectangle")
                        .font(.system(size: 9))
                        .foregroundColor(Theme.textSecondary)
                    Text(snap.name)
                        .font(.system(size: 11))
                        .foregroundColor(Theme.textPrimary)
                        .lineLimit(1)
                    Spacer()
                    Text("\(snap.nodeCount) · \(Self.shortTime(snap.at))")
                        .font(.custom("Menlo", size: 9))
                        .foregroundColor(Theme.textSecondary)
                    snapshotButton("checkmark", tint: Theme.success,
                                   help: "Apply this snapshot (a new history step)") {
                        model.snapshot("restore", id: snap.id)
                        historyShown = false
                    }
                    snapshotButton("xmark", tint: Theme.error, help: "Delete this snapshot") {
                        deletingSnapshot = ChainSnapshotRef(id: snap.id, name: snap.name)
                    }
                }
                .padding(.vertical, 3)
                .contextMenu {
                    Button("Rename…") {
                        snapshotNameDraft = snap.name
                        renamingSnapshotID = snap.id
                        namingSnapshot = true
                    }
                }
            }
        }
        .alert("Delete the snapshot \u{201C}\(deletingSnapshot?.name ?? "")\u{201D}?",
               isPresented: Binding(get: { deletingSnapshot != nil }, set: { if !$0 { deletingSnapshot = nil } })) {
            Button("Delete", role: .destructive) {
                if let snap = deletingSnapshot { model.snapshot("delete", id: snap.id) }
                deletingSnapshot = nil
            }
            Button("Cancel", role: .cancel) { deletingSnapshot = nil }
        } message: {
            Text("The photo's current look and its history are not changed.")
        }
    }

    private func commitSnapshotName() {
        let name = snapshotNameDraft.trimmingCharacters(in: .whitespaces)
        guard !name.isEmpty else { return }
        if let id = renamingSnapshotID {
            model.snapshot("rename", name: name, id: id)
        } else {
            model.snapshot("save", name: name)
        }
        namingSnapshot = false
    }

    private func snapshotButton(_ symbol: String, tint: Color, help: String, action: @escaping () -> Void) -> some View {
        SnapshotGlyphButton(symbol: symbol, tint: tint, help: help, action: action)
    }

    private static func shortTime(_ iso: String) -> String {
        // "2026-10-11T18:21:07Z" -> "18:21"
        guard let t = iso.firstIndex(of: "T"), iso.distance(from: t, to: iso.endIndex) >= 6 else { return "" }
        let start = iso.index(after: t)
        return String(iso[start..<iso.index(start, offsetBy: 5)])
    }

    private var spooledGlyph: some View {
        Image(systemName: "exclamationmark.triangle")
            .foregroundColor(Theme.warning)
            .font(.system(size: 11))
            .help("The edit is saved; its sidecar waits for the edits folder to be reachable (\(model.sidecarPath))")
    }

    // MARK: - Inspector

    @ViewBuilder
    private var inspector: some View {
        VStack(alignment: .leading, spacing: 0) {
            if let group = model.selectedGroup {
                GroupInspector(model: model, group: group, hasImage: hasImage)
            } else if let lane = model.selectedLane {
                LaneInspector(model: model, lane: lane, hasImage: hasImage)
                // "When" sits outside the lane's own controls, which are
                // disabled while it is off: a condition is what switches
                // it off, and must stay editable (SPEC-1e).
                LaneWhenControls(model: model, lane: lane, hasImage: hasImage)
                    .padding(8)
                    .background(RoundedRectangle(cornerRadius: 6).fill(Theme.background.opacity(0.5)))
                    .padding(.horizontal, 12)
                    .padding(.bottom, 10)
            } else if let node = model.selectedNode, node.isSplit {
                SplitInspector(model: model, node: node, hasImage: hasImage)
            } else if let node = model.selectedNode {
                let descriptor = model.descriptor(for: node.tool)
                // The row above names the tool and has mute and remove;
                // here are the actions it has no room for.
                HStack(spacing: 8) {
                    Spacer()
                    Button(action: { model.copyNode(node.id) }) {
                        Image(systemName: "doc.on.doc")
                    }
                    .buttonStyle(.vurioIcon)
                    .disabled(!hasImage)
                    .help("Copy this tool's settings")
                    Button(action: { model.pasteNode(onto: node.id) }) {
                        Image(systemName: "doc.on.clipboard")
                    }
                    .buttonStyle(.vurioIcon)
                    .disabled(!hasImage || clipboard.tools == nil)
                    .help(pasteNodeHelp(node))
                    Button(action: { model.resetNode(node.id) }) {
                        Image(systemName: "arrow.counterclockwise")
                    }
                    .buttonStyle(.vurioIcon)
                    .disabled(model.tool(for: node.id)?.isIdentity ?? true)
                    .help("Reset to defaults")
                }
                .padding(.horizontal, 10)
                .padding(.vertical, 4)
                // CHAIN-2 (docs §9.1): blend and strength are the engine's
                // controls, shared by every layer node; raster nodes keep
                // the strength only.
                if model.nodeHasStrength(node) {
                    BlendStrengthHeader(model: model, node: node, hasImage: hasImage)
                        .padding(.horizontal, 12)
                        .padding(.bottom, 6)
                }
                ConditionEditor(model: model, itemID: node.id, condition: node.condition, enabled: node.enabled,
                                what: "step", hasImage: hasImage)
                    .padding(.horizontal, 12)
                    .padding(.bottom, 6)
                Group {
                    if let rotate = model.rotateTool(for: node.id) {
                        RotateSection(model: model, tool: rotate, hasImage: hasImage)
                    } else if let crop = model.cropTool(for: node.id) {
                        CropSection(model: model, tool: crop, hasImage: hasImage, customAspectText: $customAspectText)
                    } else if let generic = model.tool(for: node.id) as? GenericToolUI {
                        GenericInspector(model: model, tool: generic, nodeID: node.id, hasImage: hasImage)
                    } else {
                        Text("This build has no controls for \"\(node.tool)\"; the node is kept and renders unchanged.")
                            .font(.caption)
                            .foregroundColor(Theme.textSecondary)
                    }
                }
                .padding(.horizontal, 12)
                .padding(.bottom, 10)
                .disabled(!node.enabled)
                .opacity(node.enabled ? 1 : 0.5)
            }
        }
    }
}

/// What a chain row is dragged as: "vurio-node:<id>".
enum ChainDrag {
    static let nodePrefix = "vurio-node:"
}

/// CHAIN-1 (docs §9.1): the chain, top to bottom in processing order.
/// Rows drag to reorder; a catalogue chip dropped between rows inserts
/// there.
private struct ChainListView<Inspector: View>: View {
    @ObservedObject var model: AdjustmentsViewModel
    let hasImage: Bool
    /// The controls of the selected row, shown under it.
    @ViewBuilder let inspector: () -> Inspector

    var body: some View {
        if model.document.isEmpty {
            VStack(spacing: 6) {
                Image(systemName: "arrow.down.to.line.compact")
                    .foregroundColor(Theme.textSecondary)
                Text("No tools in the chain")
                    .font(.caption)
                    .foregroundColor(Theme.textSecondary)
            }
            .frame(maxWidth: .infinity, maxHeight: .infinity)
            .contentShape(Rectangle())
            .onDrop(of: [.plainText], isTargeted: nil) { providers in
                insertDropped(providers, at: 0)
            }
        } else {
            // CHAIN-4 (docs §9.2): the tree flattened — a split's lanes
            // indented under it, a lane's steps under the lane, each lane
            // with its own rail colour.
            // A recipe is one row; its steps show under it when expanded.
            let rows = model.visibleRows
            ScrollViewReader { proxy in
            List(selection: Binding(get: { model.selectedNodeID },
                                    set: { model.listSelected($0) })) {
                ForEach(rows) { row in
                    VStack(alignment: .leading, spacing: 4) {
                        Group {
                            switch row.kind {
                            case .node(let node):
                                ChainRow(model: model, node: node, depth: row.depth, rail: rail(for: row))
                                    .contextMenu { nodeMenu(node) }
                            case .lane(let lane, let splitID, let laneIndex):
                                LaneRow(model: model, lane: lane, splitID: splitID, laneIndex: laneIndex, depth: row.depth)
                                    .contextMenu { laneMenu(lane, splitID: splitID) }
                            case .group(let group):
                                GroupRow(model: model, group: group)
                                    .contextMenu { groupMenu(group) }
                            }
                        }
                        .padding(.leading, row.inGroup ? 12 : 0)
                        // The row's controls, right under it; the rows
                        // below move down to make room.
                        if row.id == model.selectedNodeID {
                            inspector()
                                .frame(maxWidth: .infinity, alignment: .leading)
                                .background(RoundedRectangle(cornerRadius: 6).fill(Theme.surfaceElevated.opacity(0.55)))
                                .overlay(RoundedRectangle(cornerRadius: 6).stroke(Theme.border, lineWidth: 1))
                                .padding(.bottom, 4)
                        }
                    }
                    .id(row.id)
                    .tag(row.id)
                    // No side insets of our own: the list already keeps
                    // about 8 pt between a row and the panel's edges.
                    .listRowInsets(EdgeInsets(top: 2, leading: 0, bottom: 2, trailing: 0))
                    .listRowBackground(Color.clear)
                }
                // Rows drag as "vurio-node:<id>" (the List's own reorder
                // drag goes dead once rows have been added, so the rows
                // provide their own item); the drop lands in onInsert.
                .onInsert(of: [.plainText]) { index, providers in
                    _ = insertDropped(providers, atRow: index)
                }
            }
            .listStyle(.plain)
            .scrollContentBackground(.hidden)
            .environment(\.defaultMinListRowHeight, 28)
            // Controls opened near the bottom are brought into view.
            .onChange(of: model.selectedNodeID) { id in
                guard let id else { return }
                DispatchQueue.main.async { withAnimation(.easeOut(duration: 0.15)) { proxy.scrollTo(id) } }
            }
            }
        }
    }

    @ViewBuilder
    private func nodeMenu(_ node: ChainNode) -> some View {
        Button(node.enabled ? "Mute" : "Unmute") { model.toggleNodeEnabled(node.id) }
            .disabled(model.isFullResPending)
        Button("Duplicate") { model.duplicateNode(node.id) }
        if !node.isSplit { Button("Reset") { model.resetNode(node.id) } }
        if node.isSplit { Button("Add lane") { model.addLane(toSplit: node.id) } }
        if node.isSplit, model.maskSource("sky") != nil { Button("Add sky lane") { model.addLane(toSplit: node.id, source: "sky") } }
        Divider()
        Button("Move up") { model.moveNode(node.id, by: -1) }
        Button("Move down") { model.moveNode(node.id, by: 1) }
        Divider()
        Button("Remove", role: .destructive) { model.removeNode(node.id) }
    }

    @ViewBuilder
    private func groupMenu(_ group: ChainGroup) -> some View {
        Button(group.enabled ? "Mute" : "Unmute") { model.toggleNodeEnabled(group.id) }
            .disabled(model.isFullResPending)
        Button(model.expandedGroups.contains(group.id) ? "Hide steps" : "Show steps") { model.toggleGroupExpanded(group.id) }
        Button("Ungroup") { model.ungroup(group.id) }
        Divider()
        Button("Move up") { model.moveNode(group.id, by: -1) }
        Button("Move down") { model.moveNode(group.id, by: 1) }
        Divider()
        Button("Remove", role: .destructive) { model.removeNode(group.id) }
    }

    @ViewBuilder
    private func laneMenu(_ lane: Lane, splitID: String) -> some View {
        Button("Rename…") { model.beginRenamingLane(lane.id) }
        Button(lane.enabled ? "Mute lane" : "Unmute lane") { model.setLaneEnabled(lane.id, !lane.enabled) }
            .disabled(model.isFullResPending)
        Button(model.soloLaneID == lane.id ? "Unsolo" : "Solo") {
            model.setSolo(model.soloLaneID == lane.id ? nil : lane.id)
        }
        Button(model.overlayLaneID == lane.id ? "Hide mask" : "Show mask") {
            model.setOverlay(model.overlayLaneID == lane.id ? nil : lane.id)
        }
        Divider()
        Button("Move up") { model.moveNode(lane.id, by: -1) }
        Button("Move down") { model.moveNode(lane.id, by: 1) }
        Divider()
        Button("Remove lane", role: .destructive) { model.removeLane(lane.id) }
    }

    /// The lane a trunk-level row belongs to (its colour), nil on the trunk.
    private func rail(for row: ChainRowItem) -> Color? {
        guard case .laneStep(_, let li, _) = model.document.locate(row.id) else { return nil }
        return AdjustmentsViewModel.laneColor(li)
    }


    /// A catalogue chip is dragged as "vurio-tool:<id>"; a recipe as
    /// "vurio-recipe:<id>" (inserted at the drop line, docs §7.1); a chain
    /// row as "vurio-node:<id>" (moved to the drop line, into whichever
    /// container it falls in).
    private func insertDropped(_ providers: [NSItemProvider], at index: Int) -> Bool {
        insertDropped(providers, atRow: nil, trunkIndex: index)
    }

    private func insertDropped(_ providers: [NSItemProvider], atRow row: Int) -> Bool {
        insertDropped(providers, atRow: row, trunkIndex: model.trunkIndex(forVisibleRow: row))
    }

    private func insertDropped(_ providers: [NSItemProvider], atRow row: Int?, trunkIndex index: Int) -> Bool {
        guard let provider = providers.first else { return false }
        provider.loadObject(ofClass: NSString.self) { object, _ in
            guard let text = object as? String else { return }
            if text.hasPrefix(CatalogueView.dragPrefix) {
                let toolID = String(text.dropFirst(CatalogueView.dragPrefix.count))
                Task { @MainActor in model.insertTool(toolID, at: index) }
            } else if text.hasPrefix(RecipesBrowser.dragPrefix) {
                let recipeID = String(text.dropFirst(RecipesBrowser.dragPrefix.count))
                Task { @MainActor in model.applyRecipe(recipeID, mode: "insert", index: index) }
            } else if text.hasPrefix(ChainDrag.nodePrefix) {
                let nodeID = String(text.dropFirst(ChainDrag.nodePrefix.count))
                Task { @MainActor in model.moveVisibleRow(id: nodeID, before: row ?? 0) }
            }
        }
        return true
    }
}

/// The trailing delete button shared by every chain row (nodes and lanes).
private struct RowDeleteButton: View {
    let help: String
    let action: () -> Void

    var body: some View {
        Button(action: action) {
            Image(systemName: "trash")
                .font(.system(size: 9))
                .foregroundColor(Theme.textSecondary)
                .frame(width: 14, height: 14)
                .contentShape(Rectangle())
        }
        .buttonStyle(.plain)
        .help(help)
    }
}

/// The mute toggle at the trailing edge of a chain row: an open eye while
/// the row takes part in the render, a struck-through one while muted.
/// The chain's eye. FULLRES-1: while the photo's full size is on its way the
/// eye cannot be used, and says why: a spinner in its place (a greyed-out eye
/// alone reads as "nothing to mute").
private struct MuteGlyph: View {
    let muted: Bool
    let waiting: Bool

    var body: some View {
        if waiting {
            ProgressView()
                .controlSize(.small)
                .scaleEffect(0.6)
                .frame(width: 16, height: 14)
        } else {
            Image(systemName: muted ? "eye.slash" : "eye")
        }
    }
}

private struct RowMuteButton: View {
    let enabled: Bool
    let what: String
    /// FULLRES-1: no muting while the photo's full size is on its way.
    var locked = false
    let action: () -> Void

    var body: some View {
        Button(action: action) {
            Image(systemName: enabled ? "eye" : "eye.slash")
                .font(.system(size: 9))
                .foregroundColor(enabled ? Theme.textSecondary : Theme.warning)
                .frame(width: 16, height: 14)
                .contentShape(Rectangle())
        }
        .buttonStyle(.plain)
        .disabled(locked)
        .opacity(locked ? 0.35 : 1)
        .help(locked ? AdjustmentsViewModel.fullResPendingHelp : (enabled ? "Mute \(what)" : "Unmute \(what)"))
    }
}

private struct ChainRow: View {
    @ObservedObject var model: AdjustmentsViewModel
    let node: ChainNode
    var depth: Int = 0
    var rail: Color? = nil

    var body: some View {
        let descriptor = model.descriptor(for: node.tool)
        let tool = model.tool(for: node.id)
        let selected = model.selectedNodeID == node.id
        VStack(alignment: .leading, spacing: 2) {
        HStack(spacing: 6) {
            if depth > 0 {
                RoundedRectangle(cornerRadius: 1)
                    .fill(rail ?? Theme.border)
                    .frame(width: 2)
                    .padding(.leading, CGFloat(depth - 1) * 10)
            }
            Image(systemName: "line.3.horizontal")
                .font(.system(size: 9))
                .foregroundColor(Theme.textSecondary.opacity(0.6))
            Image(systemName: descriptor?.icon ?? "questionmark")
                .font(.system(size: 11))
                .foregroundColor(node.enabled ? Theme.textPrimary : Theme.textSecondary)
                .frame(width: 16)
            Text(descriptor?.label ?? node.tool)
                .font(.system(size: 11, weight: .medium))
                .foregroundColor(node.enabled ? Theme.textPrimary : Theme.textSecondary)
                .hoverTip(HoverTip.lead(descriptor?.description ?? "", sentences: 1))
            Spacer(minLength: 4)
            Text(node.isSplit ? splitSummary : (tool?.summary() ?? (descriptor == nil ? "unknown tool" : "")))
                .font(.custom("Menlo", size: 9))
                .foregroundColor(Theme.textSecondary)
                .lineLimit(1)
            if model.nodeHasStrength(node), node.blend != nil || node.strength != nil {
                Text(compositionText)
                    .font(.custom("Menlo", size: 8))
                    .foregroundColor(Theme.textAccent.opacity(0.8))
                    .lineLimit(1)
            }
            if let condition = node.condition { ConditionBadge(condition: condition) }
            if model.editingCropID == node.id {
                Image(systemName: "crop")
                    .font(.system(size: 9))
                    .foregroundColor(Theme.success)
                    .help("Being edited")
            }
            RowMuteButton(enabled: node.enabled, what: node.isSplit ? "the split" : "this tool", locked: model.isFullResPending) {
                model.toggleNodeEnabled(node.id)
            }
            RowDeleteButton(help: node.isSplit ? "Remove the split and its lanes" : "Remove from the chain") {
                model.removeNode(node.id)
            }
        }
        // AUTO-2: why Auto added the step (the reading that called for it).
        // A split's lanes say their own. For debugging only: Auto reads as
        // a recipe, and a recipe's steps carry no commentary.
        if AdjustmentsViewModel.showsAutoReasons, let note = node.note, !(node.lanes ?? []).contains(where: { $0.note != nil }) {
            Text(note)
                .font(.system(size: 9))
                .foregroundColor(Theme.textSecondary)
                .lineLimit(2)
                .fixedSize(horizontal: false, vertical: true)
                .padding(.leading, CGFloat(max(0, depth - 1)) * 10 + (depth > 0 ? 8 : 0) + 37)
        }
        }
        .padding(.horizontal, 6)
        .padding(.vertical, 4)
        .background(RoundedRectangle(cornerRadius: 6).fill(selected ? Theme.surfaceElevated : Theme.surface))
        .overlay(RoundedRectangle(cornerRadius: 6).stroke(selected ? Theme.borderActive : Theme.border, lineWidth: 1))
        .opacity(node.enabled ? 1 : 0.6)
        .contentShape(Rectangle())
        .onTapGesture { model.rowClicked(node.id) }
        .onDrag { NSItemProvider(object: NSString(string: ChainDrag.nodePrefix + node.id)) }
    }

    private var compositionText: String {
        var parts: [String] = []
        if let blend = node.blend, blend != "normal" { parts.append(GenericToolUI.readable(blend)) }
        if let s = node.strength { parts.append(String(format: "%.0f%%", s * 100)) }
        return parts.joined(separator: " · ")
    }

    private var splitSummary: String {
        let n = node.lanes?.count ?? 0
        return n == 1 ? "1 lane" : "\(n) lanes"
    }
}

/// A recipe applied to the photo: one row for all its steps. The chevron
/// shows them underneath; mute, drag and delete act on the whole recipe.
private struct GroupRow: View {
    @ObservedObject var model: AdjustmentsViewModel
    let group: ChainGroup

    var body: some View {
        let selected = model.selectedNodeID == group.id
        let expanded = model.expandedGroups.contains(group.id)
        HStack(spacing: 6) {
            Image(systemName: "line.3.horizontal")
                .font(.system(size: 9))
                .foregroundColor(Theme.textSecondary.opacity(0.6))
            Button(action: { model.toggleGroupExpanded(group.id) }) {
                Image(systemName: expanded ? "chevron.down" : "chevron.right")
                    .font(.system(size: 9, weight: .semibold))
                    .frame(width: 12, height: 16)
                    .contentShape(Rectangle())
            }
            .buttonStyle(.plain)
            .foregroundColor(Theme.textSecondary)
            .help(expanded ? "Hide the recipe's steps" : "Show the recipe's steps")
            Image(systemName: "book.closed")
                .font(.system(size: 11))
                .foregroundColor(group.enabled ? Theme.textAccent : Theme.textSecondary)
                .frame(width: 16)
            Text(group.name)
                .font(.system(size: 11, weight: .medium))
                .foregroundColor(group.enabled ? Theme.textPrimary : Theme.textSecondary)
                .lineLimit(1)
            Spacer(minLength: 4)
            Text(group.count == 1 ? "1 step" : "\(group.count) steps")
                .font(.custom("Menlo", size: 9))
                .foregroundColor(Theme.textSecondary)
                .lineLimit(1)
            RowMuteButton(enabled: group.enabled, what: "the recipe", locked: model.isFullResPending) { model.toggleNodeEnabled(group.id) }
            RowDeleteButton(help: "Remove the recipe and its steps") { model.removeNode(group.id) }
        }
        .padding(.horizontal, 6)
        .padding(.vertical, 4)
        .background(RoundedRectangle(cornerRadius: 6).fill(selected ? Theme.surfaceElevated : Theme.surface))
        .overlay(RoundedRectangle(cornerRadius: 6).stroke(selected ? Theme.borderActive : Theme.border, lineWidth: 1))
        .opacity(group.enabled ? 1 : 0.6)
        .contentShape(Rectangle())
        .onTapGesture(count: 2) { model.toggleGroupExpanded(group.id) }
        .onTapGesture { model.rowClicked(group.id) }
        .onDrag { NSItemProvider(object: NSString(string: ChainDrag.nodePrefix + group.id)) }
    }
}

/// The inspector of a selected recipe row: what it holds and the actions
/// on the whole of it. Its steps are adjusted by expanding the row.
private struct GroupInspector: View {
    @ObservedObject var model: AdjustmentsViewModel
    let group: ChainGroup
    let hasImage: Bool

    var body: some View {
        let expanded = model.expandedGroups.contains(group.id)
        VStack(alignment: .leading, spacing: 0) {
            VStack(alignment: .leading, spacing: 8) {
                // CAP-1b: the recipe's own knobs. Each moves every value
                // of its steps that follows it.
                ForEach(model.knobs(for: group)) { knob in
                    ParamSlider(label: knob.label,
                                value: Binding(get: { model.knobValue(knob, in: group) },
                                               set: { model.setKnob(knob, in: group, to: $0, interactive: true) }),
                                range: knob.range, step: knob.step, defaultValue: knob.defaultValue,
                                onEditing: { editing in
                                    if !editing {
                                        model.setKnob(knob, in: group, to: model.knobValue(knob, in: group), interactive: false)
                                    }
                                })
                        .hoverTip(knob.description.isEmpty ? "Changes the recipe's steps that follow \(knob.label)." : knob.description)
                }
                Text(steps)
                    .font(.system(size: 11))
                    .foregroundColor(Theme.textSecondary)
                    .fixedSize(horizontal: false, vertical: true)
                // AUTO-2: the readings Auto took of the photograph (debugging only).
                if AdjustmentsViewModel.showsAutoReasons, let saw = saw, !saw.isEmpty {
                    VStack(alignment: .leading, spacing: 2) {
                        Text("What Auto saw")
                            .font(.system(size: 10, weight: .semibold))
                            .foregroundColor(Theme.textSecondary)
                        ForEach(Array(saw.enumerated()), id: \.offset) { _, line in
                            Text(line)
                                .font(.system(size: 10))
                                .foregroundColor(Theme.textSecondary)
                                .fixedSize(horizontal: false, vertical: true)
                        }
                    }
                }
                HStack(spacing: 8) {
                    Button(expanded ? "Hide steps" : "Show steps") { model.toggleGroupExpanded(group.id) }
                        .vurioButtonStyle()
                        .help("The recipe's steps appear under its row; select one to adjust it")
                    Button("Ungroup") { model.ungroup(group.id) }
                        .vurioButtonStyle()
                        .help("Turn the steps into ordinary nodes of the chain")
                }
            }
            .padding(.horizontal, 12)
            .padding(.vertical, 10)
            .disabled(!hasImage)
        }
    }

    /// "9 steps: Denoise, Split, White Balance, …"
    private var saw: [String]? {
        group.nodeIDs.lazy.compactMap { model.document.node($0)?.saw }.first
    }

    private var steps: String {
        let names = group.nodeIDs.compactMap { id in
            model.document.node(id).map { model.descriptor(for: $0.tool)?.label ?? $0.tool }
        }
        return "\(group.count == 1 ? "1 step" : "\(group.count) steps"): \(names.joined(separator: ", ")). They mute, move and remove together."
    }
}

/// CHAIN-4 (docs §9.2): a lane under its split — rail colour, name, mask
/// summary, merge summary, solo and mask-overlay toggles.
private struct LaneRow: View {
    @ObservedObject var model: AdjustmentsViewModel
    let lane: Lane
    let splitID: String
    let laneIndex: Int
    /// The row's depth in the tree: 1 under a trunk split, 3 under a split
    /// that is itself in a lane, and so on.
    var depth: Int = 1

    var body: some View {
        let selected = model.selectedNodeID == lane.id
        let colour = AdjustmentsViewModel.laneColor(laneIndex)
        let solo = model.soloLaneID == lane.id
        let overlay = model.shownOverlayLaneID == lane.id
        VStack(alignment: .leading, spacing: 2) {
        HStack(spacing: 6) {
            RoundedRectangle(cornerRadius: 1).fill(colour).frame(width: 3)
                .padding(.leading, CGFloat(max(0, depth - 1)) * 10)
            Image(systemName: "line.3.horizontal")
                .font(.system(size: 9))
                .foregroundColor(Theme.textSecondary.opacity(0.6))
            // The lane's colour (its rail on the steps below); the mute
            // toggle is the eye at the trailing edge.
            Image(systemName: lane.enabled ? "circle.fill" : "circle")
                .font(.system(size: 8))
                .foregroundColor(lane.enabled ? colour : Theme.textSecondary)
            Image(systemName: model.maskSource(lane.mask.primary.source)?.icon ?? "square.dashed")
                .font(.system(size: 11))
                .foregroundColor(lane.enabled ? Theme.textPrimary : Theme.textSecondary)
                .frame(width: 16)
            // What the lane covers: the picture, dark and grey wherever
            // its mask does not reach. Hover for a larger look.
            if let thumb = model.laneThumbnails.images[lane.id] {
                LaneThumbnailView(image: thumb, colour: colour)
            }
            Text(lane.name)
                .font(.system(size: 11, weight: .medium))
                .foregroundColor(lane.enabled ? Theme.textPrimary : Theme.textSecondary)
                .lineLimit(1)
            Spacer(minLength: 4)
            if model.pendingLaneIDs.contains(lane.id) {
                ProgressView().controlSize(.mini)
                    .help("Finding the mask…")
            }
            Text(summary)
                .font(.custom("Menlo", size: 9))
                .foregroundColor(Theme.textSecondary)
                .lineLimit(1)
            Button(action: { model.setSolo(solo ? nil : lane.id) }) {
                Text("S")
                    .font(.system(size: 9, weight: .bold))
                    .frame(width: 14, height: 14)
                    .background(RoundedRectangle(cornerRadius: 3).fill(solo ? Theme.warning : Color.clear))
                    .foregroundColor(solo ? Theme.background : Theme.textSecondary)
            }
            .buttonStyle(.plain)
            .help("Solo: this lane alone over grey")
            Button(action: { model.setOverlay(overlay ? nil : lane.id) }) {
                Text("M")
                    .font(.system(size: 9, weight: .bold))
                    .frame(width: 14, height: 14)
                    .background(RoundedRectangle(cornerRadius: 3).fill(overlay ? Color(hex: "#E05A5A") : Color.clear))
                    .foregroundColor(overlay ? Color.white : Theme.textSecondary)
            }
            .buttonStyle(.plain)
            .help("Show the mask as a red tint")
            if let condition = lane.condition { ConditionBadge(condition: condition) }
            RowMuteButton(enabled: lane.enabled, what: "the lane", locked: model.isFullResPending) { model.setLaneEnabled(lane.id, !lane.enabled) }
            RowDeleteButton(help: "Remove the lane and its steps") { model.removeLane(lane.id) }
        }
        // AUTO-2: why Auto added the lane (debugging only).
        if AdjustmentsViewModel.showsAutoReasons, let note = lane.note {
            Text(note)
                .font(.system(size: 9))
                .foregroundColor(Theme.textSecondary)
                .lineLimit(2)
                .fixedSize(horizontal: false, vertical: true)
                .padding(.leading, CGFloat(max(0, depth - 1)) * 10 + 45)
        }
        }
        .padding(.horizontal, 6)
        .padding(.vertical, 4)
        .background(RoundedRectangle(cornerRadius: 6).fill(selected ? Theme.surfaceElevated : Theme.surface))
        .overlay(RoundedRectangle(cornerRadius: 6).stroke(selected ? Theme.borderActive : Theme.border, lineWidth: 1))
        .opacity(lane.enabled ? 1 : 0.6)
        .contentShape(Rectangle())
        .onTapGesture(count: 2) { model.beginRenamingLane(lane.id) }
        .onTapGesture { model.rowClicked(lane.id) }
        .onDrag { NSItemProvider(object: NSString(string: ChainDrag.nodePrefix + lane.id)) }
    }

    private var summary: String {
        var parts: [String] = []
        let editors = model.maskTools(for: lane.id)
        var source: String
        if lane.mask.components.count <= 1 {
            source = editors.first??.summary()
                ?? model.maskSource(lane.mask.primary.source)?.summary ?? lane.mask.primary.source
        } else {
            // CHAIN-7b: "prompt − luminance ∩ radial"
            source = lane.mask.components.enumerated().map { i, c in
                let label = (model.maskSource(c.source)?.label ?? c.source).lowercased()
                return i == 0 ? label : MaskComponentRow.opSymbol(c.op) + " " + label
            }.joined(separator: " ")
        }
        parts.append(lane.mask.invert ? "¬" + source : source)
        if lane.blend != "normal" { parts.append(GenericToolUI.readable(lane.blend)) }
        if lane.strength < 0.9999 { parts.append(String(format: "%.0f%%", lane.strength * 100)) }
        return parts.joined(separator: " · ")
    }
}

/// CHAIN-4: a split node selected — its lanes and an "add lane" button.
private struct SplitInspector: View {
    @ObservedObject var model: AdjustmentsViewModel
    let node: ChainNode
    let hasImage: Bool

    var body: some View {
        VStack(alignment: .leading, spacing: 6) {
            HStack(spacing: 8) {
                Image(systemName: model.descriptor(for: node.tool)?.icon ?? "arrow.triangle.branch")
                    .foregroundColor(node.enabled ? Theme.textAccent : Theme.textSecondary)
                Text("Split")
                    .font(.system(size: 11, weight: .semibold))
                    .textCase(.uppercase)
                    .foregroundColor(Theme.textPrimary)
                Spacer()
                Button(action: { model.toggleNodeEnabled(node.id) }) {
                    Image(systemName: node.enabled ? "eye" : "eye.slash")
                }
                .buttonStyle(.vurioIcon)
                .disabled(model.isFullResPending)
                .help(model.muteHelp(node.enabled ? "Mute (⌘E)" : "Unmute (⌘E)"))
                Button(action: { model.removeNode(node.id) }) {
                    Image(systemName: "trash")
                }
                .buttonStyle(.vurioIcon)
                .help("Remove the split and its lanes (⌘⌫)")
            }
            .padding(.horizontal, 10)
            .padding(.vertical, 6)
            Text("Each lane takes the picture as it enters the split, applies its steps under its mask, and merges back in order. Tools added while a lane is selected go into that lane.")
                .font(.caption)
                .foregroundColor(Theme.textSecondary)
                .fixedSize(horizontal: false, vertical: true)
                .padding(.horizontal, 12)
            HStack(spacing: 8) {
                Button(action: { model.addLane(toSplit: node.id) }) {
                    Label("Add lane", systemImage: "plus")
                }
                .vurioButtonStyle()
                // A lane whose mask is the sky, found by the server.
                if let sky = model.maskSource("sky") {
                    Button(action: { model.addLane(toSplit: node.id, source: sky.id) }) {
                        Label("Add sky lane", systemImage: sky.icon)
                    }
                    .vurioButtonStyle()
                    .help("Add a lane that covers the sky, found automatically")
                }
            }
            .disabled(!hasImage)
            .padding(.horizontal, 12)
            .padding(.bottom, 10)
        }
    }
}

/// CHAIN-4 (docs §9.2): a lane selected — name, mask source and its
/// parameters, invert, feather, merge blend and strength, solo and
/// mask-overlay toggles.
private struct LaneInspector: View {
    @ObservedObject var model: AdjustmentsViewModel
    let lane: Lane
    let hasImage: Bool
    @State private var nameDraft = ""
    @FocusState private var nameFocused: Bool

    /// Return and clicking away keep the typed name; Escape drops it.
    private func endRenaming(keep: Bool) {
        guard model.renamingLaneID == lane.id else { return }
        model.renamingLaneID = nil
        if keep { model.renameLane(lane.id, to: nameDraft) }
    }

    var body: some View {
        let editingName = model.renamingLaneID == lane.id
        let colour = model.document.lane(lane.id).map { AdjustmentsViewModel.laneColor($0.laneIndex) } ?? Theme.textAccent
        VStack(alignment: .leading, spacing: 6) {
            HStack(spacing: 8) {
                RoundedRectangle(cornerRadius: 2).fill(colour).frame(width: 4, height: 14)
                if editingName {
                    TextField("Lane name", text: $nameDraft)
                        .textFieldStyle(.roundedBorder)
                        .font(.system(size: 11))
                        .frame(maxWidth: 180)
                        .focused($nameFocused)
                        .onSubmit { endRenaming(keep: true) }
                        .onExitCommand { endRenaming(keep: false) }
                        .onChange(of: nameFocused) { focused in if !focused { endRenaming(keep: true) } }
                        .onAppear { nameDraft = lane.name; nameFocused = true }
                } else {
                    Text(lane.name)
                        .font(.system(size: 11, weight: .semibold))
                        .textCase(.uppercase)
                        .foregroundColor(Theme.textPrimary)
                        .lineLimit(1)
                        .onTapGesture(count: 2) { model.beginRenamingLane(lane.id) }
                    Button(action: { model.beginRenamingLane(lane.id) }) {
                        Image(systemName: "pencil")
                    }
                    .buttonStyle(.vurioIcon)
                    .help("Rename the lane")
                }
                Spacer()
                Button(action: { model.setLaneEnabled(lane.id, !lane.enabled) }) {
                    Image(systemName: lane.enabled ? "eye" : "eye.slash")
                }
                .buttonStyle(.vurioIcon)
                .disabled(model.isFullResPending)
                .help(model.muteHelp(lane.enabled ? "Mute lane (⌘E)" : "Unmute lane (⌘E)"))
                Button(action: { model.removeLane(lane.id) }) {
                    Image(systemName: "trash")
                }
                .buttonStyle(.vurioIcon)
                .help("Remove the lane (⌘⌫)")
            }
            .padding(.horizontal, 10)
            .padding(.vertical, 6)

            VStack(alignment: .leading, spacing: 6) {
                // CHAIN-7b: the mask is a list of components combined left
                // to right; the selected row's controls show below.
                let selected = model.selectedMaskComponentIndex(lane.id)
                ForEach(Array(lane.mask.components.enumerated()), id: \.offset) { i, component in
                    MaskComponentRow(model: model, laneID: lane.id, index: i, component: component,
                                     selected: i == selected, removable: lane.mask.components.count > 1,
                                     hasImage: hasImage)
                }
                HStack {
                    Menu {
                        ForEach(MaskComponent.ops.dropFirst(), id: \.self) { op in
                            Section(GenericToolUI.readable(op)) {
                                ForEach(model.maskSources, id: \.id) { source in
                                    Button { model.addMaskComponent(lane.id, source: source.id, op: op) } label: {
                                        Label(source.label, systemImage: source.icon)
                                    }
                                }
                            }
                        }
                        Section("Add") {
                            ForEach(model.maskSources, id: \.id) { source in
                                Button { model.addMaskComponent(lane.id, source: source.id, op: "add") } label: {
                                    Label(source.label, systemImage: source.icon)
                                }
                            }
                        }
                    } label: {
                        Label("Combine with…", systemImage: "plus.circle")
                            .font(.system(size: 10))
                    }
                    .menuStyle(.borderlessButton)
                    .fixedSize()
                    .disabled(!hasImage)
                    .help("Add a component: subtract or intersect another mask, or add to this one")
                    Spacer()
                }
                if let editor = model.maskTool(for: lane.id) {
                    LaneMaskInspector(model: model, tool: editor, laneID: lane.id, hasImage: hasImage)
                }
                HStack {
                    Toggle("Invert", isOn: Binding(get: { lane.mask.invert },
                                                    set: { model.setLaneInvert(lane.id, $0) }))
                        .toggleStyle(.checkbox)
                        .font(.system(size: 11))
                        .disabled(!hasImage)
                    Spacer()
                    Button(action: { model.setOverlay(model.overlayLaneID == lane.id ? nil : lane.id) }) {
                        Label("Mask", systemImage: "eye.circle")
                    }
                    .vurioButtonStyle()
                    .background(RoundedRectangle(cornerRadius: 4)
                        .fill(model.shownOverlayLaneID == lane.id ? Color(hex: "#E05A5A").opacity(0.35) : Color.clear))
                    .help("Tint the lane's coverage red on the picture")
                    Button(action: { model.setSolo(model.soloLaneID == lane.id ? nil : lane.id) }) {
                        Label("Solo", systemImage: "headphones")
                    }
                    .vurioButtonStyle()
                    .background(RoundedRectangle(cornerRadius: 4)
                        .fill(model.soloLaneID == lane.id ? Theme.warning.opacity(0.35) : Color.clear))
                    .help("Show this lane alone over grey")
                }
                ParamSlider(label: "Feather",
                            value: Binding(get: { lane.mask.feather },
                                           set: { model.setLaneFeather(lane.id, $0, interactive: true) }),
                            range: 0...0.5, step: 0.005, defaultValue: 0,
                            onEditing: { editing in
                                if !editing { model.setLaneFeather(lane.id, lane.mask.feather, interactive: false) }
                            })
                    .disabled(!hasImage)
            }
            .padding(8)
            .background(RoundedRectangle(cornerRadius: 6).fill(Theme.background.opacity(0.5)))
            .padding(.horizontal, 12)

            VStack(alignment: .leading, spacing: 4) {
                HStack {
                    Text("Merge").font(.system(size: 11)).foregroundColor(Theme.textSecondary)
                    Spacer()
                    Picker("", selection: Binding(get: { lane.blend },
                                                  set: { model.setLaneBlend(lane.id, $0) })) {
                        ForEach(model.blendModes, id: \.self) { mode in
                            Text(GenericToolUI.readable(mode)).tag(mode)
                        }
                    }
                    .labelsHidden()
                    .pickerStyle(.menu)
                    .frame(maxWidth: 150)
                    .disabled(!hasImage)
                }
                ParamSlider(label: "Strength",
                            value: Binding(get: { lane.strength },
                                           set: { model.setLaneStrength(lane.id, $0, interactive: true) }),
                            range: 0...1, step: 0.01, defaultValue: 1,
                            onEditing: { editing in
                                if !editing { model.setLaneStrength(lane.id, lane.strength, interactive: false) }
                            })
                    .disabled(!hasImage)
            }
            .padding(8)
            .background(RoundedRectangle(cornerRadius: 6).fill(Theme.background.opacity(0.5)))
            .padding(.horizontal, 12)
            .padding(.bottom, 6)
        }
        .disabled(!lane.enabled)
        .opacity(lane.enabled ? 1 : 0.6)
    }
}

/// CHAIN-7b: one mask component — its op (hidden on the first, which the
/// engine takes as the starting coverage), its source and a remove button.
/// Clicking the row selects the component the inspector and pins edit.
private struct MaskComponentRow: View {
    @ObservedObject var model: AdjustmentsViewModel
    let laneID: String
    let index: Int
    let component: MaskComponent
    let selected: Bool
    let removable: Bool
    let hasImage: Bool

    static func opSymbol(_ op: String) -> String {
        switch op {
        case "subtract": return "−"
        case "intersect": return "∩"
        default: return "+"
        }
    }

    var body: some View {
        HStack(spacing: 6) {
            if index == 0 {
                Text("Mask").font(.system(size: 11)).foregroundColor(Theme.textSecondary)
            } else {
                Picker("", selection: Binding(get: { component.op },
                                              set: { model.setMaskComponentOp(laneID, at: index, $0) })) {
                    ForEach(MaskComponent.ops, id: \.self) { op in
                        Text(Self.opSymbol(op) + " " + GenericToolUI.readable(op)).tag(op)
                    }
                }
                .labelsHidden()
                .pickerStyle(.menu)
                .frame(width: 96)
                .disabled(!hasImage)
                .help("How this component combines with the coverage above it")
            }
            Spacer(minLength: 2)
            Picker("", selection: Binding(get: { component.source },
                                          set: { model.setLaneMaskSource(laneID, $0, component: index) })) {
                ForEach(model.maskSources, id: \.id) { source in
                    Label(source.label, systemImage: source.icon).tag(source.id)
                }
            }
            .labelsHidden()
            .pickerStyle(.menu)
            .frame(maxWidth: 150)
            .disabled(!hasImage)
            if removable {
                Button(action: { model.removeMaskComponent(laneID, at: index) }) {
                    Image(systemName: "minus.circle")
                }
                .buttonStyle(.plain)
                .foregroundColor(Theme.textSecondary)
                .help("Remove this component")
            }
        }
        .padding(.horizontal, 4)
        .padding(.vertical, 2)
        .background(RoundedRectangle(cornerRadius: 4).fill(selected && removable ? Theme.surfaceElevated : Color.clear))
        .contentShape(Rectangle())
        .onTapGesture { model.selectMaskComponent(laneID, index) }
    }
}

/// The lane mask's parameters, built from the mask source's schema the
/// way GenericInspector builds a tool's. Linear and radial masks also
/// have pins on the picture (ViewerView).
private struct LaneMaskInspector: View {
    @ObservedObject var model: AdjustmentsViewModel
    @ObservedObject var tool: GenericToolUI
    let laneID: String
    let hasImage: Bool

    var body: some View {
        VStack(alignment: .leading, spacing: 6) {
            ForEach(tool.descriptor.params, id: \.id) { p in
                switch p.kind {
                case .number:
                    ParamSlider(label: p.label, value: Binding(get: { tool.numbers[p.id] ?? p.defaultValue },
                                                               set: { tool.numbers[p.id] = $0
                                                                      model.paramDragged() }),
                                range: p.min...p.max, step: p.step, defaultValue: p.defaultValue,
                                onEditing: { editing in
                                    model.laneMaskChanged(laneID, label: "Mask \(p.label)", interactive: editing)
                                })
                        .disabled(!hasImage)
                case .text where p.id == "person_ids":
                    PersonPicker(label: p.label,
                                 selection: Binding(get: { tool.strings[p.id] ?? p.defaultOption },
                                                    set: { tool.strings[p.id] = $0
                                                           model.laneMaskChanged(laneID, label: "Mask people", interactive: false) }))
                        .disabled(!hasImage)
                case .text:
                    PromptField(label: p.label,
                                text: Binding(get: { tool.strings[p.id] ?? p.defaultOption },
                                              set: { tool.strings[p.id] = $0 }),
                                onCommit: { model.laneMaskChanged(laneID, label: "Mask prompt", interactive: false) })
                        .disabled(!hasImage)
                case .bool:
                    // CHAIN-5b: "Sharpen edges (SAM)" on the model-backed masks.
                    Toggle(p.label, isOn: Binding(get: { (tool.numbers[p.id] ?? p.defaultValue) != 0 },
                                                  set: { tool.numbers[p.id] = $0 ? 1 : 0
                                                         model.laneMaskChanged(laneID, label: "Mask \(p.label)", interactive: false) }))
                        .toggleStyle(.checkbox)
                        .font(.system(size: 11))
                        .disabled(!hasImage)
                default:
                    EmptyView()
                }
            }
            if tool.descriptor.id == "linear" || tool.descriptor.id == "radial" {
                Text("Drag the pins on the picture to place the gradient.")
                    .font(.caption2)
                    .foregroundColor(Theme.textSecondary)
            }
            if tool.descriptor.id == "brush" {
                // CHAIN-7c: paint mode, brush size, erase, clear.
                let painting = model.brushLaneID == laneID
                HStack(spacing: 6) {
                    Button(action: { model.setBrushMode(!painting) }) {
                        Label(painting ? "Done" : "Paint", systemImage: "paintbrush.pointed")
                    }
                    .vurioButtonStyle()
                    .background(RoundedRectangle(cornerRadius: 4)
                        .fill(painting ? Theme.accent.opacity(0.45) : Color.clear))
                    .help(painting ? "Stop painting (Esc)" : "Paint the mask on the picture")
                    Toggle("Erase", isOn: $model.brushErase)
                        .toggleStyle(.checkbox)
                        .font(.system(size: 11))
                    Spacer()
                    Button("Clear") { model.clearBrushStrokes(laneID) }
                        .buttonStyle(.plain)
                        .font(.system(size: 10))
                        .foregroundColor(Theme.textAccent)
                        .disabled((tool.strokes["strokes"] ?? []).isEmpty)
                }
                .disabled(!hasImage)
                ParamSlider(label: "Brush size", value: $model.brushRadius, range: 0.005...0.2, step: 0.005,
                            defaultValue: 0.03, onEditing: { _ in })
                    .disabled(!hasImage)
                let count = (tool.strokes["strokes"] ?? []).count
                Text(painting ? "Drag on the picture to paint; Esc when done." : (count == 1 ? "1 stroke" : "\(count) strokes"))
                    .font(.caption2)
                    .foregroundColor(Theme.textSecondary)
            }
            if model.pendingLaneIDs.contains(laneID) {
                HStack(spacing: 6) {
                    ProgressView().controlSize(.mini)
                    Text("Finding the mask… the lane shows once it is ready.")
                        .font(.caption2)
                        .foregroundColor(Theme.textSecondary)
                }
            }
        }
    }
}

/// CHAIN-5 (docs §5.6): the prompt mask's text, with the last twenty
/// prompts and a few starters a click away. Commits on Return or when a
/// recent is picked; typing alone never runs the detector.
private struct PromptField: View {
    let label: String
    @Binding var text: String
    let onCommit: () -> Void
    @State private var draft = ""

    static let recentsKey = "maskPromptRecents"
    static let starters = ["the sky", "the main subject", "the background", "the face", "water", "trees", "the building", "the road"]

    var body: some View {
        HStack(spacing: 4) {
            Text(label).font(.system(size: 11)).foregroundColor(Theme.textSecondary)
            TextField("sky, the red car, the person on the left…", text: $draft)
                .onSubmit(commit)
                .textFieldStyle(.roundedBorder)
                .font(.system(size: 11))
                .onAppear { draft = text }
                .onChange(of: text) { _, new in if new != draft { draft = new } }
            Menu {
                let recents = Self.recents()
                if !recents.isEmpty {
                    Section("Recent") {
                        ForEach(recents, id: \.self) { r in Button(r) { pick(r) } }
                    }
                }
                Section("Try") {
                    ForEach(Self.starters, id: \.self) { r in Button(r) { pick(r) } }
                }
            } label: {
                Image(systemName: "clock.arrow.circlepath")
            }
            .menuStyle(.borderlessButton)
            .fixedSize()
            .help("Recent prompts")
        }
    }

    private func pick(_ value: String) {
        draft = value
        commit()
    }

    private func commit() {
        let trimmed = draft.trimmingCharacters(in: .whitespacesAndNewlines)
        draft = trimmed
        text = trimmed
        if !trimmed.isEmpty { Self.remember(trimmed) }
        onCommit()
    }

    static func recents() -> [String] {
        UserDefaults.standard.stringArray(forKey: recentsKey) ?? []
    }

    static func remember(_ prompt: String) {
        var list = recents().filter { $0.caseInsensitiveCompare(prompt) != .orderedSame }
        list.insert(prompt, at: 0)
        UserDefaults.standard.set(Array(list.prefix(20)), forKey: recentsKey)
    }
}

/// CHAIN-5: the faces mask's people — named clusters from the library,
/// any number of them; none selected = every face.
private struct PersonPicker: View {
    let label: String
    @Binding var selection: String
    @State private var clusters: [Vurio_Dedup_FaceClusterInfo] = []
    @State private var loaded = false

    private var selectedIDs: Set<Int> {
        Set(selection.split(separator: ",").compactMap { Int($0.trimmingCharacters(in: .whitespaces)) })
    }

    var body: some View {
        HStack {
            Text(label).font(.system(size: 11)).foregroundColor(Theme.textSecondary)
            Spacer()
            Menu {
                Button("Everyone") { selection = "" }
                if clusters.isEmpty {
                    Text(loaded ? "No named people yet" : "Loading…")
                } else {
                    Divider()
                    ForEach(clusters, id: \.id) { c in
                        Button(action: { toggle(Int(c.personID)) }) {
                            if selectedIDs.contains(Int(c.personID)) {
                                Label(c.name, systemImage: "checkmark")
                            } else {
                                Text(c.name)
                            }
                        }
                    }
                }
            } label: {
                Text(summary).font(.system(size: 11)).lineLimit(1)
            }
            .menuStyle(.borderlessButton)
            .frame(maxWidth: 170)
        }
        .task { await load() }
    }

    private var summary: String {
        let ids = selectedIDs
        if ids.isEmpty { return "Everyone" }
        let names = clusters.filter { ids.contains(Int($0.personID)) }.map(\.name)
        return names.isEmpty ? "\(ids.count) selected" : names.joined(separator: ", ")
    }

    private func toggle(_ id: Int) {
        var ids = selectedIDs
        if ids.contains(id) { ids.remove(id) } else { ids.insert(id) }
        selection = ids.sorted().map(String.init).joined(separator: ",")
    }

    private func load() async {
        guard let client = VurioGrpcClient.shared.duplicates else { loaded = true; return }
        let request = Vurio_Dedup_ListFaceClustersRequest.with { $0.includeHidden = false }
        if let response = try? await client.listFaceClusters(request) {
            // One entry per person: a named cluster, the first of a name.
            var seen = Set<Int32>()
            clusters = response.clusters.filter { c in
                guard c.personID != 0, !c.name.isEmpty, !seen.contains(c.personID) else { return false }
                seen.insert(c.personID)
                return true
            }
        }
        loaded = true
    }
}

/// CHAIN-2: the engine's composition controls for a layer/raster node.
private struct BlendStrengthHeader: View {
    @ObservedObject var model: AdjustmentsViewModel
    let node: ChainNode
    let hasImage: Bool

    var body: some View {
        VStack(alignment: .leading, spacing: 4) {
            if model.nodeHasBlend(node) {
                HStack {
                    Text("Blend").font(.system(size: 11)).foregroundColor(Theme.textSecondary)
                    Spacer()
                    Picker("", selection: Binding(get: { node.blend ?? "normal" },
                                                  set: { model.setBlend($0, nodeID: node.id) })) {
                        ForEach(model.blendModes, id: \.self) { mode in
                            Text(GenericToolUI.readable(mode)).tag(mode)
                        }
                    }
                    .labelsHidden()
                    .pickerStyle(.menu)
                    .frame(maxWidth: 150)
                    .disabled(!hasImage)
                }
            }
            ParamSlider(label: "Strength",
                        value: Binding(get: { node.strength ?? 1 },
                                       set: { model.setStrength($0, nodeID: node.id, interactive: true) }),
                        range: 0...1, step: 0.01, defaultValue: 1,
                        link: model.sliderLink(nodeID: node.id, target: ChainDrivers.strength,
                                               label: "\(model.descriptor(for: node.tool)?.label ?? node.tool) Strength",
                                               value: { model.document.node(node.id)?.strength ?? 1 }),
                        onEditing: { editing in
                            if !editing { model.setStrength(node.strength ?? 1, nodeID: node.id, interactive: false) }
                        })
                .disabled(!hasImage)
        }
        .padding(8)
        .background(RoundedRectangle(cornerRadius: 6).fill(Theme.background.opacity(0.5)))
    }
}

/// CHAIN-1 (docs §9.1): the tools, by category. Click appends after the
/// selection; drag inserts at the drop line in the chain.
private struct CatalogueView: View {
    @ObservedObject var model: AdjustmentsViewModel
    let hasImage: Bool
    static let dragPrefix = "vurio-tool:"

    private var grouped: [(ToolCategory, [ToolDescriptor])] {
        let order: [ToolCategory] = [.geometry, .raster, .layer, .mask, .split]
        return order.compactMap { category in
            let tools = model.descriptors.filter { $0.category == category }
            return tools.isEmpty ? nil : (category, tools)
        }
    }

    var body: some View {
        VStack(alignment: .leading, spacing: 0) {
            Button(action: { withAnimation { model.isCatalogueCollapsed.toggle() } }) {
                HStack(spacing: 8) {
                    Image(systemName: "square.grid.2x2")
                        .foregroundColor(Theme.textPrimary)
                    Text("Catalogue")
                        .font(.system(size: 11, weight: .semibold))
                        .textCase(.uppercase)
                        .foregroundColor(Theme.textPrimary)
                    Spacer()
                    Image(systemName: model.isCatalogueCollapsed ? "chevron.right" : "chevron.down")
                        .foregroundColor(Theme.textSecondary)
                        .font(.system(size: 10))
                }
                .contentShape(Rectangle())
            }
            .buttonStyle(.plain)
            .padding(.horizontal, 10)
            .padding(.vertical, 6)
            if !model.isCatalogueCollapsed {
                VStack(alignment: .leading, spacing: 6) {
                    ForEach(grouped, id: \.0) { category, tools in
                        HStack(alignment: .top, spacing: 6) {
                            Text(category.label)
                                .font(.system(size: 10))
                                .foregroundColor(Theme.textSecondary)
                                .frame(width: 56, alignment: .leading)
                                .padding(.top, 4)
                            WrappingChips(tools: tools, hasImage: hasImage, intoLane: model.targetLaneID != nil) { tool in model.addTool(tool.id) }
                        }
                    }
                    // CHAIN-3: the recipes live in the viewer's left panel
                    // (RecipesBrowser), under the histogram.
                }
                .padding(.horizontal, 10)
                .padding(.bottom, 10)
            }
        }
    }
}

private struct WrappingChips: View {
    let tools: [ToolDescriptor]
    let hasImage: Bool
    /// CHAIN-4: a lane is the add target, so tools the server does not
    /// allow in lanes (geometry) are greyed out.
    var intoLane: Bool = false
    let onAdd: (ToolDescriptor) -> Void

    var body: some View {
        FlowLayout(spacing: 4) {
            ForEach(tools, id: \.id) { tool in
                let refused = intoLane && !tool.laneAllowed
                // Icon only: the name comes up in the app's callout on
                // hover, so the catalogue stays a compact grid.
                Button(action: { onAdd(tool) }) {
                    Image(systemName: tool.icon)
                        .font(.system(size: 11))
                        .frame(width: 18, height: 14)
                        .padding(.horizontal, 6)
                        .padding(.vertical, 3)
                }
                .vurioButtonStyle(tint: Theme.textPrimary)
                .disabled(!hasImage || refused)
                .hoverCallout(tool.description.isEmpty ? tool.label.uppercased()
                                                       : HoverTip.text(HoverTip.lead(tool.description, sentences: 1), title: tool.label))
                .onDrag { NSItemProvider(object: NSString(string: CatalogueView.dragPrefix + tool.id)) }
            }
        }
    }
}

/// Lays its children out left to right, wrapping to a new row when the
/// width runs out; each child keeps its ideal size.
struct FlowLayout: Layout {
    var spacing: CGFloat = 4

    func sizeThatFits(proposal: ProposedViewSize, subviews: Subviews, cache: inout ()) -> CGSize {
        let width = proposal.width ?? 300
        return arrange(width: width, subviews: subviews).size
    }

    func placeSubviews(in bounds: CGRect, proposal: ProposedViewSize, subviews: Subviews, cache: inout ()) {
        let result = arrange(width: bounds.width, subviews: subviews)
        for (index, origin) in result.origins.enumerated() {
            subviews[index].place(at: CGPoint(x: bounds.minX + origin.x, y: bounds.minY + origin.y),
                                  proposal: .unspecified)
        }
    }

    private func arrange(width: CGFloat, subviews: Subviews) -> (size: CGSize, origins: [CGPoint]) {
        var origins: [CGPoint] = []
        var x: CGFloat = 0, y: CGFloat = 0, rowHeight: CGFloat = 0, maxX: CGFloat = 0
        for view in subviews {
            let size = view.sizeThatFits(.unspecified)
            if x > 0, x + size.width > width {
                x = 0
                y += rowHeight + spacing
                rowHeight = 0
            }
            origins.append(CGPoint(x: x, y: y))
            x += size.width + spacing
            rowHeight = max(rowHeight, size.height)
            maxX = max(maxX, x - spacing)
        }
        return (CGSize(width: maxX, height: y + rowHeight), origins)
    }
}

// MARK: - Rotate section

private struct RotateSection: View {
    @ObservedObject var model: AdjustmentsViewModel
    @ObservedObject var tool: RotateToolUI
    let hasImage: Bool

    /// What the rotation currently amounts to: quarter turns and the
    /// straighten angle as one number, since that is what the image is
    /// actually turned by. Fixed-width so the buttons beside it do not shift
    /// as the value changes.
    private var totalDegrees: Double { tool.totalDegrees }

    /// A pointer move of this many points changes the angle by one degree,
    /// so a drag across the panel is a few degrees, like a few wheel notches.
    private static let degreesPerPoint = 0.05

    var body: some View {
        HStack(alignment: .center, spacing: 4) {
            degreesReadout

            Button(action: { model.turn(by: -1) }) { Image(systemName: "rotate.left") }
                .buttonStyle(.vurioIcon(size: 24, bordered: true))
                .disabled(!hasImage)
                .help("Rotate left")

            Button(action: { model.turn(by: 1) }) { Image(systemName: "rotate.right") }
                .buttonStyle(.vurioIcon(size: 24, bordered: true))
                .disabled(!hasImage)
                .help("Rotate right")

            // The straighten ruler: a Rotate sub-tool. It does NOT open the
            // crop editor — straightening is a rotation.
            Button(action: { model.isRulerMode.toggle() }) {
                Image(systemName: "ruler")
            }
            .buttonStyle(.vurioIcon(tint: model.isRulerMode ? Theme.textAccent : Theme.textPrimary, size: 24, bordered: true))
            .disabled(!hasImage)
            .help(model.isRulerMode
                  ? "Drag a line along something that should be level (Esc to cancel)"
                  : "Straighten ruler: drag a line along something that should be level")
        }
        .frame(maxWidth: .infinity, alignment: .leading)
    }

    /// The shared readout (NumericReadout) with Rotate's own semantics: a
    /// drag or wheel notch nudges the straighten angle through the model
    /// (which schedules its commit), a typed value is the total rotation
    /// (split into quarter turns and the remainder), and the second click
    /// resets the node. The total is unbounded, so no range clamps it.
    private var degreesReadout: some View {
        NumericReadout(value: Binding(get: { totalDegrees }, set: { _ in }),
                       range: -Double.infinity...Double.infinity,
                       defaultValue: 0,
                       format: { String(format: "%+.1f°", $0) },
                       decimals: 1,
                       dragStep: Self.degreesPerPoint,
                       wheelStep: 0.5,
                       editKey: true,
                       isEnabled: hasImage,
                       onNudge: { delta in model.nudgeAngle(by: delta) },
                       onCommit: { value in model.setTotalDegrees(value) },
                       onReset: { if let id = model.activeRotateID { model.resetNode(id) } },
                       externalEditing: $model.isEditingReadout)
    }
}

// MARK: - Crop section

private struct CropSection: View {
    @ObservedObject var model: AdjustmentsViewModel
    @ObservedObject var tool: CropToolUI
    let hasImage: Bool
    @Binding var customAspectText: String

    var body: some View {
        VStack(alignment: .leading, spacing: 8) {
            HStack(spacing: 6) {
                Button(action: { model.toggleCropEditing() }) {
                    HStack(spacing: 4) {
                        Image(systemName: model.isCropEditing ? "checkmark" : "crop")
                        Text(model.isCropEditing ? "Done" : "Crop")
                    }
                    .frame(width: 70)
                }
                .vurioButtonStyle(tint: model.isCropEditing ? Theme.success : Theme.textAccent)
                .disabled(!hasImage)
                .help(model.isCropEditing ? "Leave crop mode (Return)" : "Drag the handles over the image")

                Spacer()
                Button(action: { model.flipAspect() }) {
                    Image(systemName: "rectangle.portrait.rotate")
                }
                .buttonStyle(.vurioIcon)
                .disabled(!hasImage || tool.aspect == "free" || tool.aspect == "original")
                .help("Swap portrait / landscape")
            }
            HStack(spacing: 8) {
                Text("Aspect")
                    .font(.system(size: 11))
                    .foregroundColor(Theme.textSecondary)
                Picker("", selection: Binding(get: { tool.aspect }, set: { model.setAspect($0) })) {
                    ForEach(tool.aspectOptions, id: \.self) { option in
                        Text(Self.label(option)).tag(option)
                    }
                }
                .labelsHidden()
                .pickerStyle(.menu)
                .frame(maxWidth: 120)
                .disabled(!hasImage)
                if tool.aspect == "custom" {
                    TextField("w/h", text: $customAspectText, onCommit: {
                        if let v = Double(customAspectText) { model.setCustomAspect(v) }
                    })
                    .textFieldStyle(.roundedBorder)
                    .frame(width: 56)
                    .font(.custom("Menlo", size: 10))
                    .onAppear { customAspectText = String(format: "%.2f", tool.customAspect) }
                }
            }
            Text(tool.summary())
                .font(.custom("Menlo", size: 10))
                .foregroundColor(Theme.textSecondary)
        }
    }

    static func label(_ option: String) -> String { CropToolUI.aspectLabel(option) }
}


/// A lane's picture in its chain row: small, with a larger copy in a
/// popover while the pointer rests on it.
struct LaneThumbnailView: View {
    let image: NSImage
    let colour: Color
    @State private var hovering = false

    var body: some View {
        Image(nsImage: image)
            .resizable()
            .aspectRatio(contentMode: .fill)
            .frame(width: 34, height: 24)
            .clipShape(RoundedRectangle(cornerRadius: 3))
            .overlay(RoundedRectangle(cornerRadius: 3).stroke(colour.opacity(0.8), lineWidth: 1))
            .onHover { hovering = $0 }
            .popover(isPresented: $hovering, arrowEdge: .leading) {
                VStack(alignment: .leading, spacing: 6) {
                    Image(nsImage: image)
                        .resizable()
                        .aspectRatio(contentMode: .fit)
                        .frame(maxWidth: 320, maxHeight: 320)
                    Text("The lit part is what this lane's tools change.")
                        .font(.caption2)
                        .foregroundColor(Theme.textSecondary)
                }
                .padding(8)
            }
            .help("What this lane covers")
    }
}

/// A snapshot waiting for its delete to be confirmed.
struct ChainSnapshotRef: Equatable {
    let id: String
    let name: String
}

/// The small check and cross beside a snapshot.
private struct SnapshotGlyphButton: View {
    let symbol: String
    let tint: Color
    let help: String
    let action: () -> Void
    @Environment(\.isEnabled) private var isEnabled
    @State private var hovered = false

    var body: some View {
        Button(action: action) {
            Image(systemName: symbol)
                .font(.system(size: 9, weight: .bold))
                .foregroundColor(!isEnabled ? Theme.textSecondary.opacity(0.4) : hovered ? tint : Theme.textSecondary)
                .frame(width: 18, height: 18)
                .background(RoundedRectangle(cornerRadius: 4).fill(Theme.textSecondary.opacity(hovered && isEnabled ? 0.18 : 0.08)))
                .contentShape(Rectangle())
        }
        .buttonStyle(.plain)
        .onHover { hovered = $0 }
        .help(help)
    }
}

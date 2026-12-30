import SwiftUI
import AppKit

/// The embedded viewer: slides in over the VU/BINNED grid on a thumbnail
/// double-click, filling the tab with non-destructive view transforms
/// (zoom/pan/rotate/fit/actual-size) over a horizontally scrollable thumbnail
/// strip styled like a VU day panel. The strip holds either the library
/// timeline (opened from VU) or one duplicate group (opened from BINNED);
/// eject/restore is available in group mode only. VU and BINNED each host
/// their own instance; the X button (or Esc) slides the grid back in.
struct ViewerView: View {
    /// What to show; nil while this tab's viewer is closed. The view stays
    /// mounted (parked offscreen) so an open viewer's strip position and
    /// selection survive tab switches.
    let request: ViewerRequest?
    // Keyboard shortcuts and eject actions are gated on this instance being
    // the slid-in viewer of the frontmost tab: both instances stay mounted
    // while hidden and must not swallow keys meant for VU/BINNED.
    let isActive: Bool
    /// STATE-1: the tab this viewer belongs to, "vu" or "binned".
    var tab: String = "vu"
    /// Closes the viewer (X button / Esc): the owner slides the grid back in.
    let onClose: () -> Void

    // STATE-1: what a restored request still has to put back, each taken
    // when its moment comes: zoom and pan when the picture is up, the
    // panel when the photograph's chain has loaded.
    @State private var restoreZoom: SessionSnapshot.Viewer?
    @State private var restorePanel: SessionSnapshot.Viewer?

    @StateObject private var model = ViewerViewModel()
    /// ADJ-2 / CHAIN-1: the selected file's chain, the panel's state, the
    /// live preview and the commits. An un-edited file shows the base
    /// bitmap; an edited one shows the server's rendered frame (docs §5.4).
    @StateObject private var adjustments = AdjustmentsViewModel()
    /// HIST-1: the histogram of the picture on show, for the left panel.
    @StateObject private var histogram = HistogramModel()
    @ObservedObject private var chrome = ViewerChrome.shared

    /// What the histogram counts: the picture as displayed, chain applied.
    private var histogramSource: NSImage? {
        guard isActive, !isPlaceholderImage else { return nil }
        // FULLRES-1: the picture on screen, whatever that is — at rest the
        // full-size look (or the full-resolution original), a live frame
        // only while one is being shown.
        if let shown = restingImage { return shown }
        if adjustments.usesServerFrame, let frame = adjustments.preview.frame { return frame.image }
        return currentImage
    }

    /// The clipped pixels, painted over the picture and moving with it.
    @ViewBuilder
    private func clipOverlay(width: CGFloat, height: CGFloat) -> some View {
        if let overlay = histogram.clipOverlay {
            Image(decorative: overlay, scale: 1)
                .resizable()
                .interpolation(.none)
                .frame(width: width, height: height)
                .allowsHitTesting(false)
        }
    }

    @State private var scale: CGFloat = 1.0
    @State private var gestureScaleBase: CGFloat = 1.0
    @State private var panOffset: CGSize = .zero
    @State private var panBase: CGSize = .zero
    /// True while the drag-to-pan gesture is live, so the pointer can close
    /// from an open hand to a grab for the duration.
    @State private var isPanning = false
    @State private var mainAreaSize: CGSize = .zero
    /// The strip tile under the pointer, which shows its eject button, and
    /// whether the pointer is on that button.
    @State private var hoveredStripID: String?
    /// Where the strip and the tile of the photo in view are on screen, for
    /// the click that brings a scrolled-away tile back.
    @State private var stripWatch = StripWatch()
    @State private var ejectHoveredStripID: String?
    /// Drives the strip skeleton's breathing while the first day fetch is in
    /// flight. One flag for the whole row; each tile offsets its own phase.
    @State private var skeletonPulse = false

    @State private var currentImage: NSImage? = nil
    // Path of the bitmap currently on screen — the Image view's identity, so
    // navigation cross-fades while a same-path full-res swap stays instant.
    @State private var displayedImagePath: String? = nil
    // Fade used whenever the displayed image appears/disappears/changes.
    private static let imageFade = Animation.easeInOut(duration: 0.18)
    /// One discrete zoom step (the actual-size button, keyboard-free jumps):
    /// the same duration a tap on the zoom buttons ramps over, so every way of
    /// changing the scale moves at one familiar speed.
    private static let zoomStep = Animation.easeInOut(duration: ZoomRamp.tapDuration)
    @State private var isLoadingImage = false
    // Server negative-cached the file (unsupported/corrupted): distinct state,
    // no further requests for it.
    @State private var unreadableMessage: String? = nil

    // Full-resolution upgrade on zoom (same 1.2x threshold as the web viewer):
    // the QHD preview stays on screen until the full-res image is decoded,
    // then swaps in place. `loadedFor` stops re-requests for the current
    // image; `requestFor` is the in-flight lock, cleared on failure so the
    // next zoom retries.
    @State private var fullResLoadedFor: String? = nil
    @State private var fullResRequestFor: String? = nil
    /// CHAIN-1 (docs §5.5) / FULLRES-1: the server's full-size EDITED renders
    /// of this photo, by revision. The revision is a hash of the chain, so
    /// muting and unmuting come back to one already here: once loaded, a
    /// render is kept for as long as the photo is open (the oldest go past
    /// `maxFullRenders`), never dropped because the chain moved on.
    @State private var fullRenders: [Int: NSImage] = [:]
    @State private var fullRenderOrder: [Int] = []
    private static let maxFullRenders = 8
    /// FULLRES-1: with tools in the chain, the photo at rest shows only full
    /// sizes: the one for the chain as it is (the original when the chain
    /// renders nothing), else, until that lands, the one shown before. So a
    /// new tool or recipe appears in the chain at once but on the picture
    /// only with its full-size render.
    @State private var heldImage: NSImage? = nil
    /// After a drag the live frame stays up (its look is the new one) until
    /// the full size of the dragged chain lands.
    @State private var followFrame = false
    /// FULLRES-1: when the chain was last edited on this photo, and the
    /// pending ask for its full size once the edits settle.
    @State private var lastEditAt: Date? = nil
    /// FULLRES-1: the photo whose full-resolution image failed to load, and
    /// the one whose RAW could not be developed (each said on the picture).
    @State private var fullResFailedFor: String? = nil
    @State private var developFallbackFor: String? = nil
    @State private var settleTask: Task<Void, Never>? = nil
    /// The edited full-size render in flight, and the one that failed (not
    /// retried: the live frame is shown instead).
    @State private var editedRenderRequest: EditedRender? = nil
    @State private var editedRenderFailed: EditedRender? = nil
    private struct EditedRender: Equatable {
        let filePath: String
        let revision: Int
    }

    // True while `currentImage` is only the file's strip thumbnail, standing in
    // for a preview that is still being generated. It is a real bitmap on
    // screen, so every "do we have an image?" check passes — but it must not be
    // mistaken for the preview: no 1:1 zoom off its pixel dimensions, and no
    // full-res upgrade racing the preview that is already on its way.
    @State private var isPlaceholderImage = false

    private let minScale: CGFloat = 0.1
    private let maxScale: CGFloat = 10.0

    /// Live state of a held zoom button. A class, not @State scalars: the ramp
    /// loop reads the release flag every frame from inside an escaping task,
    /// and a shared box is the honest way to do that — it also keeps the 60Hz
    /// bookkeeping out of SwiftUI's invalidation, so only `scale` redraws.
    private final class ZoomHold {
        var task: Task<Void, Never>?
        var isHeld = false
        var isReleased = true
    }
    @State private var zoomHold = ZoomHold()

    /// Point height of the strip tiles (THUMB-1: square tiles). The asset
    /// they request is ServerImageLoader.tileAssetSize; the main image area
    /// reuses that cached bitmap as its placeholder, so the two must key the
    /// same asset. STRIP-1: the viewer strip's OWN user-dragged height
    /// (VU and BINNED keep theirs separately).
    @ObservedObject private var strip = StripLayout.shared
    private var stripTileHeight: CGFloat { strip.tileHeight(for: .viewer) }

    /// The text field being typed in, if any: its field editor is the
    /// window's first responder.
    private static var textBeingEdited: NSTextView? {
        NSApp.keyWindow?.firstResponder as? NSTextView
    }

    var body: some View {
        HStack(spacing: 0) {
            // HIST-1: in the navigation pane's place while a photo is open.
            // CHAIN-3: with the recipes under the histogram.
            HistogramPanel(model: histogram, width: chrome.panelWidth,
                           adjustments: adjustments,
                           hasImage: currentImage != nil && !isPlaceholderImage)
            VStack(spacing: 0) {
                // The path bar (and its close button) stays up even when the strip
                // is empty so the viewer can always be dismissed.
                pathBar
                if model.items.isEmpty && !model.isLoading {
                    emptyState
                } else {
                    mainImageArea
                    controlBar
                    thumbnailStrip
                }
            }
            // ADJ-2: the tool panel on the right edge, collapsible to a rail.
            if !model.items.isEmpty || model.isLoading {
                AdjustmentsPanel(model: adjustments,
                                 hasImage: currentImage != nil && !isPlaceholderImage)
            }
        }
        .background(Theme.background)
        .background(keyboardShortcuts)
        .onChange(of: isActive, initial: true) { _, active in
            stripWatch.watchClicks(active) { [model] in model.revealSelected() }
        }
        .onDisappear { stripWatch.watchClicks(false) {} }
        .onChange(of: histogramSource.map(ObjectIdentifier.init), initial: true) { _, _ in
            histogram.setSource(histogramSource)
        }
        .task(id: request?.id) {
            model.observeFoldChanges()
            if let request {
                restoreZoom = request.restore
                restorePanel = request.restore
                await model.load(request)
                if let restore = request.restore {
                    model.restoreSelection(paths: restore.selection)
                    // The photograph is gone: nothing of it to put back.
                    if model.selectedImage?.filePath != restore.filePath {
                        restoreZoom = nil
                        restorePanel = nil
                    }
                }
            }
            rememberSession()
        }
        // ADJ-2: the selected file's edits load alongside its preview.
        .task(id: model.selectedID) {
            let path = model.selectedImage?.filePath
            await adjustments.load(filePath: path)
            if let restore = restorePanel, restore.filePath == path, !Task.isCancelled {
                restorePanel = nil
                adjustments.restorePanel(selected: restore.selectedNode, expanded: restore.expandedGroups)
                rememberSession()
            }
        }
        .background(sessionWatch)
        .onReceive(NotificationCenter.default.publisher(for: .adjustmentsChanged)) { note in
            guard let filePath = note.userInfo?["filePath"] as? String,
                  let revision = note.userInfo?["renderRevision"] as? Int else { return }
            model.applyAdjustments(filePath: filePath, renderRevision: Int32(revision),
                                   displayWidth: Int32(note.userInfo?["displayWidth"] as? Int ?? 0),
                                   displayHeight: Int32(note.userInfo?["displayHeight"] as? Int ?? 0))
            if note.userInfo?["fromServer"] as? Bool == true {
                adjustments.serverRevisionChanged(filePath: filePath, revision: revision)
            }
            // FULLRES-1: nothing loaded is dropped. The edit is saved: if its
            // full size is already here (a mute undone, a drag let go where
            // it started), the live frame after a drag gives way to it now.
            // Only when this is the news of the look on screen. The server
            // also announces a commit on its own, and that can arrive
            // before the commit's answer: the revision here is then still
            // the look before the edit, and its full size is not the
            // picture to go back to. The same while a newer edit waits to
            // be saved.
            if filePath == model.selectedImage?.filePath, followFrame, revision == adjustments.renderRevision,
               !adjustments.hasQueuedCommit, fullResImage(for: displayKey) != nil {
                followFrame = false
            }
        }
        // CHAIN-1: hold `\` for the un-edited image.
        .overlay(
            KeyHoldCatcher(keyCode: KeyHoldCatcher.backslashKeyCode,
                           isEnabled: isActive && currentImage != nil && adjustments.hasEdits) { held in
                adjustments.setShowBefore(held)
            }
        )
        .onChange(of: model.selection) { _, _ in
            adjustments.batchPaths = model.selectionPaths
            rememberSession()
        }
        .onChange(of: model.items.count) { _, _ in
            adjustments.batchPaths = model.selectionPaths
        }
        .onChange(of: model.selectedID) { _, _ in
            // STATE-1: moved on from the restored photograph.
            if let restore = restoreZoom ?? restorePanel, model.selectedImage?.filePath != restore.filePath {
                restoreZoom = nil
                restorePanel = nil
            }
            rememberSession()
            // A ramp still running would fight the reset below, and it is
            // zooming an image that is on its way out.
            cancelZoom()
            // Glide a zoomed/panned image back to fit while the fade runs,
            // instead of snapping the frame before the old image disappears.
            withAnimation(Self.imageFade) {
                resetTransform()
            }
            fullResLoadedFor = nil
            fullResRequestFor = nil
            fullRenders = [:]
            fullRenderOrder = []
            heldImage = nil
            followFrame = false
            editedRenderRequest = nil
            lastEditAt = nil
            fullResFailedFor = nil
            developFallbackFor = nil
            settleTask?.cancel()
            settleTask = nil
        }
        .onChange(of: scale) { _, newScale in
            maybeLoadFullResolution(zoomScale: newScale)
        }
        // FULLRES-1: the full size follows the chain, not the zoom. A load
        // of the photo's own chain, a commit, an undo: each new revision
        // fetches its render; an edit holds the picture until it lands.
        .onChange(of: adjustments.renderRevision) { _, _ in preloadFullResolution() }
        .onChange(of: adjustments.hasEdits) { _, has in
            // Chain cleared: the base again, nothing to hold.
            if !has {
                heldImage = nil
                followFrame = false
            }
            preloadFullResolution()
        }
        .onChange(of: adjustments.filePath) { _, _ in preloadFullResolution() }
        .onChange(of: adjustments.lastEdit) { _, edit in holdForEdit(edit) }
        // The chain's state moved to one whose full size is not here yet:
        // keep the one that was on screen.
        .onChange(of: displayKey) { old, _ in
            if let shown = fullResImage(for: old) { heldImage = shown }
            preloadFullResolution()
        }
        .onChange(of: adjustments.isInteracting) { was, now in
            if was && !now { followFrame = true }
        }
        .task(id: model.selectedID) {
            // FULLRES-1: this photo's full size is served before the ones
            // still loading for photos left behind. Not awaited: the
            // picture on screen changes to the new photo at once, whatever
            // the loader is busy with for the one left behind.
            let focus = model.selectedImage?.filePath
            Task { await ServerImageLoader.shared.setFullResFocus(focus) }
            await loadPreview()
        }
        .onChange(of: fullResPending) { _, pending in adjustments.isFullResPending = pending }
        .onDisappear { cancelZoom() }
    }

    // MARK: - Empty state

    private var emptyState: some View {
        VStack(spacing: 12) {
            Spacer()
            if model.loadFailed {
                // The fetch failed — usually the server busy with a scan,
                // which the retry ladder in `callWithBusyRetry` could not
                // outlast. Saying "nothing to display" here would be wrong
                // about the library, so say what actually happened.
                Image(systemName: "exclamationmark.arrow.circlepath")
                    .font(.system(size: 48))
                    .foregroundColor(Theme.warning)
                Text("Could not load this day")
                    .foregroundColor(Theme.textPrimary)
                Text("The server was busy. Its scan may still be running.")
                    .font(.caption)
                    .foregroundColor(Theme.textSecondary)
                Button("Try again") {
                    Task { await model.retry() }
                }
                .vurioButtonStyle()
                .padding(.top, 4)
            } else {
                Image(systemName: "viewfinder")
                    .font(.system(size: 48))
                    .foregroundColor(Theme.textSecondary)
                Text("Nothing to display")
                    .foregroundColor(Theme.textSecondary)
            }
            Spacer()
        }
        .frame(maxWidth: .infinity, maxHeight: .infinity)
    }

    // MARK: - Path bar

    private var pathBar: some View {
        HStack(spacing: 12) {
            if let selected = model.selectedImage {
                // PLACE-1: where it was taken, ahead of where it lives.
                if !selected.placeLabel.isEmpty {
                    HStack(spacing: 4) {
                        Image(systemName: "mappin.and.ellipse")
                            .font(.system(size: 9))
                        Text(selected.placeLabel)
                            .font(.system(size: 10, weight: .medium))
                            .lineLimit(1)
                            .truncationMode(.tail)
                    }
                    .foregroundColor(Theme.textPrimary)
                    .help(selected.placeLabel)
                    .layoutPriority(1)
                }
                Text(selected.filePath)
                    .font(.custom("Menlo", size: 9))
                    .foregroundColor(Theme.textSecondary)
                    .lineLimit(1)
                    .truncationMode(.middle)
                    .help(selected.filePath)
            }
            Spacer()
            Button(action: onClose) {
                Image(systemName: "xmark")
            }
            .buttonStyle(.vurioIcon)
            .help("Close viewer (Esc)")
        }
        .padding(.leading, 30)
        .padding(.trailing, 22)
        .padding(.vertical, 4)
    }

    // MARK: - Main image area

    private var mainImageArea: some View {
        GeometryReader { geometry in
            ZStack {
                Theme.background

                if let image = currentImage {
                    adjustedImage(image, in: geometry.size)
                        // Identity follows the displayed file, so navigating
                        // cross-fades between images (both layers animate their
                        // opacity inside the ZStack) — while the full-res swap,
                        // which keeps the same path, stays an instant in-place
                        // replacement.
                        .id(displayedImagePath)
                        .transition(.opacity)
                } else if let message = unreadableMessage {
                    VStack(spacing: 8) {
                        Image(systemName: "exclamationmark.triangle")
                            .font(.system(size: 64))
                            .foregroundColor(Theme.warning)
                        Text("File unreadable — unsupported or corrupted")
                            .foregroundColor(Theme.textPrimary)
                        Text(message)
                            .font(.caption)
                            .foregroundColor(Theme.textSecondary)
                    }
                    .transition(.opacity)
                } else if model.selectedImage != nil, !isLoadingImage {
                    VStack {
                        Image(systemName: "photo.badge.exclamationmark")
                            .font(.system(size: 64))
                            .foregroundColor(Theme.textSecondary)
                        Text("Failed to load image")
                            .foregroundColor(Theme.textSecondary)
                    }
                    .transition(.opacity)
                }

                // Loading spinner: kept mounted and opacity-driven. The
                // AppKit-backed ProgressView ignores insertion transitions,
                // which made it pop in hard instead of fading with the image.
                // `isLoadingImage` only covers fetching ONE image's bitmap,
                // which cannot start until a day fetch has produced a
                // selection. While that fetch runs there is no selection, no
                // image and no error — every branch above is false — so
                // without `model.isLoading` here the viewer opened to a
                // completely blank frame and gave no sign it was working.
                let spinnerVisible = currentImage == nil && unreadableMessage == nil
                    && (isLoadingImage || model.isLoading)
                ProgressView()
                    .controlSize(.large)
                    .opacity(spinnerVisible ? 1 : 0)
                    .animation(Self.imageFade, value: spinnerVisible)
                    .allowsHitTesting(false)
            }
            .frame(width: geometry.size.width, height: geometry.size.height)
            .clipped()
            .contentShape(Rectangle())
            .gesture(panGesture)
            .simultaneousGesture(magnifyGesture)
            // Scroll to zoom. Hit-test-transparent, so drag-to-pan and the
            // pinch gesture above are untouched.
            .overlay(
                ScrollWheelCatcher { deltaY, location, isPrecise in
                    // While painting a mask the wheel sizes the brush; the
                    // pinch and the zoom buttons still zoom.
                    if adjustments.brushLaneID != nil {
                        adjustments.scrollBrushRadius(deltaY, isPrecise: isPrecise)
                    } else {
                        zoom(by: deltaY, at: location, in: geometry.size, isPrecise: isPrecise)
                    }
                }
            )
            // Open hand over the image, grab while panning. Hit-test-transparent
            // like the scroll catcher; the arrow stays when there is no image
            // (and in crop mode, where the handles own the pointer).
            // While the ruler is armed it owns the pointer. The pan overlay
            // is removed rather than disabled: a disabled one still tracks
            // the mouse and re-asserts the arrow on every move, which would
            // wipe the ruler cursor the moment the pointer moved.
            .overlay {
                if !adjustments.isRulerMode, !adjustments.isPicking, adjustments.brushLaneID == nil,
                   !drawsGradientByDrag {
                    PanCursorOverlay(isEnabled: currentImage != nil && !adjustments.isCropEditing,
                                     isDragging: isPanning)
                }
            }
            // Unobtrusive badge while a better bitmap than the one on screen is
            // being pulled — the thumbnail placeholder waiting on its preview,
            // or the preview waiting on its full-resolution render. What is
            // already there stays visible and interactive underneath.
            .overlay(alignment: .bottomTrailing) {
                if isPlaceholderImage && isLoadingImage {
                    loadingBadge("LOADING PREVIEW")
                } else if let selected = model.selectedImage, editedRenderRequest?.filePath == selected.filePath {
                    // FULLRES-1: the chain's edit waits for this.
                    loadingBadge("APPLYING AT FULL RES")
                } else if let selected = model.selectedImage, fullResRequestFor == selected.filePath {
                    loadingBadge(ServerImageLoader.isRaw(selected.filePath) ? "DEVELOPING RAW" : "LOADING FULL RES")
                }
            }
            // FULLRES-1: when something stands in for the full-resolution
            // image, the picture says so for as long as it does.
            .overlay(alignment: .bottomLeading) {
                if let warning = fullResWarning { warningBadge(warning) }
            }
            .animation(.easeInOut(duration: 0.2), value: fullResWarning)
            .animation(.easeInOut(duration: 0.2), value: fullResRequestFor)
            .animation(.easeInOut(duration: 0.2), value: editedRenderRequest)
            .animation(.easeInOut(duration: 0.2), value: isPlaceholderImage)
            .onAppear { mainAreaSize = geometry.size }
            .onChange(of: geometry.size) { _, newSize in
                mainAreaSize = newSize
            }
        }
        .frame(maxWidth: .infinity, maxHeight: .infinity)
    }

    /// ADJ-2 (docs §6.2): the base bitmap laid out under the file's edit
    /// chain. The strip-tile placeholder is already edited pixels, so it is
    /// shown as is. In crop mode the whole rotated canvas is fitted, nothing
    /// is clipped, and the crop editor sits on top; zoom and pan are parked.
    /// The straighten ruler, when armed, lies above everything — including
    /// the crop editor — so a drag always draws a line and never moves the
    /// crop. It needs no crop mode of its own: it is a Rotate sub-tool.
    @ViewBuilder
    private func adjustedImage(_ image: NSImage, in area: CGSize) -> some View {
        // CHAIN-1 (docs §5.4): an edited file (or one being cropped, or the
        // before view) shows the server's frame; an un-edited one the base
        // bitmap, fitted. The strip-tile placeholder is shown as is.
        let frame = (adjustments.usesServerFrame && !isPlaceholderImage) ? adjustments.preview.frame : nil
        let editing = adjustments.isCropEditing && !isPlaceholderImage && frame != nil
        // FULLRES-1: at rest a chain's look is the held full size (or what
        // was up before the edit, until that lands); the live frame only
        // while something is being dragged or edited in place.
        let held = restingImage
        return ZStack(alignment: .topLeading) {
            if let frame, let layout = AdjustmentLayout.compute(frame: frame.size, area: area,
                                                                crop: adjustments.crop?.rect ?? .full,
                                                                editing: editing) {
                // The held picture may predate a crop or rotation in the
                // edit, so it is fitted by its own shape.
                let shownLayout = held.flatMap {
                    AdjustmentLayout.compute(frame: $0.pixelDimensions ?? $0.size, area: area, editing: false)
                } ?? layout
                Image(nsImage: held ?? frame.image)
                    .resizable()
                    // The picture is replaced in one step. Inside an
                    // animation (the badge's fade) a new bitmap cross-fades
                    // with the old one, and two half-transparent copies of
                    // the same look over the dark background show as a
                    // blink when the full size takes over from its preview.
                    .transaction { $0.animation = nil }
                    .frame(width: shownLayout.frameSize.width, height: shownLayout.frameSize.height)
                    .frame(width: area.width, height: area.height)
                    .scaleEffect(editing ? 1 : scale)
                    .offset(editing ? .zero : panOffset)
                clipOverlay(width: shownLayout.frameSize.width, height: shownLayout.frameSize.height)
                    .frame(width: area.width, height: area.height)
                    .scaleEffect(editing ? 1 : scale)
                    .offset(editing ? .zero : panOffset)

                if editing, let cropTool = adjustments.crop {
                    CropOverlay(layout: layout, rect: cropTool.rect,
                                lockedAspect: cropTool.lockedAspect(turnedBase: adjustments.turnedBase),
                                onChange: { rect in adjustments.setCropRect(rect) },
                                onEnded: { adjustments.commitCrop() })
                        .frame(width: area.width, height: area.height)
                }

                // While Perspective is dragged: the photo's grid, warped as
                // the frame is, following zoom and pan like the picture.
                if !editing, adjustments.showsPerspectiveGrid {
                    PerspectiveGridOverlay(frame: frame, layout: layout)
                        .frame(width: area.width, height: area.height)
                        .scaleEffect(scale)
                        .offset(panOffset)
                }

                // CHAIN-4 (docs §9.2): the selected lane's gradient pins,
                // at fit zoom only (the frame is drawn un-zoomed there).
                // The lane is the selected one, or the one the selected
                // tool sits in. With the lane itself selected, a drag on
                // the picture draws the gradient afresh.
                if !editing, isFitZoom, let lane = gradientLane,
                   let maskTool = adjustments.maskTool(for: lane.id),
                   let found = adjustments.document.lane(lane.id) {
                    MaskPinOverlay(tool: maskTool, frame: frame, layout: layout,
                                   colour: AdjustmentsViewModel.laneColor(found.laneIndex),
                                   inverted: lane.mask.invert,
                                   drawsByDrag: drawsGradientByDrag,
                                   onChange: { interactive in
                                       adjustments.laneMaskChanged(lane.id, label: "Mask pins", interactive: interactive)
                                   })
                        .frame(width: area.width, height: area.height)
                        .offset(panOffset)
                }
                // CHAIN-7c: the brush mask's paint surface, at any zoom.
                if !editing, let laneID = adjustments.brushLaneID,
                   let brushTool = adjustments.maskTool(for: laneID),
                   let found = adjustments.document.lane(laneID) {
                    BrushOverlay(tool: brushTool, frame: frame, layout: layout,
                                 area: area, zoom: scale, pan: panOffset,
                                 radius: adjustments.brushRadius, erase: adjustments.brushErase,
                                 colour: AdjustmentsViewModel.laneColor(found.laneIndex),
                                 onChange: { interactive in
                                     adjustments.laneMaskChanged(laneID, label: adjustments.brushErase ? "Erase brush stroke" : "Brush stroke",
                                                                 interactive: interactive)
                                 })
                        .frame(width: area.width, height: area.height)
                }
            } else {
                // No frame yet: the held full size if there is one.
                let shown = held ?? image
                Image(nsImage: shown)
                    .resizable()
                    .transaction { $0.animation = nil }
                    .aspectRatio(contentMode: .fit)
                    .frame(width: area.width, height: area.height)
                    .scaleEffect(scale)
                    .offset(panOffset)
                if shown.size.width > 0, shown.size.height > 0 {
                    let fit = min(area.width / shown.size.width, area.height / shown.size.height)
                    clipOverlay(width: shown.size.width * fit, height: shown.size.height * fit)
                        .frame(width: area.width, height: area.height)
                        .scaleEffect(scale)
                        .offset(panOffset)
                }
            }

            if adjustments.isRulerMode, !isPlaceholderImage {
                RulerOverlay(onRuler: { a, b in adjustments.applyRuler(from: a, to: b) })
                    .frame(width: area.width, height: area.height)
            }
            // The eyedropper: one click on the picture, wherever it is
            // zoomed or panned to.
            if adjustments.isPicking, !isPlaceholderImage {
                let basePoint: (CGPoint) -> CGPoint? = { q in
                    let layout = frame.flatMap { AdjustmentLayout.compute(frame: $0.size, area: area, editing: false) }
                    return PickOverlay.basePoint(at: q, area: area, zoom: scale, pan: panOffset,
                                                 frame: frame, layout: layout, imageSize: image.size)
                }
                PickOverlay(onPick: { q in
                                guard let base = basePoint(q) else { return }
                                Task { await adjustments.pick(at: base) }
                            },
                            // Press and drag (Color Mixer): the colour under
                            // the press, then the travel while held.
                            onPress: adjustments.isPickDragTool ? { q in
                                guard let base = basePoint(q) else { return }
                                Task { await adjustments.beginPickDrag(at: base, origin: q) }
                            } : nil,
                            onDrag: { adjustments.updatePickDrag(travel: $0) },
                            onRelease: { adjustments.endPickDrag() },
                            drag: adjustments.pickDrag)
                .frame(width: area.width, height: area.height)
            }
        }
        .frame(width: area.width, height: area.height)
    }

    private func loadingBadge(_ text: String) -> some View {
        HStack(spacing: 6) {
            ProgressView()
                .controlSize(.small)
            Text(text)
                .font(.custom("Menlo", size: 9))
                .fontWeight(.bold)
                .foregroundColor(Theme.textSecondary)
        }
        .padding(.horizontal, 10)
        .padding(.vertical, 5)
        .background(Capsule().fill(Theme.surfaceElevated.opacity(0.9)))
        .overlay(Capsule().stroke(Theme.border, lineWidth: 1))
        .padding(12)
        .allowsHitTesting(false)
        .transition(.opacity)
    }

    private func warningBadge(_ text: String) -> some View {
        HStack(spacing: 6) {
            Image(systemName: "exclamationmark.triangle.fill")
                .font(.system(size: 9))
                .foregroundColor(Theme.warning)
            Text(text)
                .font(.custom("Menlo", size: 9))
                .fontWeight(.bold)
                .foregroundColor(Theme.warning)
        }
        .padding(.horizontal, 10)
        .padding(.vertical, 5)
        .background(Capsule().fill(Theme.surfaceElevated.opacity(0.9)))
        .overlay(Capsule().stroke(Theme.warning.opacity(0.6), lineWidth: 1))
        .padding(12)
        .allowsHitTesting(false)
        .transition(.opacity)
    }

    private var isFitZoom: Bool { abs(scale - 1) < 0.001 }

    /// The lane whose linear or radial gradient is shown on the picture:
    /// the selected lane, or the innermost lane around the selected tool.
    private var gradientLane: Lane? {
        adjustments.gradientLaneID.flatMap { adjustments.document.lane($0)?.lane }
    }

    /// True while a drag on the picture draws the selected lane's gradient
    /// and does not pan: the lane itself is selected, at fit zoom, outside
    /// crop, ruler, picker and brush.
    private var drawsGradientByDrag: Bool {
        guard isFitZoom, !adjustments.isCropEditing, !adjustments.isRulerMode, !adjustments.isPicking,
              adjustments.brushLaneID == nil, let lane = gradientLane else { return false }
        return lane.id == adjustments.selectedNodeID
    }

    private var panGesture: some Gesture {
        // Zero minimum distance so the grab cursor lands on mouse-down rather
        // than after the first few points of travel; a plain click then
        // starts and ends a pan of zero translation, which moves nothing.
        DragGesture(minimumDistance: 0)
            .onChanged { value in
                guard !adjustments.isCropEditing, !adjustments.isRulerMode, !adjustments.isPicking, adjustments.brushLaneID == nil else { return }
                isPanning = true
                panOffset = CGSize(
                    width: panBase.width + value.translation.width,
                    height: panBase.height + value.translation.height
                )
            }
            .onEnded { _ in
                isPanning = false
                panBase = panOffset
            }
    }

    private var magnifyGesture: some Gesture {
        MagnificationGesture()
            .onChanged { value in
                guard !adjustments.isCropEditing, !adjustments.isRulerMode else { return }
                scale = clampScale(gestureScaleBase * value.magnitude)
            }
            .onEnded { _ in
                gestureScaleBase = scale
            }
    }

    // MARK: - Control bar

    /// Floating pill of transform controls under the image, styled like the
    /// VU search row and the loading badge (surface fill, hairline border).
    /// Icon buttons share `VurioIconButtonStyle` with the close button; the
    /// eject/restore disk is the same red/green disk the BINNED cards use, so
    /// the action reads identically in both places.
    private var controlBar: some View {
        HStack(spacing: 2) {
            let hasImage = currentImage != nil
            zoomButton("minus.magnifyingglass", help: "Zoom out (hold to keep zooming)",
                       direction: .outward)
                .disabled(!hasImage)
            zoomButton("plus.magnifyingglass", help: "Zoom in (hold to keep zooming)",
                       direction: .inward)
                .disabled(!hasImage)
            controlButton("arrow.down.right.and.arrow.up.left", help: "Fit to window") {
                withAnimation(Self.imageFade) { resetTransform() }
            }
            .disabled(!hasImage)
            controlButton("1.magnifyingglass", help: "Actual size (1:1 pixels)") {
                withAnimation(Self.zoomStep) { zoomToActualSize() }
            }
                .disabled(!hasImage || isPlaceholderImage)

            controlDivider

            // ADJ-2 (decision 5): same buttons, but a press is now a saved
            // quarter turn through the Rotate tool.
            controlButton("rotate.left", help: "Rotate left (saved with the image)") {
                withAnimation(.easeInOut(duration: 0.2)) { adjustments.turn(by: -1) }
            }
            .disabled(!hasImage || isPlaceholderImage || !adjustments.isAvailable)
            controlButton("rotate.right", help: "Rotate right (saved with the image)") {
                withAnimation(.easeInOut(duration: 0.2)) { adjustments.turn(by: 1) }
            }
            .disabled(!hasImage || isPlaceholderImage || !adjustments.isAvailable)

            controlDivider

            // EXPORT-1: one click writes a new file with the saved export
            // settings (⇧⌘E); the settings float above the button on hover.
            ExportButton(paths: { adjustments.batchTargets },
                         what: adjustments.isBatch ? "the \(adjustments.batchPaths.count) selected photos" : "this photo",
                         prepare: { await adjustments.flushPendingCommit() })
                .disabled(!hasImage || isPlaceholderImage || !adjustments.isAvailable)
        }
        .padding(.horizontal, 6)
        .padding(.vertical, 4)
        .background(Capsule().fill(Theme.surface.opacity(0.5)))
        .overlay(Capsule().stroke(Theme.border, lineWidth: 1))
        .padding(.vertical, 10)
        .frame(maxWidth: .infinity)
    }

    /// A zoom button that keeps zooming while held. The press drives a ramp
    /// rather than a step, so a click and a long hold are one continuous
    /// motion. Mouse-down is what starts it, so the button's own action only
    /// has to cover an activation that never touched the mouse — Full Keyboard
    /// Access, VoiceOver — which sends no drag for the gesture to see.
    private func zoomButton(_ symbol: String, help: String,
                            direction: ZoomRamp.Direction) -> some View {
        controlButton(symbol, help: help) { tapZoom(direction) }
            .simultaneousGesture(
                // Zero minimum distance: the zoom must start on mouse-down,
                // and a press that never moves is still a press.
                DragGesture(minimumDistance: 0)
                    .onChanged { _ in beginZoom(direction) }
                    .onEnded { _ in releaseZoom() }
            )
    }

    /// EXPORT-1: what ⇧⌘E and the chain menu's Export do. Without a usable
    /// folder the button on the control bar explains; here a message does.
    private func exportNow() {
        if !ExportCenter.shared.export(adjustments.batchTargets, prepare: { await adjustments.flushPendingCommit() }),
           !ExportCenter.shared.folderReady {
            MessageCenter.shared.post("Choose an export folder first: the settings icon on the export button")
        }
    }

    private func controlButton(_ symbol: String, help: String,
                               action: @escaping () -> Void) -> some View {
        Button(action: action) {
            Image(systemName: symbol)
        }
        .buttonStyle(.vurioIcon)
        .help(help)
    }

    /// Hairline group separator inside the pill; the system Divider draws
    /// too light against the dark surface.
    private var controlDivider: some View {
        Rectangle()
            .fill(Theme.borderActive.opacity(0.6))
            .frame(width: 1, height: 16)
            .padding(.horizontal, 4)
    }

    /// Eject or restore the photo on screen (Delete, forward Delete). Edits still on their way are saved first, since an eject
    /// moves the file. When an eject leaves nothing that is not ejected in
    /// the strip, the viewer closes.
    private func ejectOrRestoreSelected() {
        guard let selected = model.selectedImage else { return }
        if selected.isEjected {
            model.restoreAndSelect(selected.id)
            return
        }
        Task {
            await adjustments.flushPendingCommit()
            if model.ejectSelected() == false { onClose() }
        }
    }

    // MARK: - Thumbnail strip

    private func applyScrollTarget(_ target: ViewerViewModel.ScrollTarget?, proxy: ScrollViewProxy) {
        guard let target else { return }
        func scrollNow() {
            if target.animated {
                withAnimation(.easeOut(duration: 0.15)) {
                    proxy.scrollTo(target.id, anchor: target.anchor)
                }
            } else {
                proxy.scrollTo(target.id, anchor: target.anchor)
            }
        }
        // Applied on the next runloop turn so freshly (pre)pended/rebuilt
        // items are laid out before the scroll is restored.
        DispatchQueue.main.async {
            scrollNow()
            model.scrollTarget = nil
        }
        // One tick is not always enough on a freshly (re)mounted strip: with
        // a lot of content ahead of the target (a big day, or lopsided
        // neighbor days) the LazyHStack's document geometry is still settling
        // and the scrollTo above silently resolves short. Arrow-key
        // navigation never hits this because the strip has settled by then.
        // Re-issue the scroll a couple more times — idempotent when the first
        // attempt landed right — bailing if the selection has since moved so
        // a late retry can't stomp a newer position.
        if target.anchor == .center {
            for delay in [0.08, 0.25] {
                DispatchQueue.main.asyncAfter(deadline: .now() + delay) {
                    guard target.id == model.selectedID else { return }
                    scrollNow()
                }
            }
        }
    }

    private var thumbnailStrip: some View {
        ScrollViewReader { proxy in
            // Native indicator off: the custom hover scrollbar below sizes its
            // thumb against the FULL timeline (including not-yet-loaded days),
            // which the native one cannot do.
            ScrollView(.horizontal, showsIndicators: false) {
                LazyHStack(alignment: .center, spacing: 12) {
                    // The strip's frame is already on screen by now, so an
                    // empty one reads as "this day has no images" rather than
                    // "the images are still coming". Skeletons say which.
                    if model.isLoading && model.items.isEmpty {
                        ForEach(0..<10, id: \.self) { index in
                            stripSkeletonTile(index: index)
                        }
                    }

                    if model.canLoadNewer {
                        ProgressView()
                            .frame(width: stripTileHeight, height: stripTileHeight)
                            .background(Theme.surface.opacity(0.5))
                            .cornerRadius(8)
                            .id(model.newerSentinelID)
                            .onAppear { Task { await model.loadNewer() } }
                    }

                    ForEach(model.items) { item in
                        switch item {
                        case .stamp(let day):
                            dayStamp(day)
                        case .image(let image):
                            stripTile(image)
                        case .tail(let day):
                            dayTail(day)
                        }
                    }

                    if model.canLoadOlder {
                        ProgressView()
                            .frame(width: stripTileHeight, height: stripTileHeight)
                            .background(Theme.surface.opacity(0.5))
                            .cornerRadius(8)
                            .id(model.olderSentinelID)
                            .onAppear { Task { await model.loadOlder() } }
                    }
                }
                .padding(.vertical, 14)
                .padding(.horizontal, 12)
            }
            .hoverHorizontalScrollbar(totalUnits: model.scrollbarUnits.total,
                                      loadedUnits: model.scrollbarUnits.loaded,
                                      leadingUnits: model.scrollbarUnits.leading)
            .onChange(of: model.scrollTarget) { _, target in
                applyScrollTarget(target, proxy: proxy)
            }
            // `load()` resets `items` to [] synchronously (unmounting this
            // whole ScrollViewReader — the strip is behind `if model.items
            // .isEmpty`), then repopulates it once the fetch resolves and sets
            // `scrollTarget` in the same synchronous step. That means this
            // instance's `.onChange` baseline captures the new target as its
            // STARTING value on (re)appear, so onChange never fires for it —
            // the strip opens with the selection out of view, correct only
            // once a later navigation actually changes scrollTarget. Applying
            // whatever target is already pending as soon as the strip
            // (re)mounts catches that first one too.
            .onAppear {
                applyScrollTarget(model.scrollTarget, proxy: proxy)
            }
        }
        .frame(height: 118 + strip.extraHeight(for: .viewer)) // STRIP-1: only the tile band grows
        .frame(maxWidth: .infinity)
        .onGeometryChange(for: CGRect.self) { $0.frame(in: .global) } action: { stripWatch.stripFrame = $0 }
        .background(
            RoundedRectangle(cornerRadius: 12)
                .fill(Theme.surface.opacity(0.5))
        )
        .overlay(
            RoundedRectangle(cornerRadius: 12)
                .stroke(Theme.border, lineWidth: 1)
        )
        // STRIP-1: one grip, just outside the TOP border. The strip is
        // pinned above the status bar, so its bottom edge cannot move — a
        // drag there only fought the pointer. The 12 pt inside the bottom
        // edge belong to the hover scrollbar band anyway.
        .stripResizeGrips(panel: .viewer, rowIndex: 0, outset: true, edges: [.top])
        .padding(.horizontal, 30)
        // Clears the bottom status bar the viewer underlaps (~30pt): with the
        // old 12pt the strip's bottom edge — where the hover scrollbar lives —
        // rendered hidden beneath it.
        .padding(.bottom, 42)
    }

    /// Placeholder tile standing in for a thumbnail that has not arrived.
    /// Same size and corner radius as a real strip tile, so the strip does
    /// not reflow when the images land.
    private func stripSkeletonTile(index: Int) -> some View {
        RoundedRectangle(cornerRadius: 8)
            .fill(Theme.surfaceElevated)
            .frame(width: stripTileHeight, height: stripTileHeight)
            .opacity(skeletonPulse ? 0.35 : 0.85)
            .animation(
                .easeInOut(duration: 0.9)
                    .repeatForever(autoreverses: true)
                    .delay(Double(index) * 0.07),
                value: skeletonPulse
            )
            .onAppear { skeletonPulse = true }
            .allowsHitTesting(false)
    }

    /// Vertical DSEG7 day separator between the timeline's day sections.
    private func dayStamp(_ day: String) -> some View {
        DateStampLabel(text: day) // STAMP-1: shared default size, both surfaces match
            .fixedSize()
            .rotationEffect(.degrees(-90))
            .frame(width: 24, height: 90)
    }

    /// The end of a day's stretch: the tile for the day's folded ejected
    /// photos (a click restores them all, its corner unfolds them) and the
    /// control that folds the ejected photos still in the strip. The same
    /// two as at the tail of a VU day reel.
    @ViewBuilder
    private func dayTail(_ day: String) -> some View {
        let tail = model.ejectTail(of: day)
        let busyHere = model.foldBusyDay == day
        if tail.folded > 0 {
            FoldedEjectedTile(count: tail.folded, size: stripTileHeight,
                              isRestoring: model.isRestoringFolded && busyHere,
                              isDisabled: model.isFolding || model.isRestoringFolded,
                              onRestore: { model.restoreFolded(day: day) },
                              onUnfold: model.canChangeFold ? { model.setFold(day: day, folded: false) } : nil)
        }
        if tail.unfolded > 0 {
            EjectFoldControl(count: tail.unfolded, height: stripTileHeight,
                             isFolding: model.isFolding && busyHere,
                             isDisabled: model.isFolding || model.isRestoringFolded,
                             onFold: { model.setFold(day: day, folded: true) })
        }
    }

    /// A strip tile's own eject button. Edits still on their way are saved
    /// first, since an eject moves the file; the viewer closes when nothing
    /// that is not ejected is left.
    private func ejectFromStrip(_ id: String) {
        Task {
            await adjustments.flushPendingCommit()
            if model.eject(id) == false { onClose() }
        }
    }

    private func stripTile(_ image: ViewerImage) -> some View {
        let isSelected = image.id == model.selectedID
        let inSelection = model.selection.contains(image.id)
        let tile = ThumbnailGeometry.tileSize(height: stripTileHeight,
                                              displayWidth: image.displayWidth,
                                              displayHeight: image.displayHeight)
        return ThumbnailView(
            filePath: image.filePath,
            size: tile,
            cachedThumbnailPath: image.cachedThumbnailPath,
            cachedThumbnails: image.cachedThumbnails,
            requestSize: ServerImageLoader.tileAssetSize,
            renderRevision: Int(image.renderRevision)
        )
        .frame(width: tile.width, height: tile.height)
        .cornerRadius(8)
        .opacity(image.isEjected ? 0.3 : 1.0)
        // The tile of the photo in view reports where it is; a tile the
        // lazy strip has let go reports that it is gone.
        .background {
            if isSelected {
                GeometryReader { geo in
                    Color.clear
                        .onChange(of: geo.frame(in: .global), initial: true) { _, frame in
                            stripWatch.selected = (image.id, frame)
                        }
                        .onDisappear {
                            if stripWatch.selected?.id == image.id { stripWatch.selected = nil }
                        }
                }
            }
        }
        .overlay(
            RoundedRectangle(cornerRadius: 8)
                .stroke(
                    isSelected ? Theme.textAccent : (image.isEjected ? Theme.error : Theme.border),
                    lineWidth: isSelected ? 3 : (image.isEjected ? 2 : 1)
                )
        )
        // CHAIN-7d: a tile in the multi-selection carries a second ring and
        // a check badge; the current photo keeps its accent ring.
        .overlay(alignment: .topTrailing) {
            if inSelection {
                Image(systemName: "checkmark.circle.fill")
                    .font(.system(size: 12, weight: .semibold))
                    .foregroundStyle(Color.white, Theme.success)
                    .padding(4)
            }
        }
        .overlay {
            if inSelection {
                RoundedRectangle(cornerRadius: 8)
                    .inset(by: isSelected ? 3 : 1)
                    .stroke(Theme.success, lineWidth: 2)
            }
        }
        // An ejected photo offers to come back: a click anywhere on its
        // tile restores it and then shows it.
        .overlay {
            if image.isEjected {
                Group {
                    if model.restoringIDs.contains(image.id) {
                        ProgressView().controlSize(.small)
                    } else {
                        CustomRestoreShape()
                            .stroke(style: StrokeStyle(lineWidth: 1.5, lineCap: .round, lineJoin: .round))
                            .frame(width: 12, height: 12)
                            .foregroundColor(Theme.textPrimary)
                    }
                }
                .frame(width: 26, height: 26)
                .background(
                    Circle()
                        .fill(Theme.success.opacity(0.85))
                        .shadow(color: .black.opacity(0.6), radius: 4, x: 0, y: 3)
                )
                .overlay(Circle().stroke(Color.black.opacity(0.6), lineWidth: 0.5))
                .allowsHitTesting(false)
            }
        }
        .help(image.isEjected ? "Ejected. Click to restore and show it" : "")
        .contentShape(Rectangle())
        .onTapGesture {
            if image.isEjected {
                model.restoreAndSelect(image.id)
                return
            }
            let mods = NSEvent.modifierFlags
            if mods.contains(.shift) {
                // ⇧: from the anchor to here; with ⌘ too, added to what
                // is selected.
                model.extendSelection(to: image.id, adding: mods.contains(.command))
            } else if mods.contains(.command) {
                model.toggleSelection(image.id)
            } else {
                // A plain click is a single selection again.
                model.selectOnly(image.id)
            }
        }
        // Under the pointer a photo offers its eject, as a VU tile does.
        .overlay(alignment: .topTrailing) {
            if !image.isEjected, hoveredStripID == image.id || ejectHoveredStripID == image.id {
                let onButton = ejectHoveredStripID == image.id
                Button(action: { ejectFromStrip(image.id) }) {
                    CustomEjectShape()
                        .stroke(style: StrokeStyle(lineWidth: 1.5, lineCap: .round, lineJoin: .round))
                        .frame(width: 10, height: 10)
                        .frame(width: 20, height: 20)
                        .foregroundColor(Theme.textPrimary)
                        .background(
                            Circle()
                                .fill(onButton ? Theme.error : Theme.error.opacity(0.8))
                                .shadow(color: .black.opacity(0.6), radius: 4, x: 0, y: 3)
                        )
                        .overlay(Circle().stroke(Color.black.opacity(0.6), lineWidth: 0.5))
                        .contentShape(Circle())
                }
                .buttonStyle(.plain)
                .offset(x: 8, y: -8)
                .onHover { hovering in
                    if hovering { ejectHoveredStripID = image.id }
                    else if ejectHoveredStripID == image.id { ejectHoveredStripID = nil }
                }
                .help("Eject this photo")
            }
        }
        .onHover { hovering in
            if hovering { hoveredStripID = image.id }
            else if hoveredStripID == image.id { hoveredStripID = nil }
        }
    }

    // MARK: - Keyboard

    /// Hidden buttons carrying the shortcuts. Mounted only while this viewer
    /// is the slid-in one on the frontmost tab — the view itself stays alive
    /// (parked offscreen) otherwise and must not swallow keys meant for
    /// VU/BINNED.
    @ViewBuilder
    private var keyboardShortcuts: some View {
        if isActive {
            Group {
                // ADJ-2: Esc cancels a readout edit first, then disarms the
                // ruler, then leaves crop mode, and only then closes the viewer.
                Button("") {
                    if adjustments.isEditingReadout {
                        adjustments.isEditingReadout = false
                    } else if adjustments.isBrushMode {
                        adjustments.setBrushMode(false)
                    } else if adjustments.isPicking {
                        adjustments.cancelPick()
                    } else if adjustments.isRulerMode {
                        adjustments.isRulerMode = false
                    } else if adjustments.isCropEditing {
                        adjustments.exitCropEditing()
                    } else if !model.selection.isEmpty {
                        model.clearSelection()
                    } else {
                        onClose()
                    }
                }
                    .keyboardShortcut(.escape, modifiers: [])
                    .hidden()
                // CHAIN-7d: select every tile in the strip.
                // A text field being typed in keeps its own ⌘A, ⌘Z and ⇧⌘Z
                // (seen in the trial app 2026-12-27: ⌘A in a condition
                // field selected every photo in the strip).
                Button("") {
                    if let editor = Self.textBeingEdited { editor.selectAll(nil) } else { model.selectAll() }
                }
                    .keyboardShortcut("a", modifiers: [.command])
                    .hidden()
                Button("") { adjustments.isCollapsed.toggle() }
                    .keyboardShortcut("a", modifiers: [.command, .option])
                    .hidden()
                // CHAIN-1 (docs §9.2): history and node shortcuts.
                Button("") {
                    if let editor = Self.textBeingEdited { editor.undoManager?.undo() } else { adjustments.undo() }
                }
                    .keyboardShortcut("z", modifiers: [.command])
                    .hidden()
                Button("") {
                    if let editor = Self.textBeingEdited { editor.undoManager?.redo() } else { adjustments.redo() }
                }
                    .keyboardShortcut("z", modifiers: [.command, .shift])
                    .hidden()
                if currentImage != nil && !isPlaceholderImage && adjustments.isAvailable {
                    Button("") { exportNow() }
                        .keyboardShortcut("e", modifiers: [.command, .shift])
                        .hidden()
                }
                if adjustments.selectedNodeID != nil, !adjustments.isFullResPending {
                    // The selection is read when the key fires, not when
                    // this body was built: a row clicked just before ⌘⌫
                    // must be the row that goes (seen 2026-10-12: a lane
                    // removed in place of the node clicked after it).
                    Button("") { if let id = adjustments.selectedNodeID { adjustments.removeNode(id) } }
                        .keyboardShortcut(.delete, modifiers: [.command])
                        .hidden()
                    Button("") { if let id = adjustments.selectedNodeID { adjustments.duplicateNode(id) } }
                        .keyboardShortcut("d", modifiers: [.command])
                        .hidden()
                    Button("") { if let id = adjustments.selectedNodeID { adjustments.toggleNodeEnabled(id) } }
                        .keyboardShortcut("e", modifiers: [.command])
                        .hidden()
                    Button("") { if let id = adjustments.selectedNodeID { adjustments.moveNode(id, by: -1) } }
                        .keyboardShortcut(.upArrow, modifiers: [.option])
                        .hidden()
                    Button("") { if let id = adjustments.selectedNodeID { adjustments.moveNode(id, by: 1) } }
                        .keyboardShortcut(.downArrow, modifiers: [.option])
                        .hidden()
                }
                if adjustments.isCropEditing {
                    Button("") { adjustments.exitCropEditing() }
                        .keyboardShortcut(.return, modifiers: [])
                        .hidden()
                }
                if !model.items.isEmpty {
                    Button("") { model.selectPrevious() }
                        .keyboardShortcut(.leftArrow, modifiers: [])
                        .hidden()
                    Button("") { model.selectNext() }
                        .keyboardShortcut(.rightArrow, modifiers: [])
                        .hidden()
                    // ⇧-arrow selects the photos it passes, ⇧⌘-arrow to
                    // the first or the last, as a list does on a Mac. A
                    // text field being typed in keeps its own.
                    Button("") { Self.textBeingEdited?.moveLeftAndModifySelection(nil) ?? model.extendPrevious() }
                        .keyboardShortcut(.leftArrow, modifiers: [.shift])
                        .hidden()
                    Button("") { Self.textBeingEdited?.moveRightAndModifySelection(nil) ?? model.extendNext() }
                        .keyboardShortcut(.rightArrow, modifiers: [.shift])
                        .hidden()
                    Button("") { Self.textBeingEdited?.moveToBeginningOfLineAndModifySelection(nil) ?? model.extendToStart() }
                        .keyboardShortcut(.leftArrow, modifiers: [.shift, .command])
                        .hidden()
                    Button("") { Self.textBeingEdited?.moveToEndOfLineAndModifySelection(nil) ?? model.extendToEnd() }
                        .keyboardShortcut(.rightArrow, modifiers: [.shift, .command])
                        .hidden()
                    if model.selectedImage != nil {
                        Button("") { ejectOrRestoreSelected() }
                            .keyboardShortcut(.delete, modifiers: [])
                            .hidden()
                        Button("") { ejectOrRestoreSelected() }
                            .keyboardShortcut(.deleteForward, modifiers: [])
                            .hidden()
                    }
                }
            }
        }
    }

    // MARK: - Transforms

    private func clampScale(_ value: CGFloat) -> CGFloat {
        min(max(value, minScale), maxScale)
    }

    private func setScale(_ value: CGFloat) {
        scale = clampScale(value)
        gestureScaleBase = scale
    }

    /// Starts (or restarts) the held-button zoom. Idempotent: a press sends a
    /// stream of drag changes, and only the first one means anything.
    private func beginZoom(_ direction: ZoomRamp.Direction) {
        guard !zoomHold.isHeld, currentImage != nil else { return }
        let hold = zoomHold
        hold.isHeld = true
        hold.isReleased = false
        hold.task?.cancel()

        let start = scale
        let began = Date()
        hold.task = Task { @MainActor in
            while !Task.isCancelled {
                let elapsed = Date().timeIntervalSince(began)
                let next = ZoomRamp.scale(from: start, direction: direction, elapsed: elapsed,
                                          minScale: minScale, maxScale: maxScale)
                // Set straight, with no implicit animation: the ramp already
                // IS the animation, a new value every frame. Wrapping it would
                // put an interpolation behind an interpolation and lag the
                // image a fixed distance behind the button.
                setScale(next)
                if ZoomRamp.isFinished(elapsed: elapsed, isReleased: hold.isReleased, scale: next,
                                       direction: direction,
                                       minScale: minScale, maxScale: maxScale) { break }
                try? await Task.sleep(nanoseconds: UInt64(ZoomRamp.frameInterval * 1_000_000_000))
            }
            hold.task = nil
        }
    }

    /// Mouse-up. The ramp is not cut here: it runs on until the press is worth
    /// a full tap step, so a quick click still glides its 1.5x instead of
    /// snapping a few pixels and stopping.
    private func releaseZoom() {
        zoomHold.isReleased = true
        zoomHold.isHeld = false
    }

    /// One step, for an activation with no press behind it. A mouse click
    /// arrives here too — on mouse-up, with its own ramp still settling — and
    /// that ramp being alive is exactly what marks the click as already
    /// handled, so it must not zoom a second time.
    private func tapZoom(_ direction: ZoomRamp.Direction) {
        guard zoomHold.task == nil else { return }
        beginZoom(direction)
        releaseZoom()
    }

    private func cancelZoom() {
        zoomHold.task?.cancel()
        zoomHold.task = nil
        zoomHold.isHeld = false
        zoomHold.isReleased = true
    }

    /// Scroll-wheel zoom about the pointer: the pixel under the cursor stays
    /// under the cursor, which is what makes a wheel usable for framing a
    /// detail — zooming about the centre walks the subject off screen and
    /// leaves the user dragging it back. The geometry lives in ScrollZoom,
    /// where it can be tested; this only commits the result, including the
    /// gesture bases, so a drag or pinch started next carries on from here.
    private func zoom(by deltaY: CGFloat, at location: CGPoint, in size: CGSize,
                      isPrecise: Bool) {
        guard currentImage != nil, !adjustments.isCropEditing,
              let step = ScrollZoom.step(scale: scale,
                                         panOffset: panOffset,
                                         deltaY: deltaY,
                                         at: location,
                                         in: size,
                                         isPrecise: isPrecise,
                                         minScale: minScale,
                                         maxScale: maxScale)
        else { return }
        // A trackpad sends a stream of tiny deltas that is already smooth;
        // a mouse wheel sends a few large notches, and each one lands as a
        // visible jump unless it is glided. Anchoring survives either way —
        // scale and pan animate together, so the point under the cursor is
        // held for every frame in between, not just at the ends.
        withAnimation(isPrecise ? nil : .easeOut(duration: 0.12)) {
            panOffset = step.panOffset
            panBase = step.panOffset
            scale = step.scale
            gestureScaleBase = step.scale
        }
    }

    /// STATE-1: the photograph on show and how it is shown are remembered.
    /// Apart from `body`, which is at the type checker's limit.
    private var sessionWatch: some View {
        Color.clear
            .onChange(of: scale) { _, _ in rememberSession() }
            .onChange(of: panOffset) { _, _ in rememberSession() }
            .onChange(of: adjustments.selectedNodeID) { _, _ in rememberSession() }
            .onChange(of: adjustments.expandedGroups) { _, _ in rememberSession() }
    }

    /// STATE-1: the zoom and pan a restored photograph was left at, once its
    /// picture is on screen.
    private func applyRestoredZoom(for filePath: String) {
        guard let restore = restoreZoom, restore.filePath == filePath else { return }
        restoreZoom = nil
        if restore.scale != 1 || restore.panX != 0 || restore.panY != 0 {
            scale = clampScale(CGFloat(restore.scale))
            gestureScaleBase = scale
            panOffset = CGSize(width: restore.panX, height: restore.panY)
            panBase = panOffset
        }
        rememberSession()
    }

    /// STATE-1: records the photograph on show, the strip's selection, zoom
    /// and pan, and the panel's open step. Nothing while a restore is still
    /// being put back: the values on the way would replace the ones kept.
    private func rememberSession() {
        let tab = self.tab
        guard request != nil else {
            SessionState.shared.update { if $0.viewer?.tab == tab { $0.viewer = nil } }
            return
        }
        guard restoreZoom == nil, restorePanel == nil, let image = model.selectedImage else { return }
        let ownChain = adjustments.filePath == image.filePath
        let viewer = SessionSnapshot.Viewer(
            tab: tab,
            filePath: image.filePath,
            key: model.sessionKey(ofFile: image.filePath),
            selection: model.selectionPaths,
            scale: Double(scale), panX: Double(panOffset.width), panY: Double(panOffset.height),
            selectedNode: ownChain ? adjustments.selectedNodeID : nil,
            expandedGroups: ownChain ? adjustments.expandedGroups.sorted() : [])
        SessionState.shared.update { $0.viewer = viewer }
    }

    private func resetTransform() {
        scale = 1.0
        gestureScaleBase = 1.0
        panOffset = .zero
        panBase = .zero
    }

    /// 1:1 pixel zoom: scale so one image pixel maps to one point of the fitted
    /// (aspect-fit) layout, using the bitmap's pixel dimensions.
    private func zoomToActualSize() {
        // Meaningless against the thumbnail placeholder — its pixel dimensions
        // are the tile's, not the photo's, so "1:1" would land nowhere near it.
        guard !isPlaceholderImage,
              let image = currentImage, mainAreaSize.width > 0, mainAreaSize.height > 0 else { return }
        if adjustments.usesServerFrame, let frame = adjustments.preview.frame,
           let layout = AdjustmentLayout.compute(frame: frame.size, area: mainAreaSize, editing: false),
           frame.displaySize.width > 0 {
            // CHAIN-1: the frame is a downscaled render; 1:1 is one pixel of
            // the full-resolution result per point.
            let pointsPerFullPixel = layout.fitRatio * frame.size.width / frame.displaySize.width
            setScale(1.0 / pointsPerFullPixel)
            return
        }
        let pixels = image.pixelDimensions ?? image.size
        guard pixels.width > 0, pixels.height > 0 else { return }
        guard let layout = AdjustmentLayout.compute(frame: pixels, area: mainAreaSize, editing: false) else { return }
        setScale(1.0 / layout.fitRatio)
    }

    // MARK: - Full-resolution upgrade

    /// Fires once the zoom passes 1.2x: fetch the original-resolution image
    /// and swap it under the current transforms. The swap is visually seamless
    /// (beyond added sharpness) because the image is laid out aspect-fit — the
    /// fitted frame, and thus every transform, is identical for both bitmaps.
    private func maybeLoadFullResolution(zoomScale: CGFloat) {
        // A zoom is also the retry of a full size that failed to load.
        if zoomScale > 1.2, let selected = model.selectedImage, fullResFailedFor == selected.filePath {
            fullResFailedFor = nil
        }
        // FULLRES-1: with tools in the chain, or on a RAW, the full sizes
        // are already on their way (or here) whatever the zoom.
        if needsOriginalNow {
            preloadFullResolution()
            return
        }
        guard zoomScale > 1.2 else { return }
        loadBaseFullResolution()
    }

    /// The photo's full-resolution image is wanted without waiting for a
    /// zoom: the chain runs on it, and a RAW is only ever shown developed
    /// from its sensor data (the preview is the camera's embedded JPEG).
    private var needsOriginalNow: Bool {
        guard let selected = model.selectedImage else { return false }
        return FullResLoadPolicy.needsOriginal(hasChain: hasChainHere, isRaw: ServerImageLoader.isRaw(selected.filePath))
    }

    /// The original at full size, into `currentImage` (where it stays).
    private func loadBaseFullResolution() {
        // Never off the placeholder: the preview it stands in for is already
        // being generated, and on a RAW that would put a second (much heavier)
        // render in the queue behind it for the same file. loadPreview() calls
        // back here the moment the real preview lands, so a zoom during the
        // wait is honoured, just not acted on twice.
        guard currentImage != nil,
              !isPlaceholderImage,
              let selected = model.selectedImage,
              fullResLoadedFor != selected.filePath,
              fullResRequestFor != selected.filePath else { return }

        let filePath = selected.filePath
        fullResRequestFor = filePath
        // CHAIN-1 (docs §5.5): an edited file's full-size image is the
        // server's render of the chain (preloadFullResolution); a chain
        // that renders nothing shows the base, so that is what is fetched.
        Task { @MainActor in
            do {
                // FULLRES-1: runs to the end even after a switch away; the
                // loader files it under the photo's "_preview" slot, which
                // the next visit opens straight onto.
                let image = try await ServerImageLoader.shared.loadFullResolution(filePath: filePath)
                let fallback = await ServerImageLoader.shared.usedDevelopFallback(filePath: filePath)
                if model.selectedImage?.filePath == filePath {
                    currentImage = image
                    if adjustments.baseSize == .zero { adjustments.baseSize = image.pixelDimensions ?? image.size }
                    fullResLoadedFor = filePath
                    noteDevelopFallback(fallback, filePath: filePath)
                    // The server's live session now stands on this image
                    // too: a frame made before it landed is replaced.
                    if hasChainHere { adjustments.requestPreview() }
                }
                if fullResRequestFor == filePath { fullResRequestFor = nil }
                // Next: the look of the chain on it.
                if model.selectedImage?.filePath == filePath { preloadFullResolution() }
            } catch is MediaUnreadableError {
                // Terminal for this file: keep showing the preview, never retry.
                if model.selectedImage?.filePath == filePath { fullResLoadedFor = filePath }
                if fullResRequestFor == filePath { fullResRequestFor = nil }
            } catch {
                // Transient (timeout, cancellation, connection): unlock so the
                // next zoom change retries — mirrors the web viewer's onerror.
                if fullResRequestFor == filePath { fullResRequestFor = nil }
                logDebug("Full-resolution load failed for \(filePath): \(error)")
                // FULLRES-1: said out loud, and the tools unlock: better to
                // work on the preview, knowingly, than to be locked out.
                if model.selectedImage?.filePath == filePath, !(error is CancellationError), needsOriginalNow {
                    fullResFailedFor = filePath
                    MessageCenter.shared.post("The full-resolution image could not be loaded. Showing the preview; zoom in to try again.")
                    preloadFullResolution()
                }
            }
        }
    }

    // MARK: - Full resolution with a chain (FULLRES-1)

    /// The adjustments loaded are this photo's, and its chain has tools.
    private var hasChainHere: Bool {
        guard let selected = model.selectedImage else { return false }
        return adjustments.filePath == selected.filePath && adjustments.hasEdits
    }

    /// The chain on this photo renders something: its look on screen comes
    /// from full-resolution renders, never from the live preview at rest.
    private var chainRenders: Bool { hasChainHere && !adjustments.isIdentityChain }

    /// Which full size shows the chain as it is: the edited render of the
    /// current revision, or 0 for the original (a muted or untouched chain,
    /// or one not committed yet — the revision comes with the commit).
    private var displayKey: Int { chainRenders ? adjustments.renderRevision : 0 }

    /// A full size already in memory: the original once loaded, an edited
    /// render by revision.
    private func fullResImage(for key: Int) -> NSImage? {
        if key == 0 {
            guard let selected = model.selectedImage, fullResLoadedFor == selected.filePath,
                  fullResRequestFor != selected.filePath, !isPlaceholderImage else { return nil }
            return currentImage
        }
        return fullRenders[key]
    }

    /// What the photo shows at rest with tools in the chain: the full size of
    /// the chain as it is, else the full size that was on screen before. Nil
    /// leaves the usual picture (the live frame, or the base).
    private var restingImage: NSImage? {
        guard hasChainHere, !isPlaceholderImage, !showsLiveFrame, !followFrame else { return nil }
        // A value just changed and not saved yet: the live frame is its
        // look. Read from the model so that it holds in the very pass in
        // which a drag ends, before anything here has reacted to it.
        if adjustments.hasUnsavedEdit, adjustments.lastEdit.afterGesture { return nil }
        // Last, the unedited picture: a photo opened with a chain already on
        // it shows no look at all until the full size of that look lands,
        // never the chain run on the preview (the live frame).
        return fullResImage(for: displayKey) ?? heldImage ?? currentImage
    }

    /// The chain has tools and the full-resolution image it runs on (a RAW
    /// developed from its sensor data) is not loaded yet. Once per photo:
    /// every tool, adjustment and mute waits for it. The full-size render of
    /// each look afterwards locks nothing.
    private var fullResPending: Bool {
        guard let selected = model.selectedImage else { return false }
        return FullResLoadPolicy.toolsLocked(hasChain: hasChainHere,
                                             originalLoaded: fullResLoadedFor == selected.filePath,
                                             originalFailed: fullResFailedFor == selected.filePath)
    }

    private func noteDevelopFallback(_ fallback: Bool, filePath: String) {
        guard fallback, developFallbackFor != filePath else { return }
        developFallbackFor = filePath
        MessageCenter.shared.post("This RAW could not be developed from its sensor data. Showing the camera's embedded preview instead.")
    }

    /// FULLRES-1: what stands in for the full-resolution image, said in so
    /// many words on the picture for as long as it is the case.
    private var fullResWarning: String? {
        guard let selected = model.selectedImage, !isPlaceholderImage else { return nil }
        if developFallbackFor == selected.filePath { return "RAW DEVELOP FAILED · CAMERA'S EMBEDDED PREVIEW" }
        if fullResFailedFor == selected.filePath { return "FULL RES FAILED TO LOAD · SHOWING PREVIEW" }
        if hasChainHere, chainRenders,
           editedRenderFailed == EditedRender(filePath: selected.filePath, revision: adjustments.renderRevision) {
            return "FULL-RES RENDER FAILED · SHOWING PREVIEW QUALITY"
        }
        return nil
    }

    private func keepRender(_ image: NSImage, revision: Int) {
        fullRenders[revision] = image
        fullRenderOrder.removeAll { $0 == revision }
        fullRenderOrder.append(revision)
        while fullRenderOrder.count > Self.maxFullRenders {
            let oldest = fullRenderOrder.removeFirst()
            if oldest != adjustments.renderRevision { fullRenders[oldest] = nil }
        }
    }

    /// Fetch the full sizes without waiting for a zoom. First the original
    /// (a RAW developed from its sensor data): it is what the chain runs on,
    /// what a muted chain shows, and what unlocks the tools. Then the look of
    /// the chain as it is. Each is fetched once; a zoom, a mute or an undo
    /// then finds it here.
    private func preloadFullResolution() {
        guard let selected = model.selectedImage, needsOriginalNow,
              !isPlaceholderImage, currentImage != nil else { return }
        if fullResLoadedFor != selected.filePath, fullResFailedFor != selected.filePath {
            loadBaseFullResolution()
            return
        }
        guard hasChainHere else { return }
        let revision = adjustments.renderRevision
        if chainRenders, revision != 0, fullRenders[revision] == nil {
            let key = EditedRender(filePath: selected.filePath, revision: revision)
            if editedRenderFailed != key {
                // Let a run of edits settle: one render for the look the
                // user stops on, none for the ones passed through.
                let wait = FullResLoadPolicy.settleRemaining(lastEdit: lastEditAt, now: Date())
                if wait > 0 {
                    settleTask?.cancel()
                    settleTask = Task { @MainActor in
                        try? await Task.sleep(nanoseconds: UInt64(wait * 1_000_000_000) + 10_000_000)
                        guard !Task.isCancelled else { return }
                        preloadFullResolution()
                    }
                    return
                }
                loadEditedRender(key)
                return
            }
        }
    }

    private func loadEditedRender(_ key: EditedRender) {
        guard editedRenderRequest != key else { return }
        editedRenderRequest = key
        Task { @MainActor in
            do {
                let image = try await ServerImageLoader.shared.loadFullResolution(filePath: key.filePath,
                                                                                   renderRevision: key.revision)
                // Kept whatever the chain is now: a later undo may want it.
                let fallback = await ServerImageLoader.shared.usedDevelopFallback(filePath: key.filePath)
                if model.selectedImage?.filePath == key.filePath {
                    keepRender(image, revision: key.revision)
                    // The render of the look on screen, unless an edit
                    // made since is still unsaved: this is then the look
                    // before it, and the live frame stays.
                    if displayKey == key.revision, !adjustments.hasUnsavedEdit { followFrame = false }
                    noteDevelopFallback(fallback, filePath: key.filePath)
                }
            } catch let stale as StaleRenderRevisionError {
                // The chain moved on server side. If this client still shows
                // the revision it asked for, the two disagree: stop asking
                // (the live frame stands in) rather than loop.
                if model.selectedImage?.filePath == key.filePath, displayKey == key.revision {
                    editedRenderFailed = key
                    heldImage = nil
                    followFrame = true
                }
                logDebug("Full-resolution render r\(stale.requested) superseded (server at \(stale.current.map(String.init) ?? "?"))")
            } catch {
                if !(error is CancellationError) {
                    editedRenderFailed = key
                    // Better the live frame than a look that never updates.
                    if model.selectedImage?.filePath == key.filePath, displayKey == key.revision {
                        heldImage = nil
                        followFrame = true
                        MessageCenter.shared.post("The full-resolution render of this look failed. Showing it at preview quality.")
                    }
                    logDebug("Full-resolution render failed for \(key.filePath) r\(key.revision): \(error)")
                }
            }
            if editedRenderRequest == key { editedRenderRequest = nil }
            // Next: a newer revision, or the original.
            if model.selectedImage?.filePath == key.filePath { preloadFullResolution() }
        }
    }

    /// An edit: keep what is on screen until the new full size lands. The
    /// end of a drag keeps the live frame instead (its look is already up).
    private func holdForEdit(_ edit: AdjustmentsViewModel.ChainEdit) {
        lastEditAt = Date()
        if !hasChainHere || isPlaceholderImage {
            heldImage = nil
        } else if edit.afterGesture {
            // Said here as well as where a drag ends: a click on a slider
            // starts and ends its drag in one step, which nothing watching
            // for the change from dragging to not dragging gets to see.
            followFrame = true
        } else {
            if followFrame {
                // The frame of the drag before is what is on screen.
                heldImage = adjustments.preview.frame?.image ?? heldImage
                followFrame = false
            } else if fullResImage(for: displayKey) == nil, heldImage == nil {
                // Nothing at full size to keep: the unedited picture, not
                // the previous look run on the preview.
                heldImage = currentImage
            }
        }
        preloadFullResolution()
    }

    /// The live preview, not the held full size: a drag, the crop editor,
    /// the before view and the lane views follow every change as it is made.
    private var showsLiveFrame: Bool {
        adjustments.isInteracting || adjustments.isCropEditing || adjustments.showBefore
            || adjustments.soloLaneID != nil || adjustments.shownOverlayLaneID != nil
    }

    // MARK: - Preview loading

    private func loadPreview() async {
        guard let selected = model.selectedImage else {
            withAnimation(Self.imageFade) {
                currentImage = nil
                displayedImagePath = nil
                isPlaceholderImage = false
            }
            return
        }
        let filePath = selected.filePath

        if let cached = ImageCache.shared.getImage(forKey: "\(filePath)_preview") {
            // Instant cache hit: cross-fade straight from the previous image.
            withAnimation(Self.imageFade) {
                currentImage = cached
                displayedImagePath = filePath
                isPlaceholderImage = false
                isLoadingImage = false
            }
            if adjustments.baseSize == .zero { adjustments.baseSize = cached.pixelDimensions ?? cached.size }
            applyRestoredZoom(for: filePath)
            if await ServerImageLoader.shared.isFullResolutionKnown(filePath: filePath) {
                fullResLoadedFor = filePath
            }
            // FULLRES-1: with a chain, the full size comes now, not on zoom.
            if model.selectedImage?.filePath == filePath { preloadFullResolution() }
            return
        }

        // Cold preview. The strip tile for this very file is usually already
        // decoded, so put it up as a soft, upscaled placeholder rather than
        // spinning on an empty frame — a first-time RAW preview is a full
        // transcode on the server and can take seconds to arrive. Same
        // `displayedImagePath` as the preview that replaces it, so the sharpen
        // is an instant in-place swap rather than a second cross-fade.
        let placeholder = ImageCache.shared.getImage(forKey: ThumbnailAssetKey.make(filePath: filePath, size: ServerImageLoader.tileAssetSize, revision: Int(selected.renderRevision)))
        withAnimation(Self.imageFade) {
            isLoadingImage = true
            currentImage = placeholder
            displayedImagePath = placeholder == nil ? nil : filePath
            isPlaceholderImage = placeholder != nil
            unreadableMessage = nil
        }
        if placeholder == nil {
            // Not in memory (viewer opened straight onto this file, or the tile
            // was evicted) but generated at some point: decode it off the disk
            // cache. Still far cheaper than waiting for the preview.
            loadThumbnailPlaceholder(for: selected)
        }
        do {
            let image = try await ServerImageLoader.shared.loadPreview(filePath: filePath)
            // The selection may have moved on while the preview downloaded.
            if model.selectedImage?.filePath == filePath {
                withAnimation(Self.imageFade) {
                    currentImage = image
                    displayedImagePath = filePath
                    isPlaceholderImage = false
                    isLoadingImage = false
                }
                if adjustments.baseSize == .zero { adjustments.baseSize = image.pixelDimensions ?? image.size }
                applyRestoredZoom(for: filePath)
                // Served best-available: when the preview is already full
                // resolution (original file or materialized render), there is
                // nothing to upgrade on zoom.
                if await ServerImageLoader.shared.isFullResolutionKnown(filePath: filePath) {
                    fullResLoadedFor = filePath
                } else {
                    // If the user zoomed in while the preview was still
                    // loading, kick the full-resolution upgrade now.
                    maybeLoadFullResolution(zoomScale: scale)
                }
                // FULLRES-1: with a chain, the full size comes now, not on
                // zoom (it waited for the placeholder to go).
                preloadFullResolution()
            }
        } catch is CancellationError {
            // Selection changed; the new .task run owns the state.
        } catch let error as MediaUnreadableError {
            if model.selectedImage?.filePath == filePath {
                withAnimation(Self.imageFade) {
                    // Drop the thumbnail placeholder: it would otherwise sit on
                    // top of the warning state (any image wins that branch) and
                    // read as a successfully loaded, merely soft, preview.
                    clearPlaceholder()
                    unreadableMessage = error.message
                    isLoadingImage = false
                }
            }
        } catch {
            logDebug("Failed to load preview for \(filePath): \(error)")
            if model.selectedImage?.filePath == filePath {
                withAnimation(Self.imageFade) {
                    clearPlaceholder()
                    isLoadingImage = false
                }
            }
        }
    }

    /// Put the file's cached thumbnail up as the placeholder, unless the real
    /// preview (or a newer selection) beat it there.
    private func loadThumbnailPlaceholder(for image: ViewerImage) {
        let thumbnailPath = image.cachedThumbnailPath
        guard !thumbnailPath.isEmpty else { return }
        let filePath = image.filePath

        Task { @MainActor in
            guard let thumbnail = await ServerImageLoader.shared.decodeCachedAsset(path: thumbnailPath) else { return }
            guard model.selectedImage?.filePath == filePath, currentImage == nil else { return }
            withAnimation(Self.imageFade) {
                currentImage = thumbnail
                displayedImagePath = filePath
                isPlaceholderImage = true
            }
        }
    }

    /// Take a stand-in bitmap back off screen, restoring the "no image" state
    /// the error and empty branches expect.
    private func clearPlaceholder() {
        guard isPlaceholderImage else { return }
        currentImage = nil
        displayedImagePath = nil
        isPlaceholderImage = false
    }
}

/// Brings the strip back to the photo in view: when its tile has been
/// scrolled out of the strip, a click anywhere in the window outside the
/// strip scrolls it back to the centre. The click itself is passed on
/// untouched.
@MainActor
final class StripWatch {
    var stripFrame: CGRect = .zero
    var selected: (id: String, frame: CGRect)?
    private var monitor: Any?

    func watchClicks(_ on: Bool, reveal: @escaping @MainActor () -> Void) {
        if let monitor { NSEvent.removeMonitor(monitor) }
        monitor = nil
        guard on else { return }
        monitor = NSEvent.addLocalMonitorForEvents(matching: .leftMouseDown) { [weak self] event in
            MainActor.assumeIsolated {
                guard let self, let window = event.window, window.isMainWindow,
                      let content = window.contentView, self.stripFrame.width > 0 else { return }
                // SwiftUI's global space has its origin at the top left.
                let point = CGPoint(x: event.locationInWindow.x,
                                    y: content.bounds.height - event.locationInWindow.y)
                guard !self.stripFrame.contains(point), !self.selectedIsInView else { return }
                reveal()
            }
            return event
        }
    }

    /// At least a third of the tile shows inside the strip.
    private var selectedIsInView: Bool {
        guard let frame = selected?.frame, frame.width > 0 else { return false }
        let shown = frame.intersection(stripFrame)
        return !shown.isNull && shown.width >= frame.width / 3
    }
}

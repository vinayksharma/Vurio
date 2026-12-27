import SwiftUI
import AppKit

/// One row of the day-based "ALL" view: every photo taken on one calendar day,
/// sorted left-to-right by taken time, with a DSEG7 date stamp in the top-left.
/// Files that belong to a duplicate group collapse into a stack; tapping the
/// stack expands it inline into a bordered set (that day's members), tapping the
/// collapse button folds it back.
struct DayGroupCard: View {
    let day: Vurio_Dedup_DayGroup
    var isEjecting: Bool
    var isSelected: Bool
    // Path of the file selected by single-click (accent border on its tile).
    var selectedFilePath: String?
    // Single-click selects the file; double-click opens it in the VIEWER tab.
    var onThumbnailTapped: (Vurio_Dedup_DayFile) -> Void
    var onThumbnailDoubleTapped: (Vurio_Dedup_DayFile) -> Void
    var onLocateSet: (String) -> Void
    // Called when the trailing sentinel scrolls into view and the day has more
    // files than are loaded (horizontal-scroll pagination).
    var onLoadMore: (() -> Void)? = nil
    // EXPORT-1: every photo of this day as the view shows it (the pages not
    // loaded yet included). nil = no export button on the card.
    var exportPaths: (() async -> [String])? = nil
    // Eject or restore photos from VU. A single tile acts at once; a
    // collapsed group goes through onEjectGroup, which warns first. nil =
    // no eject or restore on this card.
    var onSetEjected: ((_ isEjected: Bool, _ paths: [String]) -> Void)? = nil
    var onEjectGroup: ((_ paths: [String]) -> Void)? = nil
    // EJECT-FOLD-1: restore every folded ejected photo of this day (the
    // tail tile). nil = no tail tile.
    var onRestoreFolded: (() -> Void)? = nil
    var isRestoringFolded: Bool = false
    // EJECT-FOLD-2: fold this day's ejected photos into the tail tile
    // (true) or put the folded ones back in the reel (false). nil = neither
    // control.
    var onSetFold: ((_ folded: Bool) -> Void)? = nil
    var isFolding: Bool = false
    // True while a search is active: render tiny ai/xf/fc badges under each
    // tile's bottom-left corner (advanced overlay only). Which badge lights
    // up is per-file — the server unions the CLIP and EXIF halves and tags
    // every DayFile with matchedAi / matchedExif / matchedFace.
    var showSearchBadges: Bool = false
    // STRIP-1: this card's row in the VU list, so a drag on its grip can keep
    // the grabbed edge under the pointer while every row above it grows.
    var rowIndex: Int = 0

    @AppStorage("advancedOverlayEnabled") private var advancedOverlayEnabled = false
    @ObservedObject private var strip = StripLayout.shared

    @State private var expandedGroupIDs: Set<String> = []
    @State private var isCardHovered = false
    @State private var hoveredStackID: String? = nil
    @State private var isStackEjectHovered = false
    @State private var isFoldedTileHovered = false
    @State private var isUnfoldHovered = false
    @State private var isFoldControlHovered = false

    /// EJECT-FOLD-1: photos ejected long enough ago are not shown on their
    /// own; the day's tail tile stands for all of them.
    private var shownFiles: [Vurio_Dedup_DayFile] { day.files.filter { !$0.ejectedFolded } }
    private var shownTotal: Int { max(0, Int(day.totalFiles) - Int(day.foldedEjected)) }

    /// THUMB-1: every VU tile is this tall (square, ThumbnailGeometry).
    /// STRIP-1: the height is VU's own user-dragged strip height; the row
    /// grows by exactly the same delta (VurioDuplicatesView.dayRowHeight).
    private var tileHeight: CGFloat { strip.tileHeight(for: .vu) }

    /// Display items: unique files stay singles; a duplicate group's members
    /// (this day's only) coalesce into one stack at the earliest member's slot.
    private enum DayItem: Identifiable {
        case single(Vurio_Dedup_DayFile)
        case stack(String, [Vurio_Dedup_DayFile])

        var id: String {
            switch self {
            case .single(let file): return "file-\(file.id)"
            case .stack(let groupID, _): return "stack-\(groupID)"
            }
        }
    }

    private var items: [DayItem] {
        // Single pass: bucket group members first, then emit each single/stack at
        // its first member's slot. (The previous per-group `filter` was O(files²),
        // recomputed on every body evaluation — a real cost on multi-hundred-file
        // days, re-triggered by hover/expand state changes.)
        let files = shownFiles
        var membersByGroup: [String: [Vurio_Dedup_DayFile]] = [:]
        for file in files where !file.groupID.isEmpty {
            membersByGroup[file.groupID, default: []].append(file)
        }
        var result: [DayItem] = []
        var seenGroups: Set<String> = []
        for file in files {
            if file.groupID.isEmpty {
                result.append(.single(file))
            } else if seenGroups.insert(file.groupID).inserted {
                let members = membersByGroup[file.groupID] ?? [file]
                // A group whose other members were taken on different days (or
                // are not loaded yet) has only one member here — render it as a
                // plain single; a fanned "stack of 1" with a ×1 badge is noise.
                if members.count == 1 {
                    result.append(.single(file))
                } else {
                    result.append(.stack(file.groupID, members))
                }
            }
        }
        return result
    }

    /// "YYYY-MM-DD  HH:MM" — the day plus the first photo's taken time. Double
    /// space: DSEG7 renders a single space too narrow to read as a separator.
    private var dateStampText: String {
        if let first = shownFiles.first ?? day.files.first, first.takenTime.count >= 16 {
            let time = String(first.takenTime.dropFirst(11).prefix(5))
            return "\(day.day)  \(time)"
        }
        return day.day
    }

    var body: some View {
        VStack(alignment: .leading, spacing: 0) {
            HStack(spacing: 8) {
                DateStampLabel(text: dateStampText)
                if let exportPaths {
                    // Shown while the pointer is on the card, or while an
                    // export runs, so the reel stays clean otherwise.
                    ExportButton(paths: exportPaths,
                                 what: showSearchBadges ? "this day's \(shownTotal) matching photos"
                                                        : "this day's \(shownTotal) photos",
                                 size: 20, gearEdge: .trailing)
                        .opacity(isCardHovered ? 1 : 0)
                        .allowsHitTesting(isCardHovered)
                }
            }

            VerticalScrollingFixView {
                // Native indicator off: the hover scrollbar below scales its
                // thumb to the day's TOTAL file count, not just the pages
                // loaded so far.
                ScrollView(.horizontal, showsIndicators: false) {
                    LazyHStack(alignment: .center, spacing: 12) {
                        ForEach(items) { item in
                            switch item {
                            case .single(let file):
                                singleView(file)
                            case .stack(let groupID, let members):
                                if expandedGroupIDs.contains(groupID) {
                                    expandedStackView(groupID: groupID, members: members)
                                } else {
                                    collapsedStackView(groupID: groupID, members: members)
                                }
                            }
                        }

                        // Trailing sentinel: the LazyHStack materializes it only
                        // when scrolled near the end of the loaded files, which
                        // pages in the day's next chunk. Its id changes with the
                        // loaded count so each appended page re-arms onAppear.
                        if day.files.count < Int(day.totalFiles) {
                            ProgressView()
                                .frame(width: tileHeight, height: tileHeight)
                                .background(Theme.surface.opacity(0.5))
                                .cornerRadius(8)
                                .id("load-more-\(day.files.count)")
                                .onAppear { onLoadMore?() }
                        }

                        // EJECT-FOLD-1: one tile for every photo of this day
                        // ejected long enough ago, at the tail of the reel.
                        if day.foldedEjected > 0, onRestoreFolded != nil {
                            foldedEjectedTile
                        }

                        // EJECT-FOLD-2: after the tile, a slim control that
                        // folds the ejected photos still shown on their own.
                        if day.unfoldedEjected > 0, onSetFold != nil, !showSearchBadges {
                            foldControl
                        }
                    }
                    .padding(.top, 22)
                    .padding(.bottom, 18)
                    .padding(.leading, 6)
                    .padding(.trailing, 12)
                }
                .hoverHorizontalScrollbar(totalUnits: shownTotal,
                                          loadedUnits: shownFiles.count)
            }
            // STRIP-1: only the tile band grows; the paddings above and
            // below it (which also hold the hover scrollbar) are unchanged.
            .frame(height: 118 + strip.extraHeight(for: .vu))
            .frame(maxWidth: .infinity, alignment: .leading)
        }
        .padding(.horizontal, 20)
        .padding(.vertical, 10)
        .frame(maxWidth: .infinity, alignment: .leading)
        .background(
            RoundedRectangle(cornerRadius: 12)
                .fill(isSelected ? Theme.surfaceElevated.opacity(0.8) : (isCardHovered ? Color.primary.opacity(0.05) : Theme.surface.opacity(0.5)))
        )
        .overlay(
            RoundedRectangle(cornerRadius: 12)
                .stroke(isSelected ? Theme.textAccent : Theme.border, lineWidth: isSelected ? 2 : 1)
        )
        // STRIP-1: drag either border to resize the VU strip alone (BINNED
        // and the viewer keep their own heights); double-click resets VU.
        .stripResizeGrips(panel: .vu, rowIndex: rowIndex)
        .onHover { isCardHovered = $0 }
        .padding(.bottom, 4)
    }

    /// EJECT-FOLD-1: the eject glyph and how many photos a click brings
    /// back. Red at rest, the restore green under the pointer.
    private var foldedEjectedTile: some View {
        let count = Int(day.foldedEjected)
        // The pointer on the unfold button is not a promise to restore.
        let promisesRestore = isFoldedTileHovered && !isUnfoldHovered
        let tint = promisesRestore ? Theme.success : Theme.error
        return Button(action: { onRestoreFolded?() }) {
            VStack(spacing: 6) {
                if isRestoringFolded {
                    ProgressView().controlSize(.small)
                } else if promisesRestore {
                    CustomRestoreShape()
                        .stroke(style: StrokeStyle(lineWidth: 1.5, lineCap: .round, lineJoin: .round))
                        .frame(width: 18, height: 18)
                } else {
                    CustomEjectShape()
                        .stroke(style: StrokeStyle(lineWidth: 1.5, lineCap: .round, lineJoin: .round))
                        .frame(width: 18, height: 18)
                }
                Text("\(count)")
                    .font(.system(size: 13, weight: .semibold, design: .monospaced))
            }
            .foregroundColor(tint)
            .frame(width: tileHeight, height: tileHeight)
            .background(RoundedRectangle(cornerRadius: 8).fill(tint.opacity(0.08)))
            .overlay(
                RoundedRectangle(cornerRadius: 8)
                    .stroke(tint.opacity(0.7), style: StrokeStyle(lineWidth: 1, dash: [4, 3]))
            )
            .contentShape(RoundedRectangle(cornerRadius: 8))
        }
        .buttonStyle(.plain)
        .disabled(isRestoringFolded || isFolding || isEjecting)
        .help(count == 1 ? "1 ejected photo of this day. Click to restore it."
                         : "\(count) ejected photos of this day. Click to restore them all.")
        // EJECT-FOLD-2: under the pointer the tile's corner offers to put
        // the photos back in the reel instead.
        .overlay(alignment: .topTrailing) {
            if isFoldedTileHovered, onSetFold != nil, !showSearchBadges, !isRestoringFolded {
                unfoldButton(count: count)
                    .padding(4)
            }
        }
        .onHover { hovering in
            isFoldedTileHovered = hovering
            if !hovering { isUnfoldHovered = false }
        }
    }

    /// EJECT-FOLD-2: the small button in the folded tile's corner. Puts the
    /// day's folded photos back in the reel, dimmed, each with its own
    /// restore button.
    private func unfoldButton(count: Int) -> some View {
        Button(action: { onSetFold?(false) }) {
            Image(systemName: "arrow.up.left.and.arrow.down.right")
                .font(.system(size: 9, weight: .bold))
                .foregroundColor(isUnfoldHovered ? Theme.textPrimary : Theme.error)
                .frame(width: 18, height: 18)
                .background(Circle().fill(isUnfoldHovered ? Theme.error : Theme.surface))
                .overlay(Circle().stroke(Theme.error.opacity(0.7), lineWidth: 1))
                .contentShape(Circle())
        }
        .buttonStyle(.plain)
        .disabled(isFolding || isEjecting)
        .onHover { isUnfoldHovered = $0 }
        .help(count == 1 ? "Show the ejected photo in the reel again"
                         : "Show the \(count) ejected photos in the reel again")
        .accessibilityLabel("Unfold ejected photos")
    }

    /// EJECT-FOLD-2: a tile's height and about a third of its width, a fold
    /// glyph and how many ejected photos of this day a click folds away.
    private var foldControl: some View {
        let count = Int(day.unfoldedEjected)
        let tint = isFoldControlHovered ? Theme.error : Theme.error.opacity(0.75)
        return Button(action: { onSetFold?(true) }) {
            VStack(spacing: 6) {
                if isFolding {
                    ProgressView().controlSize(.small)
                } else {
                    Image(systemName: "arrow.down.right.and.arrow.up.left")
                        .font(.system(size: 11, weight: .semibold))
                }
                Text("\(count)")
                    .font(.system(size: 11, weight: .semibold, design: .monospaced))
                    .lineLimit(1)
                    .minimumScaleFactor(0.6)
            }
            .foregroundColor(tint)
            .frame(width: max(24, (tileHeight / 3).rounded()), height: tileHeight)
            .background(RoundedRectangle(cornerRadius: 8).fill(tint.opacity(isFoldControlHovered ? 0.16 : 0.06)))
            .overlay(
                RoundedRectangle(cornerRadius: 8)
                    .stroke(tint.opacity(0.7), style: StrokeStyle(lineWidth: 1, dash: [4, 3]))
            )
            .contentShape(RoundedRectangle(cornerRadius: 8))
        }
        .buttonStyle(.plain)
        .disabled(isFolding || isRestoringFolded || isEjecting)
        .onHover { isFoldControlHovered = $0 }
        .help(count == 1 ? "Fold the 1 ejected photo of this day into one tile"
                         : "Fold the \(count) ejected photos of this day into one tile")
        .accessibilityLabel("Fold ejected photos")
    }

    /// Reuses the binned view's member tile (hover eject/restore, ejected and
    /// missing states) by mapping the DayFile onto the DuplicateFile shape.
    private func asDuplicateFile(_ file: Vurio_Dedup_DayFile) -> Vurio_Dedup_DuplicateFile {
        Vurio_Dedup_DuplicateFile.with {
            $0.id = file.id
            $0.filePath = file.filePath
            $0.sizeBytes = file.sizeBytes
            $0.isRepresentative = file.isRepresentative
            $0.similarityScore = file.similarityScore
            $0.isEjected = file.isEjected
            $0.cachedThumbnailPath = file.cachedThumbnailPath
            $0.isAvailable = file.isAvailable
            // THUMB-1: without these the VU tiles silently fall back to square.
            $0.displayWidth = file.displayWidth
            $0.displayHeight = file.displayHeight
            $0.cachedThumbnails = file.cachedThumbnails // STRIP-2
            // ADJ-2: without this an edited file's tile keys its bitmap at
            // revision 0, which is what every strip shows once the edits
            // are removed.
            $0.renderRevision = file.renderRevision
        }
    }

    @ViewBuilder
    private func singleView(_ file: Vurio_Dedup_DayFile) -> some View {
        memberView(file, isRep: false)
    }

    @ViewBuilder
    private func memberView(_ file: Vurio_Dedup_DayFile, isRep: Bool) -> some View {
        // A tile ejects or restores its own photo, as on BINNED.
        DuplicateMemberView(file: asDuplicateFile(file), isRep: isRep, isEjecting: isEjecting, onRestore: {
            onSetEjected?(false, [file.filePath])
        }, onEject: {
            onSetEjected?(true, [file.filePath])
        }, onThumbnailTapped: {
            if !isEjecting { onThumbnailTapped(file) }
        }, onThumbnailDoubleTapped: {
            if !isEjecting { onThumbnailDoubleTapped(file) }
        }, onLocate: {
            onLocateSet(file.filePath)
        }, isFocusedCandidate: file.filePath == selectedFilePath, allowEject: onSetEjected != nil, fixedSize: tileHeight, showMatchScore: false, panel: .vu)
        .overlay(alignment: .bottomLeading) { searchBadgeStrip(for: file) }
    }

    /// Advanced-overlay "ai"/"xf"/"fc" badges under a tile's bottom-left corner:
    /// which search half admitted THIS file (results are a union of CLIP
    /// semantic and EXIF constraint matches, so tiles differ). Lit = that
    /// half matched, dimmed = it didn't. Drawn in the strip's bottom padding
    /// via offset, so the row height is unchanged.
    @ViewBuilder
    private func searchBadgeStrip(for file: Vurio_Dedup_DayFile) -> some View {
        if advancedOverlayEnabled, showSearchBadges {
            HStack(spacing: 3) {
                searchBadge("ai", enabled: file.matchedAi)
                searchBadge("xf", enabled: file.matchedExif)
                searchBadge("fc", enabled: file.matchedFace)
            }
            .offset(y: 13)
            .allowsHitTesting(false)
        }
    }

    private func searchBadge(_ label: String, enabled: Bool) -> some View {
        Text(label)
            .font(.custom("Menlo", size: 7).weight(.bold))
            .foregroundColor(enabled ? Color.black.opacity(0.85) : Theme.textSecondary.opacity(0.55))
            .padding(.horizontal, 3)
            .padding(.vertical, 1)
            .background(
                RoundedRectangle(cornerRadius: 3)
                    .fill(enabled ? Theme.textAccent.opacity(0.9) : Theme.surface.opacity(0.7))
            )
            .overlay(
                RoundedRectangle(cornerRadius: 3)
                    .stroke(enabled ? Color.clear : Theme.border.opacity(0.6), lineWidth: 0.5)
            )
            .help({
                let verb = enabled ? "matched" : "did not match"
                switch label {
                case "ai": return "This image \(verb) the AI (semantic) search"
                case "fc": return "This image \(verb) the face search (person names, face counts)"
                default: return "This image \(verb) the EXIF metadata search"
                }
            }())
    }

    /// Collapsed duplicate group: up to three fanned thumbnails plus a count
    /// badge. Tapping expands the set inline.
    @ViewBuilder
    private func collapsedStackView(groupID: String, members: [Vurio_Dedup_DayFile]) -> some View {
        let top = members.first ?? members[0]
        // THUMB-1: every layer is laid out at its own display geometry, but the
        // stack's footprint in the strip is the TOP member's width — pinned with
        // .frame(width:) so a wider occluded layer cannot silently widen the
        // slot. (Members of one group are the same photo, so in practice the
        // layers share a shape; this only matters for rotated/cropped variants.)
        let topSize = ThumbnailGeometry.tileSize(height: tileHeight,
                                                 displayWidth: top.displayWidth,
                                                 displayHeight: top.displayHeight)
        Button(action: {
            withAnimation(.spring(response: 0.3, dampingFraction: 0.75)) {
                _ = expandedGroupIDs.insert(groupID)
            }
        }) {
            ZStack {
                ForEach(Array(members.prefix(3).enumerated().reversed()), id: \.offset) { index, file in
                    // Layer priority = stack depth: the visible top (index 0) loads
                    // first; the occluded layers behind it wait until every stack's
                    // top has been delivered, then load one layer at a time.
                    let layerSize = ThumbnailGeometry.tileSize(height: tileHeight,
                                                               displayWidth: file.displayWidth,
                                                               displayHeight: file.displayHeight)
                    ThumbnailView(filePath: file.filePath, size: layerSize, cachedThumbnailPath: file.cachedThumbnailPath, cachedThumbnails: file.cachedThumbnails, layerPriority: index, requestSize: ServerImageLoader.tileAssetSize, renderRevision: Int(file.renderRevision))
                        .frame(width: layerSize.width, height: layerSize.height)
                        .cornerRadius(8)
                        .overlay(
                            RoundedRectangle(cornerRadius: 8)
                                .stroke(index == 0 ? Theme.success : Theme.border, lineWidth: index == 0 ? 1.5 : 1)
                        )
                        .opacity(file.isEjected && index == 0 ? 0.3 : 1.0)
                        .rotationEffect(.degrees(Double(index) * 3))
                        .offset(x: CGFloat(index) * 4, y: CGFloat(index) * -2)
                }
            }
            .frame(width: topSize.width, height: topSize.height)
            .overlay(alignment: .bottomLeading) { searchBadgeStrip(for: top) }
            .overlay(alignment: .bottomTrailing) {
                Text("\u{00D7}\(members.count)")
                    .font(.custom("Menlo", size: 9))
                    .fontWeight(.bold)
                    .foregroundColor(Theme.textPrimary)
                    .padding(.horizontal, 4)
                    .padding(.vertical, 2)
                    .background(Capsule().fill(Theme.success.opacity(0.85)))
                    .offset(x: 6, y: 6)
            }
            .contentShape(Rectangle())
        }
        .buttonStyle(.plain)
        .help("\(members.count) duplicates taken this day — click to expand")
        .opacity(top.isEjected ? 0.85 : 1.0)
        // The whole group at once, after a warning. Outside the button
        // above, so a click on the disk does not also expand the stack.
        .overlay(alignment: .topTrailing) {
            let remaining = members.filter { !$0.isEjected && $0.isAvailable }.map(\.filePath)
            if let onEjectGroup, !remaining.isEmpty, !isEjecting {
                let shown = hoveredStackID == groupID
                Button(action: { onEjectGroup(remaining) }) {
                    CustomEjectShape()
                        .stroke(style: StrokeStyle(lineWidth: 1.5, lineCap: .round, lineJoin: .round))
                        .frame(width: 10, height: 10)
                        .frame(width: 20, height: 20)
                        .foregroundColor(Theme.textPrimary)
                        .background(
                            Circle()
                                .fill(isStackEjectHovered ? Theme.error : Theme.error.opacity(0.8))
                                .shadow(color: .black.opacity(0.6), radius: 4, x: 0, y: 3)
                        )
                        .overlay(Circle().stroke(Color.black.opacity(0.6), lineWidth: 0.5))
                }
                .buttonStyle(.plain)
                .offset(x: 8, y: -8)
                .opacity(shown ? 1 : 0)
                .allowsHitTesting(shown)
                .onHover { isStackEjectHovered = $0 }
                .help("Eject this group's \(remaining.count) photos")
            }
        }
        .onHover { hovering in
            if hovering {
                hoveredStackID = groupID
            } else if hoveredStackID == groupID {
                hoveredStackID = nil
            }
        }
    }

    /// Expanded duplicate group: this day's members side by side inside a green
    /// bordered set. Each member ejects or restores on its own tile.
    @ViewBuilder
    private func expandedStackView(groupID: String, members: [Vurio_Dedup_DayFile]) -> some View {
        let setFill: Color = Theme.success.opacity(0.06)
        let setStroke: Color = Theme.success.opacity(0.8)

        HStack(alignment: .center, spacing: 12) {
            ForEach(members, id: \.id) { file in
                memberView(file, isRep: file.isRepresentative)
            }
        }
        .padding(.horizontal, 8)
        .padding(.vertical, 8)
        .background(
            RoundedRectangle(cornerRadius: 10)
                .fill(setFill)
        )
        .overlay(
            RoundedRectangle(cornerRadius: 10)
                .stroke(setStroke, style: StrokeStyle(lineWidth: 1.5))
        )
        .overlay(alignment: .topLeading) {
            Button(action: {
                withAnimation(.spring(response: 0.3, dampingFraction: 0.75)) {
                    _ = expandedGroupIDs.remove(groupID)
                }
            }) {
                Image(systemName: "arrow.right.and.line.vertical.and.arrow.left")
                    .font(.system(size: 8, weight: .bold))
                    .foregroundColor(Theme.textPrimary)
                    .frame(width: 18, height: 18)
                    .background(
                        Circle()
                            .fill(Theme.success.opacity(0.85))
                            .shadow(color: .black.opacity(0.6), radius: 3, x: 0, y: 2)
                    )
            }
            .buttonStyle(.plain)
            .offset(x: -7, y: -7)
            .help("Collapse this duplicate set")
        }
    }
}

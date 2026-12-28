import SwiftUI

/// EJECT-FOLD-1: one tile for every photo of a day ejected long enough
/// ago, at the tail of the day's reel on VU and of the day's stretch of the
/// viewer's strip. A click restores them all; under the pointer its corner
/// offers to put them back in the reel instead (EJECT-FOLD-2).
struct FoldedEjectedTile: View {
    let count: Int
    let size: CGFloat
    var isRestoring: Bool = false
    var isDisabled: Bool = false
    let onRestore: () -> Void
    /// nil = no unfold offered here (a search, a filter).
    var onUnfold: (() -> Void)? = nil

    @State private var isHovered = false
    @State private var isUnfoldHovered = false

    var body: some View {
        let tint = Theme.success
        Button(action: onRestore) {
            VStack(spacing: 6) {
                if isRestoring {
                    ProgressView().controlSize(.small)
                } else {
                    CustomRestoreShape()
                        .stroke(style: StrokeStyle(lineWidth: 1.5, lineCap: .round, lineJoin: .round))
                        .frame(width: 18, height: 18)
                }
                Text("\(count)")
                    .font(.system(size: 13, weight: .semibold, design: .monospaced))
            }
            .foregroundColor(tint)
            .frame(width: size, height: size)
            .background(RoundedRectangle(cornerRadius: 8).fill(tint.opacity(0.08)))
            .overlay(
                RoundedRectangle(cornerRadius: 8)
                    .stroke(tint.opacity(0.7), style: StrokeStyle(lineWidth: 1, dash: [4, 3]))
            )
            .contentShape(RoundedRectangle(cornerRadius: 8))
        }
        .buttonStyle(.plain)
        .disabled(isRestoring || isDisabled)
        .help(count == 1 ? "1 ejected photo of this day. Click to restore it."
                         : "\(count) ejected photos of this day. Click to restore them all.")
        .overlay(alignment: .topTrailing) {
            if isHovered, let onUnfold, !isRestoring {
                Button(action: onUnfold) {
                    Image(systemName: "arrow.up.left.and.arrow.down.right")
                        .font(.system(size: 9, weight: .bold))
                        .foregroundColor(isUnfoldHovered ? Theme.textPrimary : Theme.error)
                        .frame(width: 18, height: 18)
                        .background(Circle().fill(isUnfoldHovered ? Theme.error : Theme.surface))
                        .overlay(Circle().stroke(Theme.error.opacity(0.7), lineWidth: 1))
                        .contentShape(Circle())
                }
                .buttonStyle(.plain)
                .disabled(isDisabled)
                .onHover { isUnfoldHovered = $0 }
                .help(count == 1 ? "Show the ejected photo in the reel again"
                                 : "Show the \(count) ejected photos in the reel again")
                .accessibilityLabel("Unfold ejected photos")
                .padding(4)
            }
        }
        .onHover { hovering in
            isHovered = hovering
            if !hovering { isUnfoldHovered = false }
        }
    }
}

/// EJECT-FOLD-2: a tile's height and about a third of its width, a fold
/// glyph and how many ejected photos of the day a click folds away.
struct EjectFoldControl: View {
    let count: Int
    let height: CGFloat
    var isFolding: Bool = false
    var isDisabled: Bool = false
    let onFold: () -> Void

    @State private var isHovered = false

    var body: some View {
        let tint = isHovered ? Theme.error : Theme.error.opacity(0.75)
        Button(action: onFold) {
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
            .frame(width: max(24, (height / 3).rounded()), height: height)
            .background(RoundedRectangle(cornerRadius: 8).fill(tint.opacity(isHovered ? 0.16 : 0.06)))
            .overlay(
                RoundedRectangle(cornerRadius: 8)
                    .stroke(tint.opacity(0.7), style: StrokeStyle(lineWidth: 1, dash: [4, 3]))
            )
            .contentShape(RoundedRectangle(cornerRadius: 8))
        }
        .buttonStyle(.plain)
        .disabled(isFolding || isDisabled)
        .onHover { isHovered = $0 }
        .help(count == 1 ? "Fold the 1 ejected photo of this day into one tile"
                         : "Fold the \(count) ejected photos of this day into one tile")
        .accessibilityLabel("Fold ejected photos")
    }
}

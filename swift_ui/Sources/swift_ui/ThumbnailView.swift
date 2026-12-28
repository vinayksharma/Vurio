import SwiftUI
import QuickLookThumbnailing

struct ThumbnailView: View {
    let filePath: String
    // THUMB-1: the tile's box. A fixed square (ThumbnailGeometry) — known
    // before the image arrives and never changes when it lands; the bitmap
    // letterboxes inside via `.fit`.
    let size: CGSize
    // Pre-STRIP-2 single best-fit path (older servers); see cachedThumbnails.
    var cachedThumbnailPath: String? = nil
    // STRIP-2: every cached bucket the server listed for this file. The tile
    // decodes the smallest one that covers `requestSize` straight from disk
    // and only goes through gRPC when none does.
    var cachedThumbnails: [Vurio_Dedup_CachedThumbnail] = []
    // Stack layer for prioritized loading: 0 = top/visible (highest priority),
    // deeper layers load only after all shallower ones are delivered. Defaults to
    // 0 so non-stacked thumbnails always load at top priority.
    var layerPriority: Int = 0
    // Pixel size to request from the server and key the cache by. REQUIRED and
    // deliberately independent of `size`: with variable tile widths, keying by
    // width would give every file its own cache entry and destroy sharing
    // across VU / BINNED / the viewer strip. Callers pass
    // ServerImageLoader.tileAssetSize.
    let requestSize: Int
    // ADJ-2: the file's render revision from its list row; keys the cache
    // and the request so an edited file never shows its pre-edit bitmap.
    var renderRevision: Int = 0
    // A small mark in the corner of a photo that has edits (a tool chain
    // or a recipe applied). Off for the lower layers of a stack.
    var showsEditMark: Bool = true

    @State private var thumbnail: NSImage?
    @State private var isLoading = true
    // Set when the server negative-cached this file (unsupported/corrupted):
    // rendered as a distinct warning tile, never re-requested.
    @State private var unreadableReason: String? = nil

    private var assetSize: Int { requestSize }
    private var cacheKey: String { ThumbnailAssetKey.make(filePath: filePath, size: assetSize, revision: renderRevision) }

    /// STRIP-1: the bitmap of the strips' OTHER bucket, if resident. After a
    /// resize the sharper (or smaller) asset is still loading; showing the
    /// bucket already decoded — scaled — is the "live zoom, then sharpen"
    /// behaviour, and it never flashes the spinner over a strip that had
    /// pictures a moment ago.
    private var otherBucketImage: NSImage? {
        for other in ServerImageLoader.stripAssetSizes where other != assetSize {
            if let image = ImageCache.shared.getImage(forKey: ThumbnailAssetKey.make(filePath: filePath, size: other, revision: renderRevision)) {
                return image
            }
        }
        return nil
    }

    private var directPath: String? {
        CachedThumbnails.directPath(in: cachedThumbnails, legacyPath: cachedThumbnailPath ?? "", assetSize: assetSize)
    }

    var body: some View {
        // The cache re-check happens synchronously at render (NSCache is cheap
        // and thread-safe): a row recycled back on screen repaints its image on
        // the first frame instead of flashing the spinner through the 75 ms
        // debounce even though the bitmap was already decoded.
        let displayed = thumbnail ?? ImageCache.shared.getImage(forKey: cacheKey) ?? otherBucketImage
        Group {
            if let displayed = displayed {
                // THUMB-1: `.fit`, never `.fill`. The tile is a fixed square,
                // so any non-square image letterboxes — the image is never
                // cropped. The backing colour gives the letterbox bars a
                // defined surface so they read as part of the tile, not a
                // hole in the card. `.clipped()` stays as a guard against any
                // overflow bleeding into the neighbouring tile.
                Image(nsImage: displayed)
                    .resizable()
                    .aspectRatio(contentMode: .fit)
                    .frame(width: size.width, height: size.height)
                    .background(Theme.surface)
                    .clipped()
            } else if let reason = unreadableReason {
                VStack(spacing: 2) {
                    Image(systemName: "exclamationmark.triangle")
                        .foregroundColor(Theme.warning)
                    Text("Unreadable")
                        .font(.system(size: 8, weight: .semibold))
                        .foregroundColor(Theme.textSecondary)
                }
                .frame(width: size.width, height: size.height)
                .background(Color.gray.opacity(0.2))
                .help("File unreadable — \(reason)")
            } else if isLoading {
                ProgressView()
                    .frame(width: size.width, height: size.height)
                    .background(Color.gray.opacity(0.2))
            } else {
                VStack {
                    Image(systemName: "photo.badge.exclamationmark")
                        .foregroundColor(.secondary)
                }
                .frame(width: size.width, height: size.height)
                .background(Color.gray.opacity(0.2))
            }
        }
        .overlay(alignment: .topLeading) {
            if showsEditMark, renderRevision > 0, displayed != nil {
                Image(systemName: "slider.horizontal.3")
                    .font(.system(size: 7, weight: .bold))
                    .foregroundColor(.white.opacity(0.9))
                    .frame(width: 13, height: 13)
                    .background(Circle().fill(Color.black.opacity(0.45)))
                    .padding(3)
                    .allowsHitTesting(false)
                    .accessibilityLabel("Edited")
            }
        }
        // Re-armed by a bucket change too (a strip resize crossing 128 pt):
        // the old bitmap stays up via `displayed` while the new one loads.
        .task(id: "\(filePath)|\(assetSize)|r\(renderRevision)") {
            if let cached = ImageCache.shared.getImage(forKey: cacheKey) {
                // Promote the cache hit into local state so later body
                // passes skip the lookup.
                thumbnail = cached
                isLoading = false
            } else {
                thumbnail = nil
                isLoading = true
                await generateThumbnail()
            }
        }
        .onDisappear {
            thumbnail = nil
            isLoading = true
            unreadableReason = nil
        }
        // A user-initiated clear-caches wiped the server assets and the shared
        // ImageCache; drop this tile's state (including a stale "Unreadable"
        // verdict — the server also reset its negative cache) and re-request.
        .onReceive(NotificationCenter.default.publisher(for: .cachesCleared)) { _ in
            thumbnail = nil
            isLoading = true
            unreadableReason = nil
            Task { await generateThumbnail() }
        }
    }

    private func generateThumbnail() async {
        logDebug("ThumbnailView.generateThumbnail started for \(filePath)")
        do {
            // Debounce: wait 75ms before fetching. If scrolled off-screen quickly, this throws CancellationError.
            try await Task.sleep(nanoseconds: 75_000_000)

            logDebug("ThumbnailView calling loadThumbnail for \(filePath)")
            let image = try await ServerImageLoader.shared.loadThumbnail(filePath: filePath, size: assetSize, cachedThumbnailPath: directPath, layerPriority: layerPriority, revision: renderRevision)
            await MainActor.run {
                self.thumbnail = image
                self.isLoading = false
            }
            logDebug("ThumbnailView SUCCESS for \(filePath)")
        } catch is CancellationError {
            logDebug("ThumbnailView CANCELLED for \(filePath)")
            // Task was cancelled (e.g. scrolled off screen), do nothing
        } catch let error as MediaUnreadableError {
            logDebug("ThumbnailView UNREADABLE for \(filePath): \(error.message)")
            await MainActor.run {
                self.unreadableReason = error.message
                self.isLoading = false
            }
        } catch {
            logDebug("ThumbnailView ERROR for \(filePath): \(error.localizedDescription)")
            await MainActor.run {
                self.isLoading = false
            }
        }
    }
}

import AppKit
import CVurioShm
import Foundation
import GRPC

/// CHAIN-1 (docs/todo_tool_chain.md §5.4): the client side of the live
/// preview. One request in flight at a time; while it runs, newer requests
/// replace each other and only the newest is sent when the frame returns,
/// so a slider at 120 Hz costs the server one render per round trip. The
/// server renders every frame; this only asks and decodes.
struct PreviewFrameRequest: Equatable {
    var filePath: String
    var documentJSON: String
    var maxSide: Int
    var truncateAtNodeID: String = ""
    var before = false
    var soloLaneID: String = ""
    var overlayLaneID: String = ""
}

/// Pure "latest wins" bookkeeping, kept apart from the gRPC plumbing so the
/// tests can pin it: at most one request is out; a request arriving while
/// one is out parks itself and replaces any earlier parked one; completion
/// hands back the parked request to send next.
struct LatestWinsQueue<Request: Equatable> {
    private(set) var inFlight: Request?
    private(set) var pending: Request?

    /// Returns the request to send now, or nil when one is already out.
    mutating func submit(_ request: Request) -> Request? {
        if inFlight == nil {
            inFlight = request
            return request
        }
        pending = request
        return nil
    }

    /// The in-flight request finished; returns the next to send, if any.
    mutating func completed() -> Request? {
        inFlight = pending
        pending = nil
        return inFlight
    }

    mutating func reset() {
        inFlight = nil
        pending = nil
    }
}

/// PIPE-OPT-1, step 6: how large a frame to ask for while a control is
/// dragged, from how long frames have been taking. A drag feels live at
/// about 30 frames a second, so the size steps down a rung when round
/// trips run long and up again when there is time to spare. The frame
/// asked for once the control rests is always the full size.
struct PreviewSizer: Equatable {
    /// Long sides a dragged frame may have, small to large.
    static let ladder = [640, 960, 1280, 1920, 2560]
    /// Step down above this round trip; up below the other. The gap keeps
    /// the size from flapping: a rung up costs about 2.2 times the pixels.
    static let slowMs = 40.0
    static let fastMs = 14.0
    /// Round trips at the current size before the size may change.
    static let settle = 4

    private(set) var dragSide = 1280
    private var average = 0.0
    private var samples = 0

    /// A frame of `side` came back after `ms`. Only frames at the current
    /// drag size count: the full-size frame at rest says nothing about it.
    mutating func observe(side: Int, ms: Double) {
        guard side == dragSide, ms > 0 else { return }
        samples += 1
        // The first frame at a size is often a cold one (nothing cached at
        // that size yet) and is not counted; the second starts the average.
        if samples == 1 { return }
        average = samples == 2 ? ms : average * 0.6 + ms * 0.4
        guard samples >= Self.settle, let rung = Self.ladder.firstIndex(of: dragSide) else { return }
        if average > Self.slowMs, rung > 0 {
            move(to: Self.ladder[rung - 1])
        } else if average < Self.fastMs, rung < Self.ladder.count - 1 {
            move(to: Self.ladder[rung + 1])
        }
    }

    private mutating func move(to side: Int) {
        dragSide = side
        average = 0
        samples = 0
    }
}

/// A rendered frame as the viewer draws it.
struct PreviewFrame {
    let image: NSImage
    let filePath: String
    /// Frame pixels.
    let size: CGSize
    /// Full-resolution size of what the frame shows.
    let displaySize: CGSize
    /// Full-resolution base (EXIF-oriented).
    let baseSize: CGSize
    let truncateAtNodeID: String
    let before: Bool
    let renderMs: Int
    /// CHAIN-4: normalised base coordinates → frame pixels. A row-major
    /// 3×3 homography (9 values, CHAIN-7f) or a 2×3 affine (6 values).
    let baseToCanvas: [Double]
    /// CHAIN-5: lanes whose detected mask was still computing; they
    /// rendered as no-ops and a "mask" event will follow.
    var pendingLaneIDs: [String] = []

    /// The transform as a 3×3 (row-major), whatever was received.
    private var matrix: [Double]? {
        if baseToCanvas.count == 9 { return baseToCanvas }
        if baseToCanvas.count == 6 { return baseToCanvas + [0, 0, 1] }
        return nil
    }

    func project(_ p: CGPoint) -> CGPoint {
        guard let m = matrix else { return CGPoint(x: p.x * size.width, y: p.y * size.height) }
        var w = m[6] * p.x + m[7] * p.y + m[8]
        if abs(w) < 1e-12 { w = 1e-12 }
        return CGPoint(x: (m[0] * p.x + m[1] * p.y + m[2]) / w, y: (m[3] * p.x + m[4] * p.y + m[5]) / w)
    }

    /// Frame pixels → normalised base coordinates (the inverse mapping).
    func unproject(_ q: CGPoint) -> CGPoint {
        guard let m = matrix, let inv = Self.invert3x3(m) else { return CGPoint(x: q.x / size.width, y: q.y / size.height) }
        var w = inv[6] * q.x + inv[7] * q.y + inv[8]
        if abs(w) < 1e-12 { w = 1e-12 }
        return CGPoint(x: (inv[0] * q.x + inv[1] * q.y + inv[2]) / w, y: (inv[3] * q.x + inv[4] * q.y + inv[5]) / w)
    }

    /// Pixels per normalised unit of the base's shorter side, measured at
    /// the base's centre (exact for an affine transform).
    var affineScale: CGFloat {
        guard let m = matrix else { return min(size.width, size.height) }
        let nx = 0.5, ny = 0.5
        var w = m[6] * nx + m[7] * ny + m[8]
        if abs(w) < 1e-12 { w = 1e-12 }
        let u = m[0] * nx + m[1] * ny + m[2], v = m[3] * nx + m[4] * ny + m[5]
        let w2 = w * w
        let j00 = (m[0] * w - u * m[6]) / w2, j01 = (m[1] * w - u * m[7]) / w2
        let j10 = (m[3] * w - v * m[6]) / w2, j11 = (m[4] * w - v * m[7]) / w2
        return CGFloat(min(hypot(j00, j10), hypot(j01, j11)))
    }

    static func invert3x3(_ m: [Double]) -> [Double]? {
        let a = m[0], b = m[1], c = m[2], d = m[3], e = m[4], f = m[5], g = m[6], h = m[7], i = m[8]
        let det = a * (e * i - f * h) - b * (d * i - f * g) + c * (d * h - e * g)
        guard abs(det) > 1e-18 else { return nil }
        let k = 1 / det
        return [(e * i - f * h) * k, (c * h - b * i) * k, (b * f - c * e) * k,
                (f * g - d * i) * k, (a * i - c * g) * k, (c * d - a * f) * k,
                (d * h - e * g) * k, (b * g - a * h) * k, (a * e - b * d) * k]
    }
}

@MainActor
final class PreviewRenderer: ObservableObject {
    /// Frame sizes (longest side) the viewer asks for while a control is
    /// dragged and once it rests (docs §5.4).
    static let restMaxSide = 2560
    /// The size to ask for while a control is dragged: adapted to how
    /// long frames take on this machine and this chain (PIPE-OPT-1).
    var dragMaxSide: Int { sizer.dragSide }
    private var sizer = PreviewSizer()
    /// The stages of the last frame's render, as the server timed them.
    private(set) var lastStages: [Vurio_Dedup_PreviewStage] = []

    @Published private(set) var frame: PreviewFrame?
    @Published private(set) var isRendering = false
    @Published private(set) var lastError: String?

    private var queue = LatestWinsQueue<PreviewFrameRequest>()
    private var seq: Int64 = 0
    private var task: Task<Void, Never>?

    /// Ask for a frame. A request that matches the one on screen is a no-op.
    func request(_ r: PreviewFrameRequest) {
        // An identical request is skipped — unless the last frame rendered
        // a lane as a no-op while its detected mask was computing (CHAIN-5):
        // the same document now renders differently.
        if let f = frame, task == nil, queue.inFlight == nil, f.pendingLaneIDs.isEmpty,
           f.filePath == r.filePath, f.truncateAtNodeID == r.truncateAtNodeID, f.before == r.before,
           lastDocumentJSON == r.documentJSON, lastMaxSide == r.maxSide,
           lastSolo == r.soloLaneID, lastOverlay == r.overlayLaneID {
            return
        }
        guard let next = queue.submit(r) else { return }
        send(next)
    }

    /// The next request is sent even when it equals the last one: what
    /// the document renders to changed without the document changing.
    func forgetLastRequest() {
        lastDocumentJSON = nil
    }

    /// The file changed: drop the frame and anything queued for the old one.
    func clear() {
        task?.cancel()
        task = nil
        queue.reset()
        frame = nil
        isRendering = false
        lastDocumentJSON = nil
        lastMaxSide = 0
        lastSolo = ""
        lastOverlay = ""
    }

    private var lastDocumentJSON: String?
    private var lastMaxSide = 0
    private var lastSolo = ""
    private var lastOverlay = ""

    /// PIPE-OPT-1: a server on this machine hands the frame over as raw
    /// pixels in shared memory, so no JPEG is encoded there or decoded
    /// here. Off once a shared frame could not be taken, and for a server
    /// elsewhere; VURIO_PREVIEW_JPEG=1 forces the JPEG.
    private var sharedFramesBroken = ProcessInfo.processInfo.environment["VURIO_PREVIEW_JPEG"] == "1"

    /// The picture in a shared frame, or nil when it could not be taken
    /// (the server already let it go, or the reply makes no sense). The
    /// memory is unmapped when the image is released.
    nonisolated static func image(shared: Vurio_Dedup_SharedFrame, width: Int, height: Int) -> NSImage? {
        let row = Int(shared.bytesPerRow), count = Int(shared.byteCount)
        guard shared.pixelFormat == "bgrx8", width > 0, height > 0, row >= width * 4, count >= row * height,
              let memory = vurio_shm_take(shared.name, count) else { return nil }
        let data = Data(bytesNoCopy: memory, count: count, deallocator: .custom { pointer, size in
            vurio_shm_release(pointer, size)
        })
        // Blue, green, red, unused: a little-endian 32-bit pixel with its
        // first (high) byte skipped. sRGB, as an untagged JPEG is read.
        let info = CGBitmapInfo(rawValue: CGImageAlphaInfo.noneSkipFirst.rawValue | CGBitmapInfo.byteOrder32Little.rawValue)
        guard let provider = CGDataProvider(data: data as CFData),
              let space = CGColorSpace(name: CGColorSpace.sRGB),
              let cg = CGImage(width: width, height: height, bitsPerComponent: 8, bitsPerPixel: 32, bytesPerRow: row,
                               space: space, bitmapInfo: info, provider: provider, decode: nil,
                               shouldInterpolate: true, intent: .defaultIntent) else { return nil }
        return NSImage(cgImage: cg, size: NSSize(width: width, height: height))
    }

    private func send(_ r: PreviewFrameRequest) {
        guard let client = VurioGrpcClient.shared.preview else {
            queue.reset()
            return
        }
        seq += 1
        let mySeq = seq
        isRendering = true
        let wantShared = !sharedFramesBroken && VurioGrpcClient.shared.isServerLocal
        let sentAt = DispatchTime.now().uptimeNanoseconds
        task = Task { [weak self] in
            var decoded: PreviewFrame?
            var failure: String?
            do {
                var request = Vurio_Dedup_RenderPreviewRequest.with {
                    $0.filePath = r.filePath
                    $0.documentJson = r.documentJSON
                    $0.maxSide = Int32(r.maxSide)
                    $0.quality = 85
                    $0.seq = mySeq
                    $0.truncateAtNodeID = r.truncateAtNodeID
                    $0.before = r.before
                    $0.soloLaneID = r.soloLaneID
                    $0.overlayLaneID = r.overlayLaneID
                }
                request.acceptSharedFrame = wantShared
                var response = try await client.renderPreview(request)
                var image: NSImage?
                if response.hasShared {
                    let shared = response.shared
                    image = Self.image(shared: shared, width: Int(response.width), height: Int(response.height))
                    if image == nil {
                        // The shared frame was gone: ask once more for a
                        // JPEG, and stay with JPEGs from here on.
                        await MainActor.run { self?.sharedFramesBroken = true }
                        logDebug("RenderPreview: shared frame \(shared.name) could not be taken; using JPEG")
                        request.acceptSharedFrame = false
                        response = try await client.renderPreview(request)
                    }
                }
                if image == nil {
                    let data = response.jpeg
                    image = await Task.detached(priority: .userInitiated) { NSImage(data: data) }.value
                }
                if let image {
                    decoded = PreviewFrame(
                        image: image, filePath: r.filePath,
                        size: CGSize(width: Int(response.width), height: Int(response.height)),
                        displaySize: CGSize(width: Int(response.displayWidth), height: Int(response.displayHeight)),
                        baseSize: CGSize(width: Int(response.baseWidth), height: Int(response.baseHeight)),
                        truncateAtNodeID: r.truncateAtNodeID, before: r.before, renderMs: Int(response.renderMs),
                        baseToCanvas: response.baseToCanvas, pendingLaneIDs: response.pendingLaneIds)
                    let stages = response.stages
                    await MainActor.run { self?.lastStages = stages }
                } else {
                    failure = "The preview frame could not be decoded"
                }
            } catch {
                if !isGrpcCancellation(error) {
                    failure = (error as? GRPCStatus)?.message ?? error.localizedDescription
                }
            }
            guard let self, !Task.isCancelled else { return }
            if decoded != nil {
                // The whole round trip, as the user feels it.
                self.sizer.observe(side: r.maxSide, ms: Double(DispatchTime.now().uptimeNanoseconds - sentAt) / 1e6)
            }
            if let decoded, mySeq == self.seq || self.queue.pending == nil {
                self.frame = decoded
                self.lastDocumentJSON = r.documentJSON
                self.lastMaxSide = r.maxSide
                self.lastSolo = r.soloLaneID
                self.lastOverlay = r.overlayLaneID
                self.lastError = nil
            } else if let failure {
                self.lastError = failure
                logDebug("RenderPreview failed for \(r.filePath): \(failure)")
            }
            self.task = nil
            if let next = self.queue.completed() {
                self.send(next)
            } else {
                self.isRendering = false
            }
        }
    }
}

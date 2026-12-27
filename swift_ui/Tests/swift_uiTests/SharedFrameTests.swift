import AppKit
import CVurioShm
import Testing
@testable import VURIO

// PIPE-OPT-1, step 4: a preview frame taken from shared memory.

private func sharedFrame(name: String, pixels: [UInt8], width: Int, height: Int) -> Vurio_Dedup_SharedFrame {
    pixels.withUnsafeBytes { _ = vurio_shm_put(name, $0.baseAddress, pixels.count) }
    return Vurio_Dedup_SharedFrame.with {
        $0.name = name
        $0.bytesPerRow = Int32(width * 4)
        $0.byteCount = Int64(width * 4 * height)
        $0.pixelFormat = "bgrx8"
    }
}

/// The picture's pixels as red, green, blue, alpha.
private func rgba(_ image: NSImage, width: Int, height: Int) -> [UInt8] {
    var out = [UInt8](repeating: 0, count: width * height * 4)
    let cg = image.cgImage(forProposedRect: nil, context: nil, hints: nil)!
    out.withUnsafeMutableBytes { buffer in
        let ctx = CGContext(data: buffer.baseAddress, width: width, height: height, bitsPerComponent: 8,
                            bytesPerRow: width * 4, space: CGColorSpace(name: CGColorSpace.sRGB)!,
                            bitmapInfo: CGImageAlphaInfo.noneSkipLast.rawValue)!
        ctx.interpolationQuality = .none
        ctx.draw(cg, in: CGRect(x: 0, y: 0, width: width, height: height))
    }
    return out
}

@Test func aSharedFrameShowsItsColoursInTheRightPlacesAndIsTakenOnce() {
    // Top row: pure blue, pure green. Bottom row: pure red, mid grey.
    // Stored as the server writes them: blue, green, red, unused.
    let pixels: [UInt8] = [255, 0, 0, 0,   0, 255, 0, 0,
                           0, 0, 255, 0,   128, 128, 128, 0]
    let name = "/vurio.test.\(getpid()).1"
    let shared = sharedFrame(name: name, pixels: pixels, width: 2, height: 2)
    let image = PreviewRenderer.image(shared: shared, width: 2, height: 2)
    #expect(image != nil)
    guard let image else { return }
    #expect(image.size == NSSize(width: 2, height: 2))
    let got = rgba(image, width: 2, height: 2)
    #expect(Array(got[0..<3]) == [0, 0, 255], "top left is blue")
    #expect(Array(got[4..<7]) == [0, 255, 0], "top right is green")
    #expect(Array(got[8..<11]) == [255, 0, 0], "bottom left is red")
    #expect(Array(got[12..<15]) == [128, 128, 128], "bottom right is grey")

    // Taking a frame removes its name: nobody can take it twice.
    #expect(PreviewRenderer.image(shared: shared, width: 2, height: 2) == nil)
}

@Test func aSharedFrameThatMakesNoSenseIsRefused() {
    let pixels = [UInt8](repeating: 7, count: 16)
    let name = "/vurio.test.\(getpid()).2"
    // Claims more bytes than the object holds.
    var shared = sharedFrame(name: name, pixels: pixels, width: 2, height: 2)
    shared.byteCount = 4096 * 4096
    shared.bytesPerRow = 4096 * 4
    #expect(PreviewRenderer.image(shared: shared, width: 4096, height: 1024) == nil)
    // A pixel format this build does not know.
    shared = sharedFrame(name: name, pixels: pixels, width: 2, height: 2)
    shared.pixelFormat = "rgb16"
    #expect(PreviewRenderer.image(shared: shared, width: 2, height: 2) == nil)
    _ = vurio_shm_take(name, 16).map { vurio_shm_release($0, 16) }
    // A name that was never there.
    shared = Vurio_Dedup_SharedFrame.with { $0.name = "/vurio.test.none"; $0.bytesPerRow = 8; $0.byteCount = 16; $0.pixelFormat = "bgrx8" }
    #expect(PreviewRenderer.image(shared: shared, width: 2, height: 2) == nil)
}

@Test func onlyAServerOnThisMachineIsAskedForSharedFrames() {
    #expect(VurioGrpcClient.isLocal(endpoint: "unix:/tmp/vurio.sock"))
    #expect(VurioGrpcClient.isLocal(endpoint: "ipv4:127.0.0.1:50051"))
    #expect(VurioGrpcClient.isLocal(endpoint: "127.0.0.1:50051"))
    #expect(VurioGrpcClient.isLocal(endpoint: "localhost:50051"))
    #expect(VurioGrpcClient.isLocal(endpoint: "ipv6:[::1]:50051"))
    #expect(!VurioGrpcClient.isLocal(endpoint: "ipv4:192.168.1.20:50051"))
    #expect(!VurioGrpcClient.isLocal(endpoint: "studio.local:50051"))
    #expect(!VurioGrpcClient.isLocal(endpoint: "ipv4:100.99.228.6:50051"))
}

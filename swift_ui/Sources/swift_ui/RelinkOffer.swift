import SwiftUI

/// OFFLINE-1, part 2: a drive that came back under another name.
///
/// The server probes each newly mounted volume against the locations that
/// are disconnected and, when at least four in five sampled files are
/// there, sends an offer. Nothing is changed until the user says so here.
@MainActor
final class RelinkOfferModel: ObservableObject {
    static let shared = RelinkOfferModel()

    struct Offer: Equatable {
        let oldPath: String
        let newPath: String
    }

    @Published var offer: Offer?
    @Published private(set) var isRelinking = false
    /// Offers the user said no to: not asked again while the app runs.
    private var declined: Set<String> = []

    func received(oldPath: String, newPath: String) {
        guard !oldPath.isEmpty, !newPath.isEmpty, oldPath != newPath else { return }
        guard !declined.contains(Self.key(oldPath, newPath)), offer == nil, !isRelinking else { return }
        offer = Offer(oldPath: oldPath, newPath: newPath)
    }

    func decline(_ offer: Offer) {
        declined.insert(Self.key(offer.oldPath, offer.newPath))
        self.offer = nil
    }

    func accept(_ offer: Offer) {
        self.offer = nil
        guard let client = VurioGrpcClient.shared.media else {
            MessageCenter.shared.post("Could not relink: the server is not connected.")
            return
        }
        isRelinking = true
        Task {
            defer { isRelinking = false }
            do {
                let request = Vurio_Dedup_ChangePathRequest.with {
                    $0.oldPath = offer.oldPath
                    $0.newPath = offer.newPath
                }
                let response = try await client.changePath(request)
                if response.success {
                    MessageCenter.shared.post("Relinked \(response.filesUpdated.formatted(.number)) files to \(offer.newPath).")
                    // The same refresh a changed location list gets.
                    NotificationCenter.default.post(name: .mediaLocationDeregistered, object: nil)
                } else {
                    MessageCenter.shared.post("Could not relink: \(response.errorMessage)")
                }
            } catch {
                MessageCenter.shared.post("Could not relink: \(error.localizedDescription)")
            }
        }
    }

    private static func key(_ old: String, _ new: String) -> String { old + "\n" + new }
}

/// Asks once per offer, at the top of the window.
struct RelinkOfferPrompt: ViewModifier {
    @ObservedObject private var model = RelinkOfferModel.shared

    func body(content: Content) -> some View {
        content
            .onReceive(NotificationCenter.default.publisher(for: .relinkOffered)) { note in
                model.received(oldPath: note.userInfo?["oldPath"] as? String ?? "",
                               newPath: note.userInfo?["newPath"] as? String ?? "")
            }
            .alert("This drive's photos are back", isPresented: Binding(
                get: { model.offer != nil },
                set: { if !$0, let offer = model.offer { model.decline(offer) } }
            ), presenting: model.offer) { offer in
                Button("Relink") { model.accept(offer) }
                Button("Not Now", role: .cancel) { model.decline(offer) }
            } message: { offer in
                Text("The photos Vurio knows at\n\(offer.oldPath)\nare now at\n\(offer.newPath)\n\nRelink them? Nothing on the drive is moved or changed.")
            }
    }
}

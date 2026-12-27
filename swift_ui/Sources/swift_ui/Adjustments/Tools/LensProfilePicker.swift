import SwiftUI

/// CATCHUP-3: what a lens profile reply means for the `lens` step.
enum LensProfileReply {
    /// The tool's numbers in the reply's `params_json`, and the line that
    /// names the profile. Nil when the text is not the object expected.
    static func settings(fromJSON text: String) -> (numbers: [String: Double], name: String)? {
        guard let data = text.data(using: .utf8),
              let object = try? JSONSerialization.jsonObject(with: data) as? [String: Any] else { return nil }
        var numbers: [String: Double] = [:]
        for (key, value) in object where key != "profile" {
            // A Bool is an NSNumber too: only real numbers are settings.
            if let number = value as? NSNumber, CFGetTypeID(number) != CFBooleanGetTypeID() {
                numbers[key] = number.doubleValue
            }
        }
        return (numbers, object["profile"] as? String ?? "")
    }
}

/// CATCHUP-3: the profile row of a `lens` step. "Find" asks the server
/// which lens took the photograph and puts the profile's numbers on the
/// step's sliders; when the file does not name its lens, the lenses that
/// fit the camera are offered. The sliders stay the step's truth: the
/// profile only fills them in.
struct LensProfilePicker: View {
    let label: String
    let filePath: String
    let profile: String
    let apply: ([String: Double], String) -> Void
    @State private var busy = false
    @State private var note: String?
    @State private var candidates: [String] = []

    var body: some View {
        VStack(alignment: .leading, spacing: 3) {
            HStack(spacing: 6) {
                Text(label).font(.system(size: 11)).foregroundColor(Theme.textSecondary)
                Text(profile.isEmpty ? "None" : profile)
                    .font(.system(size: 11))
                    .foregroundColor(Theme.textPrimary)
                    .lineLimit(1)
                    .truncationMode(.middle)
                    .help(profile)
                Spacer(minLength: 4)
                if !candidates.isEmpty {
                    Menu {
                        ForEach(candidates, id: \.self) { name in
                            Button(name) { find(lens: name) }
                        }
                    } label: {
                        Text("Choose lens").font(.system(size: 11))
                    }
                    .menuStyle(.borderlessButton)
                    .controlSize(.small)
                    .fixedSize()
                }
                Button(busy ? "…" : "Find") { find(lens: "") }
                    .controlSize(.small)
                    .disabled(busy || filePath.isEmpty)
                    .help("Look up the profile of the lens this photograph was taken with")
            }
            if let note {
                Text(note)
                    .font(.system(size: 10))
                    .foregroundColor(.orange)
                    .fixedSize(horizontal: false, vertical: true)
            }
        }
    }

    private func find(lens: String) {
        guard let client = VurioGrpcClient.shared.adjustments else { note = "Not connected"; return }
        busy = true
        let path = filePath
        Task { @MainActor in
            defer { busy = false }
            do {
                let reply = try await client.lensProfile(Vurio_Dedup_LensProfileRequest.with {
                    $0.filePath = path
                    $0.lens = lens
                })
                candidates = reply.candidates
                if reply.found, let settings = LensProfileReply.settings(fromJSON: reply.paramsJson) {
                    note = reply.message.isEmpty ? nil : reply.message
                    apply(settings.numbers, settings.name)
                } else if reply.candidates.isEmpty {
                    note = reply.message
                } else {
                    note = reply.message + " Choose it from the \(reply.candidates.count) that fit the camera."
                }
            } catch {
                note = "The profile could not be looked up."
            }
        }
    }
}

import AppKit
import SwiftUI

/// CATCHUP-7: what the table menu of a `lut` step says. The step holds
/// the id of a table; the library holds the tables.
enum LutChoice {
    /// The menu's title: the table's name, "None" for no table, and
    /// "Missing table" for an id the library does not have (the step
    /// then leaves the picture alone).
    static func title(id: String, names: [String: String], loaded: Bool) -> String {
        if id.isEmpty { return "None" }
        if let name = names[id] { return name }
        return loaded ? "Missing table" : "…"
    }

    static func isMissing(id: String, names: [String: String], loaded: Bool) -> Bool {
        loaded && !id.isEmpty && names[id] == nil
    }

    /// The name a file's table gets: the file's name without ".cube".
    static func name(forFile url: URL) -> String {
        url.deletingPathExtension().lastPathComponent
    }
}

/// CATCHUP-7: the table of a `lut` step: the library's tables, and
/// "Add .cube file…" which reads a file here and hands its text to the
/// server (the server may be on another machine and cannot read it).
struct LutPicker: View {
    let label: String
    @Binding var selection: String
    /// A table was added to or removed from the library: a step that
    /// names it renders differently now though its settings did not change.
    var onLibraryChange: () -> Void = {}
    @State private var tables: [Vurio_Dedup_LutRecord] = []
    @State private var loaded = false
    @State private var error: String?

    private var names: [String: String] {
        Dictionary(tables.map { ($0.id, $0.name) }, uniquingKeysWith: { a, _ in a })
    }

    var body: some View {
        VStack(alignment: .leading, spacing: 3) {
            HStack {
                Text(label).font(.system(size: 11)).foregroundColor(Theme.textSecondary)
                Spacer()
                Menu {
                    Button("None") { selection = "" }
                    if !tables.isEmpty { Divider() }
                    ForEach(tables, id: \.id) { table in
                        Button {
                            selection = table.id
                        } label: {
                            if table.id == selection {
                                Label("\(table.name) (\(table.size)³)", systemImage: "checkmark")
                            } else {
                                Text("\(table.name) (\(table.size)³)")
                            }
                        }
                    }
                    Divider()
                    Button("Add .cube file…") { addFromFile() }
                    if names[selection] != nil {
                        Button("Remove \u{201C}\(names[selection] ?? "")\u{201D} from the library") {
                            remove(selection)
                        }
                    }
                } label: {
                    Text(LutChoice.title(id: selection, names: names, loaded: loaded))
                        .font(.system(size: 11))
                        .lineLimit(1)
                }
                .menuStyle(.borderlessButton)
                .frame(maxWidth: 170)
            }
            if LutChoice.isMissing(id: selection, names: names, loaded: loaded) {
                Text("This table is not in the library; the step does nothing until it is added again.")
                    .font(.system(size: 10)).foregroundColor(.orange)
                    .fixedSize(horizontal: false, vertical: true)
            }
            if let error {
                Text(error).font(.system(size: 10)).foregroundColor(.red)
                    .fixedSize(horizontal: false, vertical: true)
            }
        }
        .task { await load() }
    }

    private func load() async {
        guard let client = VurioGrpcClient.shared.recipes else { loaded = true; return }
        if let list = try? await client.listLuts(Vurio_Dedup_Empty()) {
            tables = list.luts
        }
        loaded = true
    }

    private func addFromFile() {
        let panel = NSOpenPanel()
        panel.title = "Add a 3D LUT"
        panel.message = "Choose a .cube file."
        panel.canChooseFiles = true
        panel.canChooseDirectories = false
        panel.allowsMultipleSelection = false
        guard panel.runModal() == .OK, let url = panel.url else { return }
        guard let text = (try? String(contentsOf: url, encoding: .utf8))
                ?? (try? String(contentsOf: url, encoding: .isoLatin1)) else {
            error = "Could not read \(url.lastPathComponent)"
            return
        }
        Task {
            guard let client = VurioGrpcClient.shared.recipes else { error = "Not connected"; return }
            do {
                let response = try await client.addLut(Vurio_Dedup_AddLutRequest.with {
                    $0.name = LutChoice.name(forFile: url)
                    $0.cubeText = text
                })
                if response.success {
                    error = nil
                    await load()
                    if selection == response.lut.id { onLibraryChange() }
                    selection = response.lut.id
                } else {
                    error = response.errorMessage
                }
            } catch let failure {
                error = failure.localizedDescription
            }
        }
    }

    private func remove(_ id: String) {
        Task {
            guard let client = VurioGrpcClient.shared.recipes else { return }
            let response = try? await client.removeLut(Vurio_Dedup_LutIdRequest.with { $0.id = id })
            if let response, !response.success { error = response.errorMessage }
            await load()
            if response?.success == true { onLibraryChange() }
        }
    }
}

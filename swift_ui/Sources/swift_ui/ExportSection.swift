import SwiftUI

/// EXPORT-1: Settings › Export. The same settings the icon over every
/// export button opens, and below them export control: what those
/// settings may offer. All of it is kept in the catalogue's database.
struct ExportSection: View {
    @RememberedCollapsed("settings.export") private var isCollapsed // STATE-1
    @State private var allowQuality = ExportSettings.allowQualityAndDpi
    @State private var allowSource = ExportSettings.allowSourceFiles

    var body: some View {
        VStack(alignment: .leading, spacing: 0) {
            Button(action: { withAnimation { isCollapsed.toggle() } }) {
                HStack(spacing: 12) {
                    Image(systemName: "square.and.arrow.up")
                        .font(.title2)
                        .foregroundColor(Theme.textPrimary)
                    Text("Export")
                        .font(.title2)
                        .textCase(.uppercase)
                        .fontWeight(.semibold)
                        .foregroundColor(Theme.textPrimary)
                    Spacer()
                    Image(systemName: isCollapsed ? "chevron.right" : "chevron.down")
                        .foregroundColor(Theme.textSecondary)
                }
                .padding()
                .contentShape(Rectangle())
            }
            .buttonStyle(PlainButtonStyle())

            if !isCollapsed {
                VStack(alignment: .leading, spacing: 16) {
                    Text("What a click on an export button (⇧⌘E in the viewer) does. Exports are new files named after the source; the source is never moved or changed. These settings belong to the open catalogue.")
                        .foregroundColor(Theme.textSecondary)
                        .fixedSize(horizontal: false, vertical: true)

                    // Rebuilt when export control changes what it may offer.
                    ExportSettingsPanel(embedded: true)
                        .id("\(allowQuality)-\(allowSource)")

                    Divider().background(Theme.border)

                    VStack(alignment: .leading, spacing: 6) {
                        Text("Export Control")
                            .font(.headline)
                            .textCase(.uppercase)
                        Toggle("Allow choosing quality and resolution (DPI)", isOn: $allowQuality)
                            .toggleStyle(.checkbox)
                            .onChange(of: allowQuality) { _, value in
                                if value != ExportSettings.allowQualityAndDpi { ExportSettings.allowQualityAndDpi = value }
                            }
                        Text("Off: the export settings do not offer them, and every export uses the default quality and the source's own resolution.")
                            .font(.subheadline)
                            .foregroundColor(Theme.textSecondary)
                            .fixedSize(horizontal: false, vertical: true)
                        Toggle("Allow exporting source files", isOn: $allowSource)
                            .toggleStyle(.checkbox)
                            .onChange(of: allowSource) { _, value in
                                if value != ExportSettings.allowSourceFiles { ExportSettings.allowSourceFiles = value }
                            }
                        Text("On: the export settings offer a copy of the original file (the RAW, the HEIC) in place of the rendered picture. Off: only rendered pictures are exported.")
                            .font(.subheadline)
                            .foregroundColor(Theme.textSecondary)
                            .fixedSize(horizontal: false, vertical: true)
                    }
                }
                .padding([.horizontal, .bottom])
                // The settings live in the catalogue's database: show what it has.
                .task {
                    await ExportCenter.shared.loadSettings()
                    allowQuality = ExportSettings.allowQualityAndDpi
                    allowSource = ExportSettings.allowSourceFiles
                }
            }
        }
        .background(Theme.surface)
        .cornerRadius(10)
        .shadow(color: Color.black.opacity(0.3), radius: 10, x: 0, y: 5)
    }
}

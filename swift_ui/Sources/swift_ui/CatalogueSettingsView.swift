import SwiftUI

/// CAT-3: Settings' list of catalogues. Each catalogue is one group holding
/// everything that belongs to it; the open one also carries the folders it
/// scans (`locations`), which only a catalogue that is open can show.
struct CatalogueSettingsView<Locations: View>: View {
    @ObservedObject private var model = CatalogueModel.shared
    @ViewBuilder var locations: () -> Locations

    var body: some View {
        VStack(alignment: .leading, spacing: 20) {
            HStack(alignment: .center, spacing: 12) {
                Text("Each catalogue keeps its own photos, edits and caches in its own folder.")
                    .foregroundColor(Theme.textSecondary)
                    .font(.subheadline)
                Spacer()
                action("New Catalogue", "Create a catalogue in its own folder and open it") { model.newCatalogue() }
            }

            if model.catalogues.isEmpty {
                Text("No catalogues.")
                    .foregroundColor(Theme.textSecondary)
            }

            ForEach(model.catalogues, id: \.id) { catalogue in
                group(catalogue)
            }
        }
        .task { await model.refresh() }
    }

    private func group(_ catalogue: Vurio_Dedup_Catalogue) -> some View {
        VStack(alignment: .leading, spacing: 20) {
            HStack(alignment: .center, spacing: 12) {
                VStack(alignment: .leading, spacing: 4) {
                    HStack(spacing: 8) {
                        Text(catalogue.name)
                            .font(.title3)
                            .fontWeight(.bold)
                            .foregroundColor(Theme.textPrimary)
                        if catalogue.current {
                            Text("Open")
                                .font(.caption)
                                .textCase(.uppercase)
                                .foregroundColor(Theme.success)
                        } else if !catalogue.available {
                            Text("Folder missing")
                                .font(.caption)
                                .textCase(.uppercase)
                                .foregroundColor(Theme.warning)
                        }
                    }
                    Text(CatalogueModel.tilde(catalogue.path))
                        .font(.subheadline)
                        .foregroundColor(Theme.textSecondary)
                        .lineLimit(1)
                        .truncationMode(.middle)
                        .help(catalogue.path)
                }
                Spacer()
                defaultChoice(catalogue)
            }

            if catalogue.current {
                HStack(spacing: 12) {
                    action("Rename", "Rename the catalogue and its folder") { model.renameOpenCatalogue() }
                    action("Move", "Move the catalogue's folder somewhere else") { model.moveOpenCatalogue() }
                    action("Show in Finder", "Open the catalogue's folder") { model.showOpenCatalogueInFinder() }
                    Spacer()
                    action("Delete", "Delete the catalogue. Imported photos stay in its folder.", tint: Theme.error) {
                        model.deleteOpenCatalogue()
                    }
                }
                Divider().background(Theme.border)
                locations()
            } else {
                HStack(spacing: 12) {
                    if catalogue.available {
                        action("Open", "Close the open catalogue and open “\(catalogue.name)”") {
                            Task { await model.openCatalogue(id: catalogue.id) }
                        }
                    } else {
                        action("Locate", "Point to where this catalogue's folder is now") {
                            model.locateCatalogue(catalogue)
                        }
                    }
                    Text(catalogue.available ? "Open this catalogue to see and change its media locations."
                                             : "Its folder is not where it was. Locate it, or delete it from this list.")
                        .font(.subheadline)
                        .foregroundColor(Theme.textSecondary)
                    if !catalogue.available {
                        Spacer()
                        action("Delete", "Take this catalogue off the list. Nothing on disk is touched.", tint: Theme.error) {
                            model.deleteMissingCatalogue(catalogue)
                        }
                    }
                }
            }
        }
        .padding()
        .background(Theme.surface.opacity(0.3))
        .cornerRadius(8)
        .overlay(
            RoundedRectangle(cornerRadius: 8)
                .stroke(catalogue.current ? Theme.borderActive : Theme.border, lineWidth: 1)
        )
    }

    /// One of the catalogues is the default; the choice is a radio button.
    private func defaultChoice(_ catalogue: Vurio_Dedup_Catalogue) -> some View {
        HStack(spacing: 6) {
            Button(action: { Task { await model.setDefault(id: catalogue.id) } }) {
                HStack(spacing: 6) {
                    Image(systemName: catalogue.isDefault ? "largecircle.fill.circle" : "circle")
                        .foregroundColor(catalogue.isDefault ? Theme.textAccent : Theme.textSecondary)
                    Text("Default")
                        .font(.subheadline)
                        .foregroundColor(catalogue.isDefault ? Theme.textPrimary : Theme.textSecondary)
                }
                .contentShape(Rectangle())
            }
            .buttonStyle(PlainButtonStyle())
            .accessibilityLabel("Default catalogue: \(catalogue.name)")
            .accessibilityAddTraits(catalogue.isDefault ? .isSelected : [])

            InfoCallout(text: "The default catalogue is the one Vurio opens when it starts. Opening another catalogue lasts until you quit; the next launch comes back to the default.")
        }
    }

    private func action(_ title: String, _ help: String, tint: Color = Theme.textAccent,
                        _ run: @escaping () -> Void) -> some View {
        Button(action: run) {
            Text(title).frame(width: 140)
        }
        .vurioButtonStyle(tint: tint)
        .help(help)
    }
}

/// An (i) that explains itself in a callout while the pointer is over it.
struct InfoCallout: View {
    let text: String
    @State private var shown = false

    var body: some View {
        Image(systemName: "info.circle")
            .foregroundColor(Theme.textSecondary)
            .onHover { shown = $0 }
            .popover(isPresented: $shown, arrowEdge: .bottom) {
                Text(text)
                    .font(.subheadline)
                    .foregroundColor(Theme.textPrimary)
                    .fixedSize(horizontal: false, vertical: true)
                    .frame(width: 280, alignment: .leading)
                    .padding(12)
            }
            .accessibilityLabel(text)
    }
}

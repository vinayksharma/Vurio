import SwiftUI

/// CHAIN-3: the saved recipes, in the viewer's left panel under the
/// histogram. A search box on top narrows the list by name and description;
/// click a recipe to add it to the chain, drag it to a place in the chain,
/// or use the icons at the end of its row to archive it or delete it (no
/// context menu; replacing the chain with a recipe is in the Chain panel's
/// book menu). Archived recipes sit folded away under the
/// list, each with icons to restore or delete it.
struct RecipesBrowser: View {
    @ObservedObject var model: AdjustmentsViewModel
    let hasImage: Bool
    @ObservedObject private var recipes = RecipesModel.shared
    @AppStorage("recipes.collapsed") private var isCollapsed = false
    @AppStorage("recipes.archivedShown") private var archivedShown = false
    @State private var query = ""
    @State private var deleteCandidate: Recipe?
    @FocusState private var searchFocused: Bool

    /// What a recipe row carries when dragged; the chain's drop handler
    /// reads it.
    static let dragPrefix = "vurio-recipe:"

    /// Every word of the query must appear in the name or the description,
    /// in any order and case.
    static func matches(_ recipe: Recipe, query: String) -> Bool {
        let words = query.split(whereSeparator: \.isWhitespace)
        return words.allSatisfy { word in
            recipe.name.localizedCaseInsensitiveContains(word)
                || recipe.description.localizedCaseInsensitiveContains(word)
        }
    }

    private var shown: [Recipe] { recipes.recipes.filter { Self.matches($0, query: query) } }
    private var shownArchived: [Recipe] { recipes.archived.filter { Self.matches($0, query: query) } }

    var body: some View {
        VStack(alignment: .leading, spacing: 0) {
            header
            if !isCollapsed {
                Divider().background(Theme.border)
                VStack(alignment: .leading, spacing: 6) {
                    searchField
                    // FULLRES-1: no recipe goes on while the photo's
                    // full-resolution image is still loading.
                    list
                        .disabled(model.isFullResPending)
                        .opacity(model.isFullResPending ? 0.55 : 1)
                }
                .padding(10)
            }
        }
        .task { await recipes.ensureLoaded() }
        .confirmationDialog("Delete “\(deleteCandidate?.name ?? "")”?",
                            isPresented: Binding(get: { deleteCandidate != nil }, set: { if !$0 { deleteCandidate = nil } }),
                            titleVisibility: .visible) {
            Button("Delete", role: .destructive) {
                if let recipe = deleteCandidate { Task { await recipes.delete(recipe) } }
                deleteCandidate = nil
            }
            if deleteCandidate?.archived == false {
                Button("Archive Instead") {
                    if let recipe = deleteCandidate { Task { await recipes.setArchived(recipe, true) } }
                    deleteCandidate = nil
                }
            }
            Button("Cancel", role: .cancel) { deleteCandidate = nil }
        } message: {
            Text(RecipesModel.deleteWarning(for: deleteCandidate))
        }
    }

    private var header: some View {
        Button(action: { withAnimation { isCollapsed.toggle() } }) {
            HStack(spacing: 6) {
                Image(systemName: "book.closed")
                    .foregroundColor(Theme.textPrimary)
                Text("Recipes")
                    .font(.system(size: 11, weight: .semibold))
                    .textCase(.uppercase)
                    .foregroundColor(Theme.textPrimary)
                if !recipes.recipes.isEmpty {
                    Text("\(recipes.recipes.count)")
                        .font(.custom("Menlo", size: 9))
                        .foregroundColor(Theme.textSecondary)
                }
                Spacer()
                Image(systemName: isCollapsed ? "chevron.right" : "chevron.down")
                    .foregroundColor(Theme.textSecondary)
                    .font(.system(size: 10))
            }
            .contentShape(Rectangle())
        }
        .buttonStyle(.plain)
        .padding(.horizontal, 10)
        .padding(.vertical, 6)
        .help(isCollapsed ? "Show recipes" : "Hide recipes")
    }

    private var searchField: some View {
        HStack(spacing: 4) {
            Image(systemName: "magnifyingglass")
                .font(.system(size: 10))
                .foregroundColor(Theme.textSecondary)
            TextField("Search recipes", text: $query)
                .textFieldStyle(.plain)
                .font(.system(size: 11))
                .focused($searchFocused)
                .onExitCommand { query = ""; searchFocused = false }
            if !query.isEmpty {
                Button(action: { query = "" }) {
                    Image(systemName: "xmark.circle.fill")
                        .font(.system(size: 10))
                        .foregroundColor(Theme.textSecondary)
                }
                .buttonStyle(.plain)
                .help("Clear the search (esc)")
            }
        }
        .padding(.horizontal, 6)
        .padding(.vertical, 4)
        .background(RoundedRectangle(cornerRadius: 4).fill(Theme.background.opacity(0.7)))
        .overlay(RoundedRectangle(cornerRadius: 4)
            .stroke(searchFocused ? Theme.textAccent : Theme.border, lineWidth: 1))
        .disabled(recipes.all.isEmpty)
    }

    @ViewBuilder
    private var list: some View {
        if recipes.all.isEmpty {
            note(recipes.isLoading ? "Loading…" : "No recipes yet. Save the chain as one from the book menu in the Chain panel.")
        } else if shown.isEmpty && shownArchived.isEmpty {
            note("No recipe matches \"\(query.trimmingCharacters(in: .whitespaces))\".")
        } else {
            ScrollView(.vertical) {
                VStack(alignment: .leading, spacing: 4) {
                    if recipes.recipes.isEmpty {
                        note("Every recipe is archived.")
                    }
                    ForEach(shown) { row($0) }
                    if !shownArchived.isEmpty { archivedSection }
                }
            }
        }
    }

    /// The archive, folded by default; a search that matches only archived
    /// recipes opens it so the match is not hidden.
    private var archivedSection: some View {
        let open = archivedShown || (shown.isEmpty && !query.trimmingCharacters(in: .whitespaces).isEmpty)
        return VStack(alignment: .leading, spacing: 4) {
            Button(action: { archivedShown.toggle() }) {
                HStack(spacing: 4) {
                    Image(systemName: open ? "chevron.down" : "chevron.right")
                        .font(.system(size: 8))
                    Image(systemName: "archivebox")
                    Text("Archived")
                    Text("\(shownArchived.count)")
                        .font(.custom("Menlo", size: 9))
                    Spacer(minLength: 0)
                }
                .font(.system(size: 10))
                .foregroundColor(Theme.textSecondary)
                .padding(.top, 4)
                .contentShape(Rectangle())
            }
            .buttonStyle(.plain)
            .help(open ? "Hide archived recipes" : "Show archived recipes")
            if open {
                ForEach(shownArchived) { archivedRow($0) }
            }
        }
    }

    private func archivedRow(_ recipe: Recipe) -> some View {
        HStack(spacing: 4) {
            Image(systemName: "book.closed")
            Text(recipe.name)
                .lineLimit(1)
                .truncationMode(.tail)
            Spacer(minLength: 0)
            HStack(spacing: Self.rowIconSpacing) {
                rowIcon("arrow.uturn.backward", help: "Restore to the recipes list") {
                    Task { await recipes.setArchived(recipe, false) }
                }
                rowIcon("trash", help: "Delete…") { deleteCandidate = recipe }
            }
        }
        .font(.system(size: 10))
        .foregroundColor(Theme.textSecondary)
        .padding(.horizontal, 7)
        .padding(.vertical, 3)
        .frame(maxWidth: .infinity, alignment: .leading)
        .background(RoundedRectangle(cornerRadius: 4).stroke(Theme.border, lineWidth: 1))
    }

    private func row(_ recipe: Recipe) -> some View {
        ZStack(alignment: .trailing) {
            Button(action: { model.applyRecipe(recipe.id, mode: "append") }) {
                HStack(spacing: 4) {
                    Image(systemName: "book.closed")
                    Text(recipe.name)
                        .lineLimit(1)
                        .truncationMode(.tail)
                    Spacer(minLength: 0)
                }
                .font(.system(size: 10))
                .padding(.leading, 7)
                .padding(.trailing, 7 + Self.rowIconsWidth) // room for the icons laid over the row
                .padding(.vertical, 3)
                .frame(maxWidth: .infinity, alignment: .leading)
            }
            .vurioButtonStyle(tint: Theme.textAccent)
            .disabled(!hasImage)
            .hoverCallout(recipe.description.uppercased())
            .onDrag { NSItemProvider(object: NSString(string: Self.dragPrefix + recipe.id)) }
            HStack(spacing: Self.rowIconSpacing) {
                rowIcon("archivebox", help: "Archive: take it out of this list, keep the recipe") {
                    Task { await recipes.setArchived(recipe, true) }
                }
                rowIcon("trash", help: "Delete…") { deleteCandidate = recipe }
            }
            .padding(.trailing, 7)
        }
    }

    private static let rowIconSize: CGFloat = 16
    private static let rowIconSpacing: CGFloat = 2
    /// Two icons, the gap between them, and a gap before them.
    private static let rowIconsWidth: CGFloat = rowIconSize * 2 + rowIconSpacing * 2

    /// A small icon button at the end of a recipe row. Like the app's other
    /// icon buttons it lifts onto a tinted pad while the pointer is over it
    /// (the trash in the warning colour).
    private func rowIcon(_ systemName: String, help: String, action: @escaping () -> Void) -> some View {
        Button(action: action) {
            Image(systemName: systemName)
                .font(.system(size: 10))
        }
        .buttonStyle(.vurioIcon(tint: systemName == "trash" ? Theme.warning : Theme.textPrimary,
                                size: Self.rowIconSize, bordered: false))
        .help(help)
    }

    private func note(_ text: String) -> some View {
        Text(text)
            .font(.caption)
            .foregroundColor(Theme.textSecondary)
            .fixedSize(horizontal: false, vertical: true)
    }
}

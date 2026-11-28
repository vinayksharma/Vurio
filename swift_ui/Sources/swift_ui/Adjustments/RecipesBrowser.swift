import SwiftUI

/// CHAIN-3: the saved recipes, in the viewer's left panel under the
/// histogram. A search box on top narrows the list by name and description;
/// click a recipe to add it to the chain, drag it to a place in the chain,
/// or right-click to replace the chain with it.
struct RecipesBrowser: View {
    @ObservedObject var model: AdjustmentsViewModel
    let hasImage: Bool
    @ObservedObject private var recipes = RecipesModel.shared
    @AppStorage("recipes.collapsed") private var isCollapsed = false
    @State private var query = ""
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

    private var batchSuffix: String { model.isBatch ? " (\(model.batchPaths.count) photos)" : "" }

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
        .disabled(recipes.recipes.isEmpty)
    }

    @ViewBuilder
    private var list: some View {
        if recipes.recipes.isEmpty {
            note(recipes.isLoading ? "Loading…" : "No recipes yet. Save the chain as one from the book menu in the Chain panel.")
        } else if shown.isEmpty {
            note("No recipe matches \"\(query.trimmingCharacters(in: .whitespaces))\".")
        } else {
            ScrollView(.vertical) {
                VStack(alignment: .leading, spacing: 4) {
                    ForEach(shown) { row($0) }
                }
            }
        }
    }

    private func row(_ recipe: Recipe) -> some View {
        Button(action: { model.applyRecipe(recipe.id, mode: "append") }) {
            HStack(spacing: 4) {
                Image(systemName: "book.closed")
                Text(recipe.name)
                    .lineLimit(1)
                    .truncationMode(.tail)
                Spacer(minLength: 0)
            }
            .font(.system(size: 10))
            .padding(.horizontal, 7)
            .padding(.vertical, 3)
            .frame(maxWidth: .infinity, alignment: .leading)
        }
        .vurioButtonStyle(tint: Theme.textAccent)
        .disabled(!hasImage)
        .hoverCallout(recipe.description.uppercased())
        .onDrag { NSItemProvider(object: NSString(string: Self.dragPrefix + recipe.id)) }
        .contextMenu {
            Button("Add to chain" + batchSuffix) { model.applyRecipe(recipe.id, mode: "append") }
            Button("Replace chain" + batchSuffix) { model.applyRecipe(recipe.id, mode: "replace") }
        }
    }

    private func note(_ text: String) -> some View {
        Text(text)
            .font(.caption)
            .foregroundColor(Theme.textSecondary)
            .fixedSize(horizontal: false, vertical: true)
    }
}

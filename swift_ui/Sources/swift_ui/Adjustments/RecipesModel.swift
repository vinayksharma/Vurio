import AppKit
import Foundation
import GRPC

/// CHAIN-3 (docs/todo_tool_chain.md §7): the recipe list as the viewer's
/// catalogue and the Settings section both see it. The server validates
/// and stores; this fetches, caches, and writes/reads the interchange
/// files the user picks (the server stays out of their folders).
struct Recipe: Identifiable, Equatable {
    let id: String
    let name: String
    let description: String
    let chainJSON: String
    let nodeCount: Int
    let includesGeometry: Bool
    let source: String
    let updatedAt: Int64
    /// Kept on the server but left out of the catalogue until restored.
    let archived: Bool

    /// A starter recipe that came with the app. Deleting one is final: it
    /// is offered to a library only once.
    var isBuiltin: Bool { source == "builtin" }

    init(_ r: Vurio_Dedup_Recipe) {
        id = r.id
        name = r.name
        description = r.description_p
        chainJSON = r.chainJson
        nodeCount = Int(r.nodeCount)
        includesGeometry = r.includesGeometry
        source = r.source
        updatedAt = r.updatedAt
        archived = r.archived
    }
}

struct RecipeImportOutcome: Identifiable {
    let id = UUID()
    let name: String
    let outcome: String
    let message: String
    /// SPEC-3: what the recipe needs that this server does not have, as
    /// the file lists it. Not empty: it was made with a newer Vurio.
    var lacking: [String] = []

    var refused: Bool { outcome == "error" }
    var needsNewer: Bool { refused && !lacking.isEmpty }
}

struct RecipeImportSummary {
    var imported = 0
    var replaced = 0
    var skipped = 0
    var outcomes: [RecipeImportOutcome] = []
    var error: String?
    /// The file's name, for the result's heading.
    var fileName = ""
    /// Set when the file was written for a later specification than the
    /// server reads: (file's minor, server's minor).
    var newerSpecification: (file: Int, server: Int)?

    var needingNewer: Int { outcomes.filter(\.needsNewer).count }
    var refused: Int { outcomes.filter(\.refused).count }
}

@MainActor
final class RecipesModel: ObservableObject {
    static let shared = RecipesModel()

    /// The catalogue: every recipe that is not archived.
    @Published private(set) var recipes: [Recipe] = []
    /// Recipes taken out of the catalogue; they can be restored or deleted.
    @Published private(set) var archived: [Recipe] = []
    /// Both, catalogue first.
    var all: [Recipe] { recipes + archived }
    @Published private(set) var isLoading = false
    @Published private(set) var lastError: String?

    private var loaded = false

    func ensureLoaded() async {
        if !loaded { await reload() }
    }

    func reload() async {
        guard let client = VurioGrpcClient.shared.recipes else { return }
        isLoading = true
        defer { isLoading = false }
        do {
            let list = try await client.listRecipes(Vurio_Dedup_Empty())
            let everything = list.recipes.map(Recipe.init)
            recipes = everything.filter { !$0.archived }
            archived = everything.filter(\.archived)
            loaded = true
            lastError = nil
        } catch {
            if !isGrpcCancellation(error) { lastError = Self.message(error) }
        }
    }

    /// Save a photo's committed chain (or an explicit chain) under a name.
    @discardableResult
    func save(name: String, description: String, chainJSON: String?, fromFilePath: String?, includeGeometry: Bool) async -> Recipe? {
        guard let client = VurioGrpcClient.shared.recipes else { return nil }
        do {
            let response = try await client.saveRecipe(Vurio_Dedup_SaveRecipeRequest.with {
                $0.name = name
                $0.description_p = description
                if let chainJSON { $0.chainJson = chainJSON }
                if let fromFilePath { $0.fromFilePath = fromFilePath }
                $0.includeGeometry = includeGeometry
            })
            await reload()
            lastError = nil
            return Recipe(response.recipe)
        } catch {
            lastError = Self.message(error)
            MessageCenter.shared.post(lastError ?? "The recipe could not be saved")
            return nil
        }
    }

    func rename(_ recipe: Recipe, to name: String, description: String? = nil) async -> Bool {
        guard let client = VurioGrpcClient.shared.recipes else { return false }
        do {
            _ = try await client.updateRecipe(Vurio_Dedup_UpdateRecipeRequest.with {
                $0.id = recipe.id
                $0.name = name
                $0.description_p = description ?? recipe.description
            })
            await reload()
            lastError = nil
            return true
        } catch {
            lastError = Self.message(error)
            MessageCenter.shared.post(lastError ?? "The recipe could not be renamed")
            return false
        }
    }

    /// Archive a recipe (out of the catalogue, kept) or restore it.
    func setArchived(_ recipe: Recipe, _ archived: Bool) async {
        guard let client = VurioGrpcClient.shared.recipes else { return }
        do {
            _ = try await client.setRecipeArchived(Vurio_Dedup_SetRecipeArchivedRequest.with {
                $0.id = recipe.id
                $0.archived = archived
            })
            await reload()
            lastError = nil
        } catch {
            lastError = Self.message(error)
            MessageCenter.shared.post(lastError ?? "The recipe could not be \(archived ? "archived" : "restored")")
        }
    }

    /// What the delete confirmation says under its title.
    static func deleteWarning(for recipe: Recipe?) -> String {
        let kept = "Photos the recipe was applied to keep their edits; only the recipe goes."
        guard recipe?.isBuiltin == true else { return kept }
        return kept + " This is a starter recipe and will not come back; archive it to keep it out of the way instead."
    }

    func delete(_ recipe: Recipe) async {
        guard let client = VurioGrpcClient.shared.recipes else { return }
        do {
            _ = try await client.deleteRecipe(Vurio_Dedup_RecipeIdRequest.with { $0.id = recipe.id })
            await reload()
            lastError = nil
        } catch {
            lastError = Self.message(error)
            MessageCenter.shared.post(lastError ?? "The recipe could not be deleted")
        }
    }

    /// The pipeline file text (SPEC-1, `vurio-pipeline`) for the ids (all when empty).
    func exportText(ids: [String]) async -> String? {
        guard let client = VurioGrpcClient.shared.recipes else { return nil }
        do {
            return try await client.exportRecipes(Vurio_Dedup_RecipeIdsRequest.with { $0.ids = ids }).json
        } catch {
            lastError = Self.message(error)
            return nil
        }
    }

    func importText(_ text: String, policy: String) async -> RecipeImportSummary {
        var summary = RecipeImportSummary()
        guard let client = VurioGrpcClient.shared.recipes else {
            summary.error = "Not connected"
            return summary
        }
        do {
            let result = try await client.importRecipes(Vurio_Dedup_ImportRecipesRequest.with {
                $0.json = text
                $0.conflictPolicy = policy
            })
            summary.imported = Int(result.imported)
            summary.replaced = Int(result.replaced)
            summary.skipped = Int(result.skipped)
            // SPEC-3: which of the refused ones need a newer Vurio.
            let server = await serverFeatures()
            let needs = server.map { RecipeRequirements.needs(ofFile: text, features: $0.features) }
            summary.outcomes = result.outcomes.map {
                RecipeImportOutcome(name: $0.name, outcome: $0.outcome, message: $0.message,
                                    lacking: needs?.missing[$0.name] ?? [])
            }
            if let server, let minor = needs?.minor, minor > server.minor {
                summary.newerSpecification = (minor, server.minor)
            }
            if !result.success { summary.error = result.errorMessage }
            await reload()
        } catch {
            summary.error = Self.message(error)
        }
        return summary
    }

    /// SPEC-3: what the server's pipeline reader has. Asked once.
    private var features: (features: [String], minor: Int)?
    private func serverFeatures() async -> (features: [String], minor: Int)? {
        if let features { return features }
        guard let client = VurioGrpcClient.shared.adjustments,
              let reply = try? await client.describeTools(Vurio_Dedup_Empty()), !reply.features.isEmpty else { return nil }
        features = (reply.features, Int(reply.pipelineMinor))
        return features
    }

    /// Validate a chain (pasted text) before it is committed.
    func validate(chainJSON: String, filePath: String?) async -> (ok: Bool, error: String) {
        guard let client = VurioGrpcClient.shared.recipes else { return (false, "Not connected") }
        do {
            let r = try await client.validateChain(Vurio_Dedup_ValidateChainRequest.with {
                $0.chainJson = chainJSON
                if let filePath { $0.filePath = filePath }
            })
            return (r.ok, r.errorMessage)
        } catch {
            return (false, Self.message(error))
        }
    }

    /// LOOK-4: the signals the server offers, with this photo's readings.
    func sceneSignals(filePath: String) async -> [SceneSignal] {
        guard let client = VurioGrpcClient.shared.recipes else { return [] }
        let response = try? await client.getSceneSignals(Vurio_Dedup_SceneSignalsRequest.with { $0.filePath = filePath })
        return response?.signals.map(SceneSignal.init) ?? []
    }

    /// SPEC-1e: check a condition and answer it for a photo. An empty
    /// expression only lists what a condition can read.
    /// `parameters` (CAP-1b): the knobs of the recipe the condition's step
    /// belongs to, read as `params.<id>`; they are listed with the rest.
    func checkCondition(_ expression: String, filePath: String?, parameters: [String: Double] = [:]) async -> ConditionCheck {
        guard let client = VurioGrpcClient.shared.recipes else { return ConditionCheck(error: "Not connected") }
        do {
            let r = try await client.checkCondition(Vurio_Dedup_CheckConditionRequest.with {
                $0.expression = expression
                if let filePath { $0.filePath = filePath }
                $0.parameters = parameters
            })
            return ConditionCheck(ok: r.ok, error: r.errorMessage, answer: r.answered ? r.answer : nil,
                                  fields: r.fields.map {
                                      ConditionField(path: $0.path, kind: $0.kind, optional: $0.optional,
                                                     hasValue: $0.hasValue_p, valueText: $0.valueText)
                                  } + ConditionField.knobs(parameters))
        } catch {
            return ConditionCheck(error: Self.message(error))
        }
    }

    /// LOOK-5: the chain with every driven value written for this photo's
    /// scene. Nothing is committed. Nil with the reason when it is refused.
    func resolveDrivers(chainJSON: String, filePath: String) async -> (chain: ChainDocument?, error: String) {
        let r = await resolveForPhoto(chainJSON: chainJSON, filePath: filePath)
        return (r.chain, r.error)
    }

    /// LOOK-5 and SPEC-1: a chain from another photo made this photo's:
    /// driven values written, and steps and branches switched by their
    /// conditions. `unanswered` lists conditions with no answer here.
    func resolveForPhoto(chainJSON: String, filePath: String) async
        -> (chain: ChainDocument?, error: String, unanswered: [String]) {
        guard let client = VurioGrpcClient.shared.recipes else { return (nil, "Not connected", []) }
        do {
            let r = try await client.resolveDrivers(Vurio_Dedup_ResolveDriversRequest.with {
                $0.filePath = filePath
                $0.chainJson = chainJSON
            })
            guard r.ok else { return (nil, r.errorMessage, []) }
            guard let chain = ChainDocument.parseChainText(r.chainJson) else {
                return (nil, "The server returned no chain", [])
            }
            return (chain, "", r.conditionErrors)
        } catch {
            return (nil, Self.message(error), [])
        }
    }

    /// CAP-1b: the chain with the knobs of one applied recipe moved to
    /// `values` and everything that follows them written. Nothing is saved.
    /// `filePath`: the photograph, so a condition that reads a knob and
    /// the photograph is answered again too.
    func setChainParameters(chainJSON: String, groupID: String, values: [String: Double], filePath: String? = nil) async
        -> (chain: ChainDocument?, error: String) {
        guard let client = VurioGrpcClient.shared.recipes else { return (nil, "Not connected") }
        do {
            let r = try await client.setChainParameters(Vurio_Dedup_SetChainParametersRequest.with {
                $0.chainJson = chainJSON
                $0.groupID = groupID
                $0.values = values
                if let filePath { $0.filePath = filePath }
            })
            guard r.ok else { return (nil, r.errorMessage) }
            guard let chain = ChainDocument.parseChainText(r.chainJson) else { return (nil, "The server returned no chain") }
            return (chain, "")
        } catch {
            return (nil, Self.message(error))
        }
    }

    /// Apply onto a photo; returns the commit response (revision, history).
    func apply(_ recipeID: String, to filePath: String, mode: String, index: Int) async -> Vurio_Dedup_SetAdjustmentsResponse? {
        guard let client = VurioGrpcClient.shared.recipes else { return nil }
        do {
            let r = try await client.applyRecipe(Vurio_Dedup_ApplyRecipeRequest.with {
                $0.filePath = filePath
                $0.recipeID = recipeID
                $0.mode = mode
                $0.index = Int32(index)
            })
            lastError = nil
            return r
        } catch {
            lastError = Self.message(error)
            MessageCenter.shared.post(lastError ?? "The recipe could not be applied")
            return nil
        }
    }

    /// AUTO-1: the server measures the photo and commits its Auto group.
    func autoEnhance(_ filePath: String) async -> Vurio_Dedup_SetAdjustmentsResponse? {
        guard let client = VurioGrpcClient.shared.recipes else { return nil }
        do {
            let r = try await client.autoEnhance(Vurio_Dedup_AdjustmentsFileRequest.with { $0.filePath = filePath })
            lastError = nil
            return r
        } catch {
            lastError = Self.message(error)
            return nil
        }
    }

    // MARK: - Files (the client owns the user's folders)

    /// Ask for a destination and write the export there.
    func exportToFile(ids: [String]) async {
        guard let text = await exportText(ids: ids) else { return }
        let panel = NSSavePanel()
        panel.title = ids.isEmpty ? "Export all recipes" : "Export \(ids.count) recipe\(ids.count == 1 ? "" : "s")"
        panel.nameFieldStringValue = ids.count == 1 && all.contains(where: { $0.id == ids[0] })
            ? "\(all.first { $0.id == ids[0] }!.name).vurio-pipeline.json"
            : "recipes.vurio-pipeline.json"
        panel.canCreateDirectories = true
        guard panel.runModal() == .OK, let url = panel.url else { return }
        do {
            try text.write(to: url, atomically: true, encoding: .utf8)
            MessageCenter.shared.post("Recipes exported to \(url.lastPathComponent)")
        } catch {
            MessageCenter.shared.post("Could not write \(url.lastPathComponent): \(error.localizedDescription)")
        }
    }

    /// Ask for files and import each with the policy.
    func importFromFiles(policy: String) async -> [RecipeImportSummary] {
        let panel = NSOpenPanel()
        panel.title = "Import recipes"
        panel.canChooseFiles = true
        panel.canChooseDirectories = false
        panel.allowsMultipleSelection = true
        guard panel.runModal() == .OK else { return [] }
        var summaries: [RecipeImportSummary] = []
        for url in panel.urls {
            guard let text = try? String(contentsOf: url, encoding: .utf8) else {
                var s = RecipeImportSummary()
                s.error = "Could not read \(url.lastPathComponent)"
                s.fileName = url.lastPathComponent
                summaries.append(s)
                continue
            }
            var summary = await importText(text, policy: policy)
            summary.fileName = url.lastPathComponent
            summaries.append(summary)
        }
        return summaries
    }

    private static func message(_ error: Error) -> String {
        (error as? GRPCStatus)?.message ?? error.localizedDescription
    }
}

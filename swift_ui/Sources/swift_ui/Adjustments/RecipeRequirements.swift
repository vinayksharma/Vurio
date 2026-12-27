import Foundation

// SPEC-3 (docs/todo_pipeline_spec.md §5c): a pipeline file lists what each
// recipe needs (`requires`), and the server says what it has
// (`DescribeTools.features`). The server decides what is imported; the
// client reads the two lists to tell the user which of the refused recipes
// were made with a newer Vurio, apart from the ones that are simply wrong.

enum RecipeRequirements {
    /// What one file asks for.
    struct FileNeeds: Equatable {
        /// Recipe name → the entries of its `requires` the server lacks.
        var missing: [String: [String]] = [:]
        /// The specification's minor version the file was written for.
        var minor: Int?
    }

    /// Whether `features` covers `requirement`. A tool or mask source
    /// ("tool.grain@2") is had at every version up to the one listed.
    static func has(_ requirement: String, in features: [String]) -> Bool {
        if features.contains(requirement) { return true }
        guard let (name, version) = versioned(requirement) else { return false }
        return features.contains { versioned($0).map { $0.name == name && $0.version >= version } ?? false }
    }

    /// "tool.grain@2" → ("tool.grain", 2); nil for a name without a version.
    static func versioned(_ requirement: String) -> (name: String, version: Int)? {
        guard let at = requirement.lastIndex(of: "@"), let version = Int(requirement[requirement.index(after: at)...]) else {
            return nil
        }
        return (String(requirement[..<at]), version)
    }

    /// Read a pipeline file's needs against the server's features. A file
    /// that is not a pipeline file, or lists nothing, needs nothing here.
    static func needs(ofFile text: String, features: [String]) -> FileNeeds {
        var out = FileNeeds()
        guard let data = text.data(using: .utf8),
              let file = try? JSONSerialization.jsonObject(with: data) as? [String: Any] else { return out }
        out.minor = (file["minor"] as? NSNumber)?.intValue
        for case let pipeline as [String: Any] in file["pipelines"] as? [Any] ?? [] {
            guard let name = pipeline["name"] as? String, let required = pipeline["requires"] as? [Any] else { continue }
            let lacking = required.compactMap { $0 as? String }.filter { !has($0, in: features) }
            if !lacking.isEmpty { out.missing[name] = lacking }
        }
        return out
    }

    /// A requirement in words, for a line under the recipe's name.
    static func phrase(_ requirement: String) -> String {
        let (name, version) = versioned(requirement).map { ($0.name, Optional($0.version)) } ?? (requirement, nil)
        let parts = name.split(separator: ".", maxSplits: 1).map(String.init)
        guard parts.count == 2 else { return requirement }
        let what = parts[1]
        switch parts[0] {
        case "tool":
            if what == "recipe" { return "a step that runs another recipe" }
            return version.map { "the tool \(what) (version \($0))" } ?? "the tool \(what)"
        case "mask": return version.map { "the mask \(what) (version \($0))" } ?? "the mask \(what)"
        case "blend": return "the blend mode \(what)"
        case "signal": return "the scene signal \(what)"
        case "field": return "the condition value \(what)"
        case "spec":
            switch what {
            case "parameters": return "recipe parameters"
            case "parameters.conditions": return "conditions that read a recipe parameter"
            case "choose": return "branches of which one is chosen"
            default: return requirement
            }
        default: return requirement
        }
    }
}

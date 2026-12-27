import Foundation

// CAP-1b (docs/todo_pipeline_spec.md §5d): a recipe's parameters. A driver
// that follows one is `{"param": id, "points": …, "declaration": {label,
// min, max, default, description?}, "value"?: n}`. The server reads and
// writes them (`SetChainParameters`); the client only lists the knobs of an
// applied recipe and carries the drivers untouched in `extras`.

/// One knob of an applied recipe, as its drivers describe it.
struct RecipeKnob: Equatable, Identifiable {
    let id: String
    let label: String
    let min: Double
    let max: Double
    let defaultValue: Double
    /// Where it stands on this photo.
    let value: Double
    let description: String

    var range: ClosedRange<Double> { min...Swift.max(max, min + 1e-9) }
    /// A hundredth of the range, in round figures.
    var step: Double {
        let raw = (max - min) / 100
        guard raw > 0 else { return 0.01 }
        let magnitude = pow(10, floor(log10(raw)))
        return (raw / magnitude).rounded() * magnitude
    }

    /// Nil when `json` is not a driver that follows a declared parameter.
    init?(driver json: Any?) {
        guard let object = json as? [String: Any], let id = object["param"] as? String, !id.isEmpty,
              let declaration = object["declaration"] as? [String: Any],
              let lo = (declaration["min"] as? NSNumber)?.doubleValue,
              let hi = (declaration["max"] as? NSNumber)?.doubleValue,
              let def = (declaration["default"] as? NSNumber)?.doubleValue, lo < hi else { return nil }
        self.id = id
        let label = declaration["label"] as? String ?? ""
        self.label = label.isEmpty ? id : label
        min = lo
        max = hi
        defaultValue = def
        value = Swift.min(hi, Swift.max(lo, (object["value"] as? NSNumber)?.doubleValue ?? def))
        description = declaration["description"] as? String ?? ""
    }
}

extension ChainDrivers {
    /// Whether the target's driver follows a recipe parameter.
    static func followsParameter(in extras: [String: Any], target: String) -> Bool {
        (((extras[key] as? [String: Any])?[target]) as? [String: Any])?["param"] is String
    }

    /// The knob the target follows; nil when it follows none.
    static func knob(in extras: [String: Any], target: String) -> RecipeKnob? {
        RecipeKnob(driver: (extras[key] as? [String: Any])?[target])
    }

    /// The knobs the drivers in `extras` follow, targets in name order.
    static func knobs(in extras: [String: Any]) -> [RecipeKnob] {
        guard let drivers = extras[key] as? [String: Any] else { return [] }
        return drivers.keys.sorted().compactMap { RecipeKnob(driver: drivers[$0]) }
    }
}

extension ChainDocument {
    /// The knobs a condition on the step or branch `id` reads as
    /// `params.<id>`: those of the applied recipe its trunk step belongs
    /// to (the trunk steps sharing its group; the steps in no group are
    /// one scope), each where it stands. The server uses the same rule.
    func knobValues(forItem id: String) -> [String: Double] {
        func holds(_ node: ChainNode) -> Bool {
            if node.id == id { return true }
            for lane in node.lanes ?? [] {
                if lane.id == id { return true }
                if lane.steps.contains(where: holds) { return true }
            }
            return false
        }
        guard let trunk = nodes.first(where: holds) else { return [:] }
        let group = trunk.groupID
        let scope = nodes.filter { $0.groupID == group }.map(\.id)
        return Dictionary(knobs(ofNodes: scope).map { ($0.id, $0.value) }, uniquingKeysWith: { first, _ in first })
    }

    /// The knobs of the steps `ids` (an applied recipe's), each once, in
    /// the order the steps first use them.
    func knobs(ofNodes ids: [String]) -> [RecipeKnob] {
        var out: [RecipeKnob] = []
        var seen = Set<String>()
        func take(_ extras: [String: Any]) {
            for knob in ChainDrivers.knobs(in: extras) where seen.insert(knob.id).inserted { out.append(knob) }
        }
        for id in ids {
            guard let node = nodes.first(where: { $0.id == id }) else { continue }
            func visit(_ n: ChainNode) {
                take(n.extras)
                for lane in n.lanes ?? [] {
                    take(lane.extras)
                    for step in lane.steps { visit(step) }
                }
            }
            visit(node)
        }
        return out
    }
}

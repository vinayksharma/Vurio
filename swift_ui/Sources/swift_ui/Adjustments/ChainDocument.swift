import Foundation

/// CHAIN-1 (docs/todo_tool_chain.md §4): one node of a photo's chain, as
/// the client edits it. `params` is the tool's section; unknown keys on the
/// node round-trip in `extras` so a newer build's data survives this one.
struct ChainNode: Identifiable, Equatable {
    var id: String
    var tool: String
    var version: Int
    var enabled: Bool
    var params: [String: Any]
    /// Layer/raster nodes only; nil = the server default ("normal", 1.0).
    var blend: String?
    var strength: Double?
    /// CHAIN-4: a split node's lanes (nil for a tool node).
    var lanes: [Lane]?
    var extras: [String: Any]

    static let splitTool = "split"
    var isSplit: Bool { tool == ChainNode.splitTool }

    init(id: String = ChainNode.newID(), tool: String, version: Int = 1, enabled: Bool = true,
         params: [String: Any] = [:], blend: String? = nil, strength: Double? = nil, lanes: [Lane]? = nil,
         extras: [String: Any] = [:]) {
        self.id = id
        self.tool = tool
        self.version = version
        self.enabled = enabled
        self.params = params
        self.blend = blend
        self.strength = strength
        self.lanes = lanes
        self.extras = extras
    }

    /// A split with one lane covering the whole image.
    static func split(name: String = "Lane 1") -> ChainNode {
        ChainNode(tool: splitTool, lanes: [Lane(name: name)])
    }

    static func == (lhs: ChainNode, rhs: ChainNode) -> Bool {
        lhs.id == rhs.id && lhs.tool == rhs.tool && lhs.version == rhs.version && lhs.enabled == rhs.enabled
            && lhs.blend == rhs.blend && lhs.strength == rhs.strength && lhs.lanes == rhs.lanes
            && NSDictionary(dictionary: lhs.params).isEqual(to: rhs.params)
            && NSDictionary(dictionary: lhs.extras).isEqual(to: rhs.extras)
    }

    /// Eight base32 characters, the server's convention; the server checks
    /// uniqueness within a document.
    static func newID() -> String {
        let alphabet = Array("abcdefghijklmnopqrstuvwxyz234567")
        return String((0..<8).map { _ in alphabet[Int.random(in: 0..<alphabet.count)] })
    }

    /// The node with new ids for itself, its lanes and their steps, so a
    /// copy never collides with the chain it lands in.
    func withFreshIDs() -> ChainNode {
        var copy = self
        copy.id = ChainNode.newID()
        if var lanes = copy.lanes {
            for li in lanes.indices {
                lanes[li].id = ChainNode.newID()
                // A step may itself be a split: its lanes get new ids too.
                lanes[li].steps = lanes[li].steps.map { $0.withFreshIDs() }
            }
            copy.lanes = lanes
        }
        return copy
    }

    /// Every node below this one: its lanes' steps, and theirs, in order.
    var descendantNodes: [ChainNode] {
        var out: [ChainNode] = []
        for lane in lanes ?? [] {
            for step in lane.steps {
                out.append(step)
                out.append(contentsOf: step.descendantNodes)
            }
        }
        return out
    }

    /// Every lane below this node, at any depth.
    var descendantLanes: [Lane] {
        var out: [Lane] = []
        for lane in lanes ?? [] {
            out.append(lane)
            for step in lane.steps { out.append(contentsOf: step.descendantLanes) }
        }
        return out
    }

    /// Visits this node, then every lane and node below it, changing them
    /// in place. A lane is visited before its steps.
    mutating func mutateSubtree(node: (inout ChainNode) -> Void, lane: (inout Lane) -> Void) {
        node(&self)
        guard var own = lanes else { return }
        for li in own.indices {
            lane(&own[li])
            for si in own[li].steps.indices { own[li].steps[si].mutateSubtree(node: node, lane: lane) }
        }
        lanes = own
    }

    private static let knownKeys: Set<String> = ["id", "tool", "version", "enabled", "params", "blend", "strength", "lanes"]

    init?(json: [String: Any]) {
        guard let tool = json["tool"] as? String, !tool.isEmpty else { return nil }
        self.tool = tool
        id = (json["id"] as? String).flatMap { $0.isEmpty ? nil : $0 } ?? ChainNode.newID()
        enabled = json["enabled"] as? Bool ?? true
        params = json["params"] as? [String: Any] ?? [:]
        version = params["version"] as? Int ?? (json["version"] as? Int ?? 1)
        blend = json["blend"] as? String
        strength = (json["strength"] as? NSNumber)?.doubleValue
        if tool == ChainNode.splitTool {
            lanes = (json["lanes"] as? [[String: Any]])?.map(Lane.init(json:)) ?? []
        }
        extras = json.filter { !ChainNode.knownKeys.contains($0.key) }
    }

    func toJSON() -> [String: Any] {
        var object = extras
        object["id"] = id
        object["tool"] = tool
        object["version"] = version
        if !enabled { object["enabled"] = false }
        object["params"] = params
        if let blend { object["blend"] = blend }
        if let strength { object["strength"] = strength }
        if let lanes { object["lanes"] = lanes.map { $0.toJSON() } }
        return object
    }
}

// MARK: - Lanes (CHAIN-4, docs §4)

struct MaskComponent: Equatable {
    var source: String
    var params: [String: Any]
    var op: String // add | subtract | intersect
    /// Keys this build does not model (`version`, anything newer) round-trip
    /// verbatim (docs §4).
    var extras: [String: Any] = [:]

    static let ops = ["add", "subtract", "intersect"]

    init(source: String = "full", params: [String: Any] = [:], op: String = "add") {
        self.source = source
        self.params = params
        self.op = op
    }

    init(json: [String: Any]) {
        source = json["source"] as? String ?? "full"
        params = json["params"] as? [String: Any] ?? [:]
        op = json["op"] as? String ?? "add"
        extras = json.filter { !["source", "params", "op"].contains($0.key) }
    }

    func toJSON() -> [String: Any] {
        var o = extras
        o["source"] = source
        o["params"] = params
        if op != "add" { o["op"] = op }
        return o
    }

    static func == (lhs: MaskComponent, rhs: MaskComponent) -> Bool {
        lhs.source == rhs.source && lhs.op == rhs.op && NSDictionary(dictionary: lhs.params).isEqual(to: rhs.params)
    }
}

struct MaskSpec: Equatable {
    var components: [MaskComponent] = [MaskComponent()]
    var invert = false
    var feather = 0.0

    init() {}

    init(json: [String: Any]) {
        components = (json["components"] as? [[String: Any]])?.map(MaskComponent.init(json:)) ?? [MaskComponent()]
        if components.isEmpty { components = [MaskComponent()] }
        invert = json["invert"] as? Bool ?? false
        feather = (json["feather"] as? NSNumber)?.doubleValue ?? 0
    }

    func toJSON() -> [String: Any] {
        var o: [String: Any] = ["components": components.map { $0.toJSON() }]
        if invert { o["invert"] = true }
        if feather > 0 { o["feather"] = feather }
        return o
    }

    /// The first component's source: the one the inspector edits.
    var primary: MaskComponent {
        get { components.first ?? MaskComponent() }
        set { if components.isEmpty { components = [newValue] } else { components[0] = newValue } }
    }
}

struct Lane: Identifiable, Equatable {
    var id: String
    var name: String
    var enabled: Bool
    var mask: MaskSpec
    var steps: [ChainNode]
    var blend: String   // merge
    var strength: Double
    /// Keys this build does not model (`drivers`, anything newer) round-trip
    /// verbatim, as a node's do.
    var extras: [String: Any] = [:]

    private static let knownKeys: Set<String> = ["id", "name", "enabled", "mask", "steps", "merge"]

    static func == (lhs: Lane, rhs: Lane) -> Bool {
        lhs.id == rhs.id && lhs.name == rhs.name && lhs.enabled == rhs.enabled && lhs.mask == rhs.mask
            && lhs.steps == rhs.steps && lhs.blend == rhs.blend && lhs.strength == rhs.strength
            && NSDictionary(dictionary: lhs.extras).isEqual(to: rhs.extras)
    }

    init(id: String = ChainNode.newID(), name: String, enabled: Bool = true, mask: MaskSpec = MaskSpec(),
         steps: [ChainNode] = [], blend: String = "normal", strength: Double = 1.0) {
        self.id = id
        self.name = name
        self.enabled = enabled
        self.mask = mask
        self.steps = steps
        self.blend = blend
        self.strength = strength
    }

    init(json: [String: Any]) {
        id = (json["id"] as? String).flatMap { $0.isEmpty ? nil : $0 } ?? ChainNode.newID()
        name = json["name"] as? String ?? "Lane"
        enabled = json["enabled"] as? Bool ?? true
        mask = (json["mask"] as? [String: Any]).map(MaskSpec.init(json:)) ?? MaskSpec()
        steps = (json["steps"] as? [[String: Any]])?.compactMap(ChainNode.init(json:)) ?? []
        let merge = json["merge"] as? [String: Any] ?? [:]
        blend = merge["blend"] as? String ?? "normal"
        strength = (merge["strength"] as? NSNumber)?.doubleValue ?? 1.0
        extras = json.filter { !Lane.knownKeys.contains($0.key) }
    }

    func toJSON() -> [String: Any] {
        var o = extras
        o["id"] = id
        o["name"] = name
        o["mask"] = mask.toJSON()
        o["steps"] = steps.map { $0.toJSON() }
        o["merge"] = ["blend": blend, "strength": strength]
        if !enabled { o["enabled"] = false }
        return o
    }
}

/// Where an id lives in the tree.
enum ChainLocation: Equatable {
    case trunk(index: Int)
    case lane(splitID: String, laneIndex: Int)
    case laneStep(splitID: String, laneIndex: Int, index: Int)
}

/// One row of the chain list: the tree flattened, deepest first.
struct ChainRowItem: Identifiable, Equatable {
    enum Kind: Equatable {
        case node(ChainNode)
        case lane(Lane, splitID: String, laneIndex: Int)
        /// A recipe application folded into one row (ChainGroups.swift).
        case group(ChainGroup)
    }
    let id: String
    let kind: Kind
    let depth: Int
    /// A step shown under its expanded group row.
    var inGroup = false
}

struct HistoryStep: Equatable {
    let label: String
    let at: String
}

/// CHAIN-7e: a named copy of the chain beside the undo stack.
struct HistorySnapshot: Equatable, Identifiable {
    let id: String
    let name: String
    let at: String
    let nodeCount: Int

    init(_ p: Vurio_Dedup_HistorySnapshot) {
        id = p.id
        name = p.name
        at = p.at
        nodeCount = Int(p.nodeCount)
    }
}

/// CHAIN-1 (docs §4): the client's view of a photo's edit document — the
/// ordered chain. The server owns the revision, the history and the
/// canonical form; the client sends the chain and receives everything else.
struct ChainDocument: Equatable {
    static let format = "vurio-adjustments"
    static let version = 2

    var nodes: [ChainNode] = []

    var isEmpty: Bool { nodes.isEmpty }

    /// Parse the server's JSON (format 1 or 2). Nil for a document this
    /// build cannot read (newer format); the viewer then shows the base.
    static func parse(_ text: String) -> ChainDocument? {
        guard let data = text.data(using: .utf8),
              let object = try? JSONSerialization.jsonObject(with: data) as? [String: Any],
              object["format"] as? String == format,
              let version = object["version"] as? Int, version >= 1, version <= Self.version
        else { return nil }
        var doc = ChainDocument()
        if version == 1 {
            // Format 1: a map keyed by tool id, rendered rotate-then-crop.
            let tools = object["tools"] as? [String: Any] ?? [:]
            var remaining = tools
            for id in ["rotate", "crop"] {
                if let section = remaining.removeValue(forKey: id) as? [String: Any] {
                    doc.nodes.append(ChainNode(tool: id, version: section["version"] as? Int ?? 1, params: section))
                }
            }
            for (id, section) in remaining.sorted(by: { $0.key < $1.key }) {
                if let section = section as? [String: Any] {
                    doc.nodes.append(ChainNode(tool: id, version: section["version"] as? Int ?? 1, params: section))
                }
            }
            return doc
        }
        if let chain = object["chain"] as? [[String: Any]] {
            doc.nodes = chain.compactMap(ChainNode.init(json:))
        }
        return doc
    }

    /// CHAIN-3: a chain as the pasteboard or a recipe carries it — a bare
    /// JSON array of nodes, or a whole document (either format).
    static func parseChainText(_ text: String) -> ChainDocument? {
        guard let data = text.data(using: .utf8), let object = try? JSONSerialization.jsonObject(with: data) else { return nil }
        if let array = object as? [[String: Any]] {
            var doc = ChainDocument()
            doc.nodes = array.compactMap(ChainNode.init(json:))
            return doc
        }
        return parse(text)
    }

    /// The complete document the server expects on SetAdjustments: the
    /// chain only; history is the server's.
    func serialize() -> String {
        let object: [String: Any] = [
            "format": Self.format,
            "version": Self.version,
            "chain": nodes.map { $0.toJSON() },
        ]
        guard let data = try? JSONSerialization.data(withJSONObject: object, options: [.sortedKeys]),
              let text = String(data: data, encoding: .utf8)
        else { return "{\"format\":\"\(Self.format)\",\"version\":\(Self.version),\"chain\":[]}" }
        return text
    }

    // MARK: - Operations (every one is one history step when committed)

    func index(of id: String) -> Int? { nodes.firstIndex { $0.id == id } }

    @discardableResult
    mutating func insert(_ node: ChainNode, at index: Int) -> ChainNode {
        let clamped = min(max(index, 0), nodes.count)
        nodes.insert(node, at: clamped)
        return node
    }

    mutating func remove(id: String) {
        nodes.removeAll { $0.id == id }
    }

    /// Move the node at `from` so it lands at `to` (an index into the list
    /// after removal, the way List.onMove reports it).
    mutating func move(fromOffsets source: IndexSet, toOffset destination: Int) {
        nodes.move(fromOffsets: source, toOffset: destination)
    }

    mutating func move(id: String, by delta: Int) {
        guard let from = index(of: id) else { return }
        let to = min(max(from + delta, 0), nodes.count - 1)
        guard to != from else { return }
        let node = nodes.remove(at: from)
        nodes.insert(node, at: to)
    }

    @discardableResult
    mutating func duplicate(id: String) -> ChainNode? {
        guard let from = index(of: id) else { return nil }
        var copy = nodes[from]
        copy.id = ChainNode.newID()
        nodes.insert(copy, at: from + 1)
        return copy
    }

    mutating func setEnabled(_ enabled: Bool, id: String) {
        guard let i = index(of: id) else { return }
        nodes[i].enabled = enabled
    }

    mutating func setParams(_ params: [String: Any], id: String) {
        guard let i = index(of: id) else { return }
        nodes[i].params = params
    }

    func first(tool: String, enabledOnly: Bool = false) -> ChainNode? {
        nodes.first { $0.tool == tool && (!enabledOnly || $0.enabled) }
    }

    // MARK: - Tree (CHAIN-4)

    // A lane's step may itself be a split, to any depth the server allows
    // (three), so everything here walks the whole tree. A ChainLocation
    // names the split that directly holds the lane, wherever that split is.

    /// Every node in the tree, in order: each split is followed by its
    /// lanes' steps, and theirs.
    var allNodes: [ChainNode] {
        var out: [ChainNode] = []
        for n in nodes {
            out.append(n)
            out.append(contentsOf: n.descendantNodes)
        }
        return out
    }

    /// Every lane in the tree, at any depth.
    var allLanes: [Lane] { nodes.flatMap(\.descendantLanes) }

    /// Visits every node and lane of the tree, changing them in place.
    mutating func mutateTree(node: (inout ChainNode) -> Void, lane: (inout Lane) -> Void = { _ in }) {
        for i in nodes.indices { nodes[i].mutateSubtree(node: node, lane: lane) }
    }

    func locate(_ id: String) -> ChainLocation? {
        for (i, n) in nodes.enumerated() {
            if n.id == id { return .trunk(index: i) }
            if let found = Self.locate(id, under: n) { return found }
        }
        return nil
    }

    private static func locate(_ id: String, under split: ChainNode) -> ChainLocation? {
        for (li, lane) in (split.lanes ?? []).enumerated() {
            if lane.id == id { return .lane(splitID: split.id, laneIndex: li) }
            for (si, step) in lane.steps.enumerated() {
                if step.id == id { return .laneStep(splitID: split.id, laneIndex: li, index: si) }
                if let found = locate(id, under: step) { return found }
            }
        }
        return nil
    }

    func node(_ id: String) -> ChainNode? {
        allNodes.first { $0.id == id }
    }

    func lane(_ id: String) -> (lane: Lane, splitID: String, laneIndex: Int)? {
        for n in allNodes {
            for (li, lane) in (n.lanes ?? []).enumerated() where lane.id == id {
                return (lane, n.id, li)
            }
        }
        return nil
    }

    /// The lanes that enclose `id`, outermost first; a lane's own id counts
    /// as inside itself. Empty on the trunk.
    func enclosingLaneIDs(of id: String) -> [String] {
        func search(_ node: ChainNode, _ path: [String]) -> [String]? {
            for lane in node.lanes ?? [] {
                let here = path + [lane.id]
                if lane.id == id { return here }
                for step in lane.steps {
                    if step.id == id { return here }
                    if let found = search(step, here) { return found }
                }
            }
            return nil
        }
        for n in nodes { if let found = search(n, []) { return found } }
        return []
    }

    /// How many splits deep `id` sits: 0 on the trunk, 1 in a lane of a
    /// trunk split, and so on.
    func laneDepth(of id: String) -> Int { enclosingLaneIDs(of: id).count }

    /// The deepest a lane may sit; the server refuses more.
    static let maxLaneDepth = 3

    /// The chain list's rows.
    var rows: [ChainRowItem] {
        var out: [ChainRowItem] = []
        func emit(_ n: ChainNode, _ depth: Int) {
            out.append(ChainRowItem(id: n.id, kind: .node(n), depth: depth))
            for (li, lane) in (n.lanes ?? []).enumerated() {
                out.append(ChainRowItem(id: lane.id, kind: .lane(lane, splitID: n.id, laneIndex: li), depth: depth + 1))
                for step in lane.steps { emit(step, depth + 2) }
            }
        }
        for n in nodes { emit(n, 0) }
        return out
    }

    mutating func update(_ id: String, _ change: (inout ChainNode) -> Void) {
        _ = Self.update(&nodes, id, change)
    }

    private static func update(_ list: inout [ChainNode], _ id: String, _ change: (inout ChainNode) -> Void) -> Bool {
        for i in list.indices {
            if list[i].id == id { change(&list[i]); return true }
            guard var lanes = list[i].lanes else { continue }
            for li in lanes.indices where update(&lanes[li].steps, id, change) {
                list[i].lanes = lanes
                return true
            }
        }
        return false
    }

    mutating func updateLane(_ id: String, _ change: (inout Lane) -> Void) {
        _ = Self.updateLane(&nodes, id, change)
    }

    private static func updateLane(_ list: inout [ChainNode], _ id: String, _ change: (inout Lane) -> Void) -> Bool {
        for i in list.indices {
            guard var lanes = list[i].lanes else { continue }
            if let li = lanes.firstIndex(where: { $0.id == id }) {
                change(&lanes[li])
                list[i].lanes = lanes
                return true
            }
            for li in lanes.indices where updateLane(&lanes[li].steps, id, change) {
                list[i].lanes = lanes
                return true
            }
        }
        return false
    }

    /// Remove a node or lane anywhere in the tree.
    mutating func removeAny(id: String) {
        switch locate(id) {
        case .trunk(let i): nodes.remove(at: i)
        case .lane(let splitID, let li):
            update(splitID) { $0.lanes?.remove(at: li) }
        case .laneStep(let splitID, let li, let si):
            update(splitID) { $0.lanes?[li].steps.remove(at: si) }
        case nil: break
        }
    }

    /// Insert a node into the lane that holds `laneID` at `index`.
    mutating func insert(_ node: ChainNode, inLane laneID: String, at index: Int) {
        updateLane(laneID) { lane in
            lane.steps.insert(node, at: min(max(index, 0), lane.steps.count))
        }
    }

    /// Move a node up or down within its own container.
    mutating func moveAny(id: String, by delta: Int) {
        switch locate(id) {
        case .trunk: move(id: id, by: delta)
        case .laneStep(let splitID, let li, let si):
            update(splitID) { split in
                guard var steps = split.lanes?[li].steps else { return }
                let to = min(max(si + delta, 0), steps.count - 1)
                guard to != si else { return }
                let n = steps.remove(at: si)
                steps.insert(n, at: to)
                split.lanes?[li].steps = steps
            }
        case .lane(let splitID, let li):
            update(splitID) { split in
                guard var lanes = split.lanes else { return }
                let to = min(max(li + delta, 0), lanes.count - 1)
                guard to != li else { return }
                let l = lanes.remove(at: li)
                lanes.insert(l, at: to)
                split.lanes = lanes
            }
        case nil: break
        }
    }
}

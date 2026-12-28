import Combine
import Foundation
import SwiftUI

/// ADJ-2 / CHAIN-1: one control's limits and default, as the server
/// describes it (`DescribeTools`). The client builds every control from
/// this and never hard-codes a range.
struct ToolParamSpec: Equatable {
    /// CHAIN-7: `curve` is `[[x, y], …]` (a curve editor), `strokes` is a
    /// brush mask's stroke list (painted on the picture).
    enum Kind: String { case number, integer, `enum`, bool, text, curve, strokes }
    let id: String
    let label: String
    let kind: Kind
    let min: Double
    let max: Double
    let step: Double
    let defaultValue: Double
    let defaultOption: String
    let options: [String]
    /// CHAIN-7: the default of an array-valued kind, as JSON text.
    let defaultJSON: String
    /// CHAIN-7: params sharing a group are shown one group at a time behind
    /// a chip row (HSL's bands, Curves' channels); empty = ungrouped.
    let group: String
    /// An enum whose options are shortcuts for values of other params
    /// (Monochrome's filters → its weights): option → param id → value.
    let presets: [String: [String: Double]]
    /// The option an edit of a preset-governed param selects ("" = none).
    let customOption: String
    /// "#RRGGBB" gradient stops for the slider's track (Color Mixer's
    /// bands); empty = the plain track.
    let trackColors: [String]
    /// TIP-1: what the parameter does, its unit and which way it goes.
    let description: String

    init(_ p: Vurio_Dedup_ParamSpec) {
        id = p.id
        label = p.label
        kind = Kind(rawValue: p.kind) ?? .number
        min = p.min
        max = p.max
        step = p.step
        defaultValue = p.defaultValue
        defaultOption = p.defaultOption
        options = p.options
        defaultJSON = p.defaultJson
        group = p.group
        presets = Dictionary(p.presets.map { ($0.option, $0.values) }, uniquingKeysWith: { _, last in last })
        customOption = p.customOption
        trackColors = p.trackColors
        description = p.description_p
    }

    /// The default of a `curve` param as points (identity when unparsable).
    var defaultCurve: [CGPoint] {
        guard let data = defaultJSON.data(using: .utf8),
              let any = try? JSONSerialization.jsonObject(with: data),
              let pts = MonotoneCurve.points(from: any), pts.count >= 2 else {
            return [CGPoint(x: 0, y: 0), CGPoint(x: 1, y: 1)]
        }
        return pts
    }
}

/// CHAIN-1 (docs §3.2): how the engine composes a tool and where it may
/// be placed.
enum ToolCategory: String {
    case geometry, raster, layer, mask, split

    var label: String {
        switch self {
        case .geometry: return "Geometry"
        case .raster: return "Raster"
        case .layer: return "Layers"
        case .mask: return "Masks"
        case .split: return "Splits"
        }
    }
}

struct ToolDescriptor: Equatable {
    let id: String
    let label: String
    let version: Int
    let category: ToolCategory
    let icon: String
    let laneAllowed: Bool
    let resolutionDependent: Bool
    let summary: String
    /// The defaults already change pixels (Monochrome): never identity.
    let activeAtDefaults: Bool
    /// Non-empty: the tool has an eyedropper; the text says what to click.
    let pickHint: String
    /// The eyedropper is press-and-drag: the server answers a press with a
    /// weight per param and the drag moves those params together.
    let pickDrag: Bool
    /// TIP-1: what the tool (or mask source) does, in a sentence.
    let description: String
    let params: [ToolParamSpec]

    init(_ d: Vurio_Dedup_ToolDescriptor) {
        id = d.id
        label = d.label
        version = Int(d.version)
        category = ToolCategory(rawValue: d.category) ?? .layer
        icon = d.icon.isEmpty ? "slider.horizontal.3" : d.icon
        laneAllowed = d.laneAllowed
        resolutionDependent = d.resolutionDependent
        summary = d.summary
        activeAtDefaults = d.activeAtDefaults
        pickHint = d.pickHint
        pickDrag = d.pickDrag
        description = d.description_p
        params = d.params.map(ToolParamSpec.init)
    }

    func param(_ id: String) -> ToolParamSpec? { params.first { $0.id == id } }
}

/// ADJ-2 / CHAIN-1 (docs §5.6): a tool's client half. Owns the state of ONE
/// node, its params section, its inspector and (for a geometric tool) the
/// overlay drawn on the image. Pixels are the server's business: the client
/// never renders. The view model names the concrete types (`toolTypes`).
@MainActor
protocol AdjustmentToolUI: AnyObject, ObservableObject {
    var descriptor: ToolDescriptor { get }
    var isIdentity: Bool { get }
    /// Load this node's params (nil = defaults).
    func load(params: [String: Any]?)
    /// This node's params; nil when identity and nothing worth keeping.
    func encode() -> [String: Any]?
    func reset()
    /// Chain-row text ("+2.5°", "3:2").
    func summary() -> String
}

extension AdjustmentToolUI {
    /// Type-erased change stream, so the view model can observe a tool it
    /// only holds as `any AdjustmentToolUI`.
    var changes: AnyPublisher<Void, Never> {
        objectWillChange.map { _ in () }.eraseToAnyPublisher()
    }
}

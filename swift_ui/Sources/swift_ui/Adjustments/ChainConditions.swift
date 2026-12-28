import SwiftUI

/// SPEC-1e (dedup_server/docs/todo_pipeline_spec.md): a step's or a
/// branch's condition. `"when"` holds a CEL expression about the photo's
/// camera and scene values; when it is false for a photo the step is
/// switched off. The server checks and answers it; the client only keeps
/// the text, which travels in the node's `extras`.
enum ChainConditions {
    static let key = "when"

    static func condition(in extras: [String: Any]) -> String? {
        (extras[key] as? String).flatMap { $0.isEmpty ? nil : $0 }
    }

    static func setting(_ condition: String?, in extras: [String: Any]) -> [String: Any] {
        var out = extras
        if let condition, !condition.isEmpty { out[key] = condition } else { out.removeValue(forKey: key) }
        return out
    }
}

extension ChainNode {
    var condition: String? { ChainConditions.condition(in: extras) }
    mutating func setCondition(_ condition: String?) { extras = ChainConditions.setting(condition, in: extras) }
}

extension Lane {
    var condition: String? { ChainConditions.condition(in: extras) }
    mutating func setCondition(_ condition: String?) { extras = ChainConditions.setting(condition, in: extras) }
}

extension ChainDocument {
    /// Whether any step or branch in the tree has a condition.
    var hasConditions: Bool {
        allNodes.contains { $0.condition != nil }
            || allLanes.contains { $0.condition != nil }
    }
}

/// One thing a condition can read, with the open photo's value.
struct ConditionField: Identifiable, Equatable {
    let path: String      // "source.iso"
    let kind: String      // number | text | bool | time
    let optional: Bool
    let hasValue: Bool
    let valueText: String
    var id: String { path }
    /// What the list button writes. A time is not compared as it is: the
    /// usual question is the hour on the camera's clock (CAP-1a).
    var inserted: String { kind == "time" ? "\(path).getHours()" : path }

    /// CAP-1b: a recipe's knobs as values a condition can read.
    static func knobs(_ values: [String: Double]) -> [ConditionField] {
        values.keys.sorted().map {
            ConditionField(path: "params.\($0)", kind: "number", optional: false, hasValue: true,
                           valueText: String(format: "%.2f", values[$0] ?? 0))
        }
    }
}

/// The server's verdict on an expression.
struct ConditionCheck: Equatable {
    var ok = false
    var error = ""
    /// This photo's answer; nil when there is none (no photo, or it failed).
    var answer: Bool?
    var fields: [ConditionField] = []
}

/// The "IF" mark on a chain row whose step has a condition.
struct ConditionBadge: View {
    let condition: String

    var body: some View {
        Text("IF")
            .font(.system(size: 8, weight: .bold))
            .foregroundColor(Theme.textAccent)
            .padding(.horizontal, 4)
            .padding(.vertical, 1)
            .overlay(Capsule().stroke(Theme.textAccent.opacity(0.7), lineWidth: 1))
            .help("Only if: \(condition)")
            .accessibilityLabel("Has a condition")
    }
}

/// The inspector's condition block for a step or a branch: add, edit and
/// remove the expression, see what it may read with this photo's values,
/// and see this photo's answer.
struct ConditionEditor: View {
    @ObservedObject var model: AdjustmentsViewModel
    let itemID: String
    let condition: String?
    let enabled: Bool
    /// "step" or "branch", for the wording.
    let what: String
    let hasImage: Bool
    /// Inside a branch's "When" block: no row of its own, the field is
    /// always there, and the mode picker is what removes the condition.
    var embedded = false

    @State private var draft = ""
    @State private var adding = false
    @State private var check = ConditionCheck()
    @State private var draftError = ""
    @State private var busy = false
    /// Counts removals and cancels, so a check that returns after one of
    /// them does not bring its text back.
    @State private var generation = 0
    @FocusState private var focused: Bool

    private var locked: Bool { !hasImage || model.isFullResPending || busy }

    var body: some View {
        VStack(alignment: .leading, spacing: 4) {
            if !embedded {
                HStack(spacing: 6) {
                    Text("Only if").font(.system(size: 11)).foregroundColor(Theme.textSecondary)
                        .help("A condition on the photo's camera and scene values. When it is false for a photo, this \(what) is switched off.")
                    Spacer()
                    if condition == nil && !adding {
                        Button("Add condition") {
                            draft = ""
                            draftError = ""
                            adding = true
                            focused = true
                        }
                        .buttonStyle(.plain)
                        .font(.system(size: 11))
                        .foregroundColor(Theme.textAccent)
                        .disabled(locked)
                    } else {
                        insertMenu
                        // Not `locked`: leaving the field starts a check
                        // (busy), and the click that left it must still land.
                        Button(action: remove) { Image(systemName: "xmark.circle") }
                            .buttonStyle(.vurioIcon)
                            .disabled(!hasImage || model.isFullResPending)
                            .help("Remove the condition")
                    }
                }
            }
            if condition != nil || adding || embedded {
                HStack(spacing: 6) {
                    TextField("source.iso >= 1600", text: $draft)
                        .textFieldStyle(.roundedBorder)
                        .font(.custom("Menlo", size: 11))
                        .focused($focused)
                        .disabled(locked)
                        .onSubmit { commit() }
                        .onExitCommand { cancel() }
                        .onChange(of: focused) { _, isFocused in if !isFocused { commit() } }
                        .accessibilityLabel("Condition")
                    if embedded { insertMenu }
                }
                status
            }
        }
        .task(id: refreshKey) { await refresh() }
    }

    /// The saved condition and the photo it is answered for.
    private var refreshKey: String {
        // CAP-1b: a knob moved may change the answer.
        let knobs = model.document.knobValues(forItem: itemID).sorted { $0.key < $1.key }.map { "\($0.key)=\($0.value)" }
        return "\(itemID)|\(condition ?? "")|\(model.filePath ?? "")|\(knobs.joined(separator: ","))"
    }

    private var insertMenu: some View {
        Menu {
            if check.fields.isEmpty {
                Text("Nothing to list yet")
            }
            ForEach(check.fields) { field in
                Button(field.hasValue ? "\(field.path)   \(field.valueText)" : "\(field.path)   (not in this photo)") {
                    draft += (draft.isEmpty || draft.hasSuffix(" ") ? "" : " ") + field.inserted
                    focused = true
                }
            }
        } label: {
            Image(systemName: "list.bullet")
        }
        .menuStyle(.borderlessButton)
        .menuIndicator(.hidden)
        .fixedSize()
        .disabled(locked)
        .help("What a condition can read, with this photo's values")
    }

    @ViewBuilder
    private var status: some View {
        if !draftError.isEmpty {
            line(draftError, Theme.error)
        } else if condition == nil {
            line("Press Return to check and save.", Theme.textSecondary)
        } else if !check.ok && !check.error.isEmpty {
            line(Self.readable(check.error), Theme.error)
        } else if let answer = check.answer {
            HStack(spacing: 6) {
                Image(systemName: answer ? "checkmark.circle.fill" : "minus.circle.fill")
                    .font(.system(size: 10))
                    .foregroundColor(answer ? Theme.success : Theme.textSecondary)
                line(answerText(answer), Theme.textSecondary)
                if answer != enabled {
                    Button(answer ? "Switch on" : "Switch off") { model.setConditionedEnabled(itemID, answer) }
                        .buttonStyle(.plain)
                        .font(.system(size: 10))
                        .foregroundColor(Theme.textAccent)
                        .disabled(locked)
                }
            }
        } else if !check.error.isEmpty {
            line("No answer for this photo: \(check.error)", Theme.warning)
        }
    }

    private func answerText(_ answer: Bool) -> String {
        switch (answer, enabled) {
        case (true, true): return "True for this photo."
        case (false, false): return "False for this photo, so the \(what) is off."
        case (true, false): return "True for this photo, but the \(what) is off."
        case (false, true): return "False for this photo, but the \(what) is on."
        }
    }

    /// The checker's first line without its "ERROR: <input>:1:7:" prefix,
    /// as "Character 7: …". Anything in another shape is shown as it is.
    static func readable(_ error: String) -> String {
        let first = error.split(separator: "\n").first.map(String.init) ?? error
        let prefix = "ERROR: <input>:"
        guard first.hasPrefix(prefix) else { return first }
        // "1:7: message"
        let parts = first.dropFirst(prefix.count).split(separator: ":", maxSplits: 2)
        guard parts.count == 3, Int(parts[1]) != nil else { return first }
        return "Character \(parts[1]):\(parts[2])"
    }

    private func line(_ text: String, _ colour: Color) -> some View {
        Text(text)
            .font(.system(size: 10))
            .foregroundColor(colour)
            .fixedSize(horizontal: false, vertical: true)
            .textSelection(.enabled)
    }

    private func refresh() async {
        draft = condition ?? draft
        if condition != nil { adding = false; draftError = "" }
        check = await RecipesModel.shared.checkCondition(condition ?? "", filePath: model.filePath,
                                                         parameters: model.document.knobValues(forItem: itemID))
    }

    private func cancel() {
        generation += 1
        draft = condition ?? ""
        draftError = ""
        adding = false
        focused = false
    }

    private func remove() {
        generation += 1
        adding = false
        draft = ""
        draftError = ""
        if condition != nil { model.removeCondition(itemID) }
    }

    /// Check the typed text with the server; keep it only if it checks.
    private func commit() {
        let text = draft.trimmingCharacters(in: .whitespacesAndNewlines)
        if text.isEmpty {
            if condition != nil { remove() } else { adding = false }
            return
        }
        guard text != condition, !busy else { return }
        busy = true
        let started = generation
        Task {
            let result = await RecipesModel.shared.checkCondition(text, filePath: model.filePath,
                                                                  parameters: model.document.knobValues(forItem: itemID))
            busy = false
            guard generation == started else { return }
            guard result.ok else {
                draftError = result.error.isEmpty ? "The condition could not be checked." : Self.readable(result.error)
                return
            }
            draftError = ""
            adding = false
            check = result
            model.setCondition(itemID, text, answer: result.answer)
        }
    }
}

// AUTO-2: what Auto wrote on the steps it added. Both travel in `extras`.
extension ChainNode {
    /// The reading that called for the step ("Sky 6% clipped").
    var note: String? { (extras["note"] as? String).flatMap { $0.isEmpty ? nil : $0 } }
    /// The readings Auto took of the photograph, on its group's first step.
    var saw: [String]? { extras["saw"] as? [String] }
    /// A lens or straighten step Auto put in front of the chain.
    var isAutoGeometry: Bool { extras["auto"] != nil }
}

extension Lane {
    /// Why Auto added the lane ("Sky 6% clipped").
    var note: String? { (extras["note"] as? String).flatMap { $0.isEmpty ? nil : $0 } }
}

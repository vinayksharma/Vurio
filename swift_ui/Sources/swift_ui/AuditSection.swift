import SwiftUI

/// AUDIT-1: one row of the audit trail as the list shows it. The server
/// keeps an event's name, the path before it and a JSON detail; the words
/// are made here, so a kind of event this build does not know still shows
/// (by its name) and nothing in the trail is ever hidden.
struct AuditLine: Equatable {
    /// What was done, as a short sentence.
    var what: String
    /// The thing it was done to: a file's name, a folder, a recipe.
    var subject: String
    /// Where it went or what else there is to say; "" when nothing.
    var note: String
    var icon: String

    static func describe(event: String, path: String, detailJSON: String) -> AuditLine {
        let detail = parse(detailJSON)
        let name = (path as NSString).lastPathComponent
        func text(_ key: String) -> String { detail[key] as? String ?? "" }
        func number(_ key: String) -> Int { (detail[key] as? NSNumber)?.intValue ?? 0 }
        func flag(_ key: String) -> Bool { (detail[key] as? NSNumber)?.boolValue ?? false }
        func photos(_ n: Int) -> String { n == 1 ? "1 photo" : "\(n) photos" }
        let to = text("to")
        let category = text("category")

        switch event {
        case "eject":
            return AuditLine(what: category.isEmpty ? "Ejected" : "Ejected (\(category))", subject: name,
                             note: to.isEmpty ? "" : "to \(folder(to))", icon: "eject")
        case "restore":
            return AuditLine(what: category.isEmpty ? "Restored" : "Restored (\(category))", subject: name,
                             note: to.isEmpty ? "" : "to \(folder(to))", icon: "arrow.uturn.backward")
        case "purge":
            return AuditLine(what: "Removed from the catalogue", subject: name,
                             note: "the file stays at \(folder(path))", icon: "trash")
        case "export":
            return AuditLine(what: flag("source_file") ? "Exported (source file)" : "Exported", subject: name,
                             note: to.isEmpty ? "" : "as \(to)" + (flag("replaced") ? ", replacing the one there" : ""),
                             icon: "square.and.arrow.up")
        case "edit":
            let step = text("step")
            var what = "Edited"
            if flag("removed") {
                what = "Edits removed"
            } else if detail["history"] != nil {
                what = step.isEmpty ? "Moved through the edit history" : "Went back or forward to “\(step)”"
            } else if !text("snapshot").isEmpty {
                let snapshot = text("name")
                switch text("snapshot") {
                case "save": what = "Snapshot saved: “\(snapshot)”"
                case "restore": what = "Snapshot restored: “\(snapshot)”"
                case "rename": what = "Snapshot renamed to “\(snapshot)”"
                case "delete": what = "Snapshot deleted"
                default: what = "Snapshot \(text("snapshot"))"
                }
            } else if !step.isEmpty {
                what = "Edited: \(step)"
            }
            return AuditLine(what: what, subject: name, note: "", icon: "slider.horizontal.3")
        case "edits.root":
            return AuditLine(what: "Edits folder changed", subject: path,
                             note: (to.isEmpty ? "to the location's own folder" : "to \(to)")
                                + (number("moved") > 0 ? ", \(number("moved")) edit files moved" : ""),
                             icon: "folder.badge.gearshape")
        case "catalogue.add":
            var parts: [String] = []
            if number("imported") > 0 { parts.append("\(photos(number("imported"))) imported") }
            if number("linked") > 0 { parts.append("\(photos(number("linked"))) linked") }
            if number("folders") > 0 { parts.append(number("folders") == 1 ? "1 folder linked" : "\(number("folders")) folders linked") }
            var rest: [String] = []
            if number("already") > 0 { rest.append("\(number("already")) already there") }
            if number("skipped") > 0 { rest.append("\(number("skipped")) skipped") }
            if number("failed") > 0 { rest.append("\(number("failed")) failed") }
            return AuditLine(what: parts.isEmpty ? "Photographs added" : parts.joined(separator: ", ").capitalizedFirst,
                             subject: "", note: rest.joined(separator: ", "), icon: "plus.rectangle.on.folder")
        case "location.add":
            return AuditLine(what: "Location added", subject: path, note: "", icon: "folder.badge.plus")
        case "location.remove":
            return AuditLine(what: "Location removed", subject: path,
                             note: number("edit_files_deleted") > 0 ? "\(number("edit_files_deleted")) edit files deleted" : "",
                             icon: "folder.badge.minus")
        case "location.move":
            return AuditLine(what: "Location moved", subject: path, note: to.isEmpty ? "" : "to \(to)", icon: "folder")
        case "file.relink":
            return AuditLine(what: "Missing file located", subject: name, note: to.isEmpty ? "" : "at \(to)", icon: "link")
        case "recipe.save":
            return AuditLine(what: "Recipe saved", subject: text("name"), note: "", icon: "wand.and.stars")
        case "recipe.update":
            let was = text("was_name")
            return AuditLine(what: "Recipe changed", subject: text("name"),
                             note: !was.isEmpty && was != text("name") ? "was “\(was)”" : "", icon: "wand.and.stars")
        case "recipe.delete":
            return AuditLine(what: "Recipe deleted", subject: text("name"), note: "", icon: "trash")
        case "recipe.archive":
            return AuditLine(what: flag("archived") ? "Recipe archived" : "Recipe taken out of the archive",
                             subject: text("name"), note: "", icon: "archivebox")
        case "recipe.import":
            let names = (detail["names"] as? [String] ?? []).joined(separator: ", ")
            let n = number("imported") + number("replaced")
            return AuditLine(what: n == 1 ? "1 recipe imported" : "\(n) recipes imported", subject: names,
                             note: number("replaced") > 0 ? "\(number("replaced")) replaced" : "", icon: "square.and.arrow.down")
        case "catalogue.create":
            return AuditLine(what: "Catalogue created", subject: text("name"), note: "at \(path)", icon: "books.vertical")
        case "catalogue.open":
            return AuditLine(what: "Switched to catalogue", subject: text("name"), note: "", icon: "books.vertical")
        case "catalogue.default":
            return AuditLine(what: "Catalogue made the default", subject: text("name"), note: "", icon: "star")
        case "catalogue.rename":
            return AuditLine(what: "Catalogue renamed", subject: text("name"), note: "to “\(text("to_name"))”", icon: "pencil")
        case "catalogue.move":
            return AuditLine(what: "Catalogue moved", subject: text("name"), note: to.isEmpty ? "" : "to \(to)", icon: "folder")
        case "catalogue.delete":
            let kept = number("kept_files")
            return AuditLine(what: "Catalogue deleted", subject: text("name"),
                             note: kept > 0 ? "\(photos(kept)) kept in \(text("kept_folder"))" : "", icon: "trash")
        case "catalogue.locate":
            return AuditLine(what: "Catalogue located", subject: text("name"), note: to.isEmpty ? "" : "at \(to)", icon: "magnifyingglass")
        default:
            return AuditLine(what: event, subject: name.isEmpty ? path : name, note: "", icon: "circle")
        }
    }

    /// The filter menu's name for a kind of event.
    static func kindLabel(_ event: String) -> String {
        switch event {
        case "eject": return "Ejects"
        case "restore": return "Restores"
        case "purge": return "Removed from the catalogue"
        case "export": return "Exports"
        case "edit": return "Edits"
        case "edits.root": return "Edits folder changes"
        case "catalogue.add": return "Photographs added"
        case "location.add": return "Locations added"
        case "location.remove": return "Locations removed"
        case "location.move": return "Locations moved"
        case "file.relink": return "Missing files located"
        case "recipe.save": return "Recipes saved"
        case "recipe.update": return "Recipes changed"
        case "recipe.delete": return "Recipes deleted"
        case "recipe.archive": return "Recipes archived"
        case "recipe.import": return "Recipes imported"
        case "catalogue.create": return "Catalogues created"
        case "catalogue.open": return "Catalogue switches"
        case "catalogue.default": return "Default catalogue changes"
        case "catalogue.rename": return "Catalogues renamed"
        case "catalogue.move": return "Catalogues moved"
        case "catalogue.delete": return "Catalogues deleted"
        case "catalogue.locate": return "Catalogues located"
        default: return event
        }
    }

    /// Who asked, for the list. The trail keeps the client's address as
    /// the server saw it; the app on this Mac reaches its server over a
    /// local socket, whose "address" is a run of escaped zero bytes, so
    /// that and the loopback addresses read "this Mac". Anything else is
    /// shown as it is. (What an actor should be is still to be decided.)
    static func actorLabel(_ actor: String) -> String {
        if actor.isEmpty { return "" }
        if actor.hasPrefix("unix") || actor.hasPrefix("ipv4:127.") || actor.hasPrefix("ipv6:[::1]")
            || actor.hasPrefix("ipv6:%5B::1%5D") {
            return "this Mac"
        }
        return actor
    }

    /// The server's time (UTC, "YYYY-MM-DDTHH:MM:SSZ"; the database's own
    /// "YYYY-MM-DD HH:MM:SS" is read too) as a date; nil when it is
    /// something else.
    static func date(_ occurredAt: String) -> Date? {
        let f = DateFormatter()
        f.locale = Locale(identifier: "en_US_POSIX")
        f.timeZone = TimeZone(identifier: "UTC")
        for format in ["yyyy-MM-dd'T'HH:mm:ss'Z'", "yyyy-MM-dd HH:mm:ss"] {
            f.dateFormat = format
            if let date = f.date(from: occurredAt) { return date }
        }
        return nil
    }

    private static func parse(_ json: String) -> [String: Any] {
        guard let data = json.data(using: .utf8),
              let object = try? JSONSerialization.jsonObject(with: data) as? [String: Any] else { return [:] }
        return object
    }

    private static func folder(_ path: String) -> String {
        (path as NSString).deletingLastPathComponent
    }
}

private extension String {
    var capitalizedFirst: String { prefix(1).uppercased() + dropFirst() }
}

/// AUDIT-1: Settings › Audit Trail. What was done to the library, newest
/// first: the open catalogue's own trail, or the app's (what was done to
/// catalogues as a whole). Reading only; a row is never changed or removed.
struct AuditSection: View {
    @RememberedCollapsed("settings.audit") private var isCollapsed // STATE-1
    @State private var appTrail = false
    @State private var kind = ""
    @State private var events: [Vurio_Dedup_AuditEventRecord] = []
    @State private var kinds: [String] = []
    @State private var total: Int64 = 0
    @State private var hasMore = false
    @State private var loading = false
    @State private var error: String?

    private static let pageSize: Int32 = 100
    private static let timeFormat: DateFormatter = {
        let f = DateFormatter()
        f.dateStyle = .medium
        f.timeStyle = .medium
        return f
    }()

    var body: some View {
        VStack(alignment: .leading, spacing: 0) {
            Button(action: { withAnimation { isCollapsed.toggle() } }) {
                HStack(spacing: 12) {
                    Image(systemName: "list.bullet.clipboard")
                        .font(.title2)
                        .foregroundColor(Theme.textPrimary)
                    Text("Audit Trail")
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
                VStack(alignment: .leading, spacing: 12) {
                    Text("What was done to the library, newest first: ejects and restores, exports, edits, photographs and locations added or removed, recipes, and what was done to catalogues. A row is added when something happens and is never changed or removed.")
                        .foregroundColor(Theme.textSecondary)
                        .fixedSize(horizontal: false, vertical: true)

                    HStack(spacing: 12) {
                        Picker("", selection: $appTrail) {
                            Text("This catalogue").tag(false)
                            Text("Catalogues").tag(true)
                        }
                        .pickerStyle(.segmented)
                        .labelsHidden()
                        .frame(width: 240)
                        .onChange(of: appTrail) { _, _ in
                            kind = ""
                            Task { await reload() }
                        }

                        Picker("", selection: $kind) {
                            Text("Everything").tag("")
                            ForEach(kinds, id: \.self) { k in
                                Text(AuditLine.kindLabel(k)).tag(k)
                            }
                        }
                        .labelsHidden()
                        .frame(width: 240)
                        .onChange(of: kind) { _, _ in Task { await reload() } }

                        Spacer()

                        Text(countText)
                            .foregroundColor(Theme.textSecondary)
                        Button(action: { Task { await reload() } }) {
                            Image(systemName: "arrow.clockwise")
                        }
                        .buttonStyle(.vurioIcon)
                        .help("Read the trail again")
                        .disabled(loading)
                    }

                    if let error {
                        Text(error).foregroundColor(Theme.error)
                    }

                    if events.isEmpty && !loading && error == nil {
                        Text(appTrail ? "Nothing has been done to a catalogue since this trail began."
                                      : "Nothing has been recorded in this catalogue yet.")
                            .foregroundColor(Theme.textSecondary)
                            .padding(.vertical, 8)
                    } else {
                        ScrollView {
                            LazyVStack(alignment: .leading, spacing: 0) {
                                ForEach(events, id: \.id) { event in
                                    AuditRow(event: event, time: Self.time(event.occurredAt))
                                    Divider().background(Theme.border)
                                }
                                if hasMore {
                                    Button(loading ? "Reading…" : "Show older") { Task { await loadMore() } }
                                        .vurioButtonStyle(tint: Theme.textPrimary)
                                        .disabled(loading)
                                        .padding(.vertical, 10)
                                        .frame(maxWidth: .infinity)
                                }
                            }
                        }
                        .frame(maxHeight: 380)
                        .background(Theme.background.opacity(0.5))
                        .cornerRadius(6)
                    }
                }
                .padding([.horizontal, .bottom])
                .task { await reload() }
            }
        }
        .background(Theme.surface)
        .cornerRadius(10)
        .shadow(color: Color.black.opacity(0.3), radius: 10, x: 0, y: 5)
    }

    private var countText: String {
        if loading && events.isEmpty { return "Reading…" }
        if total == 0 { return "" }
        return events.count < total ? "\(events.count) of \(total)" : (total == 1 ? "1 row" : "\(total) rows")
    }

    private static func time(_ occurredAt: String) -> String {
        guard let date = AuditLine.date(occurredAt) else { return occurredAt }
        return timeFormat.string(from: date)
    }

    private func reload() async {
        await read(below: 0)
    }

    private func loadMore() async {
        guard let last = events.last else { return }
        await read(below: last.id)
    }

    /// One page: from the newest (`below` 0, replacing the list) or below
    /// the last row shown (added to it).
    private func read(below: Int64) async {
        guard !loading, let client = VurioGrpcClient.shared.advanced else { return }
        loading = true
        defer { loading = false }
        let request = Vurio_Dedup_ListAuditEventsRequest.with {
            $0.app = appTrail
            $0.event = kind
            $0.beforeID = below
            $0.limit = Self.pageSize
        }
        do {
            let page = try await client.listAuditEvents(request)
            // The trail or the filter changed while this was on its way.
            guard request.app == appTrail, request.event == kind else { return }
            events = below == 0 ? page.events : events + page.events
            total = page.total
            hasMore = page.hasMore_p
            kinds = page.kinds
            error = nil
        } catch {
            self.error = "Could not read the trail: \(error.localizedDescription)"
        }
    }
}

private struct AuditRow: View {
    let event: Vurio_Dedup_AuditEventRecord
    let time: String

    var body: some View {
        let line = AuditLine.describe(event: event.event, path: event.filePath, detailJSON: event.detailJson)
        HStack(alignment: .firstTextBaseline, spacing: 10) {
            Text(time)
                .font(.system(.caption, design: .monospaced))
                .foregroundColor(Theme.textSecondary)
                .frame(width: 170, alignment: .leading)
            Image(systemName: line.icon)
                .foregroundColor(Theme.textSecondary)
                .frame(width: 18)
            VStack(alignment: .leading, spacing: 2) {
                HStack(alignment: .firstTextBaseline, spacing: 6) {
                    Text(line.what)
                        .foregroundColor(Theme.textPrimary)
                    if !line.subject.isEmpty {
                        Text(line.subject)
                            .fontWeight(.semibold)
                            .foregroundColor(Theme.textPrimary)
                            .lineLimit(1)
                            .truncationMode(.middle)
                    }
                }
                if !line.note.isEmpty {
                    Text(line.note)
                        .font(.caption)
                        .foregroundColor(Theme.textSecondary)
                        .lineLimit(1)
                        .truncationMode(.middle)
                }
            }
            Spacer(minLength: 8)
            if !event.actor.isEmpty {
                Text(AuditLine.actorLabel(event.actor))
                    .font(.caption)
                    .foregroundColor(Theme.textSecondary)
                    .lineLimit(1)
                    .truncationMode(.middle)
                    .frame(maxWidth: 160, alignment: .trailing)
                    .help("Who asked: \(event.actor)")
            }
        }
        .padding(.vertical, 6)
        .padding(.horizontal, 8)
        .help(event.filePath.isEmpty ? line.what : event.filePath)
    }
}

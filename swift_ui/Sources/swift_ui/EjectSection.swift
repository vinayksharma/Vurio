import SwiftUI

extension Notification.Name {
    /// EJECT-FOLD-1/2: which ejected photos are folded changed (the setting,
    /// a day's folded photos restored from the viewer, a day folded or
    /// unfolded by hand). Views that show day reels take the server's rows
    /// again; `object` is the sender, which has them already.
    static let ejectFoldChanged = Notification.Name("EjectFoldChanged")
}

/// EJECT-FOLD-1: Settings › Ejected Photos. An ejected photo is shown on
/// its own, dimmed, with its restore button. Once it has been ejected for
/// longer than the delay here it folds into its day's single tile at the
/// tail of the reel. Kept in the open catalogue's database.
struct EjectSection: View {
    @RememberedCollapsed("settings.eject") private var isCollapsed // STATE-1
    @State private var loaded = false
    @State private var fold = true
    @State private var amount = 1
    @State private var inDays = true
    @State private var error: String?

    private var hours: Int { max(0, amount) * (inDays ? 24 : 1) }

    var body: some View {
        VStack(alignment: .leading, spacing: 0) {
            Button(action: { withAnimation { isCollapsed.toggle() } }) {
                HStack(spacing: 12) {
                    Image(systemName: "eject")
                        .font(.title2)
                        .foregroundColor(Theme.textPrimary)
                    Text("Ejected Photos")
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
                    Text("A photo you eject stays in its day, dimmed, with its own restore button. After the delay below it folds into one tile at the end of the day's reel, which shows how many photos it holds and restores them all. This setting belongs to the open catalogue.")
                        .foregroundColor(Theme.textSecondary)
                        .fixedSize(horizontal: false, vertical: true)

                    Toggle("Fold ejected photos into one tile per day", isOn: $fold)
                        .toggleStyle(.checkbox)
                        .onChange(of: fold) { _, _ in save() }

                    HStack(spacing: 8) {
                        Text("After")
                        TextField("", value: $amount, format: .number)
                            .textFieldStyle(.roundedBorder)
                            .frame(width: 60)
                            .multilineTextAlignment(.trailing)
                            .onSubmit { save() }
                        Stepper("", value: $amount, in: 0...3650)
                            .labelsHidden()
                            .onChange(of: amount) { _, _ in save() }
                        Picker("", selection: $inDays) {
                            Text("hours").tag(false)
                            Text("days").tag(true)
                        }
                        .labelsHidden()
                        .frame(width: 90)
                        .onChange(of: inDays) { _, _ in save() }
                        Text(amount == 0 ? "(as soon as it is ejected)" : "")
                            .foregroundColor(Theme.textSecondary)
                    }
                    .disabled(!fold)
                    .opacity(fold ? 1 : 0.5)

                    if let error {
                        Text(error).foregroundColor(Theme.error)
                    }
                }
                .padding([.horizontal, .bottom])
                .disabled(!loaded)
                .task { await load() }
            }
        }
        .background(Theme.surface)
        .cornerRadius(10)
    }

    private func load() async {
        guard !loaded, let client = VurioGrpcClient.shared.duplicates else { return }
        do {
            let stored = try await client.getEjectSettings(Vurio_Dedup_Empty())
            fold = stored.fold
            let h = Int(stored.foldAfterHours)
            if h % 24 == 0 { amount = h / 24; inDays = true } else { amount = h; inDays = false }
            error = nil
            // The assignments above fire onChange; let those pass first.
            try? await Task.sleep(nanoseconds: 50_000_000)
            loaded = true
        } catch {
            self.error = "Could not read the setting: \(error.localizedDescription)"
        }
    }

    private func save() {
        guard loaded, let client = VurioGrpcClient.shared.duplicates else { return }
        let request = Vurio_Dedup_EjectSettings.with {
            $0.fold = fold
            $0.foldAfterHours = Int32(min(hours, 87_600))
        }
        Task {
            do {
                _ = try await client.setEjectSettings(request)
                error = nil
                NotificationCenter.default.post(name: .ejectFoldChanged, object: nil)
            } catch {
                self.error = "Could not save the setting: \(error.localizedDescription)"
            }
        }
    }
}

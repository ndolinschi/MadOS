import AppIntents

/// Lets users return to Henge from Shortcuts, Spotlight, Action Button, or Siri.
struct SwitchToMacIntent: AppIntent {
    static var title: LocalizedStringResource = "Switch to Mac"
    static var description: IntentDescription? = IntentDescription("Brings Henge to the front so you can continue using your Mac.")
    static var openAppWhenRun: Bool = true

    func perform() async throws -> some IntentResult {
        .result()
    }
}

struct HengeShortcuts: AppShortcutsProvider {
    static var appShortcuts: [AppShortcut] {
        AppShortcut(
            intent: SwitchToMacIntent(),
            phrases: [
                "Switch to Mac in \(.applicationName)",
                "Open Mac in \(.applicationName)"
            ],
            shortTitle: "Switch to Mac",
            systemImageName: "macwindow"
        )
    }
}

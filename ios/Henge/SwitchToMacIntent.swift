import AppIntents
import Foundation

/// Lets users return to Henge from Shortcuts, Spotlight, Action Button, or Siri.
struct SwitchToMacIntent: AppIntent {
    static var title: LocalizedStringResource = "Switch to Mac"
    static var description: IntentDescription? = IntentDescription("Brings Henge to the front so you can continue using your Mac.")
    static var openAppWhenRun: Bool = true

    func perform() async throws -> some IntentResult {
        .result()
    }
}

/// Represents an installed Mac app for Shortcuts, Spotlight, and Home Screen app launchers.
struct MacAppEntity: AppEntity {
    static var typeDisplayRepresentation: TypeDisplayRepresentation = "Mac App"
    static var defaultQuery = MacAppEntityQuery()

    let id: String
    let name: String

    var displayRepresentation: DisplayRepresentation {
        DisplayRepresentation(title: LocalizedStringResource(stringLiteral: name))
    }
}

/// Scans `MacAppsStore.folder` directly using `henge_tl_info` without booting a VM or translation layer.
struct MacAppEntityQuery: EntityQuery {
    func entities(for identifiers: [String]) async throws -> [MacAppEntity] {
        let wanted = Set(identifiers)
        let folder = await MainActor.run { MacAppsStore.folder }
        return Self.scanInstalledApps(in: folder).filter { wanted.contains($0.id) }
    }

    func suggestedEntities() async throws -> [MacAppEntity] {
        let folder = await MainActor.run { MacAppsStore.folder }
        return Self.scanInstalledApps(in: folder)
    }

    private static func scanInstalledApps(in folder: URL) -> [MacAppEntity] {
        let items = (try? FileManager.default.contentsOfDirectory(at: folder, includingPropertiesForKeys: nil)) ?? []
        var entities: [MacAppEntity] = []
        for url in items {
            let fileName = url.lastPathComponent
            if fileName.hasPrefix(".") || url.pathExtension == "txt" { continue }
            var info = HengeTlInfo()
            var err = [CChar](repeating: 0, count: 256)
            guard henge_tl_info(url.path, &info, &err, err.count) == 0 else { continue }
            let rawName = withUnsafeBytes(of: info.name) { raw -> String in
                guard let base = raw.bindMemory(to: CChar.self).baseAddress else { return "" }
                return String(cString: base)
            }
            let identifier = withUnsafeBytes(of: info.identifier) { raw -> String in
                guard let base = raw.bindMemory(to: CChar.self).baseAddress else { return "" }
                return String(cString: base)
            }
            let launchID = MacAppCatalogPolicy.stableLaunchID(bundleIdentifier: identifier, bundleFileName: fileName)
            let displayName = rawName.isEmpty ? fileName : rawName
            entities.append(MacAppEntity(id: launchID, name: displayName))
        }
        return entities.sorted {
            $0.name.localizedStandardCompare($1.name) == .orderedAscending
        }
    }
}

/// Queues launching an installed Mac app via HybridLaunchPolicy (Apps Mode or headless Coherence VM window).
struct LaunchMacAppIntent: AppIntent {
    static var title: LocalizedStringResource = "Launch Mac App"
    static var description: IntentDescription? = IntentDescription("Opens an installed Mac app in MadOS Apps Mode or in its own macOS window.")
    static var openAppWhenRun: Bool = true

    @Parameter(title: "Mac App")
    var app: MacAppEntity

    func perform() async throws -> some IntentResult {
        let launchID = app.id
        await MainActor.run {
            AppLaunchRouter.shared.queueLaunch(launchID: launchID)
        }
        return .result()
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
        AppShortcut(
            intent: LaunchMacAppIntent(),
            phrases: [
                "Open \(\.$app) in \(.applicationName)",
                "Launch \(\.$app) in \(.applicationName)"
            ],
            shortTitle: "Launch Mac App",
            systemImageName: "square.grid.2x2"
        )
    }
}

// SPDX-License-Identifier: GPL-2.0-or-later
import Combine
import Foundation

@MainActor
final class AppLaunchRouter: ObservableObject {
    static let shared = AppLaunchRouter()
    static let pendingNextLaunchKey = "henge.macApps.pendingNextLaunchID"

    @Published var activeAppToLaunch: MacApp?
    @Published var pendingImportURL: URL?
    @Published var pendingNextLaunchAppID: String?
    @Published var pendingDesktopAppName: String?
    @Published var pendingModeSwitch: MadOSMode?
    @Published var alertMessage: String?
    @Published var needsConsentPrompt: Bool = false
    @Published var needsBrowserTrustPrompt: Bool = false
    @Published var desktopLaunchTrigger: Int = 0
    @Published var pendingCoherenceWindow: GuestAppWindowRequest?
    @Published var intelWarningApp: MacApp?
    @Published var missingVMApp: MacApp?
    @Published var needsJITForCoherenceApp: MacApp?
    @Published var openDesktopTrigger: Int = 0

    private init() {
        let saved = UserDefaults.standard.string(forKey: Self.pendingNextLaunchKey)
        if let saved, !saved.isEmpty {
            pendingNextLaunchAppID = saved
        }
    }

    func handleIncomingURL(_ url: URL) {
        if url.isFileURL {
            let ext = url.pathExtension.lowercased()
            let fileName = url.lastPathComponent
            if ext == "dmg" || ext == "zip" || ext == "app" {
                pendingImportURL = url
                HengeLog.log("router", "queued pending import: \(fileName)")
            } else {
                alertMessage = "Unsupported file type: \(fileName). Choose a .dmg, .zip, or .app file."
            }
            return
        }

        guard let route = MacAppCatalogPolicy.parseLaunchURL(url) else {
            HengeLog.log("router", "ignoring unrecognized URL route")
            return
        }
        switch route {
        case .switchMode(let mode):
            pendingModeSwitch = mode
        case .launchApp(let id):
            queueLaunch(launchID: id)
        }
    }

    func requestLaunch(app: MacApp, preferCoherenceVM: Bool = false, allowIntelAttemptInVM: Bool = false) {
        MacAppsFeature.applyGate()
        let decision = HybridLaunchPolicy.decide(
            kind: app.hybridKind,
            arm64: app.arm64,
            intel: app.intel,
            isChromium: app.isChromium,
            consentGranted: MacAppsFeature.isAllowed,
            browserTrustGranted: MacAppsFeature.browserTrustAllowed,
            tlAlreadyUsed: henge_tl_ran_program() != 0,
            hasVM: !Machines.shared.all.isEmpty,
            vmRunning: VMRuntimeCoordinator.shared.isVMRunning,
            jitReady: JITBootstrap.ready,
            allowIntelAttemptInVM: allowIntelAttemptInVM,
            preferCoherenceVM: preferCoherenceVM
        )
        switch decision {
        case .runInAppsMode:
            activeAppToLaunch = app
        case .launchInCoherenceVM:
            if let req = VMRuntimeCoordinator.shared.launchCoherenceApp(app) {
                pendingCoherenceWindow = req
            } else {
                missingVMApp = app
            }
        case .intelUnsupportedWarning:
            pendingModeSwitch = .apps
            intelWarningApp = app
        case .needsVMSetup:
            pendingModeSwitch = .apps
            missingVMApp = app
        case .needsJITForVM:
            pendingModeSwitch = .apps
            needsJITForCoherenceApp = app
        case .needsRelaunchForVM:
            pendingModeSwitch = .apps
            pendingNextLaunchAppID = app.launchID
            UserDefaults.standard.set(app.launchID, forKey: Self.pendingNextLaunchKey)
            alertMessage = "A translation-layer app already ran in this launch. Close and reopen MadOS to open \(app.name) in a macOS window."
        case .needsConsent:
            pendingModeSwitch = .apps
            needsConsentPrompt = true
        case .needsBrowserTrust:
            pendingModeSwitch = .apps
            needsBrowserTrustPrompt = true
        case .needsRelaunchForSingleAppLimit:
            pendingModeSwitch = .apps
            queueForNextLaunch(app: app)
        }
    }

    func requestShowFullDesktop() {
        openDesktopTrigger &+= 1
    }

    func queueLaunch(launchID: String) {
        guard MacAppCatalogPolicy.isValidLaunchID(launchID) else {
            pendingModeSwitch = .apps
            alertMessage = "App not found."
            return
        }
        if let cached = MacAppsStore.shared.app(forLaunchID: launchID) {
            requestLaunch(app: cached)
            return
        }
        if let scanned = scanFolderForLaunchID(launchID) {
            MacAppsStore.shared.reload()
            requestLaunch(app: scanned)
            return
        }
        pendingModeSwitch = .apps
        alertMessage = "App not found. It may have been removed from Mac Apps."
    }

    func queueForNextLaunch(app: MacApp) {
        let id = app.launchID
        let appName = app.name
        pendingNextLaunchAppID = id
        UserDefaults.standard.set(id, forKey: Self.pendingNextLaunchKey)
        alertMessage = "MadOS runs one Mac app per launch. Close and reopen MadOS to open \(appName)."
    }

    func consumePendingNextLaunchIfReady() {
        guard let pendingID = pendingNextLaunchAppID, !pendingID.isEmpty else {
            return
        }
        guard henge_tl_ran_program() == 0 else {
            return
        }
        clearPendingNextLaunch()
        queueLaunch(launchID: pendingID)
    }

    func requestOpenInDesktopMode(app: MacApp) {
        pendingDesktopAppName = app.url.lastPathComponent
        pendingModeSwitch = .desktop
        desktopLaunchTrigger &+= 1
    }

    func clearPendingImport() {
        pendingImportURL = nil
    }

    func clearPendingNextLaunch() {
        pendingNextLaunchAppID = nil
        UserDefaults.standard.removeObject(forKey: Self.pendingNextLaunchKey)
    }

    private func scanFolderForLaunchID(_ launchID: String) -> MacApp? {
        let folder = MacAppsStore.folder
        let items = (try? FileManager.default.contentsOfDirectory(at: folder, includingPropertiesForKeys: nil)) ?? []
        for item in items {
            let name = item.lastPathComponent
            if name.hasPrefix(".") || item.pathExtension == "txt" {
                continue
            }
            if let candidate = MacApp(url: item), candidate.launchID == launchID {
                return candidate
            }
        }
        return nil
    }
}

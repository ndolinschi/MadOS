import SwiftUI
import UniformTypeIdentifiers

/// Mac apps without macOS (experimental): apps and programs brought in from a .dmg or an .app and run through
/// Henge's translation layer (tl/), inside Henge, with no Mac started. Today that is command-line programs; an app
/// that draws with AppKit, SwiftUI or Mac Catalyst is listed with what it would need.
enum MacAppsFeature {
    static let key = "henge.macApps"
    static let consentKey = "henge.macApps.consent"
    static let browserTrustKey = "henge.macApps.browserTrust"
    static let localWebUIKey = "henge.macApps.localWebUI"
    static let workerProcessKey = "henge.macApps.workerProcess"

    static var isAllowed: Bool {
        UserDefaults.standard.bool(forKey: key) && UserDefaults.standard.bool(forKey: consentKey)
    }

    static var browserTrustAllowed: Bool {
        isAllowed && UserDefaults.standard.bool(forKey: browserTrustKey)
    }

    static var localWebUIEnabled: Bool {
        isAllowed && UserDefaults.standard.bool(forKey: localWebUIKey)
    }

    static var workerProcessEnabled: Bool {
        isAllowed && UserDefaults.standard.bool(forKey: workerProcessKey)
    }

    static func applyGate() {
        let allowed = isAllowed
        let browserTrust = browserTrustAllowed
        henge_tl_set_gate(allowed ? 1 : 0, browserTrust ? 1 : 0)
        setenv("HENGE_TL_ALLOWED", allowed ? "1" : "0", 1)
        if browserTrust {
            setenv("HENGE_TL_BROWSER_TRUST", "1", 1)
        } else {
            unsetenv("HENGE_TL_BROWSER_TRUST")
        }
    }
}

struct MacApp: Identifiable, Hashable {
    let url: URL
    let name: String
    let identifier: String
    let minMacOS: String
    let executable: String
    let arm64: Bool
    let intel: Bool
    let kind: Int32
    let launchID: String
    let isChromium: Bool
    let dataFolderURL: URL
    var id: String { launchID }

    init?(url: URL) {
        var info = HengeTlInfo()
        var err = [CChar](repeating: 0, count: 256)
        guard henge_tl_info(url.path, &info, &err, err.count) == 0 else { return nil }
        let appName = withUnsafeBytes(of: info.name) { String(cString: $0.bindMemory(to: CChar.self).baseAddress!) }
        let appIdentifier = withUnsafeBytes(of: info.identifier) { String(cString: $0.bindMemory(to: CChar.self).baseAddress!) }
        let appMinMacOS = withUnsafeBytes(of: info.min_macos) { String(cString: $0.bindMemory(to: CChar.self).baseAddress!) }
        let appExecutable = withUnsafeBytes(of: info.executable) { String(cString: $0.bindMemory(to: CChar.self).baseAddress!) }
        let appArm64 = info.arm64 != 0
        let appIntel = info.x86_64 != 0
        let appKind = info.kind
        let computedLaunchID = MacAppCatalogPolicy.stableLaunchID(
            bundleIdentifier: appIdentifier,
            bundleFileName: url.lastPathComponent
        )
        let isProgram = appKind == Int32(HENGE_TL_PROGRAM.rawValue)
        let safeBundleID = isProgram ? "" : appIdentifier
        let safeName = isProgram
            ? URL(fileURLWithPath: appExecutable).lastPathComponent
            : (appName.isEmpty ? url.lastPathComponent : appName)
        var safeID = [CChar](repeating: 0, count: 128)
        let safeRC = henge_tl_safe_app_id(safeBundleID, safeName, &safeID, safeID.count)
        let folderName = safeRC == 0 ? String(cString: safeID) : computedLaunchID

        self.url = url
        self.name = appName
        self.identifier = appIdentifier
        self.minMacOS = appMinMacOS
        self.executable = appExecutable
        self.arm64 = appArm64
        self.intel = appIntel
        self.kind = appKind
        self.launchID = computedLaunchID
        self.isChromium = henge_tl_is_chromium_app(url.path) != 0
        self.dataFolderURL = Sharing.appDataFolder.appendingPathComponent(folderName, isDirectory: true)
    }

    var hybridKind: HybridAppKind {
        switch UInt32(kind) {
        case HENGE_TL_PROGRAM.rawValue: return .program
        case HENGE_TL_SWIFTUI.rawValue: return .swiftui
        case HENGE_TL_CATALYST.rawValue: return .catalyst
        case HENGE_TL_APPKIT.rawValue: return .appkit
        default: return .intel
        }
    }

    var canRun: Bool { kind == Int32(HENGE_TL_PROGRAM.rawValue) }
    /// An AppKit app opens against Henge's own AppKit (experimental: browsers built on Chromium are what it is made for).
    var canOpenWindowed: Bool { kind == Int32(HENGE_TL_APPKIT.rawValue) && arm64 }
    var isRunnableInAppsMode: Bool { canRun || canOpenWindowed }
    var requiresBrowserTrust: Bool { canOpenWindowed && isChromium }

    var compatibilityBadge: (title: String, color: Color) {
        if canRun {
            return ("Ready", Desk.good)
        }
        if canOpenWindowed && isChromium {
            return ("Chromium Opt-In", Desk.warn)
        }
        if canOpenWindowed {
            return ("AppKit (Exp.)", Desk.accentLight)
        }
        if UInt32(kind) == HENGE_TL_INTEL.rawValue {
            return ("Intel (Unsupported)", Desk.warn)
        }
        return ("macOS Window", Desk.accentLight)
    }

    var verdict: (title: String, detail: String) {
        switch UInt32(kind) {
        case HENGE_TL_PROGRAM.rawValue:
            return ("Runs without macOS (experimental)",
                    "A program without windows: Henge loads it into itself and runs it, with no Mac started.")
        case HENGE_TL_SWIFTUI.rawValue:
            return ("Opens in a macOS window (Coherence)",
                    "SwiftUI apps aren't started inside Henge yet. MadOS resumes your macOS VM in the background and opens just this app in its own iPadOS window.")
        case HENGE_TL_CATALYST.rawValue:
            return ("Opens in a macOS window (Coherence)",
                    "Mac Catalyst apps aren't started inside Henge yet. MadOS resumes your macOS VM in the background and opens just this app in its own iPadOS window.")
        case HENGE_TL_APPKIT.rawValue:
            return ("Experimental: an AppKit app",
                    "It draws its windows with AppKit, which iOS doesn't have; Henge stands in its own. Made for browsers built on Chromium (Chromium, apps built with Electron or CEF); others fall back to a macOS window.")
        default:
            return ("Intel only (unsupported)",
                    "This app has no Apple silicon (arm64) binary. Neither tl/ nor MadOS's emulated macOS CPU supports Rosetta 2 reliably (FEAT_FlagM2 and hardware TSO are not implemented).")
        }
    }

    var kindSymbol: String {
        switch UInt32(kind) {
        case HENGE_TL_PROGRAM.rawValue: return "terminal"
        case HENGE_TL_INTEL.rawValue: return "cpu"
        default: return "macwindow"
        }
    }
}

@MainActor
final class MacAppsStore: ObservableObject {
    static let shared = MacAppsStore()
    @Published private(set) var apps: [MacApp] = []
    @Published var busy: String?
    @Published var problem: String?

    static var folder: URL {
        Sharing.macAppsFolder
    }

    nonisolated private static func scanFolder(_ folder: URL) -> [MacApp] {
        try? FileManager.default.createDirectory(at: folder, withIntermediateDirectories: true)
        let items = (try? FileManager.default.contentsOfDirectory(at: folder, includingPropertiesForKeys: nil)) ?? []
        return items.filter { !$0.lastPathComponent.hasPrefix(".") && $0.pathExtension != "txt" }
            .compactMap(MacApp.init(url:))
            .sorted { $0.name.localizedStandardCompare($1.name) == .orderedAscending }
    }

    nonisolated private static func isSafeFileName(_ name: String) -> Bool {
        !name.isEmpty &&
            name != "." &&
            name != ".." &&
            !name.hasPrefix(".") &&
            !name.contains("/") &&
            !name.contains("\\")
    }

    nonisolated private static func writeManifestSidecar(apps: [MacApp], in folder: URL) {
        let entries: [[String: Any]] = apps
            .filter { $0.url.pathExtension.lowercased() == "app" }
            .map { app in
                [
                    "name": app.url.lastPathComponent,
                    "bundleId": app.identifier,
                    "displayName": app.name,
                    "kind": app.isRunnableInAppsMode ? "tl" : "vm",
                    "arm64": app.arm64,
                    "intel": app.intel,
                ]
            }
        let payload: [String: Any] = ["version": 1, "apps": entries]
        guard let data = try? JSONSerialization.data(withJSONObject: payload, options: [.sortedKeys]) else { return }
        let metaURL = folder.appendingPathComponent(".mados-apps-meta.json", isDirectory: false)
        try? data.write(to: metaURL, options: .atomic)
    }

    func reload() {
        let folder = Self.folder
        Task.detached(priority: .userInitiated) {
            let found = Self.scanFolder(folder)
            Self.writeManifestSidecar(apps: found, in: folder)
            await MainActor.run { self.apps = found }
        }
    }

    func app(forLaunchID id: String) -> MacApp? {
        guard !id.isEmpty else { return nil }
        if let cached = apps.first(where: { $0.launchID == id }) {
            return cached
        }
        if apps.isEmpty {
            let scanned = Self.scanFolder(Self.folder)
            apps = scanned
            return scanned.first(where: { $0.launchID == id })
        }
        return nil
    }

    /// Imports a .dmg, .zip, .app bundle (staged and symlink-validated before swap), or standalone arm64 Mach-O.
    func bring(in url: URL) {
        MacAppsFeature.applyGate()
        guard MacAppsFeature.isAllowed else {
            problem = "Enable Apps Mode and confirm the risk in Settings or on the Apps tab first."
            return
        }
        let scoped = url.startAccessingSecurityScopedResource()
        let fileName = url.lastPathComponent
        let ext = url.pathExtension.lowercased()
        busy = "Bringing in \(fileName)…"
        problem = nil
        let folder = Self.folder
        Task.detached(priority: .userInitiated) {
            defer { if scoped { url.stopAccessingSecurityScopedResource() } }
            let fm = FileManager.default
            try? fm.createDirectory(at: folder, withIntermediateDirectories: true)
            var trouble: String?
            var invalidatedID: String?

            if ext == "dmg" {
                var err = [CChar](repeating: 0, count: 512)
                let copied = henge_tl_import_dmg(url.path, folder.path, &err, err.count)
                let detail = String(cString: err)
                if copied <= 0 {
                    trouble = detail.isEmpty ? "Could not import disk image." : detail
                }
                let suffix = copied <= 0 && !detail.isEmpty ? " (" + detail + ")" : ""
                HengeLog.log("macapps", "\(fileName): \(copied) items copied\(suffix)")
            } else if ext == "zip" {
                var err = [CChar](repeating: 0, count: 512)
                let copied = henge_tl_import_zip(url.path, folder.path, &err, err.count)
                let detail = String(cString: err)
                if copied <= 0 {
                    trouble = detail.isEmpty ? "Could not import archive." : detail
                }
                let suffix = copied <= 0 && !detail.isEmpty ? " (" + detail + ")" : ""
                HengeLog.log("macapps", "\(fileName): \(copied) items copied from zip\(suffix)")
            } else if !Self.isSafeFileName(fileName) {
                trouble = "Invalid file name."
            } else {
                let stageParent = folder.appendingPathComponent(".import-\(UUID().uuidString)", isDirectory: true)
                let staged = stageParent.appendingPathComponent(fileName, isDirectory: ext == "app")
                let dest = folder.appendingPathComponent(fileName, isDirectory: ext == "app")
                defer { try? fm.removeItem(at: stageParent) }

                do {
                    try fm.createDirectory(at: stageParent, withIntermediateDirectories: true)
                    let sourceValues = try url.resourceValues(forKeys: [.isSymbolicLinkKey, .isRegularFileKey, .isDirectoryKey])
                    if ext != "app" && sourceValues.isSymbolicLink == true {
                        trouble = "Refusing to import a symlink."
                    } else if ext != "app" && sourceValues.isRegularFile != true {
                        trouble = "\(fileName) isn't a Mac app or standalone program."
                    } else {
                        try fm.copyItem(at: url, to: staged)
                        if ext == "app" {
                            var err = [CChar](repeating: 0, count: 512)
                            if henge_tl_validate_bundle(staged.path, &err, err.count) != 0 {
                                let detail = String(cString: err)
                                trouble = detail.isEmpty ? "\(fileName) contains invalid links or files." : detail
                            } else if let validated = MacApp(url: staged) {
                                invalidatedID = validated.launchID
                            } else {
                                trouble = "\(fileName) isn't a Mac app or program."
                            }
                        } else if let validated = MacApp(url: staged) {
                            if !validated.arm64 {
                                trouble = "\(fileName) has no Apple silicon (arm64) code."
                            } else {
                                invalidatedID = validated.launchID
                            }
                        } else {
                            trouble = "\(fileName) isn't a Mac app or arm64 program."
                        }

                        if trouble == nil {
                            if fm.fileExists(atPath: dest.path) {
                                _ = try fm.replaceItemAt(dest, withItemAt: staged)
                            } else {
                                try? fm.removeItem(at: dest)
                                try fm.moveItem(at: staged, to: dest)
                            }
                        }
                    }
                } catch {
                    trouble = error.localizedDescription
                }
            }

            let foundTrouble = trouble
            let launchIDToInvalidate = invalidatedID
            await MainActor.run {
                if let launchIDToInvalidate {
                    AppIconExtractor.invalidateCache(forLaunchID: launchIDToInvalidate)
                }
                self.busy = nil
                self.problem = foundTrouble
                self.reload()
            }
        }
    }

    func addSamples() {
        guard let samples = Bundle.main.url(forResource: "tl-samples", withExtension: "dmg") else {
            problem = "This build has no sample programs."
            return
        }
        bring(in: samples)
    }

    func clearData(for app: MacApp) {
        let base = Sharing.appDataFolder.standardizedFileURL.path
        let target = app.dataFolderURL.standardizedFileURL.path
        guard target.hasPrefix(base + "/") else { return }
        try? FileManager.default.removeItem(at: app.dataFolderURL)
    }

    func delete(_ app: MacApp) {
        AppIconExtractor.invalidateCache(forLaunchID: app.launchID)
        try? FileManager.default.removeItem(at: app.url)
        try? FileManager.default.removeItem(at: Self.output(for: app))
        reload()
    }

    /// What a program printed, beside it (visible in Files, for a run that ended Henge).
    static func output(for app: MacApp) -> URL {
        folder.appendingPathComponent("\(app.url.lastPathComponent) output.txt")
    }
}

/// The list: what was brought in, and a way to bring in more.
struct MacAppsView: View {
    @ObservedObject private var store = MacAppsStore.shared
    @Environment(\.dismiss) private var dismiss
    @State private var picking = false

    var body: some View {
        NavigationStack {
            ScrollView {
                VStack(spacing: 0) {
                    Text("Mac apps and programs run inside Henge itself (not in a sandboxed macOS guest). Only import DMGs, ZIPs, and apps you trust. Programs without windows run today; apps with windows are experimental.")
                        .font(.system(size: 14)).foregroundStyle(Desk.dim)
                        .frame(maxWidth: .infinity, alignment: .leading)
                        .padding(.horizontal, 4).padding(.bottom, 12)
                    if let busy = store.busy { NoticeRow(symbol: "arrow.down.circle.fill", text: busy) }
                    if let problem = store.problem { NoticeRow(symbol: "exclamationmark.triangle.fill", text: problem, tint: Desk.warn) }
                    if store.apps.isEmpty && store.busy == nil {
                        VStack(spacing: 10) {
                            Image(systemName: "shippingbox").font(.system(size: 34)).foregroundStyle(Desk.faint)
                            Text("Nothing here yet").font(.system(size: 17, weight: .semibold))
                            Text("Bring in a .dmg, .zip, or .app from Files, or try Henge's sample programs.")
                                .font(.system(size: 14)).foregroundStyle(Desk.dim).multilineTextAlignment(.center)
                        }
                        .padding(28).frame(maxWidth: .infinity).deskCard()
                    }
                    ForEach(store.apps) { app in
                        NavigationLink(value: app) { MacAppRow(app: app) }.buttonStyle(.plain).padding(.bottom, 10)
                    }
                    Button("Add the Sample Programs") { store.addSamples() }
                        .buttonStyle(DeskButtonStyle()).padding(.top, 8)
                }
                .padding(.horizontal, 16).padding(.vertical, 12).deskColumn()
            }
            .background(Desk.page)
            .navigationTitle("Mac Apps")
            .navigationDestination(for: MacApp.self) { MacAppRunView(app: $0) }
            .toolbar {
                ToolbarItem(placement: .cancellationAction) { Button("Done") { dismiss() } }
                ToolbarItem(placement: .primaryAction) {
                    Button { picking = true } label: { Image(systemName: "plus") }.accessibilityLabel("Bring in a Mac app")
                }
            }
            .fileImporter(isPresented: $picking, allowedContentTypes: [.diskImage, .zip, .applicationBundle, .folder, .unixExecutable, .data]) { result in
                if case let .success(url) = result { store.bring(in: url) }
            }
            .onAppear { store.reload() }
        }
    }
}

private struct MacAppRow: View {
    let app: MacApp
    var body: some View {
        let icon = AppIconExtractor.iconImage(for: app)
        let badge = app.compatibilityBadge
        HStack(spacing: 14) {
            Group {
                if let icon {
                    Image(uiImage: icon)
                        .resizable()
                        .aspectRatio(contentMode: .fit)
                        .clipShape(RoundedRectangle(cornerRadius: 10, style: .continuous))
                } else {
                    Image(systemName: app.kindSymbol)
                        .font(.system(size: 20))
                        .foregroundStyle(app.isRunnableInAppsMode ? Desk.accent : Desk.faint)
                        .frame(maxWidth: .infinity, maxHeight: .infinity)
                        .background(Desk.raised, in: RoundedRectangle(cornerRadius: 10, style: .continuous))
                }
            }
            .frame(width: 42, height: 42)
            VStack(alignment: .leading, spacing: 4) {
                Text(app.name).font(.system(size: 17, weight: .semibold)).foregroundStyle(Desk.text).lineLimit(1)
                Text(badge.title)
                    .font(.system(size: 12, weight: .semibold))
                    .foregroundStyle(badge.color)
            }
            Spacer()
            Image(systemName: "chevron.right").font(.system(size: 13, weight: .semibold)).foregroundStyle(Desk.faint)
        }
        .padding(16).deskCard()
    }
}

/// One app or program: what it is, and Run for a program, with what it printed.
struct MacAppRunView: View {
    let app: MacApp
    @ObservedObject private var store = MacAppsStore.shared
    @Environment(\.dismiss) private var dismiss
    @State private var running = false
    @State private var output = ""
    @State private var result: String?
    @State private var confirmDelete = false
    @State private var showScreen = false

    var body: some View {
        ScrollView {
            VStack(spacing: 0) {
                VStack(alignment: .leading, spacing: 8) {
                    Text(app.verdict.title).font(.system(size: 17, weight: .semibold)).foregroundStyle(app.canRun ? Desk.good : Desk.text)
                    Text(app.verdict.detail).font(.system(size: 14)).foregroundStyle(Desk.dim)
                }
                .frame(maxWidth: .infinity, alignment: .leading).padding(17).deskCard()

                DeskHeading("About")
                VStack(alignment: .leading, spacing: 6) {
                    if !app.identifier.isEmpty { LabeledContent("Identifier", value: app.identifier) }
                    LabeledContent("Code", value: [app.arm64 ? "Apple silicon" : nil, app.intel ? "Intel" : nil].compactMap { $0 }.joined(separator: " and "))
                    if !app.minMacOS.isEmpty { LabeledContent("Needs macOS", value: app.minMacOS + " or later") }
                }
                .font(.system(size: 15)).padding(17).deskCard()

                if app.canRun {
                    Button(running ? "Running…" : "Run") { run() }
                        .buttonStyle(DeskButtonStyle()).disabled(running || (result == nil && henge_tl_ran_program() != 0)).padding(.top, 16)
                    Text("Programs run inside Henge, one per launch. After one has run, quit Henge and open it again to run another or to start a Mac.")
                        .font(.system(size: 13)).foregroundStyle(Desk.dim).frame(maxWidth: .infinity, alignment: .leading).padding(.top, 8)
                    if result != nil || !output.isEmpty {
                        DeskHeading("Output")
                        VStack(alignment: .leading, spacing: 8) {
                            Text(output.isEmpty ? "(nothing printed)" : output)
                                .font(.system(size: 12, design: .monospaced)).textSelection(.enabled)
                                .frame(maxWidth: .infinity, alignment: .leading)
                            if let result { Text(result).font(.system(size: 13, weight: .semibold)).foregroundStyle(Desk.dim) }
                        }
                        .padding(17).deskCard()
                    }
                }
                if app.canOpenWindowed {
                    Button("Open (experimental)") { showScreen = true }
                        .buttonStyle(DeskButtonStyle()).disabled(henge_tl_ran_program() != 0).padding(.top, 16)
                    Text("It runs inside Henge, one app per launch, without a Mac. Tap to click, scroll with one finger, drag with two, hold for a right click; the keyboard button brings up the keyboard. Quit Henge (swipe it away) to stop it.")
                        .font(.system(size: 13)).foregroundStyle(Desk.dim).frame(maxWidth: .infinity, alignment: .leading).padding(.top, 8)
                }
                Button("Delete", role: .destructive) { confirmDelete = true }.padding(.top, 24)
            }
            .padding(.horizontal, 16).padding(.vertical, 12).deskColumn()
        }
        .background(Desk.page)
        .navigationTitle(app.name)
        .fullScreenCover(isPresented: $showScreen) { MacAppScreen(app: app) }
        .confirmationDialog("Delete \(app.name)?", isPresented: $confirmDelete, titleVisibility: .visible) {
            Button("Delete", role: .destructive) { store.delete(app); dismiss() }
        }
    }

    private func run() {
        try? JITPairingFileStore.migrateLegacyIfNeeded()
        MacAppsFeature.applyGate()
        running = true
        result = nil
        output = ""
        let exe = app.executable, out = MacAppsStore.output(for: app)
        HengeLog.log("macapps", "running \(app.name) (\(exe))")
        henge_share_set_appdata_busy(1)
        Task.detached(priority: .userInitiated) {
            defer { henge_share_set_appdata_busy(0) }
            var err = [CChar](repeating: 0, count: 512)
            let rc = henge_tl_run(exe, out.path, &err, err.count)
            let text = (try? String(contentsOf: out, encoding: .utf8)) ?? ""
            let why = String(cString: err)
            let suffix = why.isEmpty ? "" : ": " + why
            HengeLog.log("macapps", "\(exe) returned \(rc)\(suffix)")
            await MainActor.run {
                output = String(text.suffix(20000))
                result = rc == -1 && !why.isEmpty ? "Could not run it: \(why)" : "Finished with code \(rc)."
                running = false
            }
        }
    }
}

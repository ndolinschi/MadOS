// SPDX-License-Identifier: GPL-2.0-or-later
import SwiftUI
import UniformTypeIdentifiers

/// Native Liquid Glass home screen for Apps Mode: runs installed Mac apps in-process without starting macOS.
struct AppsModeView: View {
    var onOpenInDesktop: (MacApp) -> Void = { _ in }
    var onOpenInstall: () -> Void = {}

    @ObservedObject private var store = MacAppsStore.shared
    @ObservedObject private var router = AppLaunchRouter.shared
    @ObservedObject private var folders = SharedFoldersManager.shared
    @ObservedObject private var jit = JITCoordinator.shared
    @ObservedObject private var vmCoordinator = VMRuntimeCoordinator.shared
    @Environment(\.horizontalSizeClass) private var sizeClass
    @AppStorage(MacAppsFeature.key) private var macApps = false
    @AppStorage(MacAppsFeature.consentKey) private var macAppsConsent = false
    @AppStorage(MacAppsFeature.browserTrustKey) private var macAppsBrowserTrust = false

    @State private var jitReady = JITBootstrap.ready
    @State private var picking = false
    @State private var managedApp: MacApp?
    @State private var cliApp: MacApp?

    private let gridColumns = [
        GridItem(.adaptive(minimum: 165, maximum: 220), spacing: 14)
    ]

    var body: some View {
        NavigationStack {
            ScrollView {
                VStack(spacing: 16) {
                    statusRow
                    backgroundVMBar
                    queuedLaunchBanner
                    if !MacAppsFeature.isAllowed {
                        consentCard
                    } else {
                        actionRow
                        notices
                        if store.apps.isEmpty && store.busy == nil {
                            emptyStateCard
                        } else {
                            appGrid
                        }
                    }
                }
                .padding(.horizontal, 16)
                .padding(.bottom, 24)
                .frame(maxWidth: sizeClass == .regular ? 980 : 680)
                .frame(maxWidth: .infinity)
            }
            .background(DeskCanvasBackground())
            .navigationTitle("Apps")
            .toolbar {
                ToolbarItem(placement: .primaryAction) {
                    if MacAppsFeature.isAllowed {
                        Button {
                            picking = true
                        } label: {
                            Image(systemName: "plus")
                        }
                        .accessibilityLabel("Install Mac app")
                    }
                }
            }
            .fileImporter(
                isPresented: $picking,
                allowedContentTypes: [.diskImage, .zip, .applicationBundle, .folder, .unixExecutable, .data]
            ) { result in
                if case let .success(url) = result {
                    store.bring(in: url)
                }
            }
            .sheet(item: $managedApp) { app in
                AppManageSheet(
                    app: app,
                    onLaunch: {
                        launch(app)
                    },
                    onOpenInDesktop: {
                        onOpenInDesktop(app)
                    }
                )
            }
            .sheet(item: $cliApp) { app in
                NavigationStack {
                    MacAppRunView(app: app)
                        .toolbar {
                            ToolbarItem(placement: .cancellationAction) {
                                Button("Done") { cliApp = nil }
                            }
                        }
                }
            }
            .alert(
                pendingImportTitle,
                isPresented: pendingImportPresented,
                presenting: router.pendingImportURL
            ) { url in
                Button("Install") {
                    router.clearPendingImport()
                    store.bring(in: url)
                }
                Button("Cancel", role: .cancel) {
                    router.clearPendingImport()
                }
            } message: { url in
                Text(pendingImportMessage(for: url))
            }
            .alert("Enable Apps Mode?", isPresented: $router.needsConsentPrompt) {
                Button("Enable Apps Mode (I understand the risk)") {
                    enableAppsMode()
                }
                Button("Not Now", role: .cancel) {}
            } message: {
                Text("Apps Mode runs Mac binaries inside MadOS using tl/ without OS process isolation. Per-app Keychain, UserDefaults, and ~/Henge/App Data containers are isolated, but untrusted DMGs or ZIPs remain high risk.")
            }
            .alert("Allow Browser Compatibility?", isPresented: $router.needsBrowserTrustPrompt) {
                Button("Allow Browser Compatibility") {
                    macAppsBrowserTrust = true
                    MacAppsFeature.applyGate()
                }
                Button("Keep Off", role: .cancel) {}
            } message: {
                Text("This app uses Chromium, Electron, or CEF. Launching it relaxes code-signature checks and disables Chromium's sandbox inside the translation layer. Only allow apps you trust completely.")
            }
            .alert(
                "Intel App Unsupported",
                isPresented: intelWarningPresented,
                presenting: router.intelWarningApp
            ) { app in
                Button("Try in macOS Window Anyway") {
                    router.intelWarningApp = nil
                    router.requestLaunch(app: app, allowIntelAttemptInVM: true)
                }
                Button("Cancel", role: .cancel) {
                    router.intelWarningApp = nil
                }
            } message: { app in
                Text("\(app.name) contains no Apple silicon (arm64) binary. Neither tl/ nor MadOS's emulated macOS CPU supports Rosetta 2 reliably (FEAT_FlagM2 and hardware TSO are not implemented).")
            }
            .alert(
                "macOS VM Required",
                isPresented: missingVMPresented,
                presenting: router.missingVMApp
            ) { _ in
                Button("Open Install Tab") {
                    router.missingVMApp = nil
                    onOpenInstall()
                }
                Button("Cancel", role: .cancel) {
                    router.missingVMApp = nil
                }
            } message: { app in
                Text("\(app.name) cannot run in tl/ and needs a macOS virtual machine to open in its own window.")
            }
            .alert(
                "Turn On JIT",
                isPresented: needsJITPresented,
                presenting: router.needsJITForCoherenceApp
            ) { _ in
                Button("Turn On JIT") {
                    router.needsJITForCoherenceApp = nil
                    jit.enable()
                }
                Button("Cancel", role: .cancel) {
                    router.needsJITForCoherenceApp = nil
                }
            } message: { app in
                Text("JIT must be enabled before MadOS can resume macOS in the background for \(app.name).")
            }
            .alert(
                "Apps Mode",
                isPresented: alertMessagePresented,
                presenting: router.alertMessage
            ) { _ in
                Button("OK") { router.alertMessage = nil }
            } message: { msg in
                Text(msg)
            }
            .onAppear {
                MacAppsFeature.applyGate()
                store.reload()
            }
            .task {
                while !Task.isCancelled {
                    jitReady = JITBootstrap.ready
                    try? await Task.sleep(nanoseconds: 1_000_000_000)
                }
            }
        }
    }

    private var statusRow: some View {
        DeskGlassContainer(spacing: 10) {
            HStack(spacing: 10) {
                let jitText = jitReady ? "JIT on" : "JIT off"
                let jitColor = jitReady ? Desk.good : Desk.warn
                HStack(spacing: 6) {
                    Circle().fill(jitColor).frame(width: 8, height: 8)
                    Text(jitText)
                        .font(.system(size: 13, weight: .semibold))
                        .foregroundStyle(jitColor)
                }
                .padding(.horizontal, 12)
                .padding(.vertical, 8)
                .deskGlass(in: Capsule(), interactive: false, tint: jitColor)

                if !jitReady {
                    Button("Turn On JIT") {
                        jit.enable()
                    }
                    .buttonStyle(DeskGlassButtonStyle(foreground: Desk.accentLight))
                }

                Spacer(minLength: 4)

                NavigationLink {
                    SharedFoldersView()
                } label: {
                    let count = folders.folders.count
                    let label = count == 1 ? "1 Folder" : "\(count) Folders"
                    HStack(spacing: 6) {
                        Image(systemName: "folder.fill")
                            .font(.system(size: 13, weight: .semibold))
                        Text(label)
                            .font(.system(size: 13, weight: .semibold))
                    }
                    .foregroundStyle(Desk.text)
                    .padding(.horizontal, 12)
                    .padding(.vertical, 8)
                    .deskGlass(in: Capsule(), interactive: true, tint: nil)
                }
                .buttonStyle(.plain)
            }
        }
        .padding(.top, 4)
    }

    @ViewBuilder private var backgroundVMBar: some View {
        if vmCoordinator.phase != .idle {
            let labelText: String = {
                switch vmCoordinator.phase {
                case .resuming: return "Resuming macOS in background..."
                case .booting: return "Starting macOS in background..."
                case .running: return vmCoordinator.isHeadless ? "macOS background VM active" : "macOS VM running"
                case .stopping: return "Stopping macOS..."
                case .failed(let msg): return msg
                case .idle: return ""
                }
            }()
            let dotColor: Color = {
                switch vmCoordinator.phase {
                case .running: return Desk.good
                case .failed: return Desk.bad
                default: return Desk.warn
                }
            }()
            HStack(spacing: 10) {
                Circle().fill(dotColor).frame(width: 8, height: 8)
                Text(labelText)
                    .font(.system(size: 13, weight: .medium))
                    .foregroundStyle(Desk.text)
                    .lineLimit(1)
                    .frame(maxWidth: .infinity, alignment: .leading)
                Button("Open Desktop") {
                    router.requestShowFullDesktop()
                }
                .font(.system(size: 12, weight: .semibold))
                .foregroundStyle(Desk.accentLight)
                Button("Stop") {
                    vmCoordinator.stopVM()
                }
                .font(.system(size: 12, weight: .semibold))
                .foregroundStyle(Desk.bad)
            }
            .padding(.horizontal, 14)
            .padding(.vertical, 10)
            .deskCard(radius: 18)
        }
    }

    @ViewBuilder private var queuedLaunchBanner: some View {
        if router.pendingNextLaunchAppID != nil {
            HStack(spacing: 12) {
                Image(systemName: "arrow.clockwise.circle.fill")
                    .font(.system(size: 20))
                    .foregroundStyle(Desk.accentLight)
                Text("Reopen MadOS to launch the queued app.")
                    .font(.system(size: 14, weight: .medium))
                    .foregroundStyle(Desk.text)
                    .frame(maxWidth: .infinity, alignment: .leading)
                Button("Dismiss") {
                    router.clearPendingNextLaunch()
                }
                .font(.system(size: 13, weight: .semibold))
                .foregroundStyle(Desk.accentLight)
            }
            .padding(14)
            .deskCard()
        } else if henge_tl_ran_program() != 0 {
            NoticeRow(
                symbol: "info.circle.fill",
                text: "One Mac app has already run in this launch. Swipe MadOS closed and reopen it to launch another app or start Desktop Mode.",
                tint: Desk.warn
            )
        }
    }

    private var consentCard: some View {
        VStack(alignment: .leading, spacing: 14) {
            MacWindowChromeHeader("Experimental In-Process Runtime") {
                Text("High Risk")
                    .font(.system(size: 12, weight: .semibold))
                    .foregroundStyle(Desk.warn)
                    .padding(.horizontal, 10)
                    .padding(.vertical, 4)
                    .deskGlass(in: Capsule(), interactive: false, tint: Desk.warn)
            }
            Text("Enable Apps Mode")
                .font(.system(size: 22, weight: .bold))
                .foregroundStyle(Desk.text)
                .padding(.horizontal, 4)
            Text("Apps Mode runs Mac programs through MadOS's translation layer (tl/) inside this app process without OS process isolation. MadOS isolates Keychain, UserDefaults, and ~/Henge/App Data per app, but untrusted DMGs, ZIPs, or bundles remain high risk.")
                .font(.system(size: 14))
                .foregroundStyle(Desk.dim)
                .padding(.horizontal, 4)
            Text("Installed apps live at ~/Henge/Mac Apps (read-only in Desktop Mode) and can only access user-attached folders at ~/Henge/Folders/<name>.")
                .font(.system(size: 13))
                .foregroundStyle(Desk.faint)
                .padding(.horizontal, 4)
            Button("Enable Apps Mode (I understand the risk)") {
                enableAppsMode()
            }
            .buttonStyle(DeskProminentGlassButtonStyle())
            .padding(.top, 4)
        }
        .padding(14)
        .deskCard(radius: 28)
    }

    private var actionRow: some View {
        DeskGlassContainer(spacing: 10) {
            VStack(spacing: 10) {
                Button {
                    picking = true
                } label: {
                    Label("Install app from DMG, ZIP, or .app", systemImage: "square.and.arrow.down")
                }
                .buttonStyle(DeskProminentGlassButtonStyle())

                Button {
                    store.addSamples()
                } label: {
                    Label("Add Sample Programs", systemImage: "shippingbox")
                }
                .buttonStyle(DeskGlassButtonStyle())
            }
        }
    }

    @ViewBuilder private var notices: some View {
        if let busy = store.busy {
            NoticeRow(symbol: "arrow.down.circle.fill", text: busy)
        }
        if let problem = store.problem {
            NoticeRow(symbol: "exclamationmark.triangle.fill", text: problem, tint: Desk.warn)
        }
    }

    private var emptyStateCard: some View {
        VStack(spacing: 10) {
            Image(systemName: "square.grid.2x2")
                .font(.system(size: 38, weight: .light))
                .foregroundStyle(Desk.faint)
            Text("No apps installed")
                .font(.system(size: 18, weight: .semibold))
                .foregroundStyle(Desk.text)
            Text("Import a trusted .dmg, .zip, .app, or standalone arm64 binary. Apps are stored at ~/Henge/Mac Apps with per-app data under ~/Henge/App Data.")
                .font(.system(size: 14))
                .foregroundStyle(Desk.dim)
                .multilineTextAlignment(.center)
        }
        .frame(maxWidth: .infinity)
        .padding(28)
        .deskCard(radius: 26)
    }

    private var appGrid: some View {
        LazyVGrid(columns: gridColumns, spacing: 14) {
            ForEach(store.apps) { app in
                AppGridTile(
                    app: app,
                    onTap: {
                        launch(app)
                    },
                    onManage: {
                        managedApp = app
                    }
                )
                .contextMenu {
                    if app.isRunnableInAppsMode {
                        Button {
                            launch(app)
                        } label: {
                            Label("Launch", systemImage: "play.fill")
                        }
                    } else {
                        Button {
                            launch(app)
                        } label: {
                            Label("Open in macOS Window", systemImage: "macwindow")
                        }
                    }
                    Button {
                        managedApp = app
                    } label: {
                        Label("Manage App…", systemImage: "ellipsis.circle")
                    }
                    Button {
                        onOpenInDesktop(app)
                    } label: {
                        Label("Open in Desktop Mode", systemImage: "display")
                    }
                }
            }
        }
    }

    private var pendingImportTitle: String {
        let name = router.pendingImportURL?.lastPathComponent ?? "item"
        return "Install \(name)?"
    }

    private var pendingImportPresented: Binding<Bool> {
        Binding(
            get: { router.pendingImportURL != nil },
            set: { presented in
                if !presented {
                    router.clearPendingImport()
                }
            }
        )
    }

    private var intelWarningPresented: Binding<Bool> {
        Binding(
            get: { router.intelWarningApp != nil },
            set: { presented in
                if !presented { router.intelWarningApp = nil }
            }
        )
    }

    private var missingVMPresented: Binding<Bool> {
        Binding(
            get: { router.missingVMApp != nil },
            set: { presented in
                if !presented { router.missingVMApp = nil }
            }
        )
    }

    private var needsJITPresented: Binding<Bool> {
        Binding(
            get: { router.needsJITForCoherenceApp != nil },
            set: { presented in
                if !presented { router.needsJITForCoherenceApp = nil }
            }
        )
    }

    private var alertMessagePresented: Binding<Bool> {
        Binding(
            get: { router.alertMessage != nil },
            set: { presented in
                if !presented {
                    router.alertMessage = nil
                }
            }
        )
    }

    private func pendingImportMessage(for url: URL) -> String {
        if MacAppsFeature.isAllowed {
            return "Import \(url.lastPathComponent) into ~/Henge/Mac Apps? Only install apps from sources you trust."
        }
        return "Enable Apps Mode first before installing \(url.lastPathComponent). Apps run in-process without OS isolation."
    }

    private func enableAppsMode() {
        macApps = true
        macAppsConsent = true
        MacAppsFeature.applyGate()
        store.reload()
    }

    private func launch(_ app: MacApp) {
        if app.canOpenWindowed {
            router.requestLaunch(app: app)
        } else if app.canRun {
            if henge_tl_ran_program() != 0 {
                router.queueForNextLaunch(app: app)
            } else {
                cliApp = app
            }
        } else {
            router.requestLaunch(app: app)
        }
    }
}

private struct AppGridTile: View {
    let app: MacApp
    let onTap: () -> Void
    let onManage: () -> Void

    var body: some View {
        let icon = AppIconExtractor.iconImage(for: app)
        let badge = app.compatibilityBadge
        ZStack(alignment: .topTrailing) {
            Button(action: onTap) {
                VStack(spacing: 10) {
                    appIconView(icon: icon, symbol: app.kindSymbol, runnable: app.isRunnableInAppsMode)
                        .frame(width: 64, height: 64)
                    Text(app.name)
                        .font(.system(size: 15, weight: .semibold))
                        .foregroundStyle(Desk.text)
                        .lineLimit(2)
                        .multilineTextAlignment(.center)
                        .frame(minHeight: 36, alignment: .top)
                    Text(badge.title)
                        .font(.system(size: 11, weight: .semibold))
                        .foregroundStyle(badge.color)
                        .padding(.horizontal, 9)
                        .padding(.vertical, 4)
                        .deskGlass(in: Capsule(), interactive: false, tint: badge.color)
                }
                .frame(maxWidth: .infinity)
                .padding(.horizontal, 12)
                .padding(.vertical, 18)
                .contentShape(Rectangle())
            }
            .buttonStyle(CardButtonStyle())

            Button(action: onManage) {
                Image(systemName: "ellipsis.circle.fill")
                    .font(.system(size: 20))
                    .foregroundStyle(Desk.dim)
                    .padding(10)
            }
            .buttonStyle(.plain)
            .accessibilityLabel("Manage \(app.name)")
        }
        .deskCard(radius: 22)
    }

    @ViewBuilder
    private func appIconView(icon: UIImage?, symbol: String, runnable: Bool) -> some View {
        if let icon {
            Image(uiImage: icon)
                .resizable()
                .aspectRatio(contentMode: .fit)
                .clipShape(RoundedRectangle(cornerRadius: 14, style: .continuous))
        } else {
            Image(systemName: symbol)
                .font(.system(size: 28, weight: .medium))
                .foregroundStyle(runnable ? Desk.accentLight : Desk.faint)
                .frame(maxWidth: .infinity, maxHeight: .infinity)
                .background(Desk.raised, in: RoundedRectangle(cornerRadius: 14, style: .continuous))
        }
    }
}

private struct AppManageSheet: View {
    let app: MacApp
    let onLaunch: () -> Void
    let onOpenInDesktop: () -> Void

    @ObservedObject private var store = MacAppsStore.shared
    @Environment(\.dismiss) private var dismiss
    @State private var showLauncher = false
    @State private var confirmClearData = false
    @State private var confirmDelete = false

    var body: some View {
        let icon = AppIconExtractor.iconImage(for: app)
        let badge = app.compatibilityBadge
        let dataFolderName = app.dataFolderURL.lastPathComponent
        let relativeDataPath = "Documents/App Data/\(dataFolderName)"
        let guestDataPath = "~/Henge/App Data/\(dataFolderName)"
        let archText = [app.arm64 ? "Apple silicon" : nil, app.intel ? "Intel" : nil]
            .compactMap { $0 }
            .joined(separator: " and ")

        NavigationStack {
            ScrollView {
                VStack(spacing: 14) {
                    HStack(spacing: 14) {
                        Group {
                            if let icon {
                                Image(uiImage: icon)
                                    .resizable()
                                    .aspectRatio(contentMode: .fit)
                                    .clipShape(RoundedRectangle(cornerRadius: 14, style: .continuous))
                            } else {
                                Image(systemName: app.kindSymbol)
                                    .font(.system(size: 26))
                                    .foregroundStyle(Desk.accentLight)
                                    .frame(maxWidth: .infinity, maxHeight: .infinity)
                                    .background(Desk.raised, in: RoundedRectangle(cornerRadius: 14, style: .continuous))
                            }
                        }
                        .frame(width: 60, height: 60)

                        VStack(alignment: .leading, spacing: 4) {
                            Text(app.name)
                                .font(.system(size: 20, weight: .bold))
                                .foregroundStyle(Desk.text)
                            Text(badge.title)
                                .font(.system(size: 12, weight: .semibold))
                                .foregroundStyle(badge.color)
                                .padding(.horizontal, 9)
                                .padding(.vertical, 3)
                                .deskGlass(in: Capsule(), interactive: false, tint: badge.color)
                        }
                        Spacer(minLength: 0)
                    }
                    .padding(16)
                    .deskCard()

                    VStack(alignment: .leading, spacing: 6) {
                        Text(app.verdict.title)
                            .font(.system(size: 15, weight: .semibold))
                            .foregroundStyle(Desk.text)
                        Text(app.verdict.detail)
                            .font(.system(size: 13))
                            .foregroundStyle(Desk.dim)
                    }
                    .frame(maxWidth: .infinity, alignment: .leading)
                    .padding(16)
                    .deskCard()

                    DeskGlassContainer(spacing: 10) {
                        VStack(spacing: 10) {
                            if app.isRunnableInAppsMode {
                                Button {
                                    dismiss()
                                    DispatchQueue.main.async {
                                        onLaunch()
                                    }
                                } label: {
                                    Label("Launch in Apps Mode", systemImage: "play.fill")
                                }
                                .buttonStyle(DeskProminentGlassButtonStyle())
                            }

                            Button {
                                showLauncher = true
                            } label: {
                                Label("Add to Home Screen", systemImage: "plus.app")
                            }
                            .buttonStyle(DeskGlassButtonStyle())

                            Button {
                                dismiss()
                                DispatchQueue.main.async {
                                    onOpenInDesktop()
                                }
                            } label: {
                                Label("Open in Desktop Mode", systemImage: "macwindow")
                            }
                            .buttonStyle(DeskGlassButtonStyle())
                        }
                    }

                    VStack(alignment: .leading, spacing: 8) {
                        if !app.identifier.isEmpty {
                            LabeledContent("Identifier", value: app.identifier)
                        }
                        if !archText.isEmpty {
                            LabeledContent("Code", value: archText)
                        }
                        if !app.minMacOS.isEmpty {
                            LabeledContent("Needs macOS", value: app.minMacOS + " or later")
                        }
                        LabeledContent("Bundle path", value: "~/Henge/Mac Apps/\(app.url.lastPathComponent)")
                        LabeledContent("App Data", value: relativeDataPath)
                        Text("Mounted read-write in Desktop Mode at \(guestDataPath).")
                            .font(.system(size: 12))
                            .foregroundStyle(Desk.dim)
                    }
                    .font(.system(size: 14))
                    .padding(16)
                    .deskCard()

                    HStack(spacing: 12) {
                        Button("Clear Data", role: .destructive) {
                            confirmClearData = true
                        }
                        .buttonStyle(DeskGlassButtonStyle(foreground: Desk.warn))

                        Button("Delete App", role: .destructive) {
                            confirmDelete = true
                        }
                        .buttonStyle(DeskGlassButtonStyle(foreground: Desk.bad))
                    }
                    .padding(.top, 4)
                }
                .padding(.horizontal, 16)
                .padding(.vertical, 14)
                .deskColumn()
            }
            .background(DeskCanvasBackground())
            .navigationTitle("App Details")
            .navigationBarTitleDisplayMode(.inline)
            .toolbar {
                ToolbarItem(placement: .cancellationAction) {
                    Button("Done") { dismiss() }
                }
            }
            .sheet(isPresented: $showLauncher) {
                HomeScreenLauncherSheet(app: app)
            }
            .confirmationDialog("Clear data for \(app.name)?", isPresented: $confirmClearData, titleVisibility: .visible) {
                Button("Clear App Data", role: .destructive) {
                    store.clearData(for: app)
                }
            } message: {
                Text("This removes \(relativeDataPath) on your iPad.")
            }
            .confirmationDialog("Delete \(app.name)?", isPresented: $confirmDelete, titleVisibility: .visible) {
                Button("Delete App", role: .destructive) {
                    store.delete(app)
                    dismiss()
                }
            }
        }
    }
}

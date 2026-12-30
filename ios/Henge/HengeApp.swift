import SwiftUI
import AVFAudio

@main
struct HengeApp: App {
    /// Answers for external display scenes before iOS 27 (LegacyExternalDisplay.swift).
    @UIApplicationDelegateAdaptor(HengeAppDelegate.self) private var appDelegate
    @Environment(\.scenePhase) private var scenePhase

    init() {
        // Order matters: HengeLog takes over stderr, so the engine's and the JIT
        // allocator's first lines land in Documents/henge.log too.
        HengeLog.start()
        HengeLog.log("boot", "address space: \(henge_largest_reservation_gb()) GB can be reserved in one piece")
        Device.applySuggestedCPUsIfUnset()
        Task { @MainActor in VMResourceManager.shared.startHostMemoryMonitoring() }
        EngineTuning.apply()
        HengeLog.logFootprint("app-launch")
        JITBootstrap.noteLaunchState()
        try? JITPairingFileStore.migrateLegacyIfNeeded()
        HengeLog.log("app", "increased memory limit: \(Entitlements.increasedMemory ? "yes" : "no"); extended addressing: \(Entitlements.extendedAddressing ? "yes" : "no"); limit \(Entitlements.memoryLimitAtLaunch >> 20) MB")
        // Without the guard, a brk no debugger answers kills the app instead of failing.
        JITBootstrap.installTrapGuard()
        try? AVAudioSession.sharedInstance().setCategory(.playback, options: [.mixWithOthers])
        Machines.shared.collectImports()
        // The display question: does this iOS have Apple's paravirtualized graphics at all?
        for path in ["/System/Library/Frameworks/ParavirtualizedGraphics.framework/ParavirtualizedGraphics",
                     "/System/Library/PrivateFrameworks/ParavirtualizedGraphics.framework/ParavirtualizedGraphics"] {
            HengeLog.log("app", "\(path): \(dlopen(path, RTLD_LAZY) != nil ? "present" : "absent")")
        }
    }

    var body: some Scene {
        WindowGroup {
            RootView()
                .onOpenURL { url in
                    HengeLog.log("app", "opened with \(url.absoluteString)")
                    AppLaunchRouter.shared.handleIncomingURL(url)
                }
        }
        WindowGroup(id: GuestAppWindowRequest.sceneID, for: GuestAppWindowRequest.self) { $request in
            if let request {
                GuestAppWindowView(request: request)
            }
        }
    }
}

struct RootView: View {
    enum Tab: Hashable { case apps, macs, install, settings }

    @ObservedObject private var machines = Machines.shared
    @ObservedObject private var jit = JITCoordinator.shared
    @ObservedObject private var router = AppLaunchRouter.shared
    @ObservedObject private var vmCoordinator = VMRuntimeCoordinator.shared
    @Environment(\.scenePhase) private var scenePhase
    @Environment(\.openWindow) private var openWindow
    @State private var running: VirtualMac?
    @State private var tab: Tab = {
        let raw = UserDefaults.standard.string(forKey: MadOSMode.preferredModeKey) ?? MadOSMode.apps.rawValue
        let mode = MadOSMode(rawValue: raw) ?? .apps
        let hasApps = ((try? FileManager.default.contentsOfDirectory(atPath: MacAppsStore.folder.path)) ?? [])
            .contains { !$0.hasPrefix(".") && !$0.hasSuffix(" output.txt") }
        let choice = MacAppCatalogPolicy.initialModeTab(
            preferredMode: mode,
            hasInstalledApps: hasApps,
            machineCount: Machines.shared.all.count
        )
        switch choice {
        case .apps: return .apps
        case .macs: return .macs
        case .install: return .install
        }
    }()
    @AppStorage(DeskAppearance.key) private var appearance = DeskAppearance.system

    var body: some View {
        ZStack {
            TabView(selection: $tab) {
                AppsModeView(
                    onOpenInDesktop: { app in
                        router.requestOpenInDesktopMode(app: app)
                    },
                    onOpenInstall: {
                        tab = .install
                    }
                )
                    .tabItem { Label("Apps", systemImage: "square.grid.2x2") }
                    .tag(Tab.apps)
                HomeView(running: $running, tab: $tab)
                    .tabItem { Label("Desktop", systemImage: "macwindow") }
                    .tag(Tab.macs)
                InstallView(onLaunchMac: { mac in
                    tab = .macs
                    running = mac
                })
                    .tabItem { Label("Install", systemImage: "arrow.down.circle") }
                    .tag(Tab.install)
                SettingsView()
                    .tabItem { Label("Settings", systemImage: "gearshape") }
                    .tag(Tab.settings)
            }
            .deskAdaptiveTabs()
            .tint(Desk.accentLight)
            if let running {
                SessionView(mac: running) { self.running = nil }
                    .environment(\.colorScheme, .dark) // still dark while it fades out over a light page
                    .transition(.opacity)
            }
        }
        .background(WindowStyle(style: running != nil ? .dark : appearance.style))
        .sheet(isPresented: $jit.showSetup) { JITSetupFlow() }
        .fullScreenCover(item: $router.activeAppToLaunch) { app in
            MacAppScreen(app: app)
        }
        .onChange(of: router.pendingModeSwitch) { _, mode in
            guard let mode else { return }
            if mode == .apps { tab = .apps }
            else if mode == .desktop { tab = machines.all.isEmpty ? .install : .macs }
            router.pendingModeSwitch = nil
        }
        .onChange(of: router.pendingImportURL) { _, url in
            if url != nil { tab = .apps }
        }
        .onChange(of: router.pendingCoherenceWindow) { _, req in
            guard let req else { return }
            openWindow(id: GuestAppWindowRequest.sceneID, value: req)
            router.pendingCoherenceWindow = nil
        }
        .onChange(of: router.openDesktopTrigger) { _, _ in
            if let mac = vmCoordinator.activeMac ?? vmCoordinator.preferredMac() {
                tab = .macs
                running = mac
            } else {
                tab = .install
            }
        }
        .onChange(of: router.desktopLaunchTrigger) { _, _ in
            guard let mac = machines.all.max(by: { ($0.lastUsed ?? $0.added) < ($1.lastUsed ?? $1.added) }) else {
                router.pendingDesktopAppName = nil
                tab = .install
                return
            }
            if running == nil {
                tab = .macs
                running = mac
            }
        }
        .task(id: scenePhase) {
            guard scenePhase == .active else { return }
            machines.collectImports()
            SharedFoldersManager.shared.restoreBookmarks()
            router.consumePendingNextLaunchIfReady()
            jit.enableAtLaunchIfAsked()
            // StikDebug can launch Henge before it attaches. A task also runs
            // on the first appearance, when there may be no phase change.
            for _ in 0..<100 {
                guard !Task.isCancelled else { return }
                if JITBootstrap.prewarmed || JITBootstrap.isLive {
                    jit.objectWillChange.send()
                    return
                }
                if JITBootstrap.debuggedFlag || JITBootstrap.canGrantOwnJIT {
                    JITBootstrap.prewarm()
                    // Readiness lives outside the observable coordinator.
                    jit.objectWillChange.send()
                    return
                }
                do { try await Task.sleep(nanoseconds: 100_000_000) }
                catch { return } // going into the background cancels this wait
            }
        }
        .onChange(of: jit.attachGeneration) { _, _ in JITBootstrap.prewarm() } // the built-in helper attached
        .task { // testing only: HENGE_AUTOPILOT
            await Autopilot.run { mac in
                // A session still on screen (its Mac stopped) is closed first: the same value again would start nothing.
                guard running != nil else { running = mac; return }
                running = nil
                DispatchQueue.main.asyncAfter(deadline: .now() + 1) { running = mac }
            }
        }
    }
}

extension View {
    /// Husk's screens are written against an iOS 15 shim; Henge needs iOS 17, so this is the real thing.
    func hengeDestination<D: Hashable, C: View>(for data: D.Type, @ViewBuilder destination: @escaping (D) -> C) -> some View {
        navigationDestination(for: data, destination: destination)
    }
}

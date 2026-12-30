import SwiftUI

struct SettingsView: View {
    @ObservedObject private var jit = JITCoordinator.shared
    @ObservedObject private var folders = SharedFoldersManager.shared
    @AppStorage(JITCoordinator.autoEnableKey) private var jitAtLaunch = false
    @AppStorage(MadOSMode.preferredModeKey) private var preferredMode = MadOSMode.apps
    @AppStorage(HardwareMouse.speedKey) private var mouseSpeed = 1.0
    @AppStorage(HardwareMouse.reverseKey) private var reverseScrolling = false
    @AppStorage(HardwareMouse.scrollSpeedKey) private var scrollSpeed = 0.3
    @AppStorage(VolumeClicks.inputModeKey) private var inputMode = VolumeClicks.InputMode.touchscreen
    @AppStorage(VolumeClicks.modeKey) private var volumeMode = VolumeClicks.Mode.delayHold
    @AppStorage(VolumeClicks.swapKey) private var swapButtons = false
    @AppStorage(PhysicalMouseButtons.swapKey) private var swapMouseButtons = false
    @AppStorage(EngineTuning.refreshKey) private var refreshRate = 60
    @AppStorage(EngineTuning.fastFlushKey) private var fastFlush = true
    @AppStorage(EngineTuning.wfiSpinKey) private var wfiSpin = false
    @AppStorage(EngineTuning.superblocksKey) private var superblocks = false
    @AppStorage(EngineTuning.idleMemoryReclaimKey) private var idleMemoryReclaim = true
    @AppStorage(JITBootstrap.codeCacheKey) private var codeCacheMB = JITBootstrap.defaultCodeCacheMB
    @AppStorage(DeskAppearance.key) private var appearance = DeskAppearance.system
    @AppStorage(InstantResume.key) private var instantResume = false
    @AppStorage(MacAppsFeature.key) private var macApps = false
    @AppStorage(MacAppsFeature.consentKey) private var macAppsConsent = false
    @AppStorage(MacAppsFeature.browserTrustKey) private var macAppsBrowserTrust = false
    @AppStorage(MacAppsFeature.localWebUIKey) private var localWebUI = false
    @AppStorage(MacAppsFeature.workerProcessKey) private var workerProcess = false
    @AppStorage(EngineTuning.perfFileKey) private var perfEnvFile = false
    @AppStorage(EngineTuning.lanKey) private var allowGuestLAN = false
    @AppStorage(Sharing.syncClipboardFromMacKey) private var syncClipboardFromMac = true
    @AppStorage(AutoKeyboardPolicy.enabledKey) private var autoKeyboard = true
    @State private var guidedAccessEnabled = UIAccessibility.isGuidedAccessEnabled

    /// The second footer paragraph: how you click, given the selected input mode.
    private var inputDescription: String {
        if inputMode == .touchscreen {
            return "Tap to click once. Tap then hold to begin dragging. Quickly tap with two fingers to right-click."
        }
        switch volumeMode {
        case .delayHold:
            return "Delay hold waits to see if you're holding or just clicking the volume button, which results in all clicks being ~0.5s long."
        case .tapThenDrag:
            return "Tap then drag waits to see if you're holding or just clicking the volume button, but it unconditionally sends a single click regardless of whether you tap or hold, which results in shorter clicks at the cost of sending a click before holding."
        case .intercept:
            return "Activates the camera in order to intercept volume keys properly. This causes the volume keys to behave in the same way a mouse's buttons do, but it causes higher temperatures, as the camera is always on."
        }
    }

    var body: some View {
        NavigationStack {
            Form {
                Section {
                    Picker("Startup Mode", selection: $preferredMode) {
                        Text(MadOSMode.apps.title).tag(MadOSMode.apps)
                        Text(MadOSMode.desktop.title).tag(MadOSMode.desktop)
                    }
                    .pickerStyle(.segmented)
                    Text("Chooses whether MadOS opens to Apps Mode or Desktop Mode when launched.")
                        .font(.footnote).foregroundStyle(.secondary)
                } header: {
                    SettingsIconBadge(title: "Startup Mode", symbol: "square.grid.2x2", color: .blue)
                }
                .listRowBackground(Desk.card)
                Section {
                    LabeledContent("Status", value: JITBootstrap.ready ? "On" : "Off")
                    Picker("Method", selection: $jit.method) {
                        ForEach(JITMethod.allCases) { Text($0.title).tag($0) }
                    }
                    Text(jit.method == .automatic ? jit.automaticDescription : "Henge uses \(jit.method.title).")
                        .font(.footnote).foregroundStyle(.secondary)
                    Button("Set up JIT") { jit.showSetup = true }
                    Toggle("Turn on JIT when Henge opens", isOn: $jitAtLaunch)
                    if jitAtLaunch {
                        Text("Henge connects LocalDevVPN first when it is off, and comes back.")
                            .font(.footnote).foregroundStyle(.secondary)
                    }
                    LabeledContent("Code region", value: "\(JITBootstrap.jitBytes >> 20) MB, claimed once per launch")
                } header: {
                    SettingsIconBadge(title: "JIT", symbol: "bolt.fill", color: .orange)
                }
                .listRowBackground(Desk.card)
                Section {
                    LabeledContent("Extra memory", value: Entitlements.increasedMemory ? "On" : "Off")
                    LabeledContent("Henge's limit", value: ByteText.string(UInt64(Entitlements.memoryLimitAtLaunch)))
                    LabeledContent("Free for Henge", value: ByteText.string(UInt64(henge_available_memory())))
                    Text(Entitlements.increasedMemory
                         ? "A Mac's memory is kept out of this limit once JIT is on. If iOS refuses that, it uses free storage instead."
                         : "This install isn't signed with the increased memory limit entitlement. Reinstall Henge with a certificate that has it. Export your Mac first if the reinstall replaces the app's data.")
                        .font(.footnote).foregroundStyle(.secondary)
                } header: {
                    SettingsIconBadge(title: "Memory", symbol: "memorychip", color: .blue)
                }
                .listRowBackground(Desk.card)
                if Device.isPad {
                    Section {
                        VStack(alignment: .leading, spacing: 4) {
                            Text("Pointer speed")
                            Slider(value: $mouseSpeed, in: 0.5...3)
                        }
                        Toggle("Reverse scrolling", isOn: $reverseScrolling)
                        VStack(alignment: .leading, spacing: 4) {
                            Text("Scroll speed")
                            Slider(value: $scrollSpeed, in: 0.1...1.5)
                        }
                        Toggle("Swap physical right and middle buttons", isOn: $swapMouseButtons)
                        Text("Only enable this if your physical mouse's right and middle buttons are reversed in the Mac. Touch controls stay unchanged. Restart the Mac session to apply.")
                            .font(.footnote).foregroundStyle(.secondary)
                        Text("A Magic Keyboard or a Bluetooth mouse moves the Mac's pointer. Pointer speed changes apply the next time a Mac starts; scroll speed changes apply immediately.")
                            .font(.footnote).foregroundStyle(.secondary)
                    } header: {
                        SettingsIconBadge(title: "Mouse and Trackpad", symbol: "computermouse", color: .gray)
                    }
                    .listRowBackground(Desk.card)
                }
                if !Device.isPad {
                    Section {
                        Picker("Input mode", selection: $inputMode) {
                            Text("Touchscreen").tag(VolumeClicks.InputMode.touchscreen)
                            Text("Volume buttons").tag(VolumeClicks.InputMode.volumeButtons)
                        }
                        .pickerStyle(.menu)
                        if inputMode == .volumeButtons {
                            Picker("Button mode", selection: $volumeMode) {
                                Text("Delay hold").tag(VolumeClicks.Mode.delayHold)
                                Text("Tap then drag").tag(VolumeClicks.Mode.tapThenDrag)
                                Text("Camera intercept").tag(VolumeClicks.Mode.intercept)
                            }
                            .pickerStyle(.menu)
                            Toggle("Swap buttons", isOn: $swapButtons)
                        }
                        Text("Henge is able to emulate a Magic Trackpad, allowing you to perform native macOS gestures using your device's touchscreen.\n\n\(inputDescription)")
                            .font(.footnote).foregroundStyle(.secondary)
                    } header: {
                        SettingsIconBadge(title: "Trackpad", symbol: "hand.point.up.left", color: .indigo)
                    }
                    .listRowBackground(Desk.card)
                }
                Section {
                    Picker("Mac refresh rate", selection: $refreshRate) {
                        Text("30 Hz").tag(30)
                        Text("60 Hz").tag(60)
                        Text("120 Hz").tag(120)
                    }
                    .pickerStyle(.segmented)
                    Toggle("Faster disk writes", isOn: $fastFlush)
                    Toggle("Quicker wake from idle", isOn: $wfiSpin)
                    Toggle("Superblocks (experimental)", isOn: $superblocks)
                    Toggle("Reclaim idle Mac memory automatically", isOn: $idleMemoryReclaim)
                        .onChange(of: idleMemoryReclaim) { _, _ in EngineTuning.apply() }
                    Picker("Code cache", selection: $codeCacheMB) {
                        Text("512 MB").tag(512)
                        Text("1 GB").tag(1024)
                        Text("1.5 GB").tag(1536)
                    }
                    Text("A bigger code cache empties less often and takes more memory (about 1.75 times its size); Henge picks one by its memory limit: 1.5 GB where there is plenty, 512 MB where there is little. Applies the next time Henge opens. If JIT stops turning on, or a Mac closes Henge during setup, choose a smaller one.")
                        .font(.footnote).foregroundStyle(.secondary)
                    Text("macOS draws a frame for every refresh: 30 Hz leaves the most of the emulated CPU to apps, at the cost of choppier animation; 60 Hz is smoother. Faster disk writes order them without waiting for a full sync; a sudden power loss could lose the last ones. Quicker wake keeps an idle CPU watching for work for 50 µs, at some battery cost. Superblocks let translated code run past conditional branches. Idle memory reclaim uses virtio-balloon to return unused guest memory when idle, backgrounded, or under memory/thermal pressure (never below a 2048 MB guest floor) and immediately releases it on activity. Changes apply the next time a Mac starts.")
                        .font(.footnote).foregroundStyle(.secondary)
                } header: {
                    SettingsIconBadge(title: "Performance", symbol: "gauge.with.dots.needle.67percent", color: .green)
                }
                .listRowBackground(Desk.card)
                Section {
                    Toggle("Auto keyboard", isOn: $autoKeyboard)
                    Text("Automatically shows the on-screen keyboard when a Mac text field (including password fields) gains focus. Only the fact of focus is reported, never field contents, window titles, or app names. Needs henge-agent installed (Session Details, Sharing) and allowed in macOS System Settings, Privacy and Security, Accessibility. Respects manual hide or show and stays hidden when a hardware keyboard is attached.")
                        .font(.footnote).foregroundStyle(.secondary)
                } header: {
                    SettingsIconBadge(title: "Keyboard", symbol: "keyboard", color: .teal)
                }
                .listRowBackground(Desk.card)
                Section {
                    LabeledContent("Guided Access", value: guidedAccessEnabled ? "On" : "Off")
                    Text("Focus Mode hides system bars and defers edge gestures while running a Mac, but an ordinary app cannot lock you in. To lock the app on screen, enable Guided Access in Settings, Accessibility, Guided Access, then triple-click the top or side button.")
                        .font(.footnote).foregroundStyle(.secondary)
                } header: {
                    SettingsIconBadge(title: "Focus Mode", symbol: "arrow.up.left.and.arrow.down.right", color: .purple)
                }
                .listRowBackground(Desk.card)
                Section {
                    Toggle("Let macOS reach your local network and VPN", isOn: $allowGuestLAN)
                        .onChange(of: allowGuestLAN) { _, _ in EngineTuning.apply() }
                    Text("Off by default: the Mac can still use the internet through the emulator, but not reach devices on your Wi‑Fi, Ethernet or VPN. The shared-folder address and DNS still work.")
                        .font(.footnote).foregroundStyle(.secondary)
                } header: {
                    SettingsIconBadge(title: "Network", symbol: "network", color: .cyan)
                }
                .listRowBackground(Desk.card)
                Section {
                    Toggle("Copy macOS clipboard to iPad automatically", isOn: $syncClipboardFromMac)
                    Text("When off, text still goes to the Mac when you paste from iPad, but macOS cannot change the iPad clipboard on its own.")
                        .font(.footnote).foregroundStyle(.secondary)
                    NavigationLink {
                        SharedFoldersView()
                    } label: {
                        LabeledContent("Attached iPad Folders", value: "\(folders.folders.count)")
                    }
                    Text("Only folders you explicitly attach appear at ~/Henge/Folders/<name> and in Apps Mode file pickers.")
                        .font(.footnote).foregroundStyle(.secondary)
                } header: {
                    SettingsIconBadge(title: "Sharing", symbol: "doc.on.clipboard", color: .blue)
                }
                .listRowBackground(Desk.card)
                Section {
                    Toggle("Resume where you left off", isOn: $instantResume)
                    Text("In full screen, leaving Henge pauses and saves the running Mac while the GPU is active. In Split View or a floating window, the Mac stays running while inactive and saves on entering the background only if iOS allows GPU readback; otherwise the save is discarded instead of storing bad graphics. The save is about the size of the Mac's memory in use, compressed, and sound pauses in the background. Experimental.")
                        .font(.footnote).foregroundStyle(.secondary)
                } header: {
                    SettingsIconBadge(title: "Instant Resume", symbol: "clock.arrow.circlepath", color: .mint)
                }
                .listRowBackground(Desk.card)
                Section {
                    Toggle("Mac apps without macOS", isOn: $macApps)
                        .onChange(of: macApps) { _, on in
                            if !on {
                                macAppsConsent = false
                                macAppsBrowserTrust = false
                                localWebUI = false
                                workerProcess = false
                            }
                            MacAppsFeature.applyGate()
                        }
                    if macApps && !macAppsConsent {
                        Text("These apps run inside Henge itself, not inside macOS. They can read Henge's files, including your Mac disks and pairing data, if you import something malicious.")
                            .font(.footnote).foregroundStyle(Desk.warn)
                        Button("I understand the risk") {
                            macAppsConsent = true
                            MacAppsFeature.applyGate()
                        }
                    }
                    if macApps && macAppsConsent {
                        Toggle("Allow Chromium/Electron browser compatibility", isOn: $macAppsBrowserTrust)
                            .onChange(of: macAppsBrowserTrust) { _, _ in MacAppsFeature.applyGate() }
                        Text("Relaxes code-signature checks and disables Chromium's sandbox for translation-layer apps. Leave off unless you trust the app completely.")
                            .font(.footnote).foregroundStyle(Desk.warn)
                        Toggle("Experimental Localhost Web UI (127.0.0.1)", isOn: $localWebUI)
                            .onChange(of: localWebUI) { _, _ in MacAppsFeature.applyGate() }
                        Text("Optional local-only interface bound to 127.0.0.1 with per-session token authentication. Off by default. iPadOS suspends background servers outside Split View or Stage Manager.")
                            .font(.footnote).foregroundStyle(.secondary)
                        Toggle("Experimental App Worker Process (NSExtension)", isOn: $workerProcess)
                        NavigationLink {
                            AppWorkerDiagnosticsView()
                        } label: {
                            Label("App Worker R&D Diagnostics", systemImage: "cpu.fill")
                        }
                        Text("Optional isolation prototype (+1 App ID when built with include_app_worker=true). Off by default.")
                            .font(.footnote).foregroundStyle(.secondary)
                    }
                    Text("Bring in a .dmg, .zip, or .app from the Apps tab and run it inside Henge through its own translation layer, without starting a Mac. Experimental and high risk.")
                        .font(.footnote).foregroundStyle(.secondary)
                } header: {
                    SettingsIconBadge(title: "Mac Apps", symbol: "exclamationmark.shield", color: .red)
                }
                .listRowBackground(Desk.card)
                Section {
                    Toggle("Read Documents/henge-env.txt (performance keys only)", isOn: $perfEnvFile)
                        .onChange(of: perfEnvFile) { _, _ in EngineTuning.apply() }
                    Text("Lets you tune the engine from iPad using henge-env.txt without a Mac. Only listed performance variables are applied; network and debug keys are ignored in release builds.")
                        .font(.footnote).foregroundStyle(.secondary)
                } header: {
                    SettingsIconBadge(title: "Advanced performance", symbol: "slider.horizontal.3", color: .gray)
                }
                .listRowBackground(Desk.card)
                Section {
                    Picker("Appearance", selection: $appearance) {
                        ForEach(DeskAppearance.allCases) { Text($0.title).tag($0) }
                    }
                    .pickerStyle(.segmented)
                    Text("System follows the \(Device.name)'s Light or Dark setting. Henge stays dark while a Mac is running.")
                        .font(.footnote).foregroundStyle(.secondary)
                } header: {
                    SettingsIconBadge(title: "Appearance", symbol: "circle.lefthalf.filled", color: .indigo)
                }
                .listRowBackground(Desk.card)
                Section {
                    ShareLink(item: HengeLog.logFileURL) { Label("Share henge.log", systemImage: "square.and.arrow.up") }
                } header: {
                    SettingsIconBadge(title: "Log", symbol: "doc.text", color: .secondary)
                }
                .listRowBackground(Desk.card)
            }
            .scrollContentBackground(.hidden)
            .background(DeskCanvasBackground())
            .navigationTitle("Settings")
            .onAppear { guidedAccessEnabled = UIAccessibility.isGuidedAccessEnabled }
            .onReceive(NotificationCenter.default.publisher(for: UIAccessibility.guidedAccessStatusDidChangeNotification)) { _ in
                guidedAccessEnabled = UIAccessibility.isGuidedAccessEnabled
            }
        }
    }
}

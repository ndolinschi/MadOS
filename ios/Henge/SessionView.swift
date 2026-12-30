import SwiftUI
import GameController

/// A running Mac. Upright, its screen sits above a trackpad; on its side the screen fills the device
/// and is its own trackpad. Zoomed in, the screen fills the device either way and follows the pointer.
/// A keyboard, trackpad or mouse attached to an iPad works throughout.
struct SessionView: View {
    let mac: VirtualMac
    let close: () -> Void

    @StateObject private var display = DisplayRouter()
    @State private var error: String?
    @State private var state: Int32 = 0
    @State private var bootAttempt = 0
    @State private var cpusOn: Int32 = 0
    @State private var userCode = false
    @State private var blocksPerSecond: Double = 0
    @State private var framesOut: UInt64 = 0
    @State private var framesIn: UInt64 = 0
    @State private var log: [String] = []
    @State private var started = Date()
    @State private var thermalState = ProcessInfo.processInfo.thermalState
    @State private var bootRAM: UInt64 = 0 /* what the Mac was started with, which a save is for */
    @AppStorage("henge.cpus") private var cpus = 4
    @AppStorage("henge.matchScreenColors") private var matchScreenColors = true
    @AppStorage("henge.display.brightness") private var screenBrightness = 1.0
    @AppStorage("henge.cursor.scale") private var cursorScale = Device.isPad ? 1 : 3
    @AppStorage("henge.cursor.sharp") private var sharpCursor = true
    @AppStorage(HardwareMouse.scrollSpeedKey) private var scrollSpeed = 0.3

    @State private var typing = false
    @State private var zoomed = false
    @State private var showDetails = false
    @State private var showAppWindows = false
    @ObservedObject private var guestWindows = GuestWindowManager.shared
    @ObservedObject private var vmResources = VMResourceManager.shared
    @Environment(\.openWindow) private var openWindow
    @State private var controlsHidden = false
    @State private var showRevealHint = false
    @State private var windowedPointerNoticeShown = false
    @State private var showWindowedPointerNotice = false
    @State private var focusMode = false
    @State private var confirmExitFocus = false
    @State private var exitFocusDimmed = false
    @State private var pointerHandedOff = false
    @State private var isSceneActive = true
    @State private var isWindowed = false
    @State private var guidedAccessEnabled = UIAccessibility.isGuidedAccessEnabled
    @State private var voiceOverRunning = UIAccessibility.isVoiceOverRunning
    @AppStorage(AutoKeyboardPolicy.enabledKey) private var autoKeyboard = true
    @State private var autoKeyboardPolicy = AutoKeyboardPolicy()
    @State private var guestFocus: GuestTextFocus = .unknown
    @State private var hardwareKeyboardAttached = HardwareKeys.isHardwareKeyboardAttached
    @AppStorage("henge.controls.hintsShown") private var revealHintsShown = 0
    @AppStorage(VolumeClicks.inputModeKey) private var inputMode = VolumeClicks.InputMode.touchscreen
    @AppStorage(VolumeClicks.modeKey) private var volumeMode = VolumeClicks.Mode.delayHold
    /// Once per install: macOS's moving wallpapers and aerial screen saver are video, decoded by the emulated
    /// CPUs (a phone ran about 30% faster with a still one).
    @AppStorage("henge.tips.stillWallpaperShown") private var stillWallpaperTipShown = false
    @State private var showWallpaperTip = false
    @State private var confirmStop = false
    @State private var zoomCentre = CGPoint(x: 0.5, y: 0.5) // where the zoomed view is, 0...1 of the Mac's screen
    @State private var map: UIImage?
    @State private var zoomFollowing: Task<Void, Never>?
    @State private var helperRunning = false
    @State private var shown = CGSize(width: 0.5, height: 0.5) // how much of the Mac's screen the zoomed view shows
    @Environment(\.scenePhase) private var scenePhase


    var body: some View {
        withSessionLifecycle(
            withNotificationReceivers(
                withFocusChrome(
                    GeometryReader { geo in sessionCanvas(geo: geo) }
                )
            )
        )
    }

    @ViewBuilder private func sessionCanvas(geo: GeometryProxy) -> some View {
        let insets = geo.safeAreaInsets
        let full = CGSize(width: geo.size.width + insets.leading + insets.trailing,
                          height: geo.size.height + insets.top + insets.bottom)
        let windowed = SessionLayout.isWindowed(window: full, screen: Self.activeScreenSize(), isPad: Device.isPad)
        let layout = SessionLayout(
            full: full,
            insets: SessionLayout.Insets(top: insets.top, leading: insets.leading, bottom: insets.bottom, trailing: insets.trailing),
            isPad: Device.isPad,
            windowed: windowed,
            zoomed: zoomed,
            typing: typing,
            centre: zoomCentre,
            aspect: mac.aspect,
            controlsVisible: !controlsHidden && !focusMode
        )
        let screenInTouch = CGRect(
            x: layout.screen.minX - layout.touch.minX,
            y: layout.screen.minY - layout.touch.minY,
            width: layout.screen.width,
            height: layout.screen.height
        )
        let guestSize = CGSize(width: CGFloat(mac.screen.width), height: CGFloat(mac.screen.height))
        withSessionAnimations(
            ZStack(alignment: .topLeading) {
                layout.fillsPhone ? Color.black : Desk.page
                macDisplay(layout)
                if state != 2 {
                    Trackpad(screenRect: screenInTouch, guestSize: guestSize)
                        .frame(width: layout.touch.width, height: layout.touch.height)
                        .position(x: layout.touch.midX, y: layout.touch.midY)
                    if inputMode == .volumeButtons && volumeMode == .intercept {
                        // The capture interaction must live in the SwiftUI hierarchy to receive
                        // the volume-button events; it passes touches through to the trackpad.
                        CaptureInteractionView()
                            .frame(maxWidth: .infinity, maxHeight: .infinity)
                            .allowsHitTesting(false)
                    }
                    if !layout.fillsPhone {
                        uprightControls(layout)
                    } else {
                        floatingControls(layout)
                    }
                    sessionOverlays(full: full, insets: insets)
                }
                if state == 2 {
                    StoppedMacView(outcome: henge_vm_exit_outcome(), reason: String(cString: henge_vm_exit_reason()),
                                   start: { bootAttempt += 1 }, close: close)
                        .frame(width: min(layout.touch.width - 32, 360))
                        .position(x: layout.touch.midX, y: layout.fillsPhone ? layout.touch.midY : layout.pad.midY)
                }
                if let error { errorCard(error, layout) }
                focusExitOverlay(full: full, insets: insets, windowed: windowed)
                KeyboardCatcher(
                    active: $typing,
                    focusMode: focusMode,
                    modalSuspended: !isSceneActive || showDetails || showAppWindows || confirmStop || confirmExitFocus || state == 2 || error != nil,
                    handoffOnly: pointerHandedOff && !focusMode,
                    onUserHide: { setTypingManual(false) }
                )
                .frame(width: 0, height: 0)
            }
            .frame(width: full.width, height: full.height)
            .ignoresSafeArea()
        )
        .onAppear {
            shown = layout.shown
            isWindowed = windowed
        }
        .onChange(of: layout.shown) { shown = $0 }
        .onChange(of: windowed) { isWindowed = $0 }
    }

    @ViewBuilder private func macDisplay(_ layout: SessionLayout) -> some View {
        // One view in every layout: it holds the layer the engine draws into.
        BootDisplay(display: display, role: .device)
            .opacity(display.isExternal ? 0 : 1)
            .overlay {
                if display.isExternal && state != 2 {
                    VStack(spacing: 8) {
                        Image(systemName: "display").font(.largeTitle)
                        Text("Mac on external display").font(.headline)
                        Text("Use the trackpad, keyboard or a connected mouse.")
                            .font(.subheadline)
                    }
                    .foregroundStyle(.white)
                    .multilineTextAlignment(.center)
                    .padding()
                    .accessibilityElement(children: .combine)
                }
            }
            .frame(width: layout.screen.width, height: layout.screen.height)
            .clipShape(RoundedRectangle(cornerRadius: layout.fillsPhone ? 0 : 15, style: .continuous))
            .overlay {
                if !layout.fillsPhone {
                    RoundedRectangle(cornerRadius: 15, style: .continuous).stroke(Color.white.opacity(0.16), lineWidth: 0.5)
                }
            }
            .position(x: layout.screen.midX, y: layout.screen.midY)
    }

    @ViewBuilder private func sessionOverlays(full: CGSize, insets: EdgeInsets) -> some View {
        if pointerHandedOff && !focusMode {
            Color.clear
                .contentShape(Rectangle())
                .frame(width: full.width, height: full.height)
                .onTapGesture { pointerHandedOff = false }
            Button {
                pointerHandedOff = false
            } label: {
                Label("iPadOS pointer active. Return to Mac", systemImage: "cursorarrow.click")
                    .font(.system(size: 14, weight: .medium))
                    .foregroundStyle(.white)
                    .padding(.horizontal, 16).padding(.vertical, 10)
                    .deskGlass(in: Capsule(), interactive: true)
            }
            .buttonStyle(.plain)
            .accessibilityLabel("Return pointer and keyboard to Mac")
            .position(x: full.width / 2, y: min(insets.top + 96, max(full.height - insets.bottom - 60, insets.top + 48)))
            .transition(.opacity)
        }
        if showWindowedPointerNotice && !showRevealHint && !focusMode && !pointerHandedOff {
            Label("Windowed pointer active. Use full screen for locked pointer.", systemImage: "cursorarrow.rays")
                .font(.system(size: 14, weight: .medium))
                .foregroundStyle(.white)
                .padding(.horizontal, 16).padding(.vertical, 10)
                .deskGlass(in: Capsule())
                .position(x: full.width / 2, y: insets.top + 44)
                .transition(.opacity)
                .allowsHitTesting(false)
        }
        if showRevealHint && !focusMode {
            Label("Tap with four fingers to show the controls", systemImage: "hand.tap")
                .font(.system(size: 15, weight: .medium))
                .foregroundStyle(.white)
                .padding(.horizontal, 18).padding(.vertical, 12)
                .deskGlass(in: Capsule())
                .position(x: full.width / 2, y: insets.top + 40)
                .transition(.opacity)
                .allowsHitTesting(false)
        }
        if showWallpaperTip && !showRevealHint && !showWindowedPointerNotice && !focusMode && !pointerHandedOff {
            Label("For more speed, give this Mac a still wallpaper and set its screen saver to Never in System Settings.", systemImage: "speedometer")
                .font(.system(size: 15, weight: .medium))
                .foregroundStyle(.white)
                .multilineTextAlignment(.leading)
                .frame(maxWidth: min(full.width - 40, 520))
                .padding(.horizontal, 18).padding(.vertical, 12)
                .deskGlass(in: RoundedRectangle(cornerRadius: 22, style: .continuous))
                .position(x: full.width / 2, y: insets.top + 56)
                .transition(.opacity)
                .allowsHitTesting(false)
        }
    }

    @ViewBuilder private func focusExitOverlay(full: CGSize, insets: EdgeInsets, windowed: Bool) -> some View {
        if focusMode && state != 2 {
            // Always visible in Focus Mode (zoomed, typing, external display). Placed bottom-trailing
            // away from the Mac's clock and Control Center, and dimmed unobtrusively in full screen.
            Button {
                confirmExitFocus = true
            } label: {
                Label("Exit Focus", systemImage: "arrow.down.right.and.arrow.up.left")
                    .font(.system(size: 13, weight: .semibold))
                    .foregroundStyle(.white)
                    .padding(.horizontal, 12).padding(.vertical, 8)
                    .deskGlass(in: Capsule(), interactive: true)
            }
            .buttonStyle(.plain)
            .opacity(!windowed && exitFocusDimmed && !voiceOverRunning ? 0.45 : 1.0)
            .accessibilityLabel("Exit Focus Mode")
            .accessibilityHint("Opens confirmation to exit Focus Mode. You can also press Control Option Escape on a hardware keyboard.")
            .position(x: max(full.width - insets.trailing - 74, 74),
                      y: max(full.height - max(insets.bottom, 12) - 28, insets.top + 28))
            .transition(.opacity)
        }
    }

    private func withSessionAnimations<V: View>(_ content: V) -> some View {
        content
            .animation(.easeInOut(duration: 0.25), value: zoomed)
            .animation(.easeInOut(duration: 0.25), value: typing)
            .animation(.easeInOut(duration: 0.25), value: controlsHidden)
            .animation(.easeInOut(duration: 0.25), value: showRevealHint)
            .animation(.easeInOut(duration: 0.25), value: showWallpaperTip)
            .animation(.easeInOut(duration: 0.2), value: focusMode)
            .animation(.easeInOut(duration: 0.25), value: exitFocusDimmed)
            .animation(.easeInOut(duration: 0.2), value: pointerHandedOff)
            .animation(.easeInOut(duration: 0.2), value: showWindowedPointerNotice)
    }

    private func withFocusChrome<V: View>(_ content: V) -> some View {
        content
            .statusBarHidden(zoomed || Device.isPad || focusMode)
            .persistentSystemOverlays(.hidden)
            .defersSystemGestures(on: focusMode ? Edge.Set.all : Edge.Set())
            .sheet(isPresented: $showDetails) { details }
            .sheet(isPresented: $showAppWindows) { appWindowsSheet }
            .confirmationDialog("Shut down \(mac.name)?", isPresented: $confirmStop, titleVisibility: .visible) {
                Button("Shut Down", role: .destructive) { finish() }
            } message: {
                Text("This turns the Mac off at once. Anything not saved on it is lost.")
            }
            .confirmationDialog("Exit Focus Mode?", isPresented: $confirmExitFocus, titleVisibility: .visible) {
                Button("Exit Focus Mode") { focusMode = false }
            } message: {
                Text("You can also press Control-Option-Esc on a hardware keyboard to leave Focus Mode.")
            }
    }

    private func withNotificationReceivers<V: View>(_ content: V) -> some View {
        content
            .onReceive(NotificationCenter.default.publisher(for: UIPointerLockState.didChangeNotification)) { _ in
                handlePointerLockChange()
            }
            .onReceive(NotificationCenter.default.publisher(for: .GCMouseDidConnect)) { _ in
                DispatchQueue.main.asyncAfter(deadline: .now() + 1) { handlePointerLockChange() }
            }
            .onReceive(NotificationCenter.default.publisher(for: .GCKeyboardDidConnect)) { _ in
                hardwareKeyboardAttached = true
                if let next = autoKeyboardPolicy.hardwareKeyboardChanged(attached: true) { typing = next }
            }
            .onReceive(NotificationCenter.default.publisher(for: .GCKeyboardDidDisconnect)) { _ in
                hardwareKeyboardAttached = HardwareKeys.isHardwareKeyboardAttached
            }
            .onReceive(NotificationCenter.default.publisher(for: UIAccessibility.guidedAccessStatusDidChangeNotification)) { _ in
                guidedAccessEnabled = UIAccessibility.isGuidedAccessEnabled
            }
            .onReceive(NotificationCenter.default.publisher(for: UIAccessibility.voiceOverStatusDidChangeNotification)) { _ in
                voiceOverRunning = UIAccessibility.isVoiceOverRunning
            }
            .onReceive(NotificationCenter.default.publisher(for: Trackpad.revealTap)) { _ in
                controlsHidden = false
                showRevealHint = false
            }
    }

    private func withSessionLifecycle<V: View>(_ content: V) -> some View {
        content
            .onChange(of: zoomed) { on in
                zoomFollowing?.cancel()
                zoomFollowing = on ? Task { await followPointer() } : nil
            }
            .onChange(of: pointerNeeded) { PointerLock.set(!$0) }
            .onChange(of: focusMode) { on in
                if on {
                    pointerHandedOff = false
                    controlsHidden = false
                    showRevealHint = false
                    showWindowedPointerNotice = false
                }
                syncHardwareKeyState()
            }
            .onChange(of: state) { _ in syncHardwareKeyState() }
            .onChange(of: scenePhase) { handleScenePhaseChange($0) }
            .onChange(of: showDetails) { showing in
                if showing { releaseAllInputs() }
                syncHardwareKeyState()
            }
            .onChange(of: showAppWindows) { showing in
                if showing { releaseAllInputs() }
                syncHardwareKeyState()
            }
            .onChange(of: confirmStop) { showing in
                if showing { releaseAllInputs() }
                syncHardwareKeyState()
            }
            .onChange(of: confirmExitFocus) { showing in
                if showing { releaseAllInputs() }
                syncHardwareKeyState()
            }
            .onChange(of: pointerHandedOff) { handedOff in
                if handedOff { releaseAllInputs() }
                syncHardwareKeyState()
            }
            .onChange(of: error) { _ in syncHardwareKeyState() }
            .onAppear { handleSessionAppear() }
            .onDisappear { handleSessionDisappear() }
            .modifier(ExternalMacDisplayModifier(presentation: MacPresentation(display: display, aspect: mac.aspect)))
            .task(id: bootAttempt) { await run() }
            .task { await Sharing.followMacClipboard() }
            .task(id: focusMode) {
                exitFocusDimmed = false
                guard focusMode else { return }
                try? await Task.sleep(nanoseconds: 3_000_000_000)
                if !Task.isCancelled && focusMode { exitFocusDimmed = true }
            }
            .task(id: state == 1) { await pollGuestFocus() }
    }

    private func handleScenePhaseChange(_ phase: ScenePhase) {
        isSceneActive = (phase == .active)
        VMResourceManager.shared.setMainScenePhase(phase)
        guard phase != .active else {
            display.refresh()
            InstantResume.cameBack(mac)
            guidedAccessEnabled = UIAccessibility.isGuidedAccessEnabled
            voiceOverRunning = UIAccessibility.isVoiceOverRunning
            hardwareKeyboardAttached = HardwareKeys.isHardwareKeyboardAttached
            syncHardwareKeyState()
            return
        }
        releaseAllInputs()
        syncHardwareKeyState()
        // Keep the shared VM running when a detached Mac app window scene stays visible.
        // Full-screen keeps upstream .inactive pause while Metal is usable if no detached windows are open.
        if phase == .inactive && !isWindowed && VMResourceManager.shared.detachedSceneCount == 0 { InstantResume.pause() }
    }

    private func handleSessionAppear() {
        UIApplication.shared.isIdleTimerDisabled = true
        HardwareMouse.shared.start()
        VolumeClicks.shared.start()
        isSceneActive = (scenePhase == .active)
        guidedAccessEnabled = UIAccessibility.isGuidedAccessEnabled
        voiceOverRunning = UIAccessibility.isVoiceOverRunning
        hardwareKeyboardAttached = HardwareKeys.isHardwareKeyboardAttached
        syncHardwareKeyState()
    }

    private func handleSessionDisappear() {
        UIApplication.shared.isIdleTimerDisabled = false
        zoomFollowing?.cancel()
        focusMode = false
        confirmExitFocus = false
        exitFocusDimmed = false
        pointerHandedOff = false
        HardwareKeys.guestInputBlocked = true
        HardwareKeys.handoffMode = false
        HardwareKeys.focusModeActive = false
        HardwareKeys.allowPointerToggle = false
        HardwareKeys.onExitFocusMode = nil
        HardwareKeys.onTogglePointerHandoff = nil
        releaseAllInputs()
        HardwareMouse.shared.stop()
        VolumeClicks.shared.stop()
        VMResourceManager.shared.setVMStopped()
    }

    private func pollGuestFocus() async {
        guard state == 1 else { return }
        while !Task.isCancelled {
            var gen: UInt64 = 0
            let focus = GuestTextFocus(rawValue: henge_share_text_focus(&gen)) ?? .unknown
            if guestFocus != focus { guestFocus = focus }
            let interactive = isSceneActive && Self.hasActiveWindowWithoutModal() && !pointerHandedOff && !showDetails && !showAppWindows && !confirmStop && !confirmExitFocus && error == nil
            if let nextVisible = autoKeyboardPolicy.applyGuestFocus(
                focus,
                generation: gen,
                autoEnabled: autoKeyboard,
                hardwareKeyboardAttached: hardwareKeyboardAttached,
                sessionInteractive: interactive,
                now: ProcessInfo.processInfo.systemUptime
            ) {
                typing = nextVisible
            }
            try? await Task.sleep(nanoseconds: 150_000_000)
        }
    }

    @MainActor
    private static func activeScreenSize() -> CGSize {
        let scenes = UIApplication.shared.connectedScenes
            .compactMap { $0 as? UIWindowScene }
            .filter { $0.session.role == .windowApplication }
        if let scene = scenes.first(where: { $0.activationState == .foregroundActive }) ?? scenes.first {
            return scene.screen.bounds.size
        }
        return UIScreen.main.bounds.size
    }

    @MainActor
    private static func hasActiveWindowWithoutModal() -> Bool {
        UIApplication.shared.connectedScenes
            .compactMap { $0 as? UIWindowScene }
            .contains { scene in
                scene.session.role == .windowApplication &&
                scene.activationState == .foregroundActive &&
                scene.windows.contains { $0.isKeyWindow && $0.rootViewController?.presentedViewController == nil }
            }
    }

    /// When there is something of the app's to point at, iPadOS gets its own pointer back.
    private var pointerNeeded: Bool { state == 2 || showDetails || showAppWindows || confirmStop || confirmExitFocus || pointerHandedOff || error != nil }

    private var needsHelperUpdate: Bool { helperRunning && guestFocus == .unknown }

    private func releaseAllInputs() {
        StickyKeys.shared.releaseAll()
        HardwareKeys.releaseAll()
        HardwareMouse.shared.releaseButtons()
        VolumeClicks.shared.releaseButtons()
        NotificationCenter.default.post(name: Trackpad.releaseAll, object: nil)
    }

    private func setTypingManual(_ visible: Bool) {
        typing = visible
        autoKeyboardPolicy.setManualVisible(visible)
    }

    private func togglePointerHandoff() {
        guard Device.isPad, !focusMode, state == 1, isSceneActive, !showDetails, !showAppWindows, !confirmStop, !confirmExitFocus, error == nil else { return }
        pointerHandedOff.toggle()
    }

    private func syncHardwareKeyState() {
        let blocked = state != 1 || !isSceneActive || showDetails || showAppWindows || confirmStop || confirmExitFocus || error != nil
        HardwareKeys.guestInputBlocked = blocked
        HardwareKeys.handoffMode = pointerHandedOff && !focusMode && !blocked
        HardwareKeys.focusModeActive = focusMode && !blocked
        HardwareKeys.allowPointerToggle = Device.isPad && !focusMode && !blocked
        HardwareKeys.onExitFocusMode = {
            guard focusMode else { return }
            focusMode = false
            confirmExitFocus = false
        }
        HardwareKeys.onTogglePointerHandoff = {
            guard Device.isPad, !focusMode, state == 1 else { return }
            togglePointerHandoff()
        }
    }

    private func handlePointerLockChange() {
        guard PointerLock.refused, !pointerHandedOff, !focusMode, !windowedPointerNoticeShown else { return }
        windowedPointerNoticeShown = true
        showWindowedPointerNotice = true
        DispatchQueue.main.asyncAfter(deadline: .now() + 4) { showWindowedPointerNotice = false }
    }

    // MARK: Upright

    @ViewBuilder private func uprightControls(_ layout: SessionLayout) -> some View {
        if !typing && !controlsHidden && !focusMode {
            let buttonSize: CGFloat = layout.compactControls ? 36 : 44
            HStack {
                tool("eye.slash", "Hide controls", size: buttonSize) { hideControls() }
                Spacer()
                tool("arrow.up.left.and.arrow.down.right", "Focus Mode", size: buttonSize) { focusMode = true }
                Spacer()
                tool("keyboard", "Keyboard", size: buttonSize) { setTypingManual(true) }
                Spacer()
                pasteTool
                Spacer()
                tool("plus.magnifyingglass", "Zoom in", size: buttonSize) { zoomed = true }
                Spacer()
                if Device.isPad {
                    Spacer()
                    tool("macwindow.on.rectangle", "App Windows", size: buttonSize) { showAppWindows = true }
                }
                tool("info.circle", "Details", size: buttonSize) { showDetails = true }
                Spacer()
                tool("power", "Shut down", tint: Desk.bad, size: buttonSize) { stopTapped() }
            }
            .padding(.horizontal, layout.compactControls ? 10 : 18)
            .frame(width: layout.pad.width, height: 54)
            .background(Desk.card, in: Capsule())
            .overlay(Capsule().stroke(Desk.hairline, lineWidth: 0.5))
            .position(x: layout.pad.midX, y: layout.toolsY + 27)
            .transition(.opacity)
        }
        trackpadPanel(layout)
    }

    private func trackpadPanel(_ layout: SessionLayout) -> some View {
        let compact = layout.pad.height < 260
        return VStack(spacing: 0) {
            ZStack {
                Trackpad()
                if compact {
                    Text("Trackpad").font(.system(size: 14)).foregroundStyle(Desk.faint).allowsHitTesting(false)
                } else {
                    VStack(spacing: 6) {
                        hint("Drag", "to move")
                        hint("Tap", "to click")
                        hint("Hold, then drag", "to grab")
                        hint("Two fingers", "to scroll")
                    }
                    .allowsHitTesting(false)
                }
            }
            Rectangle().fill(Desk.hairline).frame(height: 0.5)
            HStack(spacing: 0) {
                MouseButton(title: "Click", button: 0)
                Rectangle().fill(Desk.hairline).frame(width: 0.5)
                MouseButton(title: "Right-click", button: 1)
            }
            .frame(height: compact ? 50 : 70)
        }
        .background(Desk.card)
        .clipShape(RoundedRectangle(cornerRadius: 30, style: .continuous))
        .overlay(RoundedRectangle(cornerRadius: 30, style: .continuous).stroke(Desk.hairline, lineWidth: 0.5))
        .frame(width: layout.pad.width, height: layout.pad.height)
        .position(x: layout.pad.midX, y: layout.pad.midY)
    }

    private func hint(_ strong: String, _ rest: String) -> some View {
        (Text(strong).foregroundColor(Desk.dim).fontWeight(.semibold) + Text(" \(rest)").foregroundColor(Desk.faint))
            .font(.system(size: 15))
    }

    /// The system's paste button: iOS asks no permission for it, as it would if the app read the clipboard itself.
    private var pasteTool: some View {
        PasteButton(payloadType: String.self) { texts in
            if let text = texts.first { Sharing.paste(text) }
        }
        .labelStyle(.iconOnly)
        .buttonBorderShape(.circle)
        .tint(Desk.raised)
    }

    /// Hides the session's controls; four fingers on the screen bring them back. The first few times say so.
    private func hideControls() {
        controlsHidden = true
        setTypingManual(false)
        guard revealHintsShown < 3 else { return }
        revealHintsShown += 1
        showRevealHint = true
        DispatchQueue.main.asyncAfter(deadline: .now() + 3) { showRevealHint = false }
    }

    private func tool(_ symbol: String, _ label: String, tint: Color = Desk.text, size: CGFloat = 44, action: @escaping () -> Void) -> some View {
        Button(action: action) {
            Image(systemName: symbol)
                .font(.system(size: size < 40 ? 17 : 19, weight: .medium))
                .foregroundStyle(tint)
                .frame(width: size, height: 44)
                .contentShape(Rectangle())
        }
        .accessibilityLabel(label)
    }

    // MARK: Filling the phone

    @ViewBuilder private func floatingControls(_ layout: SessionLayout) -> some View {
        let landscape = layout.touch.width > layout.touch.height
        let top = layout.insets.top + (landscape ? 8 : 6)
        if !controlsHidden && !focusMode {
            let pill = floatingPill(layout)
            if let barY = layout.barY {
                pill.position(x: layout.touch.midX, y: barY)
            } else if landscape || typing || Device.isPad {
                pill.position(x: layout.touch.midX, y: top + 25)
            } else {
                pill.position(x: layout.touch.midX, y: layout.touch.height - layout.insets.bottom - 34)
            }
        }
        if zoomed { zoomMap(layout) }
    }

    @ViewBuilder private func floatingPill(_ layout: SessionLayout) -> some View {
        if layout.compactControls {
            HStack(spacing: 2) {
                tool("keyboard", "Keyboard", tint: typing ? Desk.accentLight : .white, size: 40) { setTypingManual(!typing) }
                tool("arrow.up.left.and.arrow.down.right", "Focus Mode", tint: .white, size: 40) { focusMode = true }
                if layout.touch.width >= 300 { pasteTool }
                tool(zoomed ? "minus.magnifyingglass" : "plus.magnifyingglass", zoomed ? "Zoom out" : "Zoom in",
                     tint: zoomed ? Desk.accentLight : .white, size: 40) { zoomed.toggle() }
                Menu {
                    Button { hideControls() } label: { Label("Hide controls", systemImage: "eye.slash") }
                    if Device.isPad {
                        Button { togglePointerHandoff() } label: {
                            Label(pointerHandedOff ? "Return pointer to Mac" : "Release pointer to iPadOS", systemImage: "cursorarrow.rays")
                        }
                    }
                    if Device.isPad {
                        Button { showAppWindows = true } label: { Label("App Windows", systemImage: "macwindow.on.rectangle") }
                    }
                    Button { showDetails = true } label: { Label("Details", systemImage: "info.circle") }
                    Button(role: .destructive) { stopTapped() } label: { Label("Shut down", systemImage: "power") }
                } label: {
                    Image(systemName: "ellipsis.circle")
                        .font(.system(size: 19, weight: .medium))
                        .foregroundStyle(.white)
                        .frame(width: 40, height: 44)
                        .contentShape(Rectangle())
                }
                .accessibilityLabel("More controls")
            }
            .padding(.horizontal, 6)
            .frame(height: 50)
            .deskGlass(in: Capsule(), interactive: true)
        } else {
            HStack(spacing: 4) {
                tool("eye.slash", "Hide controls", tint: .white) { hideControls() }
                tool("arrow.up.left.and.arrow.down.right", "Focus Mode", tint: .white) { focusMode = true }
                if Device.isPad {
                    tool("cursorarrow.rays", pointerHandedOff ? "Return pointer to Mac" : "Release pointer to iPadOS",
                         tint: pointerHandedOff ? Desk.accentLight : .white) { togglePointerHandoff() }
                }
                tool("keyboard", "Keyboard", tint: typing ? Desk.accentLight : .white) { setTypingManual(!typing) }
                pasteTool
                tool(zoomed ? "minus.magnifyingglass" : "plus.magnifyingglass", zoomed ? "Zoom out" : "Zoom in",
                     tint: zoomed ? Desk.accentLight : .white) { zoomed.toggle() }
                if Device.isPad {
                    tool("macwindow.on.rectangle", "App Windows", tint: .white) { showAppWindows = true }
                }
                tool("info.circle", "Details", tint: .white) { showDetails = true }
                Rectangle().fill(Color.white.opacity(0.3)).frame(width: 1, height: 22).padding(.horizontal, 4)
                tool("power", "Shut down", tint: Desk.bad) { stopTapped() }
            }
            .padding(.horizontal, 8)
            .frame(height: 50)
            .deskGlass(in: Capsule(), interactive: true)
        }
    }

    /// The whole screen, small, with where the zoomed view is on it.
    private func zoomMap(_ layout: SessionLayout) -> some View {
        let width: CGFloat = 112, height = width / mac.aspect
        let viewW = min(layout.touch.width / layout.screen.width, 1) * width
        let viewH = min(layout.touch.height / layout.screen.height, 1) * height
        let left = (-layout.screen.minX / layout.screen.width) * width
        let top = (-layout.screen.minY / layout.screen.height) * height
        return ZStack(alignment: .topLeading) {
            Color.black
            if let map { Image(uiImage: map).resizable() }
            RoundedRectangle(cornerRadius: 3).stroke(Color.white, lineWidth: 1.5)
                .frame(width: viewW, height: viewH)
                .offset(x: left, y: top)
        }
        .frame(width: width, height: height)
        .clipShape(RoundedRectangle(cornerRadius: 9, style: .continuous))
        .padding(3)
        .deskGlass(in: RoundedRectangle(cornerRadius: 12, style: .continuous))
        .position(x: layout.touch.width - width / 2 - 15, y: layout.insets.top + height / 2 + 20)
        .allowsHitTesting(false)
    }

    /// Keeps the pointer in view: the view moves when the pointer nears its edge.
    private func followPointer() async {
        var tick = 0
        while !Task.isCancelled {
            var x: Int32 = 0, y: Int32 = 0
            if henge_vm_pointer(&x, &y) == 0 {
                moveZoom(toward: CGPoint(x: CGFloat(x) / CGFloat(mac.screen.width), y: CGFloat(y) / CGFloat(mac.screen.height)))
            }
            if tick % 60 == 0, let image = MacPreview.capture(width: 224, height: Int(224 / mac.aspect)) { map = UIImage(cgImage: image) }
            tick += 1
            try? await Task.sleep(nanoseconds: 33_000_000)
        }
    }

    private func moveZoom(toward p: CGPoint) {
        // How much of the screen the view shows, and a margin inside that.
        let shownX = shown.width, shownY = shown.height
        let reachX = shownX * 0.3, reachY = shownY * 0.3
        var c = zoomCentre
        if p.x < c.x - reachX { c.x = p.x + reachX } else if p.x > c.x + reachX { c.x = p.x - reachX }
        if p.y < c.y - reachY { c.y = p.y + reachY } else if p.y > c.y + reachY { c.y = p.y - reachY }
        c.x = min(max(c.x, shownX / 2), 1 - shownX / 2)
        c.y = min(max(c.y, shownY / 2), 1 - shownY / 2)
        guard c != zoomCentre else { return }
        withAnimation(.linear(duration: 0.08)) { zoomCentre = c }
    }

    // MARK: Status

    private func errorCard(_ text: String, _ layout: SessionLayout) -> some View {
        VStack(alignment: .leading, spacing: 10) {
            Text("This Mac could not start").font(.system(size: 17, weight: .semibold))
            Text(text).font(.system(size: 14)).foregroundStyle(Desk.dim)
            Button("Close") { close() }.font(.system(size: 15, weight: .semibold)).foregroundStyle(Desk.accentLight)
        }
        .padding(18)
        .frame(width: min(layout.touch.width, 390) - 32, alignment: .leading)
        .background(Desk.raised, in: RoundedRectangle(cornerRadius: 22, style: .continuous))
        .position(x: (layout.fillsPhone ? layout.touch.midX : layout.pad.midX), y: layout.fillsPhone ? layout.touch.midY : layout.pad.midY)
    }

    private var phase: String {
        switch state {
        case 0: return error == nil ? "Starting…" : "Not started"
        case 1: return userCode ? "macOS is running" : "Booting"
        case 3: return "Finishing shutdown…"
        default: return "Stopped (\(String(cString: henge_vm_exit_reason())))"
        }
    }

    private var details: some View {
        NavigationStack {
            List {
                Section(phase) {
                    LabeledContent("CPUs on", value: "\(cpusOn) of \(cpus)")
                    LabeledContent("Temperature", value: Self.thermalLabel(thermalState))
                    LabeledContent("Translated blocks", value: String(format: "%.1f M/s", blocksPerSecond / 1e6))
                    LabeledContent("Network frames", value: "\(framesOut) out, \(framesIn) in")
                    LabeledContent("Up", value: "\(Int(Date().timeIntervalSince(started))) s")
                }
                Section("Display") {
                    Toggle("Color matching", isOn: $matchScreenColors)
                    LabeledContent("Brightness", value: "\(Int(screenBrightness * 100))%")
                    Slider(value: $screenBrightness, in: 0.4...1)
                    Text("Brightness dims only the Mac's screen.")
                        .font(.footnote).foregroundStyle(.secondary)
                }
                Section("Pointer") {
                    Picker("Size", selection: $cursorScale) {
                        Text("1×").tag(1)
                        Text("2×").tag(2)
                        Text("3×").tag(3)
                    }
                    .pickerStyle(.segmented)
                    Toggle("Sharp edges", isOn: $sharpCursor)
                    LabeledContent("Scroll speed", value: String(format: "%.1f×", scrollSpeed))
                    Slider(value: $scrollSpeed, in: 0.1...1.5)
                    Text("The Mac supplies a small pointer image. Enlarging it can look blurry; 1× is the sharpest on an iPad. Scroll speed changes apply immediately.")
                        .font(.footnote).foregroundStyle(.secondary)
                }
                Section("Keyboard") {
                    Toggle("Auto keyboard", isOn: $autoKeyboard)
                    LabeledContent("Status", value: autoKeyboardStatusText)
                    if needsHelperUpdate {
                        Button("Type the Update Helper Command") {
                            showDetails = false
                            Task {
                                try? await Task.sleep(nanoseconds: 600_000_000)
                                await Sharing.typeSetUpCommand()
                            }
                        }
                    }
                    Text(needsHelperUpdate
                         ? "An older henge-agent is running without focus reporting. Open Terminal on the Mac, tap Type the Update Helper Command, then press Return. Because the helper uses an ad-hoc signature, macOS may ask for Accessibility permission again after updating."
                         : "When henge-agent is installed and allowed in System Settings, Privacy and Security, Accessibility, Henge shows the on-screen keyboard when a Mac text field (including password fields) gains focus. Only the fact of focus is reported, never field contents, window titles, or app names. Dismissing it keeps it closed until focus moves, opening it manually keeps it open, and an attached hardware keyboard suppresses it. Without the helper or permission, the manual Keyboard button still works.")
                        .font(.footnote).foregroundStyle(.secondary)
                }
                Section("Focus Mode & Switching") {
                    Button(focusMode ? "Exit Focus Mode" : "Enter Focus Mode") {
                        showDetails = false
                        if focusMode {
                            confirmExitFocus = true
                        } else {
                            focusMode = true
                        }
                    }
                    LabeledContent("Guided Access", value: guidedAccessEnabled ? "On" : "Off")
                    Button("Open Settings") {
                        if let url = URL(string: UIApplication.openSettingsURLString) {
                            UIApplication.shared.open(url)
                        }
                    }
                    Text("Focus Mode hides system bars, defers edge gestures on all edges, claims supported Command shortcuts (not Command-Tab, Command-H, or Command-Space), and keeps accidental close out of the way. An ordinary app cannot lock you in. Press Control-Option-Esc or tap Exit Focus to leave. For a stronger lock, turn on Guided Access in Settings, Accessibility, Guided Access, then triple-click the top or side button. To switch between macOS and iPadOS, use Split View, Control-Option-P on iPad to toggle pointer hand-off, Command-Tab, or the Switch to Mac Shortcuts action.")
                        .font(.footnote).foregroundStyle(.secondary)
                }
                Section("Sharing") {
                    LabeledContent("Clipboard and folder", value: helperRunning ? (needsHelperUpdate ? "On (older helper)" : "On") : "Not set up")
                    if !helperRunning || needsHelperUpdate {
                        Button(needsHelperUpdate ? "Type the Update Helper Command" : "Type the Set Up Command") {
                            showDetails = false
                            Task {
                                try? await Task.sleep(nanoseconds: 600_000_000)
                                await Sharing.typeSetUpCommand()
                            }
                        }
                    }
                    Text(needsHelperUpdate
                         ? "Sharing is running with an older henge-agent. Update it to enable auto keyboard; macOS may ask for Accessibility permission again because the helper uses an ad-hoc signature."
                         : helperRunning
                         ? "Put files in Files, Henge, Shared to see them in the Henge folder in this Mac's home folder. What you copy on the Mac is copied here too, and the paste button pastes from here into the Mac."
                         : "Once for each Mac: open Terminal on the Mac, tap this, then press Return. When macOS asks about henge-agent and local networks, choose Allow. It types \(Sharing.setUpCommand) and needs the Mac's keyboard layout to be U.S.")
                        .font(.footnote).foregroundStyle(.secondary)
                }
                Section("Lighter macOS") {
                    Button("Type the Lighter macOS Command") {
                        showDetails = false
                        Task {
                            try? await Task.sleep(nanoseconds: 600_000_000)
                            await Keys.typeSlowly(Sharing.lightenCommand)
                        }
                    }
                    Button("Type the Undo Command") {
                        showDetails = false
                        Task {
                            try? await Task.sleep(nanoseconds: 600_000_000)
                            await Keys.typeSlowly(Sharing.unlightenCommand)
                        }
                    }
                    Text("Less drawing for the emulated CPUs: window and Dock animations, desktop widgets, the screen saver and a moving wallpaper go. Open Terminal on the Mac, tap the button and press Return, then log out and back in. Also turn on Reduce Motion and Reduce Transparency in the Mac's System Settings, Accessibility. Undo puts it back, apart from the wallpaper. Needs the Mac's keyboard layout to be U.S.")
                        .font(.footnote).foregroundStyle(.secondary)
                }
                Section("Log") {
                    VStack(alignment: .leading, spacing: 1) {
                        ForEach(Array(log.suffix(30).enumerated()), id: \.offset) { _, line in
                            Text(line).font(.system(size: 10, design: .monospaced)).foregroundStyle(.secondary)
                        }
                    }
                }
            }
            .navigationTitle("Details")
            .navigationBarTitleDisplayMode(.inline)
        }
    }

    private var appWindowsSheet: some View {
        NavigationStack {
            List {
                if !guestWindows.agentConnected {
                    Section("Setup Required") {
                        Text("Install or update henge-agent inside macOS (Details -> Sharing) to discover apps and pop out individual windows into separate iPadOS scenes.")
                            .font(.footnote)
                            .foregroundStyle(.secondary)
                    }
                } else if !guestWindows.screenRecordingGranted {
                    Section("Permission Needed") {
                        Text("Enable Screen Recording for henge-agent in macOS System Settings -> Privacy & Security -> Screen Recording so window previews can stream to iPadOS.")
                            .font(.footnote)
                            .foregroundStyle(.secondary)
                        if !guestWindows.accessibilityGranted {
                            Text("Enable Accessibility for henge-agent too so resizing, raising, and closing windows works.")
                                .font(.footnote)
                                .foregroundStyle(.secondary)
                        }
                    }
                }
                Section("Open Mac Windows") {
                    if guestWindows.windows.isEmpty {
                        Text(guestWindows.agentConnected ? "No open app windows reported yet." : "Waiting for henge-agent...")
                            .foregroundStyle(.secondary)
                    } else {
                        ForEach(guestWindows.windows) { win in
                            HStack {
                                VStack(alignment: .leading, spacing: 2) {
                                    Text(win.app.isEmpty ? "App" : win.app).font(.headline)
                                    Text(win.title.isEmpty ? "\(Int(win.w))×\(Int(win.h))" : win.title)
                                        .font(.caption)
                                        .foregroundStyle(.secondary)
                                        .lineLimit(1)
                                }
                                Spacer()
                                Button("Pop Out Window") {
                                    let req = GuestAppWindowRequest(
                                        windowID: win.id,
                                        bundleID: win.bundle,
                                        appName: win.app,
                                        title: win.title
                                    )
                                    showAppWindows = false
                                    openWindow(id: GuestAppWindowRequest.sceneID, value: req)
                                }
                                .buttonStyle(.borderedProminent)
                                .controlSize(.small)
                            }
                        }
                    }
                }
                Section("Installed Mac Apps") {
                    if guestWindows.apps.isEmpty {
                        Text("No apps discovered yet in /Applications or ~/Applications.")
                            .foregroundStyle(.secondary)
                    } else {
                        ForEach(guestWindows.apps) { app in
                            HStack {
                                VStack(alignment: .leading, spacing: 2) {
                                    Text(app.name).font(.body)
                                    Text(app.running ? "Running" : app.bundle)
                                        .font(.caption)
                                        .foregroundStyle(.secondary)
                                        .lineLimit(1)
                                }
                                Spacer()
                                Button("Launch & Pop Out") {
                                    guestWindows.launchApp(bundleID: app.bundle)
                                    let req = GuestAppWindowRequest(
                                        windowID: 0,
                                        bundleID: app.bundle,
                                        appName: app.name,
                                        title: ""
                                    )
                                    showAppWindows = false
                                    openWindow(id: GuestAppWindowRequest.sceneID, value: req)
                                }
                                .buttonStyle(.bordered)
                                .controlSize(.small)
                            }
                        }
                    }
                }
                Section("Shared VM Resources") {
                    LabeledContent("Shared VM RAM", value: "\(vmResources.vmRAMMB) MB")
                    LabeledContent("Visible scenes", value: "\(vmResources.visibleSceneCount)")
                    LabeledContent("Detached windows", value: "\(guestWindows.watchedWindowIDs.count)")
                    LabeledContent("Window stream", value: vmResources.currentFPS > 0 ? "\(vmResources.currentFPS) FPS · \(vmResources.captureScale)×" : "Paused")
                    LabeledContent("Idle reclaim", value: vmResources.balloonAvailable ? "\(vmResources.balloonActualMB) / \(vmResources.balloonTargetMB) MB" : "Off / awaiting driver")
                    LabeledContent("Thermal", value: Self.thermalLabel(vmResources.thermalState))
                }
            }
            .navigationTitle("App Windows")
            .navigationBarTitleDisplayMode(.inline)
            .toolbar {
                ToolbarItem(placement: .confirmationAction) {
                    Button("Done") { showAppWindows = false }
                }
            }
        }
    }

    // MARK: Running

    private static func thermalLabel(_ state: ProcessInfo.ThermalState) -> String {
        switch state {
        case .nominal: return "Normal"
        case .fair: return "Warm"
        case .serious: return "Hot — performance reduced"
        case .critical: return "Critical"
        @unknown default: return "Unknown"
        }
    }

    private var autoKeyboardStatusText: String {
        if !autoKeyboard { return "Off" }
        if hardwareKeyboardAttached { return "Paused (hardware keyboard)" }
        if guestFocus == .denied { return "Needs Accessibility permission" }
        if guestFocus == .editable { return "Text field focused" }
        if guestFocus == .none { return "Ready" }
        if needsHelperUpdate { return "Older helper (update needed)" }
        if !helperRunning { return "Helper not connected" }
        return "Waiting for focus update"
    }

    private func run() async {
        error = nil
        state = 0
        userCode = false
        cpusOn = 0
        blocksPerSecond = 0
        framesOut = 0
        framesIn = 0
        zoomed = false
        controlsHidden = false
        showRevealHint = false
        windowedPointerNoticeShown = false
        showWindowedPointerNotice = false
        focusMode = false
        confirmExitFocus = false
        pointerHandedOff = false
        guestFocus = .unknown
        autoKeyboardPolicy.reset()
        hardwareKeyboardAttached = HardwareKeys.isHardwareKeyboardAttached
        syncHardwareKeyState()
        zoomCentre = CGPoint(x: 0.5, y: 0.5)
        map = nil
        showWallpaperTip = false
        while henge_vm_state() == 3 && !Task.isCancelled {
            try? await Task.sleep(nanoseconds: 100_000_000)
        }
        guard !Task.isCancelled else { return }
        UIApplication.shared.isIdleTimerDisabled = true
        HardwareMouse.shared.start()
        var ram: UInt64 = 0
        if henge_vm_state() == 1 && VMRuntimeCoordinator.shared.activeMac?.id == mac.id {
            EngineTuning.apply()
            ram = VMRuntimeCoordinator.shared.bootRAM > 0 ? VMRuntimeCoordinator.shared.bootRAM : GuestMemory.prepare(mac)
            VMRuntimeCoordinator.shared.attachDesktopView()
            display.refresh()
        } else {
            ram = GuestMemory.prepare(mac)
            HengeLog.log("session", "available memory \(henge_available_memory() >> 20) MB")
            guard ram >= 1024 else {
                error = "There is not room for this Mac's memory: it needs a few GB of free storage."
                return
            }
            var buffer = [CChar](repeating: 0, count: 256)
            JITBootstrap.releaseLingeringDebugger()
            Sharing.prepare()
            EngineTuning.apply()
            henge_vm_set_display(UInt32(mac.screen.width), UInt32(mac.screen.height))
            if mac.isRetina {
                henge_vm_set_display_mm(UInt32(Device.retinaMM.width), UInt32(Device.retinaMM.height))
            } else {
                henge_vm_set_display_mm(0, 0)
            }
            HengeLog.log("session", "screen \(mac.screen.width)x\(mac.screen.height) retina \(mac.isRetina)")
            henge_vm_set_account_compat(AccountCompatibility.engineFlag)
            if mac.reportHostIdentity != true {
                henge_vm_set_hardware_identity(mac.resolvedChipName, mac.resolvedProductName, mac.resolvedModelID,
                                               mac.resolvedBoardID, mac.resolvedSerial, mac.resolvedMacAddress,
                                               mac.resolvedMLB)
            }
            if mac.reportHostIdentity == true {
                let modelID = Device.snappedModelIdentifier(forOS: mac.osName)
                henge_vm_set_identity(Device.chipName, Device.marketingName,
                                      mac.reportHostModelID == true ? modelID : nil)
                HengeLog.log("session", "About This Mac reports \(Device.marketingName) (model \(modelID))")
            } else {
                henge_vm_set_identity(nil, nil, nil)
            }
            var rc: Int32 = -1
            if InstantResume.enabled, let at = InstantResume.saved(for: mac, ramMB: ram, cpus: cpus) {
                HengeLog.log("resume", "picking up the Mac saved \(Int(Date().timeIntervalSince(at))) s ago")
                let t0 = Date()
                rc = henge_vm_resume(mac.rom.path, mac.disk.path, mac.aux.path, mac.ecid, mac.seed, ram, Int32(cpus),
                                     InstantResume.file(for: mac).path, InstantResume.ident(for: mac, ramMB: ram, cpus: cpus), &buffer, buffer.count)
                if rc == 0 {
                    HengeLog.log("resume", String(format: "resumed in %.1f s", Date().timeIntervalSince(t0)))
                } else {
                    HengeLog.log("resume", "could not resume (\(String(cString: buffer))); starting it from cold")
                    buffer = [CChar](repeating: 0, count: 256)
                }
            }
            InstantResume.discard(for: mac) /* used or out of date: the disk moves on from here */
            if rc != 0 {
                rc = henge_vm_boot(mac.rom.path, mac.disk.path, mac.aux.path, mac.ecid, mac.seed, ram, Int32(cpus), &buffer, buffer.count)
            }
            if rc != 0 {
                error = String(cString: buffer)
                return
            }
            VMRuntimeCoordinator.shared.noteExternalDesktopBoot(mac: mac, ram: ram, cpus: cpus)
        }
        bootRAM = ram
        VMResourceManager.shared.setVMRunning(ramMB: ram)
        VMResourceManager.shared.onAllScenesBackgrounded = {
            if bootRAM > 0 {
                InstantResume.suspend(mac, ramMB: bootRAM, cpus: cpus)
            }
        }
        VMResourceManager.shared.onAnySceneBecameActive = {
            display.refresh()
            InstantResume.cameBack(mac)
        }
        started = Date()
        var used = mac
        used.lastUsed = started
        Machines.shared.update(used)
        var lastBlocks = henge_vm_blocks()
        var lastTime = Date()
        var lastGPUFrames = henge_vm_gpu_frames()
        var tick = 0
        while !Task.isCancelled {
            state = henge_vm_state()
            if state == 3 || state == 4 { /* starting, stopping, or paused while Henge is in the background */
                try? await Task.sleep(nanoseconds: 100_000_000)
                continue
            }
            cpusOn = henge_vm_cpus_on()
            userCode = userCode || henge_vm_guest_el0() != 0
            let now = Date(), blocks = henge_vm_blocks()
            blocksPerSecond = Double(blocks &- lastBlocks) / max(now.timeIntervalSince(lastTime), 0.001)
            lastBlocks = blocks
            lastTime = now
            framesOut = henge_vm_net_frames(1)
            framesIn = henge_vm_net_frames(0)
            helperRunning = Sharing.helperRunning
            if helperRunning, let pendingApp = AppLaunchRouter.shared.pendingDesktopAppName {
                AppLaunchRouter.shared.pendingDesktopAppName = nil
                _ = guestWindows.openSharedApp(name: pendingApp)
            }
            log = Array(HengeLog.recentLines(200))
            let heat = ProcessInfo.processInfo.thermalState
            if heat.rawValue != thermalState.rawValue {
                thermalState = heat
                HengeLog.log("session", "thermal state: \(Self.thermalLabel(heat))")
            }
            if state == 2 {
                typing = false
                autoKeyboardPolicy.reset()
                guestFocus = .unknown
                focusMode = false
                confirmExitFocus = false
                pointerHandedOff = false
                showDetails = false
                showAppWindows = false
                confirmStop = false
                VMResourceManager.shared.setVMStopped()
                zoomFollowing?.cancel()
                releaseAllInputs()
                HardwareMouse.shared.stop()
                UIApplication.shared.isIdleTimerDisabled = false
                syncHardwareKeyState()
                HengeLog.log("session", "showing stopped Mac: \(String(cString: henge_vm_exit_reason()))")
                if henge_vm_exit_outcome() == Int32(HENGE_VM_OUTCOME_RESTART.rawValue) && henge_vm_can_start() != 0 {
                    bootAttempt += 1
                }
                break
            }
            tick += 1
            if tick % 10 == 0 {
                let gpuFrames = henge_vm_gpu_frames()
                HengeLog.log("perf", "blocks/s \(String(format: "%.0f", blocksPerSecond)), GPU frames/10s \(gpuFrames &- lastGPUFrames), "
                             + "network tx \(framesOut), rx \(framesIn), dns \(henge_vm_dns(0)) answered \(henge_vm_dns(2)) unanswered, "
                             + "thermal \(Self.thermalLabel(heat))")
                lastGPUFrames = gpuFrames
                JITBootstrap.releaseLingeringDebugger()
            }
            if tick == 60 && !stillWallpaperTipShown { // about when the desktop is up after a login
                stillWallpaperTipShown = true
                showWallpaperTip = true
                DispatchQueue.main.asyncAfter(deadline: .now() + 10) { showWallpaperTip = false }
            }
            if tick % 30 == 0 { HengeLog.logFootprint("session") } // how close to the limit, for a memory kill leaves no crash report
            if tick % 60 == 0 { MacPreview.save(for: mac) }
            try? await Task.sleep(nanoseconds: 1_000_000_000)
        }
    }

    private func stopTapped() {
        if state == 1 { confirmStop = true } else { close() }
    }

    private func finish() {
        focusMode = false
        confirmExitFocus = false
        pointerHandedOff = false
        syncHardwareKeyState()
        VMResourceManager.shared.setVMStopped()
        if state == 1 || state == 4 {
            MacPreview.saveNow(for: mac)
            henge_vm_stop()
        }
        InstantResume.discard(for: mac) /* turned off: nothing to pick up */
        close()
    }
}

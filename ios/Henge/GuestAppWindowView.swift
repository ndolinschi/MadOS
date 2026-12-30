// SPDX-License-Identifier: GPL-2.0-or-later
import SwiftUI
import UIKit

/// Presents a single macOS guest application window inside its own iPadOS WindowScene.
struct GuestAppWindowView: View {
    let request: GuestAppWindowRequest

    @ObservedObject private var windowManager = GuestWindowManager.shared
    @ObservedObject private var resources = VMResourceManager.shared
    @ObservedObject private var vmCoordinator = VMRuntimeCoordinator.shared
    @Environment(\.scenePhase) private var scenePhase
    @Environment(\.dismissWindow) private var dismissWindow

    @State private var sceneID = UUID()
    @State private var boundWindowID: UInt32
    @State private var baselineWindowIDs: Set<UInt32> = []
    @State private var resizeTask: Task<Void, Never>?
    @State private var lastDragDown = false
    @State private var sceneSize = CGSize(width: 900, height: 680)
    @State private var typing = false

    init(request: GuestAppWindowRequest) {
        self.request = request
        _boundWindowID = State(initialValue: request.windowID)
    }

    private var currentInfo: GuestWindowInfo? {
        guard boundWindowID > 0 else { return nil }
        return windowManager.windowInfo(for: boundWindowID)
    }

    private var displayTitle: String {
        if let info = currentInfo, !info.title.isEmpty { return "\(info.app): \(info.title)" }
        if !request.title.isEmpty { return "\(request.appName): \(request.title)" }
        return request.appName.isEmpty ? request.bundleID : request.appName
    }

    var body: some View {
        ZStack(alignment: .top) {
            DeskCanvasBackground()
            GeometryReader { geo in
                content(size: geo.size)
                    .frame(width: geo.size.width, height: geo.size.height)
                    .onAppear { sceneSize = geo.size }
                    .onChange(of: geo.size) { _, newSize in
                        sceneSize = newSize
                        scheduleResize(to: newSize)
                    }
            }
            headerBar
                .padding(.horizontal, 12)
                .padding(.top, 10)
            GuestWindowKeyCatcher(active: $typing, windowID: boundWindowID)
                .frame(width: 0, height: 0)
        }
        .onAppear {
            baselineWindowIDs = Set(windowManager.windows.map(\.id))
            resources.setDetachedScenePhase(id: sceneID, phase: scenePhase)
            if boundWindowID > 0 {
                windowManager.watch(windowID: boundWindowID)
                windowManager.focusWindow(boundWindowID)
            } else {
                tryBindPendingAppWindow()
            }
        }
        .onDisappear {
            resizeTask?.cancel()
            typing = false
            if boundWindowID > 0 {
                windowManager.unwatch(windowID: boundWindowID)
            }
            resources.removeDetachedScene(id: sceneID)
        }
        .onChange(of: scenePhase) { _, newPhase in
            if newPhase != .active { typing = false }
            resources.setDetachedScenePhase(id: sceneID, phase: newPhase)
        }
        .onChange(of: windowManager.windows) { _, _ in
            if boundWindowID == 0 {
                tryBindPendingAppWindow()
            }
        }
    }

    @ViewBuilder
    private func content(size: CGSize) -> some View {
        if henge_vm_state() != 1 {
            switch vmCoordinator.phase {
            case .resuming:
                statusCard(
                    symbol: "clock.arrow.circlepath",
                    title: "Resuming macOS...",
                    detail: "Restoring your macOS session via Instant Resume to open \(request.appName) in this window.",
                    showDesktopAction: true
                )
            case .booting:
                statusCard(
                    symbol: "hourglass",
                    title: "Starting macOS...",
                    detail: "Booting macOS in the background for \(request.appName). The full desktop stays hidden.",
                    showDesktopAction: true
                )
            case .failed(let msg):
                statusCard(
                    symbol: "exclamationmark.triangle.fill",
                    title: "Could Not Start macOS",
                    detail: msg,
                    showDesktopAction: true
                )
            default:
                statusCard(
                    symbol: "desktopcomputer",
                    title: "macOS is not running",
                    detail: "Start your Mac in the main MadOS window to view \(request.appName).",
                    showDesktopAction: true
                )
            }
        } else if !windowManager.agentConnected {
            statusCard(
                symbol: "link.badge.plus",
                title: "Waiting for henge-agent",
                detail: "Install or update henge-agent inside macOS from Details -> Sharing so individual app windows can be streamed.",
                showDesktopAction: true
            )
        } else if !windowManager.screenRecordingGranted {
            statusCard(
                symbol: "video.slash",
                title: "Screen Recording permission needed",
                detail: "Inside macOS, open System Settings -> Privacy & Security -> Screen Recording and enable henge-agent.",
                showDesktopAction: true
            )
        } else if boundWindowID == 0 {
            let detailText = vmCoordinator.statusDetail.isEmpty
                ? "Waiting for macOS to create a window for \(request.appName)."
                : vmCoordinator.statusDetail
            statusCard(
                symbol: "hourglass",
                title: "Opening \(request.appName)...",
                detail: detailText,
                showDesktopAction: true
            )
        } else if currentInfo == nil && windowManager.frames[boundWindowID] == nil {
            statusCard(
                symbol: "macwindow",
                title: "Window closed",
                detail: "This window is no longer open on macOS. You can return to the desktop or close this iPadOS window.",
                showDesktopAction: true
            )
        } else if let image = windowManager.frames[boundWindowID] {
            GeometryReader { imgGeo in
                let targetRect = Self.aspectFitRect(imageSize: image.size, in: imgGeo.size)
                ZStack {
                    Image(uiImage: image)
                        .resizable()
                        .interpolation(.high)
                        .aspectRatio(contentMode: .fit)
                        .frame(width: imgGeo.size.width, height: imgGeo.size.height)
                        .contentShape(Rectangle())
                        .gesture(
                            SpatialTapGesture()
                                .onEnded { value in
                                    resources.noteInteraction()
                                    let pt = localGuestPoint(value.location, in: targetRect)
                                    windowManager.focusWindow(boundWindowID)
                                    windowManager.sendMouse(windowID: boundWindowID, x: pt.x, y: pt.y, event: "down")
                                    windowManager.sendMouse(windowID: boundWindowID, x: pt.x, y: pt.y, event: "up")
                                }
                        )
                        .simultaneousGesture(
                            DragGesture(minimumDistance: 6)
                                .onChanged { value in
                                    resources.noteInteraction()
                                    let pt = localGuestPoint(value.location, in: targetRect)
                                    if !lastDragDown {
                                        lastDragDown = true
                                        windowManager.focusWindow(boundWindowID)
                                        windowManager.sendMouse(windowID: boundWindowID, x: pt.x, y: pt.y, event: "down")
                                    } else {
                                        windowManager.sendMouse(windowID: boundWindowID, x: pt.x, y: pt.y, event: "drag")
                                    }
                                }
                                .onEnded { value in
                                    let pt = localGuestPoint(value.location, in: targetRect)
                                    windowManager.sendMouse(windowID: boundWindowID, x: pt.x, y: pt.y, event: "up")
                                    lastDragDown = false
                                }
                        )
                        .onLongPressGesture(minimumDuration: 0.45) {
                            resources.noteInteraction()
                            let center = CGPoint(x: targetRect.midX, y: targetRect.midY)
                            let pt = localGuestPoint(center, in: targetRect)
                            windowManager.focusWindow(boundWindowID)
                            windowManager.sendMouse(windowID: boundWindowID, x: pt.x, y: pt.y, event: "down", button: 1)
                            windowManager.sendMouse(windowID: boundWindowID, x: pt.x, y: pt.y, event: "up", button: 1)
                        }
                    GuestWindowScrollOverlay(windowID: boundWindowID, targetRect: targetRect) { point, rect in
                        localGuestPoint(point, in: rect)
                    }
                    .allowsHitTesting(true)
                }
            }
            .padding(.top, 56)
        } else {
            statusCard(
                symbol: "rectangle.dashed",
                title: "Capturing window...",
                detail: "Waiting for the first frame from \(request.appName)."
            )
        }
    }

    private var headerBar: some View {
        DeskGlassContainer(spacing: 8) {
            HStack(spacing: 10) {
                Image(systemName: "macwindow")
                    .font(.system(size: 13, weight: .semibold))
                    .foregroundStyle(Desk.accentLight)
                Text(displayTitle)
                    .font(.system(size: 13, weight: .semibold))
                    .foregroundStyle(Desk.text)
                    .lineLimit(1)
                if resources.currentFPS > 0 && boundWindowID > 0 {
                    Text("\(resources.currentFPS) FPS")
                        .font(.system(size: 11, weight: .medium, design: .monospaced))
                        .foregroundStyle(Desk.dim)
                        .padding(.horizontal, 6)
                        .padding(.vertical, 2)
                        .background(Desk.raised.opacity(0.65), in: Capsule())
                }
                Spacer(minLength: 4)
                if boundWindowID > 0 {
                    Button {
                        resources.noteInteraction()
                        windowManager.focusWindow(boundWindowID)
                        typing.toggle()
                    } label: {
                        Image(systemName: "keyboard")
                            .font(.system(size: 13, weight: .semibold))
                            .foregroundStyle(typing ? Desk.accentLight : Desk.text)
                    }
                    .accessibilityLabel(typing ? "Hide keyboard" : "Show keyboard")
                    Button {
                        resources.noteInteraction()
                        let targetW = max(320, Int(sceneSize.width))
                        let targetH = max(240, Int(sceneSize.height - 56))
                        windowManager.resizeWindow(boundWindowID, width: targetW, height: targetH)
                    } label: {
                        Image(systemName: "arrow.up.left.and.arrow.down.right")
                            .font(.system(size: 13, weight: .semibold))
                            .foregroundStyle(Desk.text)
                    }
                    .accessibilityLabel("Resize guest window to fit")
                }
                Button {
                    dismissWindow()
                } label: {
                    Image(systemName: "desktopcomputer")
                        .font(.system(size: 13, weight: .semibold))
                        .foregroundStyle(Desk.text)
                }
                .accessibilityLabel("Return to desktop")
                if boundWindowID > 0 {
                    Button(role: .destructive) {
                        windowManager.closeWindow(boundWindowID)
                        dismissWindow()
                    } label: {
                        Image(systemName: "xmark.circle.fill")
                            .font(.system(size: 14, weight: .semibold))
                            .foregroundStyle(Desk.bad)
                    }
                    .accessibilityLabel("Close Mac window")
                }
            }
            .padding(.horizontal, 14)
            .padding(.vertical, 8)
            .deskGlass(in: Capsule(), interactive: true)
        }
    }

    private func statusCard(symbol: String, title: String, detail: String, showDesktopAction: Bool = false) -> some View {
        VStack(spacing: 12) {
            Image(systemName: symbol)
                .font(.system(size: 36, weight: .light))
                .foregroundStyle(Desk.dim)
            Text(title)
                .font(.system(size: 18, weight: .semibold))
                .foregroundStyle(Desk.text)
            Text(detail)
                .font(.system(size: 14))
                .foregroundStyle(Desk.dim)
                .multilineTextAlignment(.center)
                .frame(maxWidth: 360)
            HStack(spacing: 10) {
                if showDesktopAction {
                    Button("Show Full Desktop") {
                        AppLaunchRouter.shared.requestShowFullDesktop()
                        dismissWindow()
                    }
                    .buttonStyle(DeskProminentGlassButtonStyle())
                }
                Button("Close Window") { dismissWindow() }
                    .buttonStyle(DeskGlassButtonStyle())
            }
            .padding(.top, 4)
        }
        .padding(24)
        .deskCard()
        .padding(20)
    }

    private func tryBindPendingAppWindow() {
        guard boundWindowID == 0 else { return }
        if !request.bundleID.isEmpty,
           let fresh = windowManager.findFirstWindow(forBundle: request.bundleID, excluding: baselineWindowIDs)
            ?? windowManager.findFirstWindow(forBundle: request.bundleID) {
            boundWindowID = fresh.id
            windowManager.watch(windowID: fresh.id)
            windowManager.focusWindow(fresh.id)
            return
        }
        if !request.appName.isEmpty {
            let target = request.appName.lowercased()
            if let fresh = windowManager.windows.first(where: {
                !baselineWindowIDs.contains($0.id) && $0.app.lowercased() == target
            }) ?? windowManager.windows.first(where: { $0.app.lowercased() == target }) {
                boundWindowID = fresh.id
                windowManager.watch(windowID: fresh.id)
                windowManager.focusWindow(fresh.id)
            }
        }
    }

    private func scheduleResize(to size: CGSize) {
        guard boundWindowID > 0, size.width >= 200, size.height >= 256 else { return }
        resizeTask?.cancel()
        let wid = boundWindowID
        let targetW = Int(size.width)
        let targetH = Int(size.height - 56)
        resizeTask = Task {
            try? await Task.sleep(nanoseconds: 300_000_000)
            guard !Task.isCancelled else { return }
            await MainActor.run {
                windowManager.resizeWindow(wid, width: targetW, height: targetH)
            }
        }
    }

    private func localGuestPoint(_ point: CGPoint, in rect: CGRect) -> CGPoint {
        guard rect.width > 0, rect.height > 0 else { return .zero }
        let guestW = currentInfo?.w ?? Double(windowManager.frameSizes[boundWindowID]?.width ?? rect.width)
        let guestH = currentInfo?.h ?? Double(windowManager.frameSizes[boundWindowID]?.height ?? rect.height)
        let nx = min(max((point.x - rect.minX) / rect.width, 0), 1)
        let ny = min(max((point.y - rect.minY) / rect.height, 0), 1)
        return CGPoint(x: nx * guestW, y: ny * guestH)
    }

    private static func aspectFitRect(imageSize: CGSize, in bounds: CGSize) -> CGRect {
        guard imageSize.width > 0, imageSize.height > 0, bounds.width > 0, bounds.height > 0 else {
            return CGRect(origin: .zero, size: bounds)
        }
        let scale = min(bounds.width / imageSize.width, bounds.height / imageSize.height)
        let w = imageSize.width * scale
        let h = imageSize.height * scale
        return CGRect(x: (bounds.width - w) / 2, y: (bounds.height - h) / 2, width: w, height: h)
    }
}

/// Transparent two-finger pan recognizer forwarding scroll events without blocking single-finger taps or drags.
private struct GuestWindowScrollOverlay: UIViewRepresentable {
    let windowID: UInt32
    let targetRect: CGRect
    let mapPoint: (CGPoint, CGRect) -> CGPoint

    func makeCoordinator() -> Coordinator { Coordinator(self) }

    func makeUIView(context: Context) -> PassthroughScrollView {
        let view = PassthroughScrollView()
        view.backgroundColor = .clear
        let pan = UIPanGestureRecognizer(target: context.coordinator, action: #selector(Coordinator.handlePan(_:)))
        pan.minimumNumberOfTouches = 2
        pan.maximumNumberOfTouches = 2
        pan.cancelsTouchesInView = false
        pan.delegate = context.coordinator
        view.addGestureRecognizer(pan)
        return view
    }

    func updateUIView(_ uiView: PassthroughScrollView, context: Context) {
        context.coordinator.parent = self
    }

    final class PassthroughScrollView: UIView {
        override func hitTest(_ point: CGPoint, with event: UIEvent?) -> UIView? {
            // Only observe touches via gesture recognizers attached to the view; never consume 1-finger hits.
            if let touches = event?.allTouches, touches.count >= 2 {
                return super.hitTest(point, with: event)
            }
            return nil
        }
    }

    final class Coordinator: NSObject, UIGestureRecognizerDelegate {
        var parent: GuestWindowScrollOverlay
        private var lastTranslation: CGPoint = .zero

        init(_ parent: GuestWindowScrollOverlay) { self.parent = parent }

        func gestureRecognizer(_ gestureRecognizer: UIGestureRecognizer,
                               shouldRecognizeSimultaneouslyWith otherGestureRecognizer: UIGestureRecognizer) -> Bool {
            true
        }

        @objc func handlePan(_ recognizer: UIPanGestureRecognizer) {
            guard parent.windowID > 0 else { return }
            if recognizer.state == .began {
                lastTranslation = .zero
                return
            }
            guard recognizer.state == .changed else { return }
            let total = recognizer.translation(in: recognizer.view)
            let dx = Int((total.x - lastTranslation.x).rounded())
            let dy = Int((total.y - lastTranslation.y).rounded())
            lastTranslation = total
            if dx == 0 && dy == 0 { return }
            let loc = recognizer.location(in: recognizer.view)
            let pt = parent.mapPoint(loc, parent.targetRect)
            let wid = parent.windowID
            Task { @MainActor in
                VMResourceManager.shared.noteInteraction()
                GuestWindowManager.shared.sendScroll(windowID: wid, x: pt.x, y: pt.y, dx: dx, dy: dy)
            }
        }
    }
}

/// Lightweight UIKeyInput bridge for typing into a detached Mac app window.
private struct GuestWindowKeyCatcher: UIViewRepresentable {
    @Binding var active: Bool
    let windowID: UInt32

    func makeUIView(context: Context) -> KeyView {
        let view = KeyView()
        view.windowID = windowID
        view.onDismiss = {
            DispatchQueue.main.async { active = false }
        }
        return view
    }

    func updateUIView(_ view: KeyView, context: Context) {
        view.windowID = windowID
        view.onDismiss = {
            DispatchQueue.main.async { active = false }
        }
        if active && !view.isFirstResponder {
            DispatchQueue.main.async { view.becomeFirstResponder() }
        } else if !active && view.isFirstResponder {
            DispatchQueue.main.async { view.resignFirstResponder() }
        }
    }

    final class KeyView: UIView, UIKeyInput {
        var windowID: UInt32 = 0
        var onDismiss: (() -> Void)?

        override var canBecomeFirstResponder: Bool { true }
        var hasText: Bool { true }

        var autocorrectionType: UITextAutocorrectionType = .no
        var autocapitalizationType: UITextAutocapitalizationType = .none
        var spellCheckingType: UITextSpellCheckingType = .no
        var smartQuotesType: UITextSmartQuotesType = .no
        var smartDashesType: UITextSmartDashesType = .no

        override var keyCommands: [UIKeyCommand]? {
            [
                UIKeyCommand(input: UIKeyCommand.inputEscape, modifierFlags: [], action: #selector(sendEscape)),
                UIKeyCommand(input: UIKeyCommand.inputUpArrow, modifierFlags: [], action: #selector(sendUp)),
                UIKeyCommand(input: UIKeyCommand.inputDownArrow, modifierFlags: [], action: #selector(sendDown)),
                UIKeyCommand(input: UIKeyCommand.inputLeftArrow, modifierFlags: [], action: #selector(sendLeft)),
                UIKeyCommand(input: UIKeyCommand.inputRightArrow, modifierFlags: [], action: #selector(sendRight)),
            ]
        }

        @objc private func sendEscape() { tap(code: 53) }
        @objc private func sendUp() { tap(code: 126) }
        @objc private func sendDown() { tap(code: 125) }
        @objc private func sendLeft() { tap(code: 123) }
        @objc private func sendRight() { tap(code: 124) }

        func insertText(_ text: String) {
            for ch in text {
                if ch == "\n" || ch == "\r" {
                    tap(code: 36)
                } else if ch == "\t" {
                    tap(code: 48)
                } else if let mapped = Self.macKey(for: ch) {
                    tap(code: mapped.code, modifiers: mapped.shift ? 1 : 0)
                }
            }
        }

        func deleteBackward() {
            tap(code: 51)
        }

        private func tap(code: Int, modifiers: UInt64 = 0) {
            guard windowID > 0 else { return }
            let wid = windowID
            Task { @MainActor in
                VMResourceManager.shared.noteInteraction()
                GuestWindowManager.shared.sendKey(windowID: wid, keyCode: code, down: true, modifiers: modifiers)
                GuestWindowManager.shared.sendKey(windowID: wid, keyCode: code, down: false, modifiers: modifiers)
            }
        }

        // Standard ANSI macOS virtual key codes (HIToolbox Events.h).
        private static func macKey(for ch: Character) -> (code: Int, shift: Bool)? {
            let unshifted: [Character: Int] = [
                "a": 0, "s": 1, "d": 2, "f": 3, "h": 4, "g": 5, "z": 6, "x": 7, "c": 8, "v": 9,
                "b": 11, "q": 12, "w": 13, "e": 14, "r": 15, "y": 16, "t": 17,
                "1": 18, "2": 19, "3": 20, "4": 21, "6": 22, "5": 23, "=": 24, "9": 25, "7": 26,
                "-": 27, "8": 28, "0": 29, "]": 30, "o": 31, "u": 32, "[": 33, "i": 34, "p": 35,
                "l": 37, "j": 38, "'": 39, "k": 40, ";": 41, "\\": 42, ",": 43, "/": 44, "n": 45,
                "m": 46, ".": 47, " ": 49, "`": 50,
            ]
            if let code = unshifted[ch] { return (code, false) }
            let shifted: [Character: Character] = [
                "!": "1", "@": "2", "#": "3", "$": "4", "%": "5", "^": "6", "&": "7", "*": "8", "(": "9", ")": "0",
                "_": "-", "+": "=", "{": "[", "}": "]", "|": "\\", ":": ";", "\"": "'", "<": ",", ">": ".", "?": "/", "~": "`",
            ]
            if let base = shifted[ch], let code = unshifted[base] { return (code, true) }
            if ch.isASCII, ch.isUppercase, let lower = ch.lowercased().first, let code = unshifted[lower] {
                return (code, true)
            }
            return nil
        }
    }
}

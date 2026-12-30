// SPDX-License-Identifier: GPL-2.0-or-later
import SwiftUI
import UIKit

/// Identifies a secondary iPadOS window scene displaying a single macOS application window.
struct GuestAppWindowRequest: Codable, Hashable {
    static let sceneID = "guest-app-window"
    let windowID: UInt32
    let bundleID: String
    let appName: String
    let title: String
}

/// A live top-level macOS window discovered by henge-agent.
struct GuestWindowInfo: Codable, Identifiable, Hashable {
    let id: UInt32
    let pid: Int32
    let app: String
    let bundle: String
    let title: String
    let x: Double
    let y: Double
    let w: Double
    let h: Double
}

/// An installed macOS application in /Applications, ~/Applications, or currently running.
struct GuestInstalledApp: Codable, Identifiable, Hashable {
    var id: String { bundle }
    let bundle: String
    let name: String
    let running: Bool
}

private struct GuestWindowCatalogPayload: Codable {
    let screenRecording: Bool?
    let accessibility: Bool?
    let windows: [GuestWindowInfo]?
    let apps: [GuestInstalledApp]?
}

/// Manages guest app window discovery, demand-driven frame streaming, and input/control forwarding.
@MainActor
final class GuestWindowManager: ObservableObject {
    static let shared = GuestWindowManager()

    @Published private(set) var windows: [GuestWindowInfo] = []
    @Published private(set) var apps: [GuestInstalledApp] = []
    @Published private(set) var screenRecordingGranted = false
    @Published private(set) var accessibilityGranted = false
    @Published private(set) var agentConnected = false
    @Published private(set) var frames: [UInt32: UIImage] = [:]
    @Published private(set) var frameSizes: [UInt32: CGSize] = [:]
    @Published private(set) var watchedWindowIDs: Set<UInt32> = []
    @Published private(set) var currentFPS: UInt32 = 0
    @Published private(set) var currentScale: UInt32 = 1

    private var catalogGen: UInt64 = 0
    private var lastFrameSeq: [UInt32: UInt64] = [:]
    private var watchRefCounts: [UInt32: Int] = [:]
    private var catalogTask: Task<Void, Never>?
    private var frameTask: Task<Void, Never>?
    private var frameTaskID: UUID?
    private var vmRunning = false

    private init() {}

    func setVMRunning(_ running: Bool) {
        if running == vmRunning { return }
        vmRunning = running
        if running {
            startPolling()
        } else {
            resetForStoppedVM()
        }
    }

    func resetForStoppedVM() {
        vmRunning = false
        catalogTask?.cancel()
        catalogTask = nil
        frameTask?.cancel()
        frameTask = nil
        frameTaskID = nil
        windows = []
        apps = []
        frames = [:]
        frameSizes = [:]
        watchedWindowIDs = []
        watchRefCounts = [:]
        lastFrameSeq = [:]
        catalogGen = 0
        currentFPS = 0
        currentScale = 1
        agentConnected = false
        screenRecordingGranted = false
        accessibilityGranted = false
        henge_share_windows_set_watch(nil, 0, 0, 1)
    }

    func watch(windowID: UInt32) {
        guard windowID > 0 else { return }
        watchRefCounts[windowID, default: 0] += 1
        watchedWindowIDs = Set(watchRefCounts.keys)
        pushWatchToEngine()
        VMResourceManager.shared.recomputeNow()
        ensureFramePolling()
    }

    func unwatch(windowID: UInt32) {
        guard windowID > 0, let count = watchRefCounts[windowID] else { return }
        if count <= 1 {
            watchRefCounts.removeValue(forKey: windowID)
            frames.removeValue(forKey: windowID)
            frameSizes.removeValue(forKey: windowID)
            lastFrameSeq.removeValue(forKey: windowID)
        } else {
            watchRefCounts[windowID] = count - 1
        }
        watchedWindowIDs = Set(watchRefCounts.keys)
        pushWatchToEngine()
        VMResourceManager.shared.recomputeNow()
        if watchedWindowIDs.isEmpty {
            frameTask?.cancel()
            frameTask = nil
            frameTaskID = nil
        }
    }

    func updateStreamConfig(fps: UInt32, scale: UInt32) {
        let clampedScale: UInt32 = scale >= 2 ? 2 : 1
        guard fps != currentFPS || clampedScale != currentScale else { return }
        currentFPS = fps
        currentScale = clampedScale
        pushWatchToEngine()
        if fps > 0 && !watchedWindowIDs.isEmpty && vmRunning {
            ensureFramePolling()
        } else if fps == 0 {
            frameTask?.cancel()
            frameTask = nil
            frameTaskID = nil
        }
    }

    func windowInfo(for id: UInt32) -> GuestWindowInfo? {
        windows.first { $0.id == id }
    }

    func findFirstWindow(forBundle bundleID: String, excluding excluded: Set<UInt32> = []) -> GuestWindowInfo? {
        windows.first { $0.bundle == bundleID && !excluded.contains($0.id) }
    }

    // MARK: Safe Command Emitters

    @discardableResult
    func launchApp(bundleID: String) -> Bool {
        guard Self.isValidBundleID(bundleID) else { return false }
        return enqueue(["action": "launch", "bundle": bundleID])
    }

    @discardableResult
    func openSharedApp(name: String) -> Bool {
        guard Self.isValidSharedAppName(name) else { return false }
        return enqueue(["action": "open_shared_app", "name": name])
    }

    @discardableResult
    func syncApps(name: String? = nil) -> Bool {
        if let name {
            guard Self.isValidSharedAppName(name) else { return false }
            return enqueue(["action": "sync_apps", "name": name])
        }
        return enqueue(["action": "sync_apps"])
    }

    @discardableResult
    func focusWindow(_ windowID: UInt32) -> Bool {
        guard windowID > 0 else { return false }
        return enqueue(["action": "focus", "id": windowID])
    }

    @discardableResult
    func resizeWindow(_ windowID: UInt32, width: Int, height: Int) -> Bool {
        guard windowID > 0 else { return false }
        let w = max(200, min(4096, width))
        let h = max(200, min(4096, height))
        return enqueue(["action": "resize", "id": windowID, "w": w, "h": h])
    }

    @discardableResult
    func closeWindow(_ windowID: UInt32) -> Bool {
        guard windowID > 0 else { return false }
        return enqueue(["action": "close", "id": windowID])
    }

    @discardableResult
    func sendMouse(windowID: UInt32, x: Double, y: Double, event: String, button: Int = 0) -> Bool {
        guard windowID > 0 else { return false }
        let safeEvent: String
        switch event {
        case "down", "up", "drag", "move": safeEvent = event
        default: return false
        }
        return enqueue([
            "action": "mouse",
            "id": windowID,
            "x": Int(x.rounded()),
            "y": Int(y.rounded()),
            "event": safeEvent,
            "button": button == 1 ? 1 : 0,
        ])
    }

    @discardableResult
    func sendScroll(windowID: UInt32, x: Double, y: Double, dx: Int, dy: Int) -> Bool {
        guard windowID > 0 else { return false }
        return enqueue([
            "action": "scroll",
            "id": windowID,
            "x": Int(x.rounded()),
            "y": Int(y.rounded()),
            "dx": dx,
            "dy": dy,
        ])
    }

    @discardableResult
    func sendKey(windowID: UInt32, keyCode: Int, down: Bool, modifiers: UInt64 = 0) -> Bool {
        guard windowID > 0, (0...127).contains(keyCode) else { return false }
        return enqueue([
            "action": "key",
            "id": windowID,
            "keycode": keyCode,
            "down": down,
            "modifiers": modifiers,
        ])
    }

    // MARK: Internals

    private static func isValidBundleID(_ bundle: String) -> Bool {
        guard !bundle.isEmpty, bundle.utf8.count <= 128, !bundle.contains("..") else { return false }
        return bundle.unicodeScalars.allSatisfy { scalar in
            let v = scalar.value
            return (v >= 0x41 && v <= 0x5A) || (v >= 0x61 && v <= 0x7A) || (v >= 0x30 && v <= 0x39) ||
                v == 0x2E || v == 0x5F || v == 0x2D
        }
    }

    private static func isValidSharedAppName(_ name: String) -> Bool {
        let utf8Count = name.utf8.count
        guard (5...128).contains(utf8Count),
              name.hasSuffix(".app"),
              !name.hasPrefix("."),
              !name.contains("/"),
              !name.contains("\\"),
              !name.contains("..") else {
            return false
        }
        return name.unicodeScalars.allSatisfy { scalar in
            let v = scalar.value
            return v >= 0x20 && v != 0x7F
        }
    }

    private func enqueue(_ object: [String: Any]) -> Bool {
        guard let data = try? JSONSerialization.data(withJSONObject: object, options: []),
              let json = String(data: data, encoding: .utf8) else {
            return false
        }
        return henge_share_windows_enqueue(json) == 0
    }

    private func pushWatchToEngine() {
        let ids = Array(watchedWindowIDs.prefix(8)).sorted()
        if ids.isEmpty {
            henge_share_windows_set_watch(nil, 0, 0, currentScale)
        } else {
            ids.withUnsafeBufferPointer { ptr in
                henge_share_windows_set_watch(ptr.baseAddress, ptr.count, currentFPS, currentScale)
            }
        }
    }

    private func startPolling() {
        catalogTask?.cancel()
        catalogTask = Task { [weak self] in
            var buf = [CChar](repeating: 0, count: 65536)
            while !Task.isCancelled {
                guard let self else { return }
                if henge_vm_state() != 1 {
                    self.agentConnected = false
                    try? await Task.sleep(nanoseconds: 1_000_000_000)
                    continue
                }
                self.agentConnected = Sharing.helperRunning
                var gen: UInt64 = 0
                let len = henge_share_windows_catalog(&buf, buf.count, &gen)
                if len > 0 {
                    if gen != self.catalogGen {
                        self.catalogGen = gen
                        let data = Data(bytes: buf, count: Int(len))
                        if let parsed = try? JSONDecoder().decode(GuestWindowCatalogPayload.self, from: data) {
                            self.screenRecordingGranted = parsed.screenRecording ?? false
                            self.accessibilityGranted = parsed.accessibility ?? false
                            self.windows = parsed.windows ?? []
                            self.apps = parsed.apps ?? []
                        }
                    }
                } else if !self.windows.isEmpty || !self.apps.isEmpty {
                    // Catalog expired (agent stopped or VM sleeping).
                    self.windows = []
                    self.apps = []
                    self.screenRecordingGranted = false
                    self.accessibilityGranted = false
                    self.catalogGen = 0
                }
                let catalogIntervalNs: UInt64 = self.watchedWindowIDs.isEmpty ? 2_500_000_000 : 1_000_000_000
                try? await Task.sleep(nanoseconds: catalogIntervalNs)
            }
        }
        ensureFramePolling()
    }

    private func ensureFramePolling() {
        guard vmRunning, frameTask == nil, !watchedWindowIDs.isEmpty, currentFPS > 0 else { return }
        let taskID = UUID()
        frameTaskID = taskID
        frameTask = Task.detached(priority: .userInitiated) { [weak self] in
            let maxFrameBytes = 2 * 1024 * 1024
            var buf = [UInt8](repeating: 0, count: maxFrameBytes)
            var idlePollRounds = 0
            while !Task.isCancelled {
                guard let self else { return }
                let snapshot = await MainActor.run { () -> ([UInt32], UInt32, [UInt32: UInt64], Bool) in
                    (Array(self.watchedWindowIDs), self.currentFPS, self.lastFrameSeq, self.frameTaskID == taskID)
                }
                let (ids, fps, prevSeqs, stillCurrent) = snapshot
                if !stillCurrent { return }
                if ids.isEmpty || fps == 0 || henge_vm_state() != 1 {
                    await MainActor.run {
                        if self.frameTaskID == taskID {
                            self.frameTask = nil
                            self.frameTaskID = nil
                        }
                    }
                    return
                }
                var updates: [(UInt32, UIImage, CGSize, UInt64)] = []
                for wid in ids {
                    var w: UInt32 = 0
                    var h: UInt32 = 0
                    var seq: UInt64 = 0
                    let n = henge_share_windows_frame(wid, &buf, buf.count, &w, &h, &seq)
                    if n > 0 && seq != prevSeqs[wid] {
                        let data = Data(bytes: buf, count: Int(n))
                        if let image = UIImage(data: data) {
                            updates.append((wid, image, CGSize(width: CGFloat(w), height: CGFloat(h)), seq))
                        }
                    }
                }
                if !updates.isEmpty {
                    idlePollRounds = 0
                    await MainActor.run {
                        guard self.frameTaskID == taskID else { return }
                        for (wid, image, size, seq) in updates {
                            guard self.watchedWindowIDs.contains(wid) else { continue }
                            self.lastFrameSeq[wid] = seq
                            self.frames[wid] = image
                            self.frameSizes[wid] = size
                        }
                    }
                } else {
                    idlePollRounds = min(idlePollRounds + 1, 12)
                }
                let baseMs = max(16, 1000 / max(1, min(30, Int(fps))))
                let delayMs: UInt64 = idlePollRounds > 4 ? min(UInt64(baseMs) * UInt64(min(idlePollRounds - 3, 4)), 200) : UInt64(baseMs)
                try? await Task.sleep(nanoseconds: delayMs * 1_000_000)
            }
            await MainActor.run { [weak self] in
                if self?.frameTaskID == taskID {
                    self?.frameTask = nil
                    self?.frameTaskID = nil
                }
            }
        }
    }
}

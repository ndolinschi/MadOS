// SPDX-License-Identifier: GPL-2.0-or-later
import SwiftUI

/// Coordinates shared resources across the single macOS VM and any detached iPadOS app window scenes.
@MainActor
final class VMResourceManager: ObservableObject {
    static let shared = VMResourceManager()

    @Published private(set) var currentFPS: UInt32 = 0
    @Published private(set) var balloonTargetMB: UInt64 = 0
    @Published private(set) var balloonActualMB: Int = 0
    @Published private(set) var balloonAvailable = false
    @Published private(set) var captureScale: UInt32 = 1
    @Published private(set) var thermalState: ProcessInfo.ThermalState = ProcessInfo.processInfo.thermalState
    @Published private(set) var vmRAMMB: UInt64 = 0

    /// Invoked when the last visible MadOS scene (main desktop or detached app window) enters background.
    var onAllScenesBackgrounded: (() -> Void)?
    /// Invoked when any MadOS scene becomes active again after all scenes were backgrounded.
    var onAnySceneBecameActive: (() -> Void)?

    private var vmRunning = false
    private var mainScenePhase: ScenePhase = .active
    private var detachedScenePhases: [UUID: ScenePhase] = [:]
    private var wasAllBackgrounded = false
    private var lastInteraction = Date()
    private var lastAppliedBalloonMB: Int64 = -1
    private var loopTask: Task<Void, Never>?

    private init() {}

    var activeSceneCount: Int {
        (mainScenePhase == .active ? 1 : 0) + detachedScenePhases.values.filter { $0 == .active }.count
    }

    var visibleSceneCount: Int {
        (mainScenePhase != .background ? 1 : 0) + detachedScenePhases.values.filter { $0 != .background }.count
    }

    var detachedSceneCount: Int {
        detachedScenePhases.count
    }

    func setVMRunning(ramMB: UInt64) {
        vmRunning = true
        vmRAMMB = ramMB
        wasAllBackgrounded = false
        lastInteraction = Date()
        lastAppliedBalloonMB = -1
        GuestWindowManager.shared.setVMRunning(true)
        startLoop()
        recomputeNow()
    }

    func setVMStopped() {
        vmRunning = false
        loopTask?.cancel()
        loopTask = nil
        vmRAMMB = 0
        wasAllBackgrounded = false
        onAllScenesBackgrounded = nil
        onAnySceneBecameActive = nil
        currentFPS = 0
        balloonTargetMB = 0
        balloonActualMB = 0
        balloonAvailable = false
        captureScale = 1
        lastAppliedBalloonMB = -1
        GuestWindowManager.shared.setVMRunning(false)
    }

    func setMainScenePhase(_ phase: ScenePhase) {
        mainScenePhase = phase
        if phase == .active { lastInteraction = Date() }
        handleSceneTransition()
        recomputeNow()
    }

    func setDetachedScenePhase(id: UUID, phase: ScenePhase) {
        detachedScenePhases[id] = phase
        if phase == .active { lastInteraction = Date() }
        handleSceneTransition()
        recomputeNow()
    }

    func removeDetachedScene(id: UUID) {
        detachedScenePhases.removeValue(forKey: id)
        handleSceneTransition()
        recomputeNow()
    }

    func noteInteraction() {
        lastInteraction = Date()
        if currentFPS < 10 || balloonTargetMB > 0 {
            recomputeNow()
        }
    }

    private func handleSceneTransition() {
        guard vmRunning else { return }
        if visibleSceneCount == 0 && !wasAllBackgrounded {
            wasAllBackgrounded = true
            onAllScenesBackgrounded?()
        } else if activeSceneCount > 0 && wasAllBackgrounded {
            wasAllBackgrounded = false
            onAnySceneBecameActive?()
        }
    }

    func recomputeNow() {
        let heat = ProcessInfo.processInfo.thermalState
        thermalState = heat
        guard vmRunning, vmRAMMB > 0 else { return }

        let availBytes = henge_available_memory()
        let hostAvailMB = availBytes > 0 ? UInt64(availBytes >> 20) : 0
        let idleSec = UInt32(max(0, Int(Date().timeIntervalSince(lastInteraction))))
        let thermalLevel: Int32
        switch heat {
        case .nominal: thermalLevel = 0
        case .fair: thermalLevel = 1
        case .serious: thermalLevel = 2
        case .critical: thermalLevel = 3
        @unknown default: thermalLevel = 1
        }
        let watched = Int32(GuestWindowManager.shared.watchedWindowIDs.count)

        var outFPS: UInt32 = 0
        var outBalloonMB: UInt64 = 0
        var outScale: UInt32 = 1
        henge_vm_compute_resources(
            vmRAMMB,
            hostAvailMB,
            Int32(activeSceneCount),
            Int32(visibleSceneCount),
            watched,
            idleSec,
            thermalLevel,
            &outFPS,
            &outBalloonMB,
            &outScale
        )

        currentFPS = outFPS
        balloonTargetMB = outBalloonMB
        captureScale = outScale
        GuestWindowManager.shared.updateStreamConfig(fps: outFPS, scale: outScale)

        let wantBalloon = Int64(outBalloonMB)
        if henge_vm_state() == 1 && (wantBalloon != lastAppliedBalloonMB || !balloonAvailable) {
            let actual = henge_vm_balloon(Int(wantBalloon))
            if actual >= 0 {
                balloonAvailable = true
                balloonActualMB = actual
                lastAppliedBalloonMB = wantBalloon
            } else {
                balloonAvailable = false
                balloonActualMB = 0
            }
        }
    }

    private func startLoop() {
        loopTask?.cancel()
        loopTask = Task { [weak self] in
            while !Task.isCancelled {
                try? await Task.sleep(nanoseconds: 2_000_000_000)
                guard !Task.isCancelled, let self else { return }
                self.recomputeNow()
            }
        }
    }
}

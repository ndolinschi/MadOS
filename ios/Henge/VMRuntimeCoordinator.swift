// SPDX-License-Identifier: GPL-2.0-or-later
import Combine
import Foundation
import UIKit

struct PendingCoherenceApp: Equatable {
    let bundleFileName: String
    let bundleID: String
    let appName: String
}

/// Shared VM lifecycle coordinator supporting both full Desktop sessions and headless Coherence windows.
@MainActor
final class VMRuntimeCoordinator: ObservableObject {
    static let shared = VMRuntimeCoordinator()

    enum Phase: Equatable {
        case idle
        case resuming
        case booting
        case running
        case stopping
        case failed(String)
    }

    @Published private(set) var phase: Phase = .idle
    @Published private(set) var activeMac: VirtualMac?
    @Published private(set) var isHeadless: Bool = false
    @Published private(set) var statusDetail: String = ""
    @Published private(set) var bootRAM: UInt64 = 0
    @Published private(set) var cpus: Int = 1
    @Published private(set) var pendingCoherenceApps: [PendingCoherenceApp] = []

    private var monitorTask: Task<Void, Never>?
    private var startTask: Task<Bool, Never>?
    private var dispatchedAppKeys: Set<String> = []

    private init() {}

    func preferredMac() -> VirtualMac? {
        Machines.shared.all.max(by: { ($0.lastUsed ?? $0.added) < ($1.lastUsed ?? $1.added) })
    }

    var isVMRunning: Bool {
        henge_vm_state() == 1
    }

    func attachDesktopView() {
        isHeadless = false
    }

    func noteExternalDesktopBoot(mac: VirtualMac, ram: UInt64, cpus: Int) {
        activeMac = mac
        isHeadless = false
        bootRAM = ram
        self.cpus = cpus
        phase = .running
        statusDetail = pendingCoherenceApps.isEmpty ? "macOS running" : "Waiting for henge-agent..."
        GuestWindowManager.shared.setVMRunning(true)
        startMonitor()
    }

    func noteDesktopDetachedIfActive() {
        if henge_vm_state() == 1 {
            isHeadless = true
        }
    }

    func clearPendingApps() {
        pendingCoherenceApps.removeAll()
        dispatchedAppKeys.removeAll()
    }

    func enqueueCoherenceApp(bundleFileName: String, bundleID: String, appName: String) {
        let item = PendingCoherenceApp(bundleFileName: bundleFileName, bundleID: bundleID, appName: appName)
        if !pendingCoherenceApps.contains(item) {
            pendingCoherenceApps.append(item)
        }
        if Sharing.helperRunning {
            dispatchPendingAppsIfReady()
        }
    }

    func launchCoherenceApp(_ app: MacApp) -> GuestAppWindowRequest? {
        guard let mac = preferredMac() else {
            return nil
        }
        let fileName = app.url.lastPathComponent
        enqueueCoherenceApp(bundleFileName: fileName, bundleID: app.identifier, appName: app.name)
        statusDetail = isVMRunning ? "Syncing \(app.name) to macOS disk..." : "Preparing macOS for \(app.name)..."
        Task {
            _ = await ensureRunning(mac: mac, headless: true)
        }
        return GuestAppWindowRequest(windowID: 0, bundleID: app.identifier, appName: app.name, title: "")
    }

    func ensureRunning(mac: VirtualMac, headless: Bool) async -> Bool {
        if henge_vm_state() == 1 && activeMac?.id == mac.id {
            if !headless && isHeadless {
                isHeadless = false
            }
            return true
        }
        if let existing = startTask {
            let ok = await existing.value
            if ok && !headless {
                isHeadless = false
            }
            return ok
        }
        let task = Task<Bool, Never> { @MainActor in
            await performStart(mac: mac, headless: headless)
        }
        startTask = task
        let result = await task.value
        startTask = nil
        return result
    }

    func stopVM() {
        clearPendingApps()
        let st = henge_vm_state()
        if st == 1 || st == 4 {
            phase = .stopping
            statusDetail = "Stopping macOS..."
            henge_vm_stop()
        } else {
            phase = .idle
            activeMac = nil
            isHeadless = false
            statusDetail = ""
            bootRAM = 0
        }
    }

    private func performStart(mac: VirtualMac, headless: Bool) async -> Bool {
        while henge_vm_state() == 3 && !Task.isCancelled {
            try? await Task.sleep(nanoseconds: 100_000_000)
        }
        guard !Task.isCancelled else { return false }

        if henge_tl_ran_program() != 0 {
            let msg = "A translation-layer app already ran in this launch. Close and reopen MadOS to start macOS."
            phase = .failed(msg)
            statusDetail = msg
            return false
        }

        let storedCPUs = UserDefaults.standard.object(forKey: "henge.cpus") as? Int ?? 4
        let chosenCPUs = max(1, min(8, storedCPUs))
        let ram = GuestMemory.prepare(mac)
        HengeLog.log("coordinator", "available memory \(henge_available_memory() >> 20) MB (headless=\(headless))")
        guard ram >= 1024 else {
            let msg = "There is not room for this Mac's memory: it needs a few GB of free storage."
            phase = .failed(msg)
            statusDetail = msg
            return false
        }

        var buffer = [CChar](repeating: 0, count: 256)
        JITBootstrap.releaseLingeringDebugger()
        Sharing.prepare()
        EngineTuning.apply()
        if headless {
            henge_vm_set_display_layer(nil)
        }
        henge_vm_set_display(UInt32(mac.screen.width), UInt32(mac.screen.height))
        if mac.isRetina {
            henge_vm_set_display_mm(UInt32(Device.retinaMM.width), UInt32(Device.retinaMM.height))
        } else {
            henge_vm_set_display_mm(0, 0)
        }
        henge_vm_set_account_compat(AccountCompatibility.engineFlag)
        if mac.reportHostIdentity != true {
            henge_vm_set_hardware_identity(
                mac.resolvedChipName,
                mac.resolvedProductName,
                mac.resolvedModelID,
                mac.resolvedBoardID,
                mac.resolvedSerial,
                mac.resolvedMacAddress,
                mac.resolvedMLB
            )
        }
        if mac.reportHostIdentity == true {
            let modelID = Device.snappedModelIdentifier(forOS: mac.osName)
            henge_vm_set_identity(
                Device.chipName,
                Device.marketingName,
                mac.reportHostModelID == true ? modelID : nil
            )
        } else {
            henge_vm_set_identity(nil, nil, nil)
        }

        var rc: Int32 = -1
        if InstantResume.enabled, let at = InstantResume.saved(for: mac, ramMB: ram, cpus: chosenCPUs) {
            phase = .resuming
            statusDetail = "Resuming macOS via Instant Resume..."
            HengeLog.log("resume", "picking up the Mac saved \(Int(Date().timeIntervalSince(at))) s ago")
            let t0 = Date()
            rc = henge_vm_resume(
                mac.rom.path,
                mac.disk.path,
                mac.aux.path,
                mac.ecid,
                mac.seed,
                ram,
                Int32(chosenCPUs),
                InstantResume.file(for: mac).path,
                InstantResume.ident(for: mac, ramMB: ram, cpus: chosenCPUs),
                &buffer,
                buffer.count
            )
            if rc == 0 {
                HengeLog.log("resume", String(format: "resumed in %.1f s", Date().timeIntervalSince(t0)))
            } else {
                HengeLog.log("resume", "could not resume (\(String(cString: buffer))); starting it from cold")
                buffer = [CChar](repeating: 0, count: 256)
            }
        }
        InstantResume.discard(for: mac)
        if rc != 0 {
            phase = .booting
            statusDetail = "Starting macOS in background..."
            rc = henge_vm_boot(
                mac.rom.path,
                mac.disk.path,
                mac.aux.path,
                mac.ecid,
                mac.seed,
                ram,
                Int32(chosenCPUs),
                &buffer,
                buffer.count
            )
        }
        if rc != 0 {
            let reason = String(cString: buffer)
            let msg = reason.isEmpty ? "Could not start macOS." : reason
            phase = .failed(msg)
            statusDetail = msg
            return false
        }

        activeMac = mac
        isHeadless = headless
        bootRAM = ram
        cpus = chosenCPUs
        phase = .running
        statusDetail = pendingCoherenceApps.isEmpty ? "macOS running" : "Waiting for henge-agent..."
        UIApplication.shared.isIdleTimerDisabled = true
        VMResourceManager.shared.setVMRunning(ramMB: ram)
        GuestWindowManager.shared.setVMRunning(true)
        VMResourceManager.shared.onAllScenesBackgrounded = {
            if self.bootRAM > 0 {
                InstantResume.suspend(mac, ramMB: self.bootRAM, cpus: self.cpus)
            }
        }
        VMResourceManager.shared.onAnySceneBecameActive = {
            InstantResume.cameBack(mac)
        }

        var used = mac
        used.lastUsed = Date()
        Machines.shared.update(used)
        startMonitor()
        return true
    }

    private func startMonitor() {
        monitorTask?.cancel()
        monitorTask = Task { @MainActor in
            while !Task.isCancelled {
                let st = henge_vm_state()
                if st == 2 || st == 0 {
                    VMResourceManager.shared.setVMStopped()
                    GuestWindowManager.shared.setVMRunning(false)
                    UIApplication.shared.isIdleTimerDisabled = false
                    activeMac = nil
                    isHeadless = false
                    bootRAM = 0
                    clearPendingApps()
                    phase = .idle
                    statusDetail = ""
                    break
                }
                if st == 1 && Sharing.helperRunning {
                    dispatchPendingAppsIfReady()
                }
                try? await Task.sleep(nanoseconds: 500_000_000)
            }
        }
    }

    private func dispatchPendingAppsIfReady() {
        guard !pendingCoherenceApps.isEmpty else { return }
        let items = pendingCoherenceApps
        for item in items {
            let key = item.bundleFileName + "|" + item.bundleID
            guard !dispatchedAppKeys.contains(key) else { continue }
            dispatchedAppKeys.insert(key)
            if item.bundleFileName.lowercased().hasSuffix(".app") {
                statusDetail = "Syncing \(item.appName) to ~/Applications/MadOS..."
                _ = GuestWindowManager.shared.syncApps(name: item.bundleFileName)
                _ = GuestWindowManager.shared.openSharedApp(name: item.bundleFileName)
            } else if !item.bundleID.isEmpty {
                statusDetail = "Opening \(item.appName)..."
                _ = GuestWindowManager.shared.launchApp(bundleID: item.bundleID)
            }
        }
    }
}

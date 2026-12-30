// SPDX-License-Identifier: GPL-2.0-or-later
import Combine
import Foundation
import Security
import UIKit

@objc private protocol WorkerNSExtensionClassShim {
    @objc(extensionWithIdentifier:error:)
    func `extension`(withIdentifier identifier: String) throws -> AnyObject
}

@objc private protocol WorkerNSExtensionShim {
    @objc(beginExtensionRequestWithInputItems:completion:)
    func beginExtensionRequest(withInputItems items: [Any], completion: @escaping (NSUUID?) -> Void)
    @objc(pidForRequestIdentifier:)
    func pid(forRequestIdentifier identifier: NSUUID) -> Int32
    @objc(setRequestCompletionBlock:)
    func setRequestCompletionBlock(_ block: @escaping (NSUUID?, [Any]?) -> Void)
    @objc(setRequestCancellationBlock:)
    func setRequestCancellationBlock(_ block: @escaping (NSUUID?, NSError?) -> Void)
    @objc(setRequestInterruptionBlock:)
    func setRequestInterruptionBlock(_ block: @escaping (NSUUID?) -> Void)
}

/// Host client for the opt-in MadOSAppWorker.appex NSExtension isolation prototype.
/// Uses an ephemeral 127.0.0.1 TCP socket authenticated with a per-session 256-bit hex token.
@MainActor
final class AppWorkerClient: ObservableObject {
    static let shared = AppWorkerClient()
    static let extensionFile = "MadOSAppWorker.appex"

    @Published private(set) var isRunning = false
    @Published private(set) var isBenchmarking = false
    @Published private(set) var workerPID: Int32 = 0
    @Published private(set) var pidHistory: [Int32] = []
    @Published private(set) var statusText = "Idle"
    @Published private(set) var probe: AppWorkerProbeReport?
    @Published private(set) var jitReport: AppWorkerJITReport?
    @Published private(set) var latestFrame: UIImage?
    @Published private(set) var currentFPS: Double = 0
    @Published private(set) var lastInputRTTMs: UInt64 = 0
    @Published private(set) var lastInputSummary: String = "none"
    @Published private(set) var tlOutputText: String = ""
    @Published private(set) var logs: [String] = []

    private var extensionObj: AnyObject?
    private var extensionShim: WorkerNSExtensionShim?
    private var listenFD: Int32 = -1
    private var connFD: Int32 = -1
    private var sessionToken: String = ""
    private var ioQueue = DispatchQueue(label: "dev.mados.workerclient.io")
    private let writeLock = NSLock()
    private var frameCountWindow = 0
    private var fpsWindowStart = Date()
    private var stoppedByUser = false

    private init() {}

    static var extensionIdentifier: String? {
        guard let url = Bundle.main.builtInPlugInsURL?.appendingPathComponent(extensionFile) else { return nil }
        return Bundle(url: url)?.bundleIdentifier
    }

    var isEmbedded: Bool {
        Self.extensionIdentifier != nil
    }

    func appendLog(_ line: String) {
        let stamp = String(format: "%.1fs", ProcessInfo.processInfo.systemUptime.truncatingRemainder(dividingBy: 10000))
        let entry = "[\(stamp)] \(line)"
        logs.append(entry)
        if logs.count > 120 {
            logs.removeFirst(logs.count - 120)
        }
        HengeLog.log("worker", line)
    }

    func startWorker(screenWidth: Double = 600, screenHeight: Double = 400, screenScale: Double = 2.0) {
        stopWorker()
        guard let identifier = Self.extensionIdentifier else {
            statusText = "MadOSAppWorker.appex is not embedded in this build."
            appendLog("extension missing (default 2-App-ID build)")
            return
        }
        if NSClassFromString("NSExtension") == nil {
            dlopen("/System/Library/Frameworks/ExtensionFoundation.framework/ExtensionFoundation", RTLD_NOW)
        }
        guard let extClass = NSClassFromString("NSExtension") else {
            statusText = "NSExtension API unavailable."
            appendLog("NSExtension class missing")
            return
        }
        guard let token = Self.generateTokenHex(), let (srvFD, port) = Self.openLoopbackListener() else {
            statusText = "Failed to open authenticated loopback listener."
            appendLog("loopback listener setup failed")
            return
        }
        stoppedByUser = false
        listenFD = srvFD
        sessionToken = token
        statusText = "Starting worker..."
        appendLog("spawning \(identifier) via loopback 127.0.0.1:\(port)")

        let factory = unsafeBitCast(extClass as AnyObject, to: WorkerNSExtensionClassShim.self)
        let found: AnyObject
        do {
            found = try factory.extension(withIdentifier: identifier)
        } catch {
            close(srvFD)
            listenFD = -1
            statusText = "Could not create extension: \(error.localizedDescription)"
            appendLog("extension lookup error: \(error.localizedDescription)")
            return
        }

        let shim = unsafeBitCast(found, to: WorkerNSExtensionShim.self)
        extensionObj = found
        extensionShim = shim

        shim.setRequestCompletionBlock { [weak self] _, _ in
            DispatchQueue.main.async {
                guard let self else { return }
                self.appendLog("worker request completed")
                self.cleanupConnection(keepStatus: self.stoppedByUser)
            }
        }
        shim.setRequestCancellationBlock { [weak self] _, err in
            let msg = err?.localizedDescription ?? "cancelled"
            DispatchQueue.main.async {
                self?.appendLog("worker cancelled: \(msg)")
                self?.cleanupConnection(keepStatus: false)
            }
        }
        shim.setRequestInterruptionBlock { [weak self] _ in
            DispatchQueue.main.async {
                self?.appendLog("worker interrupted")
                self?.cleanupConnection(keepStatus: false)
            }
        }

        let cfg = AppWorkerLaunchConfig(
            port: port,
            token: token,
            screenWidth: screenWidth,
            screenHeight: screenHeight,
            screenScale: screenScale,
            tlAllowed: MacAppsFeature.isAllowed,
            browserTrust: MacAppsFeature.browserTrustAllowed
        )
        guard let cfgData = try? JSONEncoder().encode(cfg) else {
            cleanupConnection(keepStatus: false)
            return
        }
        let item = NSExtensionItem()
        item.userInfo = [AppWorkerLaunchConfig.itemKey: cfgData]
        shim.beginExtensionRequest(withInputItems: [item]) { [weak self] uuid in
            DispatchQueue.main.async {
                guard let self else { return }
                guard let uuid else {
                    self.statusText = "Worker failed to start."
                    self.appendLog("beginExtensionRequest returned nil uuid")
                    self.cleanupConnection(keepStatus: false)
                    return
                }
                let pid = shim.pid(forRequestIdentifier: uuid)
                self.workerPID = pid
                if pid > 0 && !self.pidHistory.contains(pid) {
                    self.pidHistory.append(pid)
                }
                self.appendLog("spawned worker pid=\(pid)")
            }
        }

        ioQueue.async { [weak self] in
            self?.acceptAndReadLoop(listenFD: srvFD, expectedToken: token)
        }
    }

    func stopWorker() {
        stoppedByUser = true
        if connFD >= 0 {
            _ = sendFrameRaw(type: UInt16(HV_WORKER_MSG_STOP.rawValue), payload: Data())
        }
        cleanupConnection(keepStatus: true)
        statusText = "Stopped"
    }

    func restartWorker() {
        appendLog("restarting worker to verify new PID without restarting MadOS")
        stopWorker()
        DispatchQueue.main.asyncAfter(deadline: .now() + 0.3) { [weak self] in
            self?.startWorker()
        }
    }

    func runMemoryProbe() {
        guard connFD >= 0 else { return }
        _ = sendFrameRaw(type: UInt16(HV_WORKER_MSG_PROBE_REQ.rawValue), payload: Data())
        appendLog("requested memory/VAS probe")
    }

    func testJITAttach() {
        guard connFD >= 0, workerPID > 0 else {
            appendLog("start worker before testing JIT attach")
            return
        }
        guard let pairing = try? JITPairingFileStore.data() else {
            appendLog("no pairing file in Keychain; pair Built-in StikJIT first or attach StikDebug to PID \(workerPID)")
            _ = sendFrameRaw(type: UInt16(HV_WORKER_MSG_JIT_ATTACHED.rawValue), payload: Data())
            return
        }
        guard let script = JITBootstrap.scriptBase64 else {
            appendLog("henge-jit.js missing")
            return
        }
        let targetPID = workerPID
        appendLog("asking HengeJITHelper to attach to worker PID \(targetPID)")
        _ = sendFrameRaw(type: UInt16(HV_WORKER_MSG_JIT_ATTACHED.rawValue), payload: Data())
        RemotePairingPortDiscovery.resolve { [weak self] port in
            HengeBuiltInJIT.send(
                .enable(targetPID: targetPID, pairingData: pairing, scriptBase64: script, rsdPort: port),
                started: {
                    Task { @MainActor in
                        self?.appendLog("HengeJITHelper started for worker PID \(targetPID)")
                    }
                },
                completion: { result in
                    Task { @MainActor in
                        switch result {
                        case .success(let resp):
                            self?.appendLog("HengeJITHelper result: ok=\(resp.success) msg=\(resp.message)")
                        case .failure(let err):
                            self?.appendLog("HengeJITHelper error: \(err.localizedDescription)")
                        }
                    }
                }
            )
        }
    }

    func startFrameBenchmark() {
        guard connFD >= 0 else { return }
        frameCountWindow = 0
        fpsWindowStart = Date()
        isBenchmarking = true
        _ = sendFrameRaw(type: UInt16(HV_WORKER_MSG_BENCH_START.rawValue), payload: Data())
        appendLog("started frame/input benchmark")
    }

    func stopFrameBenchmark() {
        guard connFD >= 0 else { return }
        isBenchmarking = false
        currentFPS = 0
        _ = sendFrameRaw(type: UInt16(HV_WORKER_MSG_BENCH_STOP.rawValue), payload: Data())
        appendLog("stopped frame/input benchmark")
    }

    func sendInput(kind: Int32, x: Double, y: Double, keycode: Int32 = 0, modifiers: UInt64 = 0) {
        guard connFD >= 0 else { return }
        let nowMs = Self.monotonicMs()
        let ev = AppWorkerInputEvent(kind: kind, x: x, y: y, keycode: keycode, modifiers: modifiers, sentAtMs: nowMs)
        guard let data = try? JSONEncoder().encode(ev) else { return }
        _ = sendFrameRaw(type: UInt16(HV_WORKER_MSG_INPUT.rawValue), payload: data)
    }

    func runInstalledAppInWorker(_ app: MacApp) {
        guard connFD >= 0 else { return }
        guard MacAppsFeature.isAllowed else {
            appendLog("enable Apps Mode consent before running tl/ app in worker")
            return
        }
        let req = AppWorkerRunRequest(
            path: app.canOpenWindowed ? app.url.path : app.executable,
            appName: app.name,
            isWindowed: app.canOpenWindowed
        )
        guard let data = try? JSONEncoder().encode(req) else { return }
        _ = sendFrameRaw(type: UInt16(HV_WORKER_MSG_RUN_TL.rawValue), payload: data)
        appendLog("sent RUN_TL for \(app.name) (windowed=\(app.canOpenWindowed))")
    }

    private func acceptAndReadLoop(listenFD: Int32, expectedToken: String) {
        var tv = timeval(tv_sec: 15, tv_usec: 0)
        setsockopt(listenFD, SOL_SOCKET, SO_RCVTIMEO, &tv, socklen_t(MemoryLayout<timeval>.size))
        let accepted = accept(listenFD, nil, nil)
        close(listenFD)
        DispatchQueue.main.async {
            if self.listenFD == listenFD { self.listenFD = -1 }
        }
        guard accepted >= 0 else {
            DispatchQueue.main.async {
                self.appendLog("timed out waiting for worker connection")
                self.cleanupConnection(keepStatus: false)
            }
            return
        }
        var yes: Int32 = 1
        setsockopt(accepted, SOL_SOCKET, SO_NOSIGPIPE, &yes, socklen_t(MemoryLayout<Int32>.size))
        var rtv = timeval(tv_sec: 30, tv_usec: 0)
        setsockopt(accepted, SOL_SOCKET, SO_RCVTIMEO, &rtv, socklen_t(MemoryLayout<timeval>.size))

        var hdr = [UInt8](repeating: 0, count: Int(HV_WORKER_HEADER_SIZE))
        guard Self.readAll(fd: accepted, into: &hdr, count: hdr.count),
              let (hType, hLen) = Self.decodeHeader(hdr),
              hType == UInt16(HV_WORKER_MSG_HELLO.rawValue) else {
            close(accepted)
            DispatchQueue.main.async {
                self.appendLog("rejected unauthenticated worker hello")
                self.cleanupConnection(keepStatus: false)
            }
            return
        }
        var helloBuf = [UInt8](repeating: 0, count: Int(hLen))
        guard hLen > 0,
              Self.readAll(fd: accepted, into: &helloBuf, count: helloBuf.count),
              let hello = try? JSONDecoder().decode(AppWorkerHello.self, from: Data(helloBuf)),
              hv_worker_ipc_token_equal(expectedToken, hello.token) != 0 else {
            close(accepted)
            DispatchQueue.main.async {
                self.appendLog("worker token verification failed")
                self.cleanupConnection(keepStatus: false)
            }
            return
        }

        // Remove receive timeout for long-lived idle sessions.
        var none = timeval(tv_sec: 0, tv_usec: 0)
        setsockopt(accepted, SOL_SOCKET, SO_RCVTIMEO, &none, socklen_t(MemoryLayout<timeval>.size))

        DispatchQueue.main.async {
            self.connFD = accepted
            self.isRunning = true
            self.workerPID = hello.pid
            if hello.pid > 0 && !self.pidHistory.contains(hello.pid) {
                self.pidHistory.append(hello.pid)
            }
            self.statusText = "Connected (PID \(hello.pid))"
            self.appendLog("authenticated worker PID \(hello.pid)")
        }

        while true {
            guard Self.readAll(fd: accepted, into: &hdr, count: hdr.count),
                  let (mType, mLen) = Self.decodeHeader(hdr) else {
                break
            }
            var payload = [UInt8](repeating: 0, count: Int(mLen))
            if mLen > 0 && !Self.readAll(fd: accepted, into: &payload, count: payload.count) {
                break
            }
            let data = Data(payload)
            DispatchQueue.main.async {
                self.handleIncoming(type: mType, payload: data)
            }
        }
        close(accepted)
        DispatchQueue.main.async {
            if self.connFD == accepted {
                self.connFD = -1
                self.cleanupConnection(keepStatus: self.stoppedByUser)
            }
        }
    }

    private func handleIncoming(type: UInt16, payload: Data) {
        switch UInt32(type) {
        case HV_WORKER_MSG_PROBE_RES.rawValue:
            if let rep = try? JSONDecoder().decode(AppWorkerProbeReport.self, from: payload) {
                probe = rep
                let availMB = rep.availableMemoryBytes >> 20
                appendLog("probe pid=\(rep.pid) avail=\(availMB)MB vas=\(rep.largestReservationGB)GB debugged=\(rep.csDebugged)")
            }
        case HV_WORKER_MSG_JIT_RES.rawValue:
            if let rep = try? JSONDecoder().decode(AppWorkerJITReport.self, from: payload) {
                jitReport = rep
                appendLog("jit pid=\(rep.pid) debugged=\(rep.csDebugged) prewarmed=\(rep.jitPrewarmed): \(rep.detail)")
            }
        case HV_WORKER_MSG_FRAME.rawValue:
            guard payload.count > 4 else { return }
            let metaLen = payload.withUnsafeBytes { raw -> Int in
                let b0 = UInt32(raw[0]) << 24
                let b1 = UInt32(raw[1]) << 16
                let b2 = UInt32(raw[2]) << 8
                let b3 = UInt32(raw[3])
                return Int(b0 | b1 | b2 | b3)
            }
            guard metaLen > 0, payload.count > 4 + metaLen else { return }
            let metaData = payload.subdata(in: 4..<(4 + metaLen))
            let jpegData = payload.subdata(in: (4 + metaLen)..<payload.count)
            guard let meta = try? JSONDecoder().decode(AppWorkerFrameMeta.self, from: metaData) else { return }
            let valid = jpegData.withUnsafeBytes { raw -> Bool in
                guard let base = raw.bindMemory(to: UInt8.self).baseAddress else { return false }
                return hv_worker_ipc_validate_frame(base, jpegData.count, meta.width, meta.height) != 0
            }
            guard valid, let img = UIImage(data: jpegData) else { return }
            latestFrame = img
            lastInputSummary = meta.lastInputSummary
            if meta.lastInputSentAtMs > 0 {
                let nowMs = Self.monotonicMs()
                if nowMs >= meta.lastInputSentAtMs {
                    lastInputRTTMs = nowMs - meta.lastInputSentAtMs
                }
            }
            frameCountWindow += 1
            let elapsed = Date().timeIntervalSince(fpsWindowStart)
            if elapsed >= 0.5 {
                currentFPS = Double(frameCountWindow) / elapsed
                frameCountWindow = 0
                fpsWindowStart = Date()
            }
        case HV_WORKER_MSG_TL_OUTPUT.rawValue:
            if let out = try? JSONDecoder().decode(AppWorkerTLOutput.self, from: payload) {
                let errPart = out.error.isEmpty ? "" : "\nerr: \(out.error)"
                tlOutputText = "exit \(out.exitCode)\n\(out.output)\(errPart)"
                appendLog("worker tl/ finished with exit \(out.exitCode)")
            }
        default:
            break
        }
    }

    private func cleanupConnection(keepStatus: Bool) {
        if listenFD >= 0 {
            close(listenFD)
            listenFD = -1
        }
        if connFD >= 0 {
            close(connFD)
            connFD = -1
        }
        isRunning = false
        isBenchmarking = false
        currentFPS = 0
        extensionObj = nil
        extensionShim = nil
        if !keepStatus {
            statusText = "Disconnected"
        }
    }

    private func sendFrameRaw(type: UInt16, payload: Data) -> Bool {
        guard connFD >= 0, payload.count <= Int(HV_WORKER_MAX_PAYLOAD) else { return false }
        var hdr = [UInt8](repeating: 0, count: Int(HV_WORKER_HEADER_SIZE))
        guard hv_worker_ipc_encode_header(type, 0, UInt32(payload.count), &hdr) == 0 else { return false }
        let fd = connFD
        writeLock.lock()
        defer { writeLock.unlock() }
        guard Self.writeAll(fd: fd, bytes: hdr) else { return false }
        if payload.isEmpty { return true }
        return payload.withUnsafeBytes { raw in
            guard let base = raw.baseAddress else { return false }
            return Self.writeAllPtr(fd: fd, ptr: base, count: payload.count)
        }
    }

    private static func decodeHeader(_ hdr: [UInt8]) -> (UInt16, UInt32)? {
        var t: UInt16 = 0
        var f: UInt32 = 0
        var l: UInt32 = 0
        let ok = hdr.withUnsafeBufferPointer { buf in
            hv_worker_ipc_decode_header(buf.baseAddress, &t, &f, &l) == 0
        }
        return ok ? (t, l) : nil
    }

    private static func openLoopbackListener() -> (Int32, UInt16)? {
        let fd = socket(AF_INET, SOCK_STREAM, 0)
        guard fd >= 0 else { return nil }
        var yes: Int32 = 1
        setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, socklen_t(MemoryLayout<Int32>.size))
        var addr = sockaddr_in()
        addr.sin_len = UInt8(MemoryLayout<sockaddr_in>.size)
        addr.sin_family = sa_family_t(AF_INET)
        addr.sin_port = 0
        inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr)
        let bindRC = withUnsafePointer(to: &addr) {
            $0.withMemoryRebound(to: sockaddr.self, capacity: 1) {
                bind(fd, $0, socklen_t(MemoryLayout<sockaddr_in>.size))
            }
        }
        guard bindRC == 0, listen(fd, 1) == 0 else {
            close(fd)
            return nil
        }
        var len = socklen_t(MemoryLayout<sockaddr_in>.size)
        let nameRC = withUnsafeMutablePointer(to: &addr) {
            $0.withMemoryRebound(to: sockaddr.self, capacity: 1) {
                getsockname(fd, $0, &len)
            }
        }
        guard nameRC == 0 else {
            close(fd)
            return nil
        }
        return (fd, UInt16(bigEndian: addr.sin_port))
    }

    private static func generateTokenHex() -> String? {
        var bytes = [UInt8](repeating: 0, count: 32)
        guard SecRandomCopyBytes(kSecRandomDefault, bytes.count, &bytes) == errSecSuccess else { return nil }
        return bytes.map { String(format: "%02x", $0) }.joined()
    }

    private static func monotonicMs() -> UInt64 {
        UInt64(max(0.0, ProcessInfo.processInfo.systemUptime * 1000.0))
    }

    private static func writeAll(fd: Int32, bytes: [UInt8]) -> Bool {
        bytes.withUnsafeBytes { raw in
            guard let base = raw.baseAddress else { return false }
            return writeAllPtr(fd: fd, ptr: base, count: bytes.count)
        }
    }

    private static func writeAllPtr(fd: Int32, ptr: UnsafeRawPointer, count: Int) -> Bool {
        var sent = 0
        while sent < count {
            let n = send(fd, ptr.advanced(by: sent), count - sent, 0)
            if n < 0 && errno == EINTR { continue }
            if n <= 0 { return false }
            sent += n
        }
        return true
    }

    private static func readAll(fd: Int32, into buf: inout [UInt8], count: Int) -> Bool {
        var got = 0
        while got < count {
            let n = buf.withUnsafeMutableBytes { raw -> Int in
                guard let base = raw.baseAddress else { return -1 }
                return recv(fd, base.advanced(by: got), count - got, 0)
            }
            if n < 0 && errno == EINTR { continue }
            if n <= 0 { return false }
            got += n
        }
        return true
    }
}

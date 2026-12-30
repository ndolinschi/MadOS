// SPDX-License-Identifier: GPL-2.0-or-later
import CoreGraphics
import Foundation
import ImageIO
import UniformTypeIdentifiers

/// Experimental NSExtension worker process for isolating tl/ runs, probing Jetsam limits,
/// testing TXM JIT attach by worker PID, and streaming JPEG frames over authenticated 127.0.0.1 loopback.
@objc(MadOSAppWorkerHandler)
final class MadOSAppWorkerHandler: NSObject, NSExtensionRequestHandling {
    private var context: NSExtensionContext?
    private var sockFD: Int32 = -1
    private var config: AppWorkerLaunchConfig?
    private let sendQueue = DispatchQueue(label: "dev.mados.worker.send")
    private let workQueue = DispatchQueue(label: "dev.mados.worker.work")
    private var benchTimer: DispatchSourceTimer?
    private var frameSeq: UInt64 = 0
    private var lastInputSentAtMs: UInt64 = 0
    private var lastInputSummary: String = "none"
    private var tlAppRunning = false
    private let stateLock = NSLock()
    private let writeLock = NSLock()
    private var finished = false

    func beginRequest(with context: NSExtensionContext) {
        self.context = context
        henge_ios_jit_install_trap_handler()

        guard let item = context.inputItems.first as? NSExtensionItem,
              let raw = item.userInfo?[AppWorkerLaunchConfig.itemKey] as? Data,
              let cfg = try? JSONDecoder().decode(AppWorkerLaunchConfig.self, from: raw),
              cfg.port > 0,
              cfg.token.count == Int(HV_WORKER_TOKEN_HEX_LEN) else {
            context.completeRequest(returningItems: nil, completionHandler: nil)
            return
        }
        self.config = cfg

        workQueue.async { [weak self] in
            self?.runSession(config: cfg)
        }
    }

    private func runSession(config: AppWorkerLaunchConfig) {
        guard let fd = connectLoopback(port: config.port) else {
            finish()
            return
        }
        sockFD = fd

        let hello = AppWorkerHello(token: config.token, pid: getpid())
        guard sendJSON(type: UInt16(HV_WORKER_MSG_HELLO.rawValue), value: hello) else {
            finish()
            return
        }

        var hdr = [UInt8](repeating: 0, count: Int(HV_WORKER_HEADER_SIZE))
        while !isFinished() {
            guard readAll(fd: fd, into: &hdr, count: hdr.count) else { break }
            var msgType: UInt16 = 0
            var flags: UInt32 = 0
            var payloadLen: UInt32 = 0
            let ok = hdr.withUnsafeBufferPointer { buf in
                hv_worker_ipc_decode_header(buf.baseAddress, &msgType, &flags, &payloadLen) == 0
            }
            guard ok else { break }

            var payload = [UInt8](repeating: 0, count: Int(payloadLen))
            if payloadLen > 0 {
                guard readAll(fd: fd, into: &payload, count: payload.count) else { break }
            }
            handleMessage(type: msgType, payload: Data(payload), config: config)
        }
        finish()
    }

    private func handleMessage(type: UInt16, payload: Data, config: AppWorkerLaunchConfig) {
        switch UInt32(type) {
        case HV_WORKER_MSG_PROBE_REQ.rawValue:
            let report = AppWorkerProbeReport(
                pid: getpid(),
                availableMemoryBytes: UInt64(mados_worker_available_memory()),
                largestReservationGB: mados_worker_largest_reservation_gb(),
                csDebugged: mados_worker_cs_debugged() != 0,
                increasedMemoryLimit: Self.hasEntitlement("com.apple.developer.kernel.increased-memory-limit"),
                extendedAddressing: Self.hasEntitlement("com.apple.developer.kernel.extended-virtual-addressing"),
                osVersion: ProcessInfo.processInfo.operatingSystemVersionString
            )
            _ = sendJSON(type: UInt16(HV_WORKER_MSG_PROBE_RES.rawValue), value: report)

        case HV_WORKER_MSG_JIT_ATTACHED.rawValue:
            henge_ios_jit_install_trap_handler()
            var debugged = mados_worker_cs_debugged() != 0
            var waited = 0
            while !debugged && waited < 100 && !isFinished() {
                usleep(100_000)
                debugged = mados_worker_cs_debugged() != 0
                waited += 1
            }
            var prewarmed = false
            let detail: String
            if debugged {
                prewarmed = henge_ios_jit_prewarm(64 * 1024 * 1024)
                detail = prewarmed
                    ? "TXM/JIT prewarmed 64 MB inside worker PID \(getpid())."
                    : "CS_DEBUGGED=true, but henge_ios_jit_prewarm(64 MB) returned false."
            } else {
                detail = "CS_DEBUGGED remained false after waiting 10 s on PID \(getpid())."
            }
            let report = AppWorkerJITReport(pid: getpid(), csDebugged: debugged, jitPrewarmed: prewarmed, detail: detail)
            _ = sendJSON(type: UInt16(HV_WORKER_MSG_JIT_RES.rawValue), value: report)

        case HV_WORKER_MSG_BENCH_START.rawValue:
            startBenchmarkTimer()

        case HV_WORKER_MSG_BENCH_STOP.rawValue:
            stopBenchmarkTimer()

        case HV_WORKER_MSG_INPUT.rawValue:
            guard let ev = try? JSONDecoder().decode(AppWorkerInputEvent.self, from: payload) else { return }
            var x = ev.x
            var y = ev.y
            var kc = ev.keycode
            let valid = hv_worker_ipc_clamp_input(ev.kind, &x, &y, &kc, 600, 400) != 0
            guard valid else { return }
            let summary = "kind=\(ev.kind) x=\(Int(x)) y=\(Int(y)) key=\(kc)"
            stateLock.lock()
            lastInputSentAtMs = ev.sentAtMs
            lastInputSummary = summary
            let runningApp = tlAppRunning
            stateLock.unlock()
            if runningApp {
                DispatchQueue.main.async {
                    if ev.kind == Int32(HV_WORKER_INPUT_KEY.rawValue) {
                        henge_tl_app_key(1, UInt16(kc), nil, UInt(ev.modifiers))
                        henge_tl_app_key(0, UInt16(kc), nil, UInt(ev.modifiers))
                    } else {
                        let nsType: Int32 = ev.kind == 1 ? 1 : (ev.kind == 2 ? 2 : (ev.kind == 4 ? 6 : 5))
                        henge_tl_app_mouse(nsType, x, 400.0 - y, 1, UInt(ev.modifiers))
                    }
                }
            }

        case HV_WORKER_MSG_RUN_TL.rawValue:
            guard config.tlAllowed else {
                let out = AppWorkerTLOutput(exitCode: -1, output: "", error: "tl/ is disabled by host consent gate.")
                _ = sendJSON(type: UInt16(HV_WORKER_MSG_TL_OUTPUT.rawValue), value: out)
                return
            }
            guard let req = try? JSONDecoder().decode(AppWorkerRunRequest.self, from: payload) else { return }
            henge_tl_set_gate(1, config.browserTrust ? 1 : 0)
            runTLRequest(req, config: config)

        case HV_WORKER_MSG_STOP.rawValue:
            finish()

        default:
            break
        }
    }

    private func runTLRequest(_ req: AppWorkerRunRequest, config: AppWorkerLaunchConfig) {
        if !req.isWindowed {
            let outPath = (NSTemporaryDirectory() as NSString).appendingPathComponent("worker-tl-out.txt")
            var err = [CChar](repeating: 0, count: 512)
            let rc = henge_tl_run(req.path, outPath, &err, err.count)
            let text = (try? String(contentsOfFile: outPath, encoding: .utf8)) ?? ""
            let msg = AppWorkerTLOutput(exitCode: rc, output: String(text.suffix(16000)), error: String(cString: err))
            _ = sendJSON(type: UInt16(HV_WORKER_MSG_TL_OUTPUT.rawValue), value: msg)
            return
        }
        DispatchQueue.main.async { [weak self] in
            guard let self else { return }
            var err = [CChar](repeating: 0, count: 512)
            henge_tl_app_set_screen(config.screenWidth, config.screenHeight, min(max(config.screenScale, 1.0), 2.0))
            if henge_tl_app_load(req.path, &err, err.count) != 0 {
                let msg = AppWorkerTLOutput(exitCode: -1, output: "", error: String(cString: err))
                _ = self.sendJSON(type: UInt16(HV_WORKER_MSG_TL_OUTPUT.rawValue), value: msg)
                return
            }
            self.stateLock.lock()
            self.tlAppRunning = true
            self.stateLock.unlock()
            henge_tl_app_run_soon { _ in }
            self.startBenchmarkTimer()
        }
    }

    private func startBenchmarkTimer() {
        stopBenchmarkTimer()
        let timer = DispatchSource.makeTimerSource(queue: sendQueue)
        timer.schedule(deadline: .now(), repeating: .milliseconds(50))
        timer.setEventHandler { [weak self] in
            self?.emitBenchmarkFrame()
        }
        benchTimer = timer
        timer.resume()
    }

    private func stopBenchmarkTimer() {
        benchTimer?.cancel()
        benchTimer = nil
    }

    private func emitBenchmarkFrame() {
        guard !isFinished() else { return }
        frameSeq &+= 1
        stateLock.lock()
        let ts = lastInputSentAtMs
        let summary = lastInputSummary
        let useApp = tlAppRunning
        stateLock.unlock()

        var jpegData: Data?
        var width: UInt32 = 600
        var height: UInt32 = 400

        if useApp {
            let cap = Int(HV_WORKER_MAX_PAYLOAD) - 4096
            var buf = [UInt8](repeating: 0, count: cap)
            var outLen = 0
            var outW: Double = 0
            var outH: Double = 0
            let rc = DispatchQueue.main.sync {
                henge_tl_app_snapshot_jpeg(&buf, buf.count, &outLen, &outW, &outH)
            }
            if rc == 0 && outLen > 0 {
                jpegData = Data(buf[0..<outLen])
                width = UInt32(max(1, Int(outW.rounded())))
                height = UInt32(max(1, Int(outH.rounded())))
            }
        }

        if jpegData == nil {
            jpegData = renderTestPatternJPEG(seq: frameSeq, pid: getpid(), inputSummary: summary, width: 600, height: 400)
            width = 600
            height = 400
        }

        guard let jpeg = jpegData else { return }
        let valid = jpeg.withUnsafeBytes { raw in
            guard let base = raw.bindMemory(to: UInt8.self).baseAddress else { return false }
            return hv_worker_ipc_validate_frame(base, jpeg.count, width, height) != 0
        }
        guard valid else { return }

        let meta = AppWorkerFrameMeta(seq: frameSeq, width: width, height: height, lastInputSentAtMs: ts, lastInputSummary: summary)
        guard let metaBytes = try? JSONEncoder().encode(meta) else { return }
        guard metaBytes.count + 4 + jpeg.count <= Int(HV_WORKER_MAX_PAYLOAD) else { return }

        var payload = Data(capacity: 4 + metaBytes.count + jpeg.count)
        var mlen = UInt32(metaBytes.count).bigEndian
        withUnsafeBytes(of: &mlen) { payload.append(contentsOf: $0) }
        payload.append(metaBytes)
        payload.append(jpeg)
        _ = sendFrameRaw(type: UInt16(HV_WORKER_MSG_FRAME.rawValue), payload: payload)
    }

    private func renderTestPatternJPEG(seq: UInt64, pid: Int32, inputSummary: String, width: Int, height: Int) -> Data? {
        let colorSpace = CGColorSpaceCreateDeviceRGB()
        guard let ctx = CGContext(
            data: nil,
            width: width,
            height: height,
            bitsPerComponent: 8,
            bytesPerRow: width * 4,
            space: colorSpace,
            bitmapInfo: CGImageAlphaInfo.premultipliedLast.rawValue
        ) else { return nil }

        let shift = CGFloat(seq % 60) / 60.0
        ctx.setFillColor(red: 0.08 + 0.14 * shift, green: 0.13, blue: 0.24 + 0.2 * (1.0 - shift), alpha: 1.0)
        ctx.fill(CGRect(x: 0, y: 0, width: width, height: height))

        // Animated indicator bar proving live frame updates inside separate extension PID.
        let barX = CGFloat((seq * 12) % UInt64(width - 80))
        ctx.setFillColor(red: 0.25, green: 0.72, blue: 0.98, alpha: 1.0)
        ctx.fill(CGRect(x: barX, y: 120, width: 80, height: 18))

        ctx.setFillColor(red: 0.95, green: 0.95, blue: 0.98, alpha: 0.9)
        let stripeW = CGFloat((Int(pid) % 5 + 1) * 28)
        ctx.fill(CGRect(x: 24, y: 24, width: stripeW, height: 12))
        let activeW = min(CGFloat(width - 48), CGFloat(inputSummary.count * 5))
        ctx.setFillColor(red: 0.35, green: 0.92, blue: 0.56, alpha: 1.0)
        ctx.fill(CGRect(x: 24, y: 56, width: activeW, height: 10))

        guard let image = ctx.makeImage() else { return nil }
        let out = NSMutableData()
        guard let dest = CGImageDestinationCreateWithData(out, UTType.jpeg.identifier as CFString, 1, nil) else {
            return nil
        }
        let opts = [kCGImageDestinationLossyCompressionQuality: 0.72] as CFDictionary
        CGImageDestinationAddImage(dest, image, opts)
        guard CGImageDestinationFinalize(dest) else { return nil }
        return out as Data
    }

    private func connectLoopback(port: UInt16) -> Int32? {
        let fd = socket(AF_INET, SOCK_STREAM, 0)
        guard fd >= 0 else { return nil }
        var yes: Int32 = 1
        setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &yes, socklen_t(MemoryLayout<Int32>.size))
        var addr = sockaddr_in()
        addr.sin_len = UInt8(MemoryLayout<sockaddr_in>.size)
        addr.sin_family = sa_family_t(AF_INET)
        addr.sin_port = port.bigEndian
        inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr)
        let rc = withUnsafePointer(to: &addr) {
            $0.withMemoryRebound(to: sockaddr.self, capacity: 1) {
                connect(fd, $0, socklen_t(MemoryLayout<sockaddr_in>.size))
            }
        }
        guard rc == 0 else {
            close(fd)
            return nil
        }
        return fd
    }

    private func sendJSON<T: Encodable>(type: UInt16, value: T) -> Bool {
        guard let data = try? JSONEncoder().encode(value) else { return false }
        return sendFrameRaw(type: type, payload: data)
    }

    private func sendFrameRaw(type: UInt16, payload: Data) -> Bool {
        guard sockFD >= 0, payload.count <= Int(HV_WORKER_MAX_PAYLOAD) else { return false }
        var hdr = [UInt8](repeating: 0, count: Int(HV_WORKER_HEADER_SIZE))
        guard hv_worker_ipc_encode_header(type, 0, UInt32(payload.count), &hdr) == 0 else { return false }
        let fd = sockFD
        writeLock.lock()
        defer { writeLock.unlock() }
        guard writeAll(fd: fd, bytes: hdr) else { return false }
        if payload.isEmpty { return true }
        return payload.withUnsafeBytes { raw in
            guard let base = raw.baseAddress else { return false }
            return writeAllPtr(fd: fd, ptr: base, count: payload.count)
        }
    }

    private func writeAll(fd: Int32, bytes: [UInt8]) -> Bool {
        bytes.withUnsafeBytes { raw in
            guard let base = raw.baseAddress else { return false }
            return writeAllPtr(fd: fd, ptr: base, count: bytes.count)
        }
    }

    private func writeAllPtr(fd: Int32, ptr: UnsafeRawPointer, count: Int) -> Bool {
        var sent = 0
        while sent < count {
            let n = send(fd, ptr.advanced(by: sent), count - sent, 0)
            if n < 0 && errno == EINTR { continue }
            if n <= 0 { return false }
            sent += n
        }
        return true
    }

    private func readAll(fd: Int32, into buf: inout [UInt8], count: Int) -> Bool {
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

    private func isFinished() -> Bool {
        stateLock.lock()
        let v = finished
        stateLock.unlock()
        return v
    }

    private func finish() {
        stateLock.lock()
        if finished {
            stateLock.unlock()
            return
        }
        finished = true
        stateLock.unlock()
        stopBenchmarkTimer()
        if sockFD >= 0 {
            close(sockFD)
            sockFD = -1
        }
        DispatchQueue.main.async { [weak self] in
            self?.context?.completeRequest(returningItems: nil, completionHandler: nil)
        }
    }

    private typealias CreateFromSelf = @convention(c) (CFAllocator?) -> CFTypeRef?
    private typealias CopyValue = @convention(c) (CFTypeRef, CFString, UnsafeMutablePointer<Unmanaged<CFError>?>?) -> CFTypeRef?

    private static func hasEntitlement(_ name: String) -> Bool {
        let handle = UnsafeMutableRawPointer(bitPattern: -2)
        guard let create = dlsym(handle, "SecTaskCreateFromSelf"),
              let copy = dlsym(handle, "SecTaskCopyValueForEntitlement"),
              let task = unsafeBitCast(create, to: CreateFromSelf.self)(nil) else {
            return false
        }
        return (unsafeBitCast(copy, to: CopyValue.self)(task, name as CFString, nil) as? NSNumber)?.boolValue ?? false
    }
}

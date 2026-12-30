// SPDX-License-Identifier: GPL-2.0-or-later
import Combine
import CoreFoundation
import Foundation
import Network
import Security
import UIKit

@MainActor
final class LocalWebUIServer: ObservableObject {
    static let shared = LocalWebUIServer()

    @Published private(set) var isRunning: Bool = false
    @Published private(set) var openURL: URL?
    @Published private(set) var port: UInt16 = 0
    @Published private(set) var activeAppName: String = ""
    @Published private(set) var lastError: String?

    private static let cookieName = "mados_session"
    private static let maxHeaderBytes = 16 * 1024
    private static let maxBodyBytes = 4 * 1024
    private static let maxFrameBytes = 512 * 1024
    private static let maxConcurrentConnections = 16
    private static let minFrameInterval: TimeInterval = 0.1
    private static let connectionTimeoutNanos: UInt64 = 5 * 1_000_000_000
    private static let allowedModifierFlags: UInt = (1 << 17) | (1 << 18) | (1 << 19) | (1 << 20)

    private let queue = DispatchQueue(label: "org.mados.local-webui")
    private var listener: NWListener?
    private var sessionToken: String?
    private var connections: [ObjectIdentifier: NWConnection] = [:]
    private var timeoutTasks: [ObjectIdentifier: Task<Void, Never>] = [:]
    private var activeIconPNG: Data?
    private var lastFrameTime: TimeInterval = 0
    private var lastJPEG: Data?
    private var lastScreenW: Double = 0
    private var lastScreenH: Double = 0

    private init() {}

    func start(appName: String) {
        guard MacAppsFeature.localWebUIEnabled else {
            lastError = "Localhost Web UI is disabled in Settings."
            stop()
            return
        }
        stop()

        guard let token = Self.generateHexToken(byteCount: 32) else {
            lastError = "Could not generate a session token."
            return
        }

        sessionToken = token
        activeAppName = appName
        lastError = nil
        activeIconPNG = Self.cachedIconData(forAppName: appName)

        let params = NWParameters.tcp
        params.includePeerToPeer = false
        params.requiredLocalEndpoint = .hostPort(host: .ipv4(.loopback), port: .any)

        let nwListener: NWListener
        do {
            nwListener = try NWListener(using: params)
        } catch {
            lastError = error.localizedDescription
            stop()
            return
        }

        listener = nwListener

        nwListener.stateUpdateHandler = { [weak self] state in
            Task { @MainActor in
                guard let self, self.listener === nwListener else { return }
                switch state {
                case .ready:
                    guard let boundPort = nwListener.port?.rawValue,
                          boundPort > 0,
                          let currentToken = self.sessionToken else {
                        self.lastError = "Failed to bind loopback port."
                        self.stop()
                        return
                    }
                    self.port = boundPort
                    self.isRunning = true
                    self.openURL = URL(string: "http://127.0.0.1:\(boundPort)/#token=\(currentToken)")
                    HengeLog.log("webui", "started on 127.0.0.1:\(boundPort)")
                case .failed(let error):
                    self.lastError = error.localizedDescription
                    HengeLog.log("webui", "listener failed")
                    self.stop()
                default:
                    break
                }
            }
        }

        nwListener.newConnectionHandler = { [weak self] conn in
            Task { @MainActor in
                guard let self, self.listener === nwListener else {
                    conn.cancel()
                    return
                }
                self.acceptConnection(conn)
            }
        }

        nwListener.start(queue: queue)
    }

    func stop() {
        listener?.cancel()
        listener = nil
        for (_, task) in timeoutTasks {
            task.cancel()
        }
        timeoutTasks.removeAll()
        for (_, conn) in connections {
            conn.cancel()
        }
        connections.removeAll()
        sessionToken = nil
        activeIconPNG = nil
        lastJPEG = nil
        lastFrameTime = 0
        lastScreenW = 0
        lastScreenH = 0
        isRunning = false
        openURL = nil
        port = 0
        activeAppName = ""
    }

    private func acceptConnection(_ conn: NWConnection) {
        guard connections.count < Self.maxConcurrentConnections else {
            conn.cancel()
            return
        }
        let id = ObjectIdentifier(conn)
        connections[id] = conn
        timeoutTasks[id] = Task { [weak self] in
            do {
                try await Task.sleep(nanoseconds: Self.connectionTimeoutNanos)
            } catch {
                return
            }
            await MainActor.run {
                self?.closeConnection(id)
            }
        }
        conn.start(queue: queue)
        receiveRequest(id: id, conn: conn, accumulated: Data(), parsedHeader: nil)
    }

    private func closeConnection(_ id: ObjectIdentifier) {
        timeoutTasks[id]?.cancel()
        timeoutTasks.removeValue(forKey: id)
        if let conn = connections.removeValue(forKey: id) {
            conn.cancel()
        }
    }

    private struct ParsedHeader {
        let method: String
        let path: String
        let headers: [String: String]
        let headerEnd: Int
        let contentLength: Int
    }

    private func receiveRequest(id: ObjectIdentifier, conn: NWConnection, accumulated: Data, parsedHeader: ParsedHeader?) {
        conn.receive(minimumIncompleteLength: 1, maximumLength: 4096) { [weak self] content, _, isComplete, error in
            Task { @MainActor in
                guard let self, self.connections[id] != nil else {
                    conn.cancel()
                    return
                }
                if error != nil {
                    self.closeConnection(id)
                    return
                }
                var buffer = accumulated
                if let content {
                    buffer.append(content)
                }

                var headerState = parsedHeader
                if headerState == nil {
                    let sep = Data([13, 10, 13, 10])
                    if let range = buffer.range(of: sep) {
                        if range.lowerBound > Self.maxHeaderBytes {
                            self.sendText(id: id, conn: conn, status: "431 Request Header Fields Too Large", text: "Headers too large")
                            return
                        }
                        let headerData = buffer.subdata(in: 0..<range.lowerBound)
                        switch self.parseHeaders(headerData, headerEnd: range.upperBound) {
                        case .success(let parsed):
                            headerState = parsed
                        case .failure(let errResponse):
                            self.sendText(id: id, conn: conn, status: errResponse.status, text: errResponse.message)
                            return
                        }
                    } else if buffer.count > Self.maxHeaderBytes {
                        self.sendText(id: id, conn: conn, status: "431 Request Header Fields Too Large", text: "Headers too large")
                        return
                    } else if isComplete {
                        self.sendText(id: id, conn: conn, status: "400 Bad Request", text: "Incomplete request")
                        return
                    } else {
                        self.receiveRequest(id: id, conn: conn, accumulated: buffer, parsedHeader: nil)
                        return
                    }
                }

                guard let parsed = headerState else {
                    self.closeConnection(id)
                    return
                }

                let receivedBodyBytes = buffer.count - parsed.headerEnd
                if receivedBodyBytes > Self.maxBodyBytes {
                    self.sendText(id: id, conn: conn, status: "413 Payload Too Large", text: "Body too large")
                    return
                }
                if receivedBodyBytes < parsed.contentLength {
                    if isComplete {
                        self.sendText(id: id, conn: conn, status: "400 Bad Request", text: "Truncated body")
                        return
                    }
                    self.receiveRequest(id: id, conn: conn, accumulated: buffer, parsedHeader: parsed)
                    return
                }

                let bodyEnd = parsed.headerEnd + parsed.contentLength
                let body = parsed.contentLength > 0 ? buffer.subdata(in: parsed.headerEnd..<bodyEnd) : Data()
                self.dispatchRequest(id: id, conn: conn, parsed: parsed, body: body)
            }
        }
    }

    private struct HeaderError: Error {
        let status: String
        let message: String
    }

    private func parseHeaders(_ data: Data, headerEnd: Int) -> Result<ParsedHeader, HeaderError> {
        guard let text = String(data: data, encoding: .utf8) else {
            return .failure(HeaderError(status: "400 Bad Request", message: "Invalid header encoding"))
        }
        let lines = text.components(separatedBy: "\r\n")
        guard let requestLine = lines.first else {
            return .failure(HeaderError(status: "400 Bad Request", message: "Missing request line"))
        }
        let parts = requestLine.split(separator: " ", omittingEmptySubsequences: false)
        guard parts.count == 3, (parts[2] == "HTTP/1.1" || parts[2] == "HTTP/1.0") else {
            return .failure(HeaderError(status: "400 Bad Request", message: "Bad request line"))
        }
        let method = String(parts[0])
        let path = String(parts[1])

        var headers: [String: String] = [:]
        let singleHeaders: Set<String> = ["host", "origin", "content-length", "authorization", "cookie", "transfer-encoding"]

        for line in lines.dropFirst() {
            guard let colon = line.firstIndex(of: ":") else {
                return .failure(HeaderError(status: "400 Bad Request", message: "Malformed header"))
            }
            let name = line[..<colon].trimmingCharacters(in: .whitespaces).lowercased()
            let value = line[line.index(after: colon)...].trimmingCharacters(in: .whitespaces)
            if singleHeaders.contains(name) && headers[name] != nil {
                return .failure(HeaderError(status: "400 Bad Request", message: "Duplicate header"))
            }
            headers[name] = value
        }

        if headers["transfer-encoding"] != nil {
            return .failure(HeaderError(status: "400 Bad Request", message: "Transfer-Encoding not supported"))
        }

        var contentLength = 0
        if let rawCL = headers["content-length"], !rawCL.isEmpty {
            let digitsOnly = rawCL.utf8.allSatisfy { $0 >= 48 && $0 <= 57 }
            guard digitsOnly, let parsedCL = Int(rawCL), parsedCL >= 0 else {
                return .failure(HeaderError(status: "400 Bad Request", message: "Invalid Content-Length"))
            }
            guard parsedCL <= Self.maxBodyBytes else {
                return .failure(HeaderError(status: "413 Payload Too Large", message: "Body too large"))
            }
            contentLength = parsedCL
        }

        return .success(ParsedHeader(method: method, path: path, headers: headers, headerEnd: headerEnd, contentLength: contentLength))
    }

    private func dispatchRequest(id: ObjectIdentifier, conn: NWConnection, parsed: ParsedHeader, body: Data) {
        guard isRunning, port > 0, let expectedToken = sessionToken else {
            sendText(id: id, conn: conn, status: "503 Service Unavailable", text: "Server stopped")
            return
        }

        guard let host = parsed.headers["host"],
              host.withCString({ hv_webui_host_valid($0, port) }) != 0 else {
            sendText(id: id, conn: conn, status: "403 Forbidden", text: "Invalid Host")
            return
        }

        if parsed.method == "POST" {
            guard let origin = parsed.headers["origin"],
                  origin.withCString({ hv_webui_origin_valid($0, port) }) != 0 else {
                sendText(id: id, conn: conn, status: "403 Forbidden", text: "Invalid Origin")
                return
            }
        } else if let origin = parsed.headers["origin"] {
            guard origin.withCString({ hv_webui_origin_valid($0, port) }) != 0 else {
                sendText(id: id, conn: conn, status: "403 Forbidden", text: "Invalid Origin")
                return
            }
        }

        let allowed = parsed.method.withCString { cMethod in
            parsed.path.withCString { cPath in
                hv_webui_endpoint_allowed(cMethod, cPath)
            }
        }
        guard allowed != 0 else {
            sendText(id: id, conn: conn, status: "404 Not Found", text: "Not found")
            return
        }

        switch (parsed.method, parsed.path) {
        case ("GET", "/"):
            let html = makeIndexHTML()
            let csp = "default-src 'none'; img-src 'self' blob:; style-src 'unsafe-inline'; script-src 'unsafe-inline'; connect-src 'self'; manifest-src 'self'; base-uri 'none'; frame-ancestors 'none'"
            sendResponse(id: id, conn: conn, status: "200 OK", contentType: "text/html; charset=utf-8", body: Data(html.utf8), extraHeaders: ["Content-Security-Policy: " + csp])

        case ("GET", "/manifest.webmanifest"):
            let manifest = makeManifestJSON()
            sendResponse(id: id, conn: conn, status: "200 OK", contentType: "application/manifest+json", body: manifest)

        case ("GET", "/icon.png"):
            guard let icon = activeIconPNG, !icon.isEmpty else {
                sendText(id: id, conn: conn, status: "404 Not Found", text: "No icon")
                return
            }
            sendResponse(id: id, conn: conn, status: "200 OK", contentType: "image/png", body: icon)

        case ("POST", "/api/auth"):
            guard matchesBearerToken(authHeader: parsed.headers["authorization"], expected: expectedToken) else {
                sendText(id: id, conn: conn, status: "401 Unauthorized", text: "Unauthorized")
                return
            }
            let cookieVal = Self.cookieName + "=" + expectedToken + "; HttpOnly; SameSite=Strict; Path=/"
            sendResponse(
                id: id,
                conn: conn,
                status: "200 OK",
                contentType: "application/json",
                body: Data("{\"ok\":true}".utf8),
                extraHeaders: ["Set-Cookie: " + cookieVal]
            )

        case ("GET", "/api/status"):
            guard matchesSessionToken(authHeader: parsed.headers["authorization"], cookieHeader: parsed.headers["cookie"], expected: expectedToken) else {
                sendText(id: id, conn: conn, status: "401 Unauthorized", text: "Unauthorized")
                return
            }
            let statusBody = makeStatusJSON()
            sendResponse(id: id, conn: conn, status: "200 OK", contentType: "application/json", body: statusBody)

        case ("GET", "/api/frame.jpg"):
            guard matchesSessionToken(authHeader: parsed.headers["authorization"], cookieHeader: parsed.headers["cookie"], expected: expectedToken) else {
                sendText(id: id, conn: conn, status: "401 Unauthorized", text: "Unauthorized")
                return
            }
            handleFrameRequest(id: id, conn: conn)

        case ("POST", "/api/input"):
            guard matchesSessionToken(authHeader: parsed.headers["authorization"], cookieHeader: parsed.headers["cookie"], expected: expectedToken) else {
                sendText(id: id, conn: conn, status: "401 Unauthorized", text: "Unauthorized")
                return
            }
            handleInputRequest(id: id, conn: conn, body: body)

        default:
            sendText(id: id, conn: conn, status: "404 Not Found", text: "Not found")
        }
    }

    private func handleFrameRequest(id: ObjectIdentifier, conn: NWConnection) {
        let now = ProcessInfo.processInfo.systemUptime
        if now - lastFrameTime < Self.minFrameInterval, let cached = lastJPEG {
            sendResponse(id: id, conn: conn, status: "200 OK", contentType: "image/jpeg", body: cached)
            return
        }

        var buffer = [UInt8](repeating: 0, count: Self.maxFrameBytes)
        var outLen: Int = 0
        var outW: Double = 0
        var outH: Double = 0
        let rc = buffer.withUnsafeMutableBufferPointer { buf in
            henge_tl_app_snapshot_jpeg(buf.baseAddress, buf.count, &outLen, &outW, &outH)
        }
        guard rc == 0, outLen > 0, outLen <= buffer.count else {
            sendResponse(id: id, conn: conn, status: "204 No Content", contentType: "application/octet-stream", body: Data())
            return
        }
        let jpeg = Data(buffer.prefix(outLen))
        lastFrameTime = now
        lastJPEG = jpeg
        if outW > 0 { lastScreenW = outW }
        if outH > 0 { lastScreenH = outH }
        sendResponse(id: id, conn: conn, status: "200 OK", contentType: "image/jpeg", body: jpeg)
    }

    private func handleInputRequest(id: ObjectIdentifier, conn: NWConnection, body: Data) {
        guard isRunning, henge_tl_app_window_count() > 0 else {
            sendText(id: id, conn: conn, status: "409 Conflict", text: "No active app window")
            return
        }
        guard !body.isEmpty,
              let json = try? JSONSerialization.jsonObject(with: body, options: []),
              let dict = json as? [String: Any],
              let kind = dict["type"] as? String else {
            sendText(id: id, conn: conn, status: "400 Bad Request", text: "Invalid input payload")
            return
        }

        switch kind {
        case "mouse":
            guard let eventType = Self.strictInt(dict["eventType"], min: 1, max: 6),
                  let x = Self.finiteDouble(dict["x"], min: 0, max: 10000),
                  let y = Self.finiteDouble(dict["y"], min: 0, max: 10000) else {
                sendText(id: id, conn: conn, status: "400 Bad Request", text: "Invalid mouse event")
                return
            }
            let clicks: Int
            if let rawClicks = dict["clicks"] {
                guard let parsedClicks = Self.strictInt(rawClicks, min: 0, max: 3) else {
                    sendText(id: id, conn: conn, status: "400 Bad Request", text: "Invalid clicks")
                    return
                }
                clicks = parsedClicks
            } else {
                clicks = 1
            }
            let flags = Self.parseModifierFlags(dict["flags"])
            henge_tl_app_mouse(Int32(eventType), x, y, Int32(clicks), flags)
            sendResponse(id: id, conn: conn, status: "200 OK", contentType: "application/json", body: Data("{\"ok\":true}".utf8))

        case "scroll":
            guard let x = Self.finiteDouble(dict["x"], min: 0, max: 10000),
                  let y = Self.finiteDouble(dict["y"], min: 0, max: 10000),
                  let dx = Self.finiteDouble(dict["dx"], min: -2000, max: 2000),
                  let dy = Self.finiteDouble(dict["dy"], min: -2000, max: 2000) else {
                sendText(id: id, conn: conn, status: "400 Bad Request", text: "Invalid scroll event")
                return
            }
            let phase: Int
            if let rawPhase = dict["phase"] {
                guard let parsedPhase = Self.strictInt(rawPhase, min: 0, max: 16) else {
                    sendText(id: id, conn: conn, status: "400 Bad Request", text: "Invalid scroll phase")
                    return
                }
                phase = parsedPhase
            } else {
                phase = 0
            }
            henge_tl_app_scroll(x, y, dx, dy, Int32(phase))
            sendResponse(id: id, conn: conn, status: "200 OK", contentType: "application/json", body: Data("{\"ok\":true}".utf8))

        case "key":
            guard let down = Self.strictBool(dict["down"]),
                  let keycode = Self.strictInt(dict["keycode"], min: 0, max: 255) else {
                sendText(id: id, conn: conn, status: "400 Bad Request", text: "Invalid key event")
                return
            }
            let chars: String
            if let rawChars = dict["chars"] {
                guard let s = rawChars as? String, s.utf8.count <= 16, !s.utf8.contains(0) else {
                    sendText(id: id, conn: conn, status: "400 Bad Request", text: "Invalid key chars")
                    return
                }
                chars = s
            } else {
                chars = ""
            }
            let flags = Self.parseModifierFlags(dict["flags"])
            chars.withCString { cChars in
                henge_tl_app_key(down ? 1 : 0, UInt16(keycode), cChars, flags)
            }
            sendResponse(id: id, conn: conn, status: "200 OK", contentType: "application/json", body: Data("{\"ok\":true}".utf8))

        default:
            sendText(id: id, conn: conn, status: "400 Bad Request", text: "Unknown input type")
        }
    }

    private func matchesBearerToken(authHeader: String?, expected: String) -> Bool {
        guard let authHeader else { return false }
        var buf = [CChar](repeating: 0, count: 128)
        let ok = authHeader.withCString { cAuth in
            buf.withUnsafeMutableBufferPointer { outBuf in
                hv_webui_extract_bearer(cAuth, outBuf.baseAddress, outBuf.count)
            }
        }
        guard ok == 1 else { return false }
        return expected.withCString { cExp in
            buf.withUnsafeBufferPointer { cCand in
                hv_webui_token_equal(cExp, cCand.baseAddress)
            }
        } == 1
    }

    private func matchesSessionToken(authHeader: String?, cookieHeader: String?, expected: String) -> Bool {
        if matchesBearerToken(authHeader: authHeader, expected: expected) {
            return true
        }
        guard let cookieHeader else { return false }
        var buf = [CChar](repeating: 0, count: 128)
        let ok = cookieHeader.withCString { cCookie in
            Self.cookieName.withCString { cName in
                buf.withUnsafeMutableBufferPointer { outBuf in
                    hv_webui_extract_cookie(cCookie, cName, outBuf.baseAddress, outBuf.count)
                }
            }
        }
        guard ok == 1 else { return false }
        return expected.withCString { cExp in
            buf.withUnsafeBufferPointer { cCand in
                hv_webui_token_equal(cExp, cCand.baseAddress)
            }
        } == 1
    }

    private func makeStatusJSON() -> Data {
        let screenH = lastScreenH > 0 ? lastScreenH : henge_tl_app_screen_height()
        let obj: [String: Any] = [
            "app": activeAppName,
            "running": isRunning,
            "screenW": lastScreenW,
            "screenH": screenH
        ]
        return (try? JSONSerialization.data(withJSONObject: obj, options: [])) ?? Data("{}".utf8)
    }

    private func makeManifestJSON() -> Data {
        let name = activeAppName.isEmpty ? "MadOS App" : activeAppName
        let obj: [String: Any] = [
            "name": name,
            "short_name": name,
            "start_url": "/",
            "display": "standalone",
            "background_color": "#0b0c10",
            "theme_color": "#0b0c10",
            "icons": [
                [
                    "src": "/icon.png",
                    "sizes": "180x180",
                    "type": "image/png"
                ]
            ]
        ]
        return (try? JSONSerialization.data(withJSONObject: obj, options: [])) ?? Data("{}".utf8)
    }

    private func makeIndexHTML() -> String {
        let title = MacAppCatalogPolicy.escapeXML(activeAppName.isEmpty ? "MadOS App" : activeAppName)
        let lines: [String] = [
            "<!doctype html>",
            "<html><head><meta charset=\"utf-8\">",
            "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1,maximum-scale=1,user-scalable=no\">",
            "<meta name=\"apple-mobile-web-app-capable\" content=\"yes\">",
            "<meta name=\"apple-mobile-web-app-title\" content=\"\(title)\">",
            "<link rel=\"manifest\" href=\"/manifest.webmanifest\">",
            "<link rel=\"apple-touch-icon\" href=\"/icon.png\">",
            "<title>\(title)</title>",
            "<style>",
            "html,body{margin:0;height:100%;background:#0b0c10;color:#f2f3f7;font-family:-apple-system,system-ui,sans-serif;overflow:hidden}",
            "#bar{font-size:12px;padding:6px 12px;background:#16181f;color:#9095a4;border-bottom:1px solid rgba(255,255,255,0.08);display:flex;justify-content:space-between;gap:12px}",
            "#wrap{height:calc(100% - 30px);display:flex;align-items:center;justify-content:center}",
            "canvas{max-width:100%;max-height:100%;touch-action:none;outline:none;background:#1e2028}",
            "</style></head><body>",
            "<div id=\"bar\"><span>\(title) — keep MadOS active in Split View or Stage Manager so iPadOS does not suspend this tab.</span><span id=\"state\">Connecting…</span></div>",
            "<div id=\"wrap\"><canvas id=\"screen\" tabindex=\"0\"></canvas></div>",
            "<script>",
            "(function(){",
            "var canvas=document.getElementById('screen');",
            "var ctx=canvas.getContext('2d');",
            "var stateEl=document.getElementById('state');",
            "var screenW=1180,screenH=680,authed=false,down=false;",
            "var keyMap={a:0,s:1,d:2,f:3,h:4,g:5,z:6,x:7,c:8,v:9,b:11,q:12,w:13,e:14,r:15,y:16,t:17,'1':18,'2':19,'3':20,'4':21,'6':22,'5':23,'=':24,'9':25,'7':26,'-':27,'8':28,'0':29,']':30,o:31,u:32,'[':33,i:34,p:35,l:37,j:38,\"'\":39,k:40,';':41,'\\\\':42,',':43,'/':44,n:45,m:46,'.':47,' ':49,'`':50,Enter:36,Backspace:51,Tab:48,Escape:53,ArrowLeft:123,ArrowRight:124,ArrowDown:125,ArrowUp:126};",
            "function mods(e){var f=0;if(e.shiftKey)f|=1<<17;if(e.ctrlKey)f|=1<<18;if(e.altKey)f|=1<<19;if(e.metaKey)f|=1<<20;return f;}",
            "function pt(e){var r=canvas.getBoundingClientRect();var nx=(e.clientX-r.left)/Math.max(1,r.width);var ny=(e.clientY-r.top)/Math.max(1,r.height);return {x:Math.max(0,Math.min(screenW,nx*screenW)),y:Math.max(0,Math.min(screenH,(1-ny)*screenH))};}",
            "function postInput(payload){if(!authed)return;fetch('/api/input',{method:'POST',credentials:'same-origin',headers:{'Content-Type':'application/json'},body:JSON.stringify(payload)}).catch(function(){});}",
            "function loadStatus(){return fetch('/api/status',{credentials:'same-origin',cache:'no-store'}).then(function(r){if(!r.ok)throw new Error('auth');return r.json();}).then(function(s){if(s.screenW>0)screenW=s.screenW;if(s.screenH>0)screenH=s.screenH;authed=true;stateEl.textContent='Connected';});}",
            "function poll(){if(!authed)return;fetch('/api/frame.jpg',{credentials:'same-origin',cache:'no-store'}).then(function(r){if(r.status===204)return null;if(!r.ok)throw new Error('frame');return r.blob();}).then(function(b){if(!b)return;return createImageBitmap(b).then(function(bmp){if(canvas.width!==bmp.width||canvas.height!==bmp.height){canvas.width=bmp.width;canvas.height=bmp.height;}ctx.drawImage(bmp,0,0);bmp.close();});}).catch(function(){stateEl.textContent='Waiting…';}).finally(function(){setTimeout(poll,120);});}",
            "canvas.addEventListener('pointerdown',function(e){canvas.focus();down=true;var p=pt(e);var t=e.button===2?3:1;postInput({type:'mouse',eventType:t,x:p.x,y:p.y,clicks:1,flags:mods(e)});});",
            "canvas.addEventListener('pointermove',function(e){var p=pt(e);var t=down?6:5;postInput({type:'mouse',eventType:t,x:p.x,y:p.y,clicks:0,flags:mods(e)});});",
            "canvas.addEventListener('pointerup',function(e){down=false;var p=pt(e);var t=e.button===2?4:2;postInput({type:'mouse',eventType:t,x:p.x,y:p.y,clicks:1,flags:mods(e)});});",
            "canvas.addEventListener('contextmenu',function(e){e.preventDefault();});",
            "canvas.addEventListener('wheel',function(e){e.preventDefault();var p=pt(e);postInput({type:'scroll',x:p.x,y:p.y,dx:-e.deltaX,dy:-e.deltaY,phase:0});},{passive:false});",
            "canvas.addEventListener('keydown',function(e){var k=keyMap[e.key]!==undefined?keyMap[e.key]:keyMap[e.key.toLowerCase()];if(k===undefined)return;e.preventDefault();var ch=e.key==='Enter'?'\\r':(e.key==='Backspace'?'\\x7f':(e.key==='Tab'?'\\t':(e.key==='Escape'?'\\x1b':(e.key.length===1?e.key:''))));postInput({type:'key',down:true,keycode:k,chars:ch,flags:mods(e)});});",
            "canvas.addEventListener('keyup',function(e){var k=keyMap[e.key]!==undefined?keyMap[e.key]:keyMap[e.key.toLowerCase()];if(k===undefined)return;e.preventDefault();postInput({type:'key',down:false,keycode:k,chars:'',flags:mods(e)});});",
            "var hash=location.hash||'';",
            "var tok='';",
            "if(hash.indexOf('#token=')===0){tok=hash.slice(7);history.replaceState(null,'',location.pathname);}",
            "var start=tok?fetch('/api/auth',{method:'POST',credentials:'same-origin',headers:{'Authorization':'Bearer '+tok}}):Promise.resolve({ok:true});",
            "start.then(function(r){if(!r.ok)throw new Error('auth');return loadStatus();}).then(function(){poll();}).catch(function(){stateEl.textContent='Auth required — reopen from MadOS';});",
            "})();",
            "</script></body></html>"
        ]
        return lines.joined(separator: "\n")
    }

    private func sendText(id: ObjectIdentifier, conn: NWConnection, status: String, text: String) {
        sendResponse(id: id, conn: conn, status: status, contentType: "text/plain; charset=utf-8", body: Data(text.utf8))
    }

    private func sendResponse(
        id: ObjectIdentifier,
        conn: NWConnection,
        status: String,
        contentType: String,
        body: Data,
        extraHeaders: [String] = []
    ) {
        let len = body.count
        var lines: [String] = [
            "HTTP/1.1 \(status)",
            "Content-Type: \(contentType)",
            "Content-Length: \(len)",
            "Cache-Control: no-store",
            "X-Content-Type-Options: nosniff",
            "Referrer-Policy: no-referrer",
            "X-Frame-Options: DENY"
        ]
        lines.append(contentsOf: extraHeaders)
        lines.append("Connection: close")
        lines.append("")
        lines.append("")

        var data = Data(lines.joined(separator: "\r\n").utf8)
        if !body.isEmpty {
            data.append(body)
        }
        conn.send(content: data, completion: .contentProcessed { [weak self] _ in
            Task { @MainActor in
                self?.closeConnection(id)
            }
        })
    }

    private static func generateHexToken(byteCount: Int) -> String? {
        guard byteCount > 0 else { return nil }
        var bytes = [UInt8](repeating: 0, count: byteCount)
        let status = SecRandomCopyBytes(kSecRandomDefault, byteCount, &bytes)
        guard status == errSecSuccess else { return nil }
        let digits = Array("0123456789abcdef")
        var chars: [Character] = []
        chars.reserveCapacity(byteCount * 2)
        for byte in bytes {
            chars.append(digits[Int(byte >> 4)])
            chars.append(digits[Int(byte & 0x0f)])
        }
        return String(chars)
    }

    private static func cachedIconData(forAppName appName: String) -> Data? {
        guard !appName.isEmpty else { return nil }
        if let app = MacAppsStore.shared.apps.first(where: { $0.name == appName || $0.url.lastPathComponent == appName }) {
            return AppIconExtractor.iconPNGData(for: app, size: 180)
        }
        return nil
    }

    private static func strictBool(_ raw: Any?) -> Bool? {
        guard let num = raw as? NSNumber else { return nil }
        guard CFGetTypeID(num) == CFBooleanGetTypeID() else { return nil }
        return num.boolValue
    }

    private static func strictInt(_ raw: Any?, min: Int, max: Int) -> Int? {
        guard let num = raw as? NSNumber else { return nil }
        guard CFGetTypeID(num) != CFBooleanGetTypeID() else { return nil }
        let doubleVal = num.doubleValue
        guard doubleVal.isFinite, doubleVal == floor(doubleVal), doubleVal >= Double(min), doubleVal <= Double(max) else {
            return nil
        }
        return Int(doubleVal)
    }

    private static func finiteDouble(_ raw: Any?, min: Double, max: Double) -> Double? {
        guard let num = raw as? NSNumber else { return nil }
        guard CFGetTypeID(num) != CFBooleanGetTypeID() else { return nil }
        let value = num.doubleValue
        guard value.isFinite, value >= min, value <= max else {
            return nil
        }
        return value
    }

    private static func parseModifierFlags(_ raw: Any?) -> UInt {
        guard let num = raw as? NSNumber, CFGetTypeID(num) != CFBooleanGetTypeID() else {
            return 0
        }
        let val = num.doubleValue
        guard val.isFinite, val >= 0, val <= Double(UInt32.max) else {
            return 0
        }
        return UInt(val) & allowedModifierFlags
    }
}

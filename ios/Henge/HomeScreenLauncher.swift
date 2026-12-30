// SPDX-License-Identifier: GPL-2.0-or-later
import Foundation
import Network
import Security
import SwiftUI
import UIKit

struct HomeScreenLauncherSheet: View {
    let app: MacApp

    @Environment(\.dismiss) private var dismiss
    @Environment(\.openURL) private var openURL
    @StateObject private var server = EphemeralLauncherServer()
    @State private var iconImage: UIImage?
    @State private var iconURL: URL?
    @State private var iconPNGData: Data?
    @State private var profileFileURL: URL?
    @State private var statusMessage: String?
    @State private var errorMessage: String?

    init(app: MacApp) {
        self.app = app
    }

    private var launchURLString: String {
        let id = app.launchID
        return "henge://launch-app?id=" + id
    }

    var body: some View {
        NavigationStack {
            ScrollView {
                VStack(alignment: .leading, spacing: 14) {
                    appHeaderCard

                    if let statusMessage {
                        HStack(spacing: 10) {
                            Image(systemName: "checkmark.circle.fill")
                                .foregroundStyle(Desk.good)
                            Text(statusMessage)
                                .font(.system(size: 14))
                                .foregroundStyle(Desk.text)
                        }
                        .padding(14)
                        .frame(maxWidth: .infinity, alignment: .leading)
                        .deskCard(radius: 16)
                    }

                    if let errorMessage {
                        HStack(spacing: 10) {
                            Image(systemName: "exclamationmark.triangle.fill")
                                .foregroundStyle(Desk.warn)
                            Text(errorMessage)
                                .font(.system(size: 14))
                                .foregroundStyle(Desk.text)
                        }
                        .padding(14)
                        .frame(maxWidth: .infinity, alignment: .leading)
                        .deskCard(radius: 16)
                    }

                    shortcutsCard
                    webClipCard
                    pwaLauncherCard
                    notesCard
                }
                .padding(.horizontal, 16)
                .padding(.vertical, 14)
                .deskColumn()
            }
            .background(DeskCanvasBackground())
            .navigationTitle("Add to Home Screen")
            .navigationBarTitleDisplayMode(.inline)
            .toolbar {
                ToolbarItem(placement: .cancellationAction) {
                    Button("Done") { dismiss() }
                }
            }
            .onAppear { loadAssets() }
            .onDisappear {
                server.stop()
                cleanupProfileFile()
            }
        }
    }

    private var appHeaderCard: some View {
        HStack(spacing: 14) {
            Group {
                if let iconImage {
                    Image(uiImage: iconImage)
                        .resizable()
                        .aspectRatio(contentMode: .fit)
                } else {
                    Image(systemName: app.kindSymbol)
                        .font(.system(size: 26, weight: .medium))
                        .foregroundStyle(Desk.accentLight)
                        .frame(maxWidth: .infinity, maxHeight: .infinity)
                        .background(Desk.raised)
                }
            }
            .frame(width: 56, height: 56)
            .clipShape(RoundedRectangle(cornerRadius: 13, style: .continuous))
            .overlay(
                RoundedRectangle(cornerRadius: 13, style: .continuous)
                    .stroke(Desk.hairline, lineWidth: 0.75)
            )

            VStack(alignment: .leading, spacing: 3) {
                Text(app.name)
                    .font(.system(size: 18, weight: .semibold))
                    .foregroundStyle(Desk.text)
                    .lineLimit(1)
                Text(launchURLString)
                    .font(.system(size: 12, design: .monospaced))
                    .foregroundStyle(Desk.dim)
                    .lineLimit(1)
            }
            Spacer(minLength: 0)
        }
        .padding(16)
        .deskCard()
    }

    private var shortcutsCard: some View {
        VStack(alignment: .leading, spacing: 12) {
            HStack {
                Label("Shortcuts + App Intent", systemImage: "square.stack.3d.up.fill")
                    .font(.system(size: 16, weight: .semibold))
                    .foregroundStyle(Desk.text)
                Spacer()
                Text("Recommended")
                    .font(.system(size: 11, weight: .bold))
                    .foregroundStyle(Desk.good)
                    .padding(.horizontal, 8)
                    .padding(.vertical, 3)
                    .deskGlass(in: Capsule(), interactive: false, tint: Desk.good)
            }

            VStack(alignment: .leading, spacing: 6) {
                stepRow(number: "1", text: "Open Apple Shortcuts and create a new shortcut.")
                stepRow(number: "2", text: "Add the \"Open Mac App in MadOS\" action and select this app.")
                stepRow(number: "3", text: "Tap Share, choose Add to Home Screen, and pick the saved icon.")
            }

            DeskGlassContainer(spacing: 10) {
                HStack(spacing: 10) {
                    if let iconURL {
                        ShareLink(item: iconURL) {
                            Label("Save Icon PNG", systemImage: "square.and.arrow.up")
                                .frame(maxWidth: .infinity)
                        }
                        .buttonStyle(DeskGlassButtonStyle(foreground: Desk.text))
                    }
                    Button {
                        UIPasteboard.general.string = launchURLString
                        statusMessage = "Copied launch URL to clipboard."
                        errorMessage = nil
                    } label: {
                        Label("Copy URL", systemImage: "doc.on.doc")
                            .frame(maxWidth: .infinity)
                    }
                    .buttonStyle(DeskGlassButtonStyle(foreground: Desk.text))
                }
            }
        }
        .padding(16)
        .deskCard()
    }

    private var webClipCard: some View {
        VStack(alignment: .leading, spacing: 12) {
            Label("WebClip Profile (.mobileconfig)", systemImage: "app.badge")
                .font(.system(size: 16, weight: .semibold))
                .foregroundStyle(Desk.text)

            Text("Downloads a removable Home Screen icon profile over a temporary 127.0.0.1 server (auto-closes after 120 seconds). Review and install it in Settings, General, VPN & Device Management.")
                .font(.system(size: 13))
                .foregroundStyle(Desk.dim)

            DeskGlassContainer(spacing: 10) {
                HStack(spacing: 10) {
                    Button {
                        serveWebClipInSafari()
                    } label: {
                        Label("Install via Safari", systemImage: "safari")
                            .frame(maxWidth: .infinity)
                    }
                    .buttonStyle(DeskProminentGlassButtonStyle())

                    if let profileFileURL {
                        ShareLink(item: profileFileURL) {
                            Label("Save", systemImage: "square.and.arrow.down")
                        }
                        .buttonStyle(DeskGlassButtonStyle(foreground: Desk.text))
                    }
                }
            }
        }
        .padding(16)
        .deskCard()
    }

    private var pwaLauncherCard: some View {
        VStack(alignment: .leading, spacing: 12) {
            Label("Local PWA Launcher Page", systemImage: "safari.fill")
                .font(.system(size: 16, weight: .semibold))
                .foregroundStyle(Desk.text)

            Text("Opens a local 127.0.0.1 page with this app's icon and a manual Launch button. Tap Share and Add to Home Screen in Safari.")
                .font(.system(size: 13))
                .foregroundStyle(Desk.dim)

            Button {
                servePWALauncherInSafari()
            } label: {
                Label("Open Launcher Page", systemImage: "arrow.up.right.square")
                    .frame(maxWidth: .infinity)
            }
            .buttonStyle(DeskGlassButtonStyle(foreground: Desk.accentLight))
        }
        .padding(16)
        .deskCard()
    }

    private var notesCard: some View {
        VStack(alignment: .leading, spacing: 8) {
            Label("Other Options & Limits", systemImage: "info.circle")
                .font(.system(size: 15, weight: .semibold))
                .foregroundStyle(Desk.text)
            Text("Experimental Localhost Web UI (Settings, Mac Apps) lets you view and control an active windowed app from a standalone browser tab on 127.0.0.1 while MadOS stays visible in Split View or Stage Manager.")
                .font(.system(size: 13))
                .foregroundStyle(Desk.dim)
            Text("Per-app sideloaded IPAs are not recommended because free Apple accounts are limited to 3 apps every 7 days. WidgetKit launchers are omitted to avoid extra background overhead and AGPL-3.0 licensing constraints.")
                .font(.system(size: 13))
                .foregroundStyle(Desk.dim)
        }
        .padding(16)
        .deskCard()
    }

    private func stepRow(number: String, text: String) -> some View {
        HStack(alignment: .top, spacing: 10) {
            Text(number)
                .font(.system(size: 12, weight: .bold))
                .foregroundStyle(Desk.accentLight)
                .frame(width: 20, height: 20)
                .background(Desk.accent.opacity(0.14), in: Circle())
            Text(text)
                .font(.system(size: 13))
                .foregroundStyle(Desk.dim)
        }
    }

    private func loadAssets() {
        let targetApp = app
        Task.detached(priority: .userInitiated) {
            let png = AppIconExtractor.iconPNGData(for: targetApp, size: 180)
            let url = AppIconExtractor.iconFileURL(for: targetApp)
            let img = png.flatMap { UIImage(data: $0) }
            let profileData = Self.makeMobileConfigData(app: targetApp, iconPNG: png)
            let tempFile = Self.writeTempProfile(data: profileData, launchID: targetApp.launchID)
            await MainActor.run {
                iconPNGData = png
                iconURL = url
                iconImage = img
                profileFileURL = tempFile
            }
        }
    }

    private func serveWebClipInSafari() {
        errorMessage = nil
        let data = Self.makeMobileConfigData(app: app, iconPNG: iconPNGData)
        guard let token = EphemeralLauncherServer.randomHexToken(byteCount: 16) else {
            errorMessage = "Could not generate a one-time token."
            return
        }
        let path = "/profile/" + token + ".mobileconfig"
        server.serve(
            path: path,
            contentType: "application/x-apple-aspen-config",
            payload: data,
            timeoutSeconds: 120
        ) { result in
            switch result {
            case .success(let url):
                statusMessage = "Serving profile locally for 120 seconds. Complete install in Safari."
                openURL(url)
            case .failure(let err):
                errorMessage = err.localizedDescription
            }
        }
    }

    private func servePWALauncherInSafari() {
        errorMessage = nil
        let data = Self.makePWALauncherHTML(app: app, iconPNG: iconPNGData)
        guard let token = EphemeralLauncherServer.randomHexToken(byteCount: 16) else {
            errorMessage = "Could not generate a one-time token."
            return
        }
        let path = "/launcher/" + token
        server.serve(
            path: path,
            contentType: "text/html; charset=utf-8",
            payload: data,
            timeoutSeconds: 120
        ) { result in
            switch result {
            case .success(let url):
                statusMessage = "Serving launcher page locally for 120 seconds."
                openURL(url)
            case .failure(let err):
                errorMessage = err.localizedDescription
            }
        }
    }

    private func cleanupProfileFile() {
        if let profileFileURL {
            try? FileManager.default.removeItem(at: profileFileURL)
            self.profileFileURL = nil
        }
    }

    private static func writeTempProfile(data: Data, launchID: String) -> URL? {
        guard MacAppCatalogPolicy.isValidLaunchID(launchID) else {
            return nil
        }
        let url = FileManager.default.temporaryDirectory.appendingPathComponent(launchID + ".mobileconfig")
        do {
            try data.write(to: url, options: .atomic)
            return url
        } catch {
            return nil
        }
    }

    private static func makeMobileConfigData(app: MacApp, iconPNG: Data?) -> Data {
        let escapedName = MacAppCatalogPolicy.escapeXML(app.name)
        let escapedID = MacAppCatalogPolicy.escapeXML(app.launchID)
        let rawLaunchURL = "henge://launch-app?id=" + app.launchID
        let escapedURL = MacAppCatalogPolicy.escapeXML(rawLaunchURL)
        let clipUUID = UUID().uuidString.uppercased()
        let profileUUID = UUID().uuidString.uppercased()

        var lines: [String] = [
            "<?xml version=\"1.0\" encoding=\"UTF-8\"?>",
            "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">",
            "<plist version=\"1.0\">",
            "<dict>",
            "  <key>PayloadContent</key>",
            "  <array>",
            "    <dict>",
            "      <key>FullScreen</key>",
            "      <false/>"
        ]
        if let iconPNG, !iconPNG.isEmpty {
            let b64 = iconPNG.base64EncodedString(options: [.lineLength64Characters, .endLineWithLineFeed])
            lines.append("      <key>Icon</key>")
            lines.append("      <data>")
            lines.append(b64)
            lines.append("      </data>")
        }
        lines.append(contentsOf: [
            "      <key>IsRemovable</key>",
            "      <true/>",
            "      <key>Label</key>",
            "      <string>\(escapedName)</string>",
            "      <key>PayloadDescription</key>",
            "      <string>Adds a Home Screen shortcut for \(escapedName) in MadOS.</string>",
            "      <key>PayloadDisplayName</key>",
            "      <string>\(escapedName)</string>",
            "      <key>PayloadIdentifier</key>",
            "      <string>org.mados.webclip.\(escapedID).\(clipUUID)</string>",
            "      <key>PayloadType</key>",
            "      <string>com.apple.webClip.managed</string>",
            "      <key>PayloadUUID</key>",
            "      <string>\(clipUUID)</string>",
            "      <key>PayloadVersion</key>",
            "      <integer>1</integer>",
            "      <key>Precomposed</key>",
            "      <true/>",
            "      <key>URL</key>",
            "      <string>\(escapedURL)</string>",
            "    </dict>",
            "  </array>",
            "  <key>PayloadDisplayName</key>",
            "  <string>\(escapedName) Shortcut</string>",
            "  <key>PayloadIdentifier</key>",
            "  <string>org.mados.webclip.profile.\(escapedID).\(profileUUID)</string>",
            "  <key>PayloadRemovalDisallowed</key>",
            "  <false/>",
            "  <key>PayloadType</key>",
            "  <string>Configuration</string>",
            "  <key>PayloadUUID</key>",
            "  <string>\(profileUUID)</string>",
            "  <key>PayloadVersion</key>",
            "  <integer>1</integer>",
            "</dict>",
            "</plist>"
        ])
        let xml = lines.joined(separator: "\n")
        return Data(xml.utf8)
    }

    nonisolated private static func makePWALauncherHTML(app: MacApp, iconPNG: Data?) -> Data {
        let escapedName = MacAppCatalogPolicy.escapeXML(app.name)
        let rawLaunchURL = "henge://launch-app?id=" + app.launchID
        let escapedURL = MacAppCatalogPolicy.escapeXML(rawLaunchURL)

        var iconHead = ""
        var iconBody = ""
        if let iconPNG, !iconPNG.isEmpty {
            let b64 = iconPNG.base64EncodedString()
            iconHead = "<link rel=\"apple-touch-icon\" href=\"data:image/png;base64,\(b64)\">"
            iconBody = "<img class=\"icon\" src=\"data:image/png;base64,\(b64)\" alt=\"\(escapedName)\">"
        }

        let lines: [String] = [
            "<!doctype html>",
            "<html><head><meta charset=\"utf-8\">",
            "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">",
            "<meta name=\"apple-mobile-web-app-capable\" content=\"yes\">",
            "<meta name=\"apple-mobile-web-app-title\" content=\"\(escapedName)\">",
            iconHead,
            "<title>\(escapedName)</title>",
            "<style>",
            ":root{color-scheme:light dark;font-family:-apple-system,system-ui,sans-serif}",
            "body{margin:0;min-height:100vh;display:flex;align-items:center;justify-content:center;background:#0b0c10;color:#f2f3f7;padding:24px;box-sizing:border-box}",
            "@media (prefers-color-scheme:light){body{background:#f2f3f7;color:#111318}}",
            ".card{max-width:340px;width:100%;text-align:center;padding:28px 22px;border-radius:24px;background:rgba(127,127,140,0.14)}",
            ".icon{width:96px;height:96px;border-radius:22px;margin-bottom:16px}",
            "h1{font-size:22px;margin:0 0 8px}",
            "p{font-size:14px;opacity:0.75;margin:0 0 22px;line-height:1.4}",
            ".btn{display:block;padding:14px 18px;border-radius:999px;background:#2e6bff;color:#fff;text-decoration:none;font-weight:700}",
            "</style></head><body><main class=\"card\">",
            iconBody,
            "<h1>\(escapedName)</h1>",
            "<p>Tap Share and Add to Home Screen in Safari. Tap below to open in MadOS.</p>",
            "<a class=\"btn\" href=\"\(escapedURL)\">Launch in MadOS</a>",
            "</main></body></html>"
        ]
        return Data(lines.joined(separator: "\n").utf8)
    }
}

@MainActor
private final class EphemeralLauncherServer: ObservableObject {
    private static let maxHeaderBytes = 16 * 1024

    private let queue = DispatchQueue(label: "org.mados.ephemeral-launcher")
    private var listener: NWListener?
    private var timeoutTask: Task<Void, Never>?
    private var activePath: String = ""
    private var activeContentType: String = "application/octet-stream"
    private var activePayload: Data = Data()
    private var boundPort: UInt16 = 0
    private var pendingStartCompletion: ((Result<URL, Error>) -> Void)?

    static func randomHexToken(byteCount: Int) -> String? {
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

    func serve(
        path: String,
        contentType: String,
        payload: Data,
        timeoutSeconds: UInt64,
        completion: @escaping (Result<URL, Error>) -> Void
    ) {
        stop()
        activePath = path
        activeContentType = contentType
        activePayload = payload
        pendingStartCompletion = completion

        let params = NWParameters.tcp
        params.includePeerToPeer = false
        params.requiredLocalEndpoint = .hostPort(host: .ipv4(.loopback), port: .any)

        let nwListener: NWListener
        do {
            nwListener = try NWListener(using: params)
        } catch {
            let cb = pendingStartCompletion
            pendingStartCompletion = nil
            cb?(.failure(error))
            return
        }

        listener = nwListener

        nwListener.stateUpdateHandler = { [weak self] state in
            Task { @MainActor in
                guard let self, self.listener === nwListener else { return }
                switch state {
                case .ready:
                    guard let portValue = nwListener.port?.rawValue, portValue > 0 else {
                        self.finishStart(.failure(NSError(domain: "EphemeralLauncherServer", code: 1, userInfo: [NSLocalizedDescriptionKey: "Failed to bind loopback port."])))
                        self.stop()
                        return
                    }
                    self.boundPort = portValue
                    self.scheduleTimeout(seconds: timeoutSeconds)
                    let urlString = "http://127.0.0.1:\(portValue)" + self.activePath
                    if let url = URL(string: urlString) {
                        self.finishStart(.success(url))
                    } else {
                        self.finishStart(.failure(NSError(domain: "EphemeralLauncherServer", code: 2, userInfo: [NSLocalizedDescriptionKey: "Invalid local URL."])))
                        self.stop()
                    }
                case .failed(let error):
                    self.finishStart(.failure(error))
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
                self.handleConnection(conn)
            }
        }

        nwListener.start(queue: queue)
    }

    func stop() {
        timeoutTask?.cancel()
        timeoutTask = nil
        listener?.cancel()
        listener = nil
        boundPort = 0
        activePath = ""
        activePayload = Data()
        pendingStartCompletion = nil
    }

    private func finishStart(_ result: Result<URL, Error>) {
        let cb = pendingStartCompletion
        pendingStartCompletion = nil
        cb?(result)
    }

    private func scheduleTimeout(seconds: UInt64) {
        timeoutTask?.cancel()
        timeoutTask = Task { [weak self] in
            do {
                try await Task.sleep(nanoseconds: seconds * 1_000_000_000)
            } catch {
                return
            }
            await MainActor.run {
                self?.stop()
            }
        }
    }

    private func handleConnection(_ conn: NWConnection) {
        conn.start(queue: queue)
        receiveRequest(conn: conn, accumulated: Data())
    }

    private func receiveRequest(conn: NWConnection, accumulated: Data) {
        conn.receive(minimumIncompleteLength: 1, maximumLength: 4096) { [weak self] content, _, isComplete, error in
            Task { @MainActor in
                guard let self else {
                    conn.cancel()
                    return
                }
                if error != nil {
                    conn.cancel()
                    return
                }
                var buf = accumulated
                if let content {
                    buf.append(content)
                }
                if buf.count > Self.maxHeaderBytes {
                    self.sendResponse(conn: conn, status: "431 Request Header Fields Too Large", contentType: "text/plain", body: Data("Too large".utf8))
                    return
                }
                let sep = Data([13, 10, 13, 10])
                if let range = buf.range(of: sep) {
                    let headerData = buf.subdata(in: 0..<range.lowerBound)
                    self.processHeaders(conn: conn, headerData: headerData)
                    return
                }
                if isComplete {
                    self.sendResponse(conn: conn, status: "400 Bad Request", contentType: "text/plain", body: Data("Bad request".utf8))
                    return
                }
                self.receiveRequest(conn: conn, accumulated: buf)
            }
        }
    }

    private func processHeaders(conn: NWConnection, headerData: Data) {
        guard let text = String(data: headerData, encoding: .utf8) else {
            sendResponse(conn: conn, status: "400 Bad Request", contentType: "text/plain", body: Data("Bad request".utf8))
            return
        }
        let lines = text.components(separatedBy: "\r\n")
        guard let requestLine = lines.first else {
            sendResponse(conn: conn, status: "400 Bad Request", contentType: "text/plain", body: Data("Bad request".utf8))
            return
        }
        let parts = requestLine.split(separator: " ", omittingEmptySubsequences: false)
        guard parts.count == 3,
              (parts[2] == "HTTP/1.1" || parts[2] == "HTTP/1.0") else {
            sendResponse(conn: conn, status: "400 Bad Request", contentType: "text/plain", body: Data("Bad request".utf8))
            return
        }
        let method = String(parts[0])
        let target = String(parts[1])

        var hostHeader: String?
        var seenHost = false
        for line in lines.dropFirst() {
            guard let colon = line.firstIndex(of: ":") else {
                sendResponse(conn: conn, status: "400 Bad Request", contentType: "text/plain", body: Data("Bad header".utf8))
                return
            }
            let name = line[..<colon].trimmingCharacters(in: .whitespaces).lowercased()
            let value = line[line.index(after: colon)...].trimmingCharacters(in: .whitespaces)
            if name == "host" {
                if seenHost {
                    sendResponse(conn: conn, status: "400 Bad Request", contentType: "text/plain", body: Data("Duplicate Host".utf8))
                    return
                }
                seenHost = true
                hostHeader = value
            }
        }

        guard let host = hostHeader,
              host.withCString({ hv_webui_host_valid($0, boundPort) }) != 0 else {
            sendResponse(conn: conn, status: "403 Forbidden", contentType: "text/plain", body: Data("Forbidden".utf8))
            return
        }

        guard method == "GET", target == activePath, !activePath.isEmpty else {
            sendResponse(conn: conn, status: "404 Not Found", contentType: "text/plain", body: Data("Not found".utf8))
            return
        }

        sendResponse(conn: conn, status: "200 OK", contentType: activeContentType, body: activePayload)
    }

    private func sendResponse(conn: NWConnection, status: String, contentType: String, body: Data) {
        let len = body.count
        let header = [
            "HTTP/1.1 \(status)",
            "Content-Type: \(contentType)",
            "Content-Length: \(len)",
            "Cache-Control: no-store",
            "X-Content-Type-Options: nosniff",
            "Referrer-Policy: no-referrer",
            "Connection: close",
            "",
            ""
        ].joined(separator: "\r\n")
        var data = Data(header.utf8)
        data.append(body)
        conn.send(content: data, completion: .contentProcessed { _ in
            conn.cancel()
        })
    }
}

// SPDX-License-Identifier: GPL-2.0-or-later
import Foundation

enum MadOSMode: String, CaseIterable, Identifiable {
    case apps
    case desktop

    static let preferredModeKey = "henge.mados.mode"

    var id: String { rawValue }

    var title: String {
        switch self {
        case .apps: return "Apps"
        case .desktop: return "Desktop"
        }
    }
}

enum InitialModeTab: Equatable {
    case apps
    case macs
    case install
}

enum LaunchRoute: Equatable {
    case launchApp(id: String)
    case switchMode(MadOSMode)
}

enum LaunchGateDecision: Equatable {
    case allowed
    case needsConsent
    case needsBrowserTrust
    case needsRelaunchForSingleAppLimit
}

enum MacAppCatalogPolicy {
    private static let maxLaunchIDLength = 96
    private static let maxURLLaunchIDBytes = 128

    /// Returns `.apps` when preferredMode is `.apps`, else `.macs` if any Mac exists, else `.install`.
    static func initialModeTab(preferredMode: MadOSMode, hasInstalledApps: Bool, machineCount: Int) -> InitialModeTab {
        if preferredMode == .apps {
            return .apps
        }
        _ = hasInstalledApps
        return machineCount > 0 ? .macs : .install
    }

    /// Produces a container-UUID-independent ASCII `[a-z0-9._-]` identifier (<= 96 chars, no `..`).
    /// Appends a deterministic FNV-1a hex suffix when the source is empty, altered by sanitization, or truncated.
    static func stableLaunchID(bundleIdentifier: String, bundleFileName: String) -> String {
        let trimmedBundleID = bundleIdentifier.trimmingCharacters(in: .whitespacesAndNewlines)
        let rawSource: String
        if !trimmedBundleID.isEmpty {
            rawSource = trimmedBundleID
        } else {
            let trimmedName = bundleFileName.trimmingCharacters(in: .whitespacesAndNewlines)
            if trimmedName.lowercased().hasSuffix(".app") && trimmedName.count > 4 {
                let end = trimmedName.index(trimmedName.endIndex, offsetBy: -4)
                rawSource = String(trimmedName[..<end])
            } else {
                rawSource = trimmedName
            }
        }

        let lowerSource = rawSource.lowercased()
        var sanitized = ""
        sanitized.reserveCapacity(rawSource.utf8.count)
        var lastWasDot = false
        for byte in lowerSource.utf8 {
            let ch: Character
            if (byte >= 97 && byte <= 122) || (byte >= 48 && byte <= 57) || byte == 95 || byte == 45 {
                ch = Character(UnicodeScalar(byte))
                lastWasDot = false
            } else if byte == 46 {
                if lastWasDot {
                    continue
                }
                ch = "."
                lastWasDot = true
            } else {
                ch = "-"
                lastWasDot = false
            }
            sanitized.append(ch)
        }

        let trimmedSanitized = trimEdgePunctuation(sanitized)
        let needsSuffix = trimmedSanitized.isEmpty
            || trimmedSanitized != lowerSource
            || trimmedSanitized.count > maxLaunchIDLength

        if !needsSuffix {
            return trimmedSanitized
        }

        let hashHex = fnv1aHex(lowerSource)
        let base = trimmedSanitized.isEmpty ? "app" : trimmedSanitized
        let maxPrefix = maxLaunchIDLength - 1 - hashHex.count
        let prefix = trimEdgePunctuation(String(base.prefix(maxPrefix)))
        let finalPrefix = prefix.isEmpty ? "app" : prefix
        return finalPrefix + "-" + hashHex
    }

    /// Parses only `henge://launch-app?id=<launchID>`, `henge://mode/apps`, and `henge://mode/desktop`.
    static func parseLaunchURL(_ url: URL) -> LaunchRoute? {
        guard let components = URLComponents(url: url, resolvingAgainstBaseURL: false) else {
            return nil
        }
        guard let scheme = components.scheme?.lowercased(), scheme == "henge" else {
            return nil
        }
        guard components.user == nil,
              components.password == nil,
              components.port == nil,
              components.fragment == nil,
              let host = components.host?.lowercased() else {
            return nil
        }

        switch host {
        case "launch-app", "open-app":
            guard components.path.isEmpty,
                  let items = components.queryItems,
                  items.count == 1,
                  items[0].name == "id",
                  let launchID = items[0].value,
                  isValidLaunchID(launchID) else {
                return nil
            }
            return .launchApp(id: launchID)
        case "mode":
            guard components.queryItems == nil else {
                return nil
            }
            switch components.path {
            case "/apps":
                return .switchMode(.apps)
            case "/desktop":
                return .switchMode(.desktop)
            default:
                return nil
            }
        default:
            return nil
        }
    }

    /// Enforces consent, Chromium browser-trust, and single-app-per-launch limits with zero bypass.
    static func canAutoLaunch(
        consentGranted: Bool,
        isChromium: Bool,
        browserTrustGranted: Bool,
        tlAlreadyUsed: Bool
    ) -> LaunchGateDecision {
        if !consentGranted {
            return .needsConsent
        }
        if isChromium && !browserTrustGranted {
            return .needsBrowserTrust
        }
        if tlAlreadyUsed {
            return .needsRelaunchForSingleAppLimit
        }
        return .allowed
    }

    /// Escapes XML special characters for plist/HTML generation.
    static func escapeXML(_ value: String) -> String {
        var out = ""
        out.reserveCapacity(value.count)
        for ch in value {
            switch ch {
            case "&": out.append("&amp;")
            case "<": out.append("&lt;")
            case ">": out.append("&gt;")
            case "\"": out.append("&quot;")
            case "'": out.append("&apos;")
            default: out.append(ch)
            }
        }
        return out
    }

    static func isValidLaunchID(_ launchID: String) -> Bool {
        let bytes = Array(launchID.utf8)
        guard bytes.count >= 1 && bytes.count <= maxURLLaunchIDBytes else {
            return false
        }
        if launchID.contains("..") {
            return false
        }
        for byte in bytes {
            let isUpper = byte >= 65 && byte <= 90
            let isLower = byte >= 97 && byte <= 122
            let isDigit = byte >= 48 && byte <= 57
            let isPunct = byte == 46 || byte == 95 || byte == 45
            if !(isUpper || isLower || isDigit || isPunct) {
                return false
            }
        }
        return true
    }

    private static func trimEdgePunctuation(_ value: String) -> String {
        var chars = Array(value)
        while let first = chars.first, first == "." || first == "-" || first == "_" {
            chars.removeFirst()
        }
        while let last = chars.last, last == "." || last == "-" || last == "_" {
            chars.removeLast()
        }
        return String(chars)
    }

    private static func fnv1aHex(_ value: String) -> String {
        var hash: UInt64 = 14_695_981_039_346_656_037
        let prime: UInt64 = 1_099_511_628_211
        for byte in value.utf8 {
            hash ^= UInt64(byte)
            hash = hash &* prime
        }
        let hex = String(hash, radix: 16, uppercase: false)
        if hex.count >= 16 {
            return hex
        }
        return String(repeating: "0", count: 16 - hex.count) + hex
    }
}

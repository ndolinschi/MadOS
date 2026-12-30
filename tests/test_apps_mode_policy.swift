// SPDX-License-Identifier: GPL-2.0-or-later
import Foundation

var failures = 0
func check(_ cond: Bool, _ msg: String) {
    if !cond {
        fputs("FAIL: \(msg)\n", stderr)
        failures += 1
    }
}

func isSafeLaunchID(_ id: String) -> Bool {
    if id.isEmpty || id.count > 96 || id.contains("..") {
        return false
    }
    for byte in id.utf8 {
        let ok = (byte >= 97 && byte <= 122)
            || (byte >= 48 && byte <= 57)
            || byte == 46 || byte == 95 || byte == 45
        if !ok { return false }
    }
    return true
}

// Mode titles and initial tab policy
check(MadOSMode.preferredModeKey == "henge.mados.mode", "preferred mode key matches contract")
check(MadOSMode.apps.title == "Apps", "apps mode title")
check(MadOSMode.desktop.title == "Desktop", "desktop mode title")
check(MacAppCatalogPolicy.initialModeTab(preferredMode: .apps, hasInstalledApps: false, machineCount: 0) == .apps, "apps mode always opens Apps")
check(MacAppCatalogPolicy.initialModeTab(preferredMode: .apps, hasInstalledApps: true, machineCount: 2) == .apps, "apps mode opens Apps with machines")
check(MacAppCatalogPolicy.initialModeTab(preferredMode: .desktop, hasInstalledApps: true, machineCount: 1) == .macs, "desktop mode with machines opens Macs")
check(MacAppCatalogPolicy.initialModeTab(preferredMode: .desktop, hasInstalledApps: false, machineCount: 0) == .install, "desktop mode with no machines opens Install")

// Stable launch IDs
let idClean = MacAppCatalogPolicy.stableLaunchID(bundleIdentifier: "com.example.MyApp", bundleFileName: "MyApp.app")
check(idClean == "com.example.myapp", "clean bundle ID lowercased")
check(isSafeLaunchID(idClean), "clean launch ID safe")

let idFallbackA = MacAppCatalogPolicy.stableLaunchID(bundleIdentifier: "", bundleFileName: "My App.app")
let idFallbackB = MacAppCatalogPolicy.stableLaunchID(bundleIdentifier: "", bundleFileName: "My-App.app")
check(idFallbackA != idFallbackB, "sanitized fallback IDs do not collide")
check(isSafeLaunchID(idFallbackA) && isSafeLaunchID(idFallbackB), "fallback IDs are safe ASCII")

let idEmpty = MacAppCatalogPolicy.stableLaunchID(bundleIdentifier: "", bundleFileName: "")
let idEmpty2 = MacAppCatalogPolicy.stableLaunchID(bundleIdentifier: "   ", bundleFileName: "")
check(idEmpty == idEmpty2 && idEmpty.hasPrefix("app-") && isSafeLaunchID(idEmpty), "empty inputs deterministic and safe")

let idDotDot = MacAppCatalogPolicy.stableLaunchID(bundleIdentifier: "com..evil...app", bundleFileName: "Evil.app")
check(!idDotDot.contains("..") && isSafeLaunchID(idDotDot), "dot-dot sanitized out of launch ID")

let longBundle = String(repeating: "a", count: 140)
let idLong = MacAppCatalogPolicy.stableLaunchID(bundleIdentifier: longBundle, bundleFileName: "Long.app")
let idLong2 = MacAppCatalogPolicy.stableLaunchID(bundleIdentifier: longBundle + "b", bundleFileName: "Long.app")
check(idLong.count <= 96 && idLong2.count <= 96 && idLong != idLong2 && isSafeLaunchID(idLong), "long IDs truncated with deterministic suffix")

// URL parsing: allowed routes
if let u = URL(string: "henge://launch-app?id=com.example.app_1-2") {
    check(MacAppCatalogPolicy.parseLaunchURL(u) == .launchApp(id: "com.example.app_1-2"), "valid launch-app route")
} else {
    check(false, "failed to construct valid launch-app URL")
}
if let u = URL(string: "HENGE://launch-app?id=App.One") {
    check(MacAppCatalogPolicy.parseLaunchURL(u) == .launchApp(id: "App.One"), "case-insensitive scheme and uppercase ID allowed")
} else {
    check(false, "failed to construct uppercase URL")
}
if let u = URL(string: "henge://mode/apps") {
    check(MacAppCatalogPolicy.parseLaunchURL(u) == .switchMode(.apps), "mode apps route")
} else {
    check(false, "failed to construct mode apps URL")
}
if let u = URL(string: "henge://mode/desktop") {
    check(MacAppCatalogPolicy.parseLaunchURL(u) == .switchMode(.desktop), "mode desktop route")
} else {
    check(false, "failed to construct mode desktop URL")
}

// URL parsing: rejected routes
let maxID = String(repeating: "x", count: 128)
let overID = String(repeating: "x", count: 129)
if let u = URL(string: "henge://launch-app?id=" + maxID) {
    check(MacAppCatalogPolicy.parseLaunchURL(u) == .launchApp(id: maxID), "128-byte launch ID accepted")
} else {
    check(false, "failed to construct 128-byte ID URL")
}

let badURLs = [
    "http://launch-app?id=com.example.app",
    "https://mode/apps",
    "henge://launch-app?id=" + overID,
    "henge://launch-app?id=",
    "henge://launch-app?id=a..b",
    "henge://launch-app?id=a%2Fb",
    "henge://launch-app?id=a%5Cb",
    "henge://launch-app?id=a%20b",
    "henge://launch-app?id=a&extra=1",
    "henge://launch-app/sub?id=abc",
    "henge://launch-app?id=abc#frag",
    "henge://mode/apps?x=1",
    "henge://mode/apps/",
    "henge://mode/settings",
    "henge://install?url=https://evil.com/a.dmg",
    "henge://jit/enable",
    "file:///tmp/App.app"
]
for raw in badURLs {
    if let u = URL(string: raw) {
        check(MacAppCatalogPolicy.parseLaunchURL(u) == nil, "rejected URL: \(raw)")
    }
}

// Auto-launch gate policy: zero bypass
check(MacAppCatalogPolicy.canAutoLaunch(consentGranted: false, isChromium: false, browserTrustGranted: false, tlAlreadyUsed: false) == .needsConsent, "no consent blocks normal app")
check(MacAppCatalogPolicy.canAutoLaunch(consentGranted: false, isChromium: true, browserTrustGranted: true, tlAlreadyUsed: true) == .needsConsent, "consent checked before trust and limit")
check(MacAppCatalogPolicy.canAutoLaunch(consentGranted: true, isChromium: true, browserTrustGranted: false, tlAlreadyUsed: false) == .needsBrowserTrust, "chromium requires browser trust")
check(MacAppCatalogPolicy.canAutoLaunch(consentGranted: true, isChromium: true, browserTrustGranted: false, tlAlreadyUsed: true) == .needsBrowserTrust, "browser trust checked before single-app limit")
check(MacAppCatalogPolicy.canAutoLaunch(consentGranted: true, isChromium: false, browserTrustGranted: false, tlAlreadyUsed: true) == .needsRelaunchForSingleAppLimit, "single-app limit requires relaunch")
check(MacAppCatalogPolicy.canAutoLaunch(consentGranted: true, isChromium: false, browserTrustGranted: false, tlAlreadyUsed: false) == .allowed, "normal app allowed with consent")
check(MacAppCatalogPolicy.canAutoLaunch(consentGranted: true, isChromium: true, browserTrustGranted: true, tlAlreadyUsed: false) == .allowed, "chromium app allowed with consent and trust")

// XML escaping
let rawXML = "A & B <tag> \"q\" 's'"
let escapedXML = MacAppCatalogPolicy.escapeXML(rawXML)
check(escapedXML == "A &amp; B &lt;tag&gt; &quot;q&quot; &apos;s&apos;", "XML special characters escaped")

if failures > 0 { exit(1) }
print("test_apps_mode_policy: ok")

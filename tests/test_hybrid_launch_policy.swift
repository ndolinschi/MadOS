// SPDX-License-Identifier: GPL-2.0-or-later
import Foundation

@main
struct HybridLaunchPolicyTests {
    static func check(_ cond: Bool, _ msg: String) {
        if !cond {
            fputs("FAIL: \(msg)\n", stderr)
            exit(1)
        }
    }

    static func main() {
        // 1. CLI program routes to Apps mode when consent granted, else gates.
        check(
            HybridLaunchPolicy.decide(
                kind: .program, arm64: true, intel: false, isChromium: false,
                consentGranted: true, browserTrustGranted: false, tlAlreadyUsed: false,
                hasVM: true, vmRunning: false, jitReady: true
            ) == .runInAppsMode,
            "program should run in Apps mode"
        )
        check(
            HybridLaunchPolicy.decide(
                kind: .program, arm64: true, intel: false, isChromium: false,
                consentGranted: false, browserTrustGranted: false, tlAlreadyUsed: false,
                hasVM: true, vmRunning: false, jitReady: true
            ) == .needsConsent,
            "program requires consent"
        )

        // 2. Chromium AppKit requires browser trust opt-in.
        check(
            HybridLaunchPolicy.decide(
                kind: .appkit, arm64: true, intel: false, isChromium: true,
                consentGranted: true, browserTrustGranted: false, tlAlreadyUsed: false,
                hasVM: true, vmRunning: false, jitReady: true
            ) == .needsBrowserTrust,
            "chromium app requires browser trust"
        )

        // 3. SwiftUI & Catalyst auto-route to Coherence VM without needing tl/ consent.
        check(
            HybridLaunchPolicy.decide(
                kind: .swiftui, arm64: true, intel: false, isChromium: false,
                consentGranted: false, browserTrustGranted: false, tlAlreadyUsed: false,
                hasVM: true, vmRunning: false, jitReady: true
            ) == .launchInCoherenceVM,
            "swiftui should route to Coherence VM"
        )
        check(
            HybridLaunchPolicy.decide(
                kind: .catalyst, arm64: true, intel: false, isChromium: false,
                consentGranted: true, browserTrustGranted: false, tlAlreadyUsed: false,
                hasVM: false, vmRunning: false, jitReady: true
            ) == .needsVMSetup,
            "catalyst with no VM needs setup"
        )
        check(
            HybridLaunchPolicy.decide(
                kind: .swiftui, arm64: true, intel: false, isChromium: false,
                consentGranted: true, browserTrustGranted: false, tlAlreadyUsed: false,
                hasVM: true, vmRunning: false, jitReady: false
            ) == .needsJITForVM,
            "stopped VM with JIT off needs JIT"
        )
        check(
            HybridLaunchPolicy.decide(
                kind: .swiftui, arm64: true, intel: false, isChromium: false,
                consentGranted: true, browserTrustGranted: false, tlAlreadyUsed: true,
                hasVM: true, vmRunning: false, jitReady: true
            ) == .needsRelaunchForVM,
            "VM after tl/ run needs relaunch"
        )

        // 4. Intel-only apps show honest warning before attempting VM.
        check(
            HybridLaunchPolicy.decide(
                kind: .intel, arm64: false, intel: true, isChromium: false,
                consentGranted: true, browserTrustGranted: false, tlAlreadyUsed: false,
                hasVM: true, vmRunning: true, jitReady: true
            ) == .intelUnsupportedWarning,
            "intel-only app must warn first"
        )
        check(
            HybridLaunchPolicy.decide(
                kind: .intel, arm64: false, intel: true, isChromium: false,
                consentGranted: true, browserTrustGranted: false, tlAlreadyUsed: false,
                hasVM: true, vmRunning: true, jitReady: true,
                allowIntelAttemptInVM: true
            ) == .launchInCoherenceVM,
            "intel-only app with explicit override tries Coherence VM"
        )

        // 5. Fallback from failed AppKit load (preferCoherenceVM).
        check(
            HybridLaunchPolicy.decide(
                kind: .appkit, arm64: true, intel: false, isChromium: false,
                consentGranted: true, browserTrustGranted: false, tlAlreadyUsed: false,
                hasVM: true, vmRunning: true, jitReady: true,
                preferCoherenceVM: true
            ) == .launchInCoherenceVM,
            "preferCoherenceVM routes AppKit to Coherence VM"
        )

        print("test_hybrid_launch_policy: ok")
    }
}

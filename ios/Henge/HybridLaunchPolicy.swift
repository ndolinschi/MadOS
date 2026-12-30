// SPDX-License-Identifier: GPL-2.0-or-later
import Foundation

enum HybridAppKind: Equatable {
    case program
    case appkit
    case swiftui
    case catalyst
    case intel
}

enum HybridLaunchDecision: Equatable {
    case runInAppsMode
    case launchInCoherenceVM
    case needsConsent
    case needsBrowserTrust
    case needsRelaunchForSingleAppLimit
    case needsRelaunchForVM
    case needsVMSetup
    case needsJITForVM
    case intelUnsupportedWarning
}

enum HybridLaunchPolicy {
    /// Routes each Mac app honestly between Apps Mode (tl/) and headless Coherence VM.
    /// Intel-only apps require explicit opt-in before attempting VM launch because MadOS's
    /// emulated CPU does not implement FEAT_FlagM2 or hardware TSO required by Rosetta 2.
    static func decide(
        kind: HybridAppKind,
        arm64: Bool,
        intel: Bool,
        isChromium: Bool,
        consentGranted: Bool,
        browserTrustGranted: Bool,
        tlAlreadyUsed: Bool,
        hasVM: Bool,
        vmRunning: Bool,
        jitReady: Bool,
        allowIntelAttemptInVM: Bool = false,
        preferCoherenceVM: Bool = false
    ) -> HybridLaunchDecision {
        if (kind == .intel || (!arm64 && intel)) && !allowIntelAttemptInVM {
            return .intelUnsupportedWarning
        }

        let tlEligible = !preferCoherenceVM && (kind == .program || (kind == .appkit && arm64))
        if tlEligible {
            let gate = MacAppCatalogPolicy.canAutoLaunch(
                consentGranted: consentGranted,
                isChromium: isChromium,
                browserTrustGranted: browserTrustGranted,
                tlAlreadyUsed: tlAlreadyUsed
            )
            switch gate {
            case .allowed:
                return .runInAppsMode
            case .needsConsent:
                return .needsConsent
            case .needsBrowserTrust:
                return .needsBrowserTrust
            case .needsRelaunchForSingleAppLimit:
                return .needsRelaunchForSingleAppLimit
            }
        }

        if tlAlreadyUsed {
            return .needsRelaunchForVM
        }
        if !hasVM {
            return .needsVMSetup
        }
        if !vmRunning && !jitReady {
            return .needsJITForVM
        }
        return .launchInCoherenceVM
    }
}

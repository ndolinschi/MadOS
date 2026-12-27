// SPDX-License-Identifier: GPL-2.0-or-later
import Foundation

/// Pure state policy for transitioning seamlessly from first-launch macOS installation into the guest desktop.
enum InstallTransitionPolicy {
    enum InitialTab: Equatable {
        case macs
        case install
    }

    static let autoLaunchDelaySeconds = 2

    /// Shows the installer on first launch when no Mac exists yet; otherwise opens the Macs library.
    static func initialTab(machineCount: Int) -> InitialTab {
        machineCount == 0 ? .install : .macs
    }

    /// True once the installer finished tearing down its VM and the app can immediately boot the installed Mac.
    static func canLaunchImmediately(vmCanStart: Bool, teardownSucceeded: Bool) -> Bool {
        vmCanStart && teardownSucceeded
    }

    /// Decrements the auto-launch countdown and reports whether it is time to enter macOS.
    static func tickCountdown(remaining: Int, cancelled: Bool) -> (remaining: Int, shouldLaunch: Bool) {
        if cancelled { return (0, false) }
        if remaining <= 1 { return (0, true) }
        return (remaining - 1, false)
    }
}

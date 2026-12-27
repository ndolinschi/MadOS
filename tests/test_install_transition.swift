// SPDX-License-Identifier: GPL-2.0-or-later
import Foundation

var failures = 0
func check(_ cond: Bool, _ msg: String) {
    if !cond {
        fputs("FAIL: \(msg)\n", stderr)
        failures += 1
    }
}

check(InstallTransitionPolicy.initialTab(machineCount: 0) == .install, "empty library opens Install")
check(InstallTransitionPolicy.initialTab(machineCount: 1) == .macs, "existing library opens Macs")
check(InstallTransitionPolicy.canLaunchImmediately(vmCanStart: true, teardownSucceeded: true), "ready when torn down")
check(!InstallTransitionPolicy.canLaunchImmediately(vmCanStart: false, teardownSucceeded: true), "blocked when VM busy")
check(!InstallTransitionPolicy.canLaunchImmediately(vmCanStart: true, teardownSucceeded: false), "blocked on teardown error")

let t1 = InstallTransitionPolicy.tickCountdown(remaining: 2, cancelled: false)
check(t1.remaining == 1 && !t1.shouldLaunch, "countdown ticks 2 -> 1")
let t2 = InstallTransitionPolicy.tickCountdown(remaining: t1.remaining, cancelled: false)
check(t2.remaining == 0 && t2.shouldLaunch, "countdown ticks 1 -> launch")
let t3 = InstallTransitionPolicy.tickCountdown(remaining: 1, cancelled: true)
check(t3.remaining == 0 && !t3.shouldLaunch, "cancelled countdown never launches")

if failures > 0 { exit(1) }
print("test_install_transition: ok")

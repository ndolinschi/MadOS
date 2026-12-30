// SPDX-License-Identifier: GPL-2.0-or-later
import Foundation

/// Shared Codable payloads exchanged between MadOS host and the optional MadOSAppWorker.appex extension.
struct AppWorkerLaunchConfig: Codable {
    static let itemKey = "dev.mados.appworker.config"

    let port: UInt16
    let token: String
    let screenWidth: Double
    let screenHeight: Double
    let screenScale: Double
    let tlAllowed: Bool
    let browserTrust: Bool
}

struct AppWorkerHello: Codable {
    let token: String
    let pid: Int32
}

struct AppWorkerProbeReport: Codable {
    let pid: Int32
    let availableMemoryBytes: UInt64
    let largestReservationGB: UInt64
    let csDebugged: Bool
    let increasedMemoryLimit: Bool
    let extendedAddressing: Bool
    let osVersion: String
}

struct AppWorkerJITReport: Codable {
    let pid: Int32
    let csDebugged: Bool
    let jitPrewarmed: Bool
    let detail: String
}

struct AppWorkerInputEvent: Codable {
    let kind: Int32
    let x: Double
    let y: Double
    let keycode: Int32
    let modifiers: UInt64
    let sentAtMs: UInt64
}

struct AppWorkerFrameMeta: Codable {
    let seq: UInt64
    let width: UInt32
    let height: UInt32
    let lastInputSentAtMs: UInt64
    let lastInputSummary: String
}

struct AppWorkerRunRequest: Codable {
    let path: String
    let appName: String
    let isWindowed: Bool
}

struct AppWorkerTLOutput: Codable {
    let exitCode: Int32
    let output: String
    let error: String
}

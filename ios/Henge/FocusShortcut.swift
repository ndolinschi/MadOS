import Foundation

enum HostShortcutAction: Equatable {
    case exitFocusMode
    case togglePointerHandoff
}

struct KeyEdge: Equatable {
    let usage: UInt8
    let down: Bool
}

struct FocusShortcutResult: Equatable {
    var releaseToGuest: [UInt8]
    var sendToGuest: [KeyEdge]
    var action: HostShortcutAction?
}

/// Intercepts host-only hardware key chords before they reach the guest, forwards priority UIKeyCommands
/// without double-sending, and handles pointer hand-off mode without leaking keys to the guest.
struct FocusShortcutTracker {
    static let leftControl: UInt8 = 0xe0
    static let rightControl: UInt8 = 0xe4
    static let leftOption: UInt8 = 0xe2
    static let rightOption: UInt8 = 0xe6
    static let leftCommand: UInt8 = 0xe3
    static let rightCommand: UInt8 = 0xe7
    static let escape: UInt8 = 0x29
    static let keyP: UInt8 = 0x13
    static let commandDedupeWindow: TimeInterval = 0.08

    private(set) var held: Set<UInt8> = []
    private var handoffHeld: Set<UInt8> = []
    private var swallowed: Set<UInt8> = []
    private var lastPressTime: [UInt8: TimeInterval] = [:]
    private var lastCommandTime: [UInt8: TimeInterval] = [:]

    var hasHeldNonModifier: Bool { held.contains { $0 < 0xe0 } }

    /// Maps a UIKeyCommand input string to its USB HID keyboard usage.
    static func hidUsage(forCommandInput input: String) -> UInt8? {
        let lower = input.lowercased()
        switch lower {
        case "a": return 0x04
        case "b": return 0x05
        case "c": return 0x06
        case "d": return 0x07
        case "e": return 0x08
        case "f": return 0x09
        case "g": return 0x0a
        case "h": return 0x0b
        case "i": return 0x0c
        case "j": return 0x0d
        case "k": return 0x0e
        case "l": return 0x0f
        case "m": return 0x10
        case "n": return 0x11
        case "o": return 0x12
        case "p": return 0x13
        case "q": return 0x14
        case "r": return 0x15
        case "s": return 0x16
        case "t": return 0x17
        case "u": return 0x18
        case "v": return 0x19
        case "w": return 0x1a
        case "x": return 0x1b
        case "y": return 0x1c
        case "z": return 0x1d
        case "1": return 0x1e
        case "2": return 0x1f
        case "3": return 0x20
        case "4": return 0x21
        case "5": return 0x22
        case "6": return 0x23
        case "7": return 0x24
        case "8": return 0x25
        case "9": return 0x26
        case "0": return 0x27
        case "\r": return 0x28
        case "\t": return 0x2b
        case " ": return 0x2c
        case "-": return 0x2d
        case "=": return 0x2e
        case "[": return 0x2f
        case "]": return 0x30
        case ",": return 0x36
        case ".": return 0x37
        case "/": return 0x38
        default: return nil
        }
    }

    mutating func process(usages: [UInt8], down: Bool,
                          focusMode: Bool, allowPointerToggle: Bool,
                          handoffMode: Bool = false, now: TimeInterval = 0) -> FocusShortcutResult {
        let valid = usages.filter { $0 >= 0x04 && $0 <= 0xe7 }
        // Press modifiers first and release them last so the guest sees clean shortcuts.
        let ordered = valid.sorted { a, b in
            let aMod = a >= 0xe0
            let bMod = b >= 0xe0
            if aMod != bMod { return down ? aMod : !aMod }
            return a < b
        }
        guard !ordered.isEmpty else {
            return FocusShortcutResult(releaseToGuest: [], sendToGuest: [], action: nil)
        }

        if handoffMode {
            if down {
                let combined = handoffHeld.union(ordered)
                let hasCtrl = combined.contains(Self.leftControl) || combined.contains(Self.rightControl)
                let hasOpt = combined.contains(Self.leftOption) || combined.contains(Self.rightOption)
                if allowPointerToggle && hasCtrl && hasOpt && ordered.contains(Self.keyP) {
                    handoffHeld.removeAll()
                    swallowed.formUnion(ordered)
                    return FocusShortcutResult(releaseToGuest: [], sendToGuest: [], action: .togglePointerHandoff)
                }
                for usage in ordered { handoffHeld.insert(usage) }
            } else {
                for usage in ordered {
                    swallowed.remove(usage)
                    handoffHeld.remove(usage)
                }
            }
            return FocusShortcutResult(releaseToGuest: [], sendToGuest: [], action: nil)
        }

        if !handoffHeld.isEmpty { handoffHeld.removeAll() }

        if down {
            let combined = held.union(ordered)
            let hasCtrl = combined.contains(Self.leftControl) || combined.contains(Self.rightControl)
            let hasOpt = combined.contains(Self.leftOption) || combined.contains(Self.rightOption)

            if focusMode && hasCtrl && hasOpt && ordered.contains(Self.escape) {
                let releases = held.sorted()
                held.removeAll()
                swallowed.formUnion(ordered)
                return FocusShortcutResult(releaseToGuest: releases, sendToGuest: [], action: .exitFocusMode)
            }
            if !focusMode && allowPointerToggle && hasCtrl && hasOpt && ordered.contains(Self.keyP) {
                let releases = held.sorted()
                held.removeAll()
                swallowed.formUnion(ordered)
                return FocusShortcutResult(releaseToGuest: releases, sendToGuest: [], action: .togglePointerHandoff)
            }

            var edges: [KeyEdge] = []
            edges.reserveCapacity(ordered.count)
            for usage in ordered {
                if usage < 0xe0, let cmdAt = lastCommandTime[usage], now >= cmdAt, now - cmdAt <= Self.commandDedupeWindow {
                    swallowed.insert(usage)
                    continue
                }
                held.insert(usage)
                swallowed.remove(usage)
                if usage < 0xe0 { lastPressTime[usage] = now }
                edges.append(KeyEdge(usage: usage, down: true))
            }
            return FocusShortcutResult(releaseToGuest: [], sendToGuest: edges, action: nil)
        } else {
            var edges: [KeyEdge] = []
            edges.reserveCapacity(ordered.count)
            for usage in ordered {
                if swallowed.remove(usage) != nil { continue }
                held.remove(usage)
                edges.append(KeyEdge(usage: usage, down: false))
            }
            return FocusShortcutResult(releaseToGuest: [], sendToGuest: edges, action: nil)
        }
    }

    /// Forwards a UIKeyCommand chord with Command modifier while avoiding duplicates with pressesBegan.
    mutating func processPriorityCommand(input: String, now: TimeInterval) -> [KeyEdge] {
        guard let usage = Self.hidUsage(forCommandInput: input) else { return [] }
        if held.contains(usage) { return [] }
        if let pressAt = lastPressTime[usage], now >= pressAt, now - pressAt <= Self.commandDedupeWindow {
            return []
        }
        lastCommandTime[usage] = now
        let cmdAlreadyHeld = held.contains(Self.leftCommand) || held.contains(Self.rightCommand)
        if cmdAlreadyHeld {
            return [
                KeyEdge(usage: usage, down: true),
                KeyEdge(usage: usage, down: false),
            ]
        }
        return [
            KeyEdge(usage: Self.leftCommand, down: true),
            KeyEdge(usage: usage, down: true),
            KeyEdge(usage: usage, down: false),
            KeyEdge(usage: Self.leftCommand, down: false),
        ]
    }

    mutating func releaseAll() -> [UInt8] {
        let releases = held.sorted()
        held.removeAll()
        handoffHeld.removeAll()
        swallowed.removeAll()
        lastPressTime.removeAll()
        lastCommandTime.removeAll()
        return releases
    }
}

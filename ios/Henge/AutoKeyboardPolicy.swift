import Foundation

/// Guest editable-text focus reported by host/share_focus.h.
enum GuestTextFocus: Int32, Equatable {
    case unknown = -1
    case none = 0
    case editable = 1
    case denied = 2
}

/// Pure policy deciding when guest focus changes may show or hide the on-screen keyboard.
struct AutoKeyboardPolicy: Equatable {
    static let enabledKey = "henge.keyboard.auto"
    static let minTransitionInterval: TimeInterval = 0.35
    static let rateWindow: TimeInterval = 10.0
    static let maxChangesPerWindow = 6

    private(set) var keyboardVisible = false
    private(set) var openedManually = false
    private(set) var dismissedManually = false
    private(set) var suppressedGeneration: UInt64?
    private(set) var lastFocus: GuestTextFocus = .unknown
    private(set) var lastGeneration: UInt64 = 0
    private var lastAutoChangeAt: TimeInterval?
    private var recentAutoChanges: [TimeInterval] = []

    mutating func setManualVisible(_ visible: Bool) {
        keyboardVisible = visible
        if visible {
            openedManually = true
            dismissedManually = false
            suppressedGeneration = nil
        } else {
            openedManually = false
            if lastFocus == .editable {
                dismissedManually = true
                suppressedGeneration = lastGeneration
            } else {
                dismissedManually = false
                suppressedGeneration = nil
            }
        }
    }

    mutating func reset() {
        self = AutoKeyboardPolicy()
    }

    /// Closes an automatically opened keyboard when a hardware keyboard attaches.
    mutating func hardwareKeyboardChanged(attached: Bool) -> Bool? {
        if attached && keyboardVisible && !openedManually {
            keyboardVisible = false
            return false
        }
        return nil
    }

    /// Evaluates the latest guest focus sample and returns a new keyboard visibility only when it should change.
    mutating func applyGuestFocus(_ focus: GuestTextFocus, generation: UInt64,
                                  autoEnabled: Bool, hardwareKeyboardAttached: Bool,
                                  sessionInteractive: Bool, now: TimeInterval) -> Bool? {
        lastFocus = focus
        lastGeneration = generation

        if focus != .editable {
            dismissedManually = false
            suppressedGeneration = nil
        } else if let suppressed = suppressedGeneration, suppressed != generation {
            dismissedManually = false
            suppressedGeneration = nil
        }

        guard autoEnabled, sessionInteractive else { return nil }

        let desired: Bool
        switch focus {
        case .editable:
            guard !hardwareKeyboardAttached, !keyboardVisible, !dismissedManually else { return nil }
            desired = true
        case .none, .unknown, .denied:
            guard keyboardVisible, !openedManually else { return nil }
            desired = false
        }

        if let last = lastAutoChangeAt, now >= last, now - last < Self.minTransitionInterval {
            return nil
        }
        if let last = lastAutoChangeAt, now < last {
            recentAutoChanges.removeAll()
        } else {
            recentAutoChanges.removeAll { now - $0 > Self.rateWindow }
        }
        guard recentAutoChanges.count < Self.maxChangesPerWindow else { return nil }

        keyboardVisible = desired
        openedManually = false
        lastAutoChangeAt = now
        recentAutoChanges.append(now)
        return desired
    }
}

import Foundation

@main
struct FocusShortcutTests {
    static func check(_ condition: Bool, _ message: String) {
        guard condition else { fatalError(message) }
    }

    static func main() {
        var tracker = FocusShortcutTracker()

        // Sequential Ctrl + Option + Esc in Focus Mode releases held modifiers and swallows Esc.
        let r1 = tracker.process(usages: [FocusShortcutTracker.leftControl], down: true, focusMode: true, allowPointerToggle: false)
        check(r1.action == nil && r1.sendToGuest == [KeyEdge(usage: 0xe0, down: true)], "ctrl down passes through")
        let r2 = tracker.process(usages: [FocusShortcutTracker.leftOption], down: true, focusMode: true, allowPointerToggle: false)
        check(r2.action == nil && r2.sendToGuest == [KeyEdge(usage: 0xe2, down: true)], "option down passes through")
        let r3 = tracker.process(usages: [FocusShortcutTracker.escape], down: true, focusMode: true, allowPointerToggle: false)
        check(r3.action == .exitFocusMode, "ctrl+opt+esc exits focus mode")
        check(r3.releaseToGuest == [0xe0, 0xe2], "held modifiers must be released to guest")
        check(r3.sendToGuest.isEmpty, "esc must not reach guest")

        // Swallowed Esc key-up must not reach guest.
        let r4 = tracker.process(usages: [FocusShortcutTracker.escape], down: false, focusMode: true, allowPointerToggle: false)
        check(r4.sendToGuest.isEmpty && r4.action == nil, "swallowed esc up must not reach guest")

        // Right-side modifiers work simultaneously too.
        tracker = FocusShortcutTracker()
        let rSim = tracker.process(usages: [FocusShortcutTracker.escape, FocusShortcutTracker.rightOption, FocusShortcutTracker.rightControl],
                                   down: true, focusMode: true, allowPointerToggle: false)
        check(rSim.action == .exitFocusMode && rSim.releaseToGuest.isEmpty && rSim.sendToGuest.isEmpty,
              "simultaneous right ctrl+opt+esc exits focus mode cleanly")

        // Outside Focus Mode, Ctrl+Option+Esc passes through to the guest.
        tracker = FocusShortcutTracker()
        _ = tracker.process(usages: [FocusShortcutTracker.leftControl, FocusShortcutTracker.leftOption],
                            down: true, focusMode: false, allowPointerToggle: true)
        let rEscGuest = tracker.process(usages: [FocusShortcutTracker.escape], down: true, focusMode: false, allowPointerToggle: true)
        check(rEscGuest.action == nil && rEscGuest.sendToGuest == [KeyEdge(usage: 0x29, down: true)],
              "ctrl+opt+esc must reach guest outside focus mode")

        // Outside Focus Mode on iPad, Ctrl+Option+P toggles pointer handoff and releases modifiers.
        tracker = FocusShortcutTracker()
        _ = tracker.process(usages: [FocusShortcutTracker.leftControl, FocusShortcutTracker.leftOption],
                            down: true, focusMode: false, allowPointerToggle: true)
        let rPtr = tracker.process(usages: [FocusShortcutTracker.keyP], down: true, focusMode: false, allowPointerToggle: true)
        check(rPtr.action == .togglePointerHandoff && rPtr.releaseToGuest == [0xe0, 0xe2] && rPtr.sendToGuest.isEmpty,
              "ctrl+opt+p toggles pointer handoff")

        // In hand-off mode, nothing reaches the guest except Ctrl+Option+P toggling back.
        let h1 = tracker.process(usages: [0x04], down: true, focusMode: false, allowPointerToggle: true, handoffMode: true, now: 1.0)
        check(h1.action == nil && h1.sendToGuest.isEmpty && h1.releaseToGuest.isEmpty, "handoff blocks guest keys")
        let h2 = tracker.process(usages: [FocusShortcutTracker.leftControl], down: true, focusMode: false, allowPointerToggle: true, handoffMode: true, now: 1.1)
        let h3 = tracker.process(usages: [FocusShortcutTracker.leftOption], down: true, focusMode: false, allowPointerToggle: true, handoffMode: true, now: 1.2)
        check(h2.sendToGuest.isEmpty && h3.sendToGuest.isEmpty, "handoff modifiers stay local")
        let h4 = tracker.process(usages: [FocusShortcutTracker.keyP], down: true, focusMode: false, allowPointerToggle: true, handoffMode: true, now: 1.3)
        check(h4.action == .togglePointerHandoff && h4.sendToGuest.isEmpty && h4.releaseToGuest.isEmpty,
              "ctrl+opt+p exits handoff mode cleanly")

        // Inside Focus Mode, Ctrl+Option+P passes through to the guest.
        tracker = FocusShortcutTracker()
        _ = tracker.process(usages: [FocusShortcutTracker.leftControl, FocusShortcutTracker.leftOption],
                            down: true, focusMode: true, allowPointerToggle: true)
        let rPtrGuest = tracker.process(usages: [FocusShortcutTracker.keyP], down: true, focusMode: true, allowPointerToggle: true)
        check(rPtrGuest.action == nil && rPtrGuest.sendToGuest == [KeyEdge(usage: 0x13, down: true)],
              "ctrl+opt+p must pass through in focus mode")

        // HID mapping for UIKeyCommand inputs.
        check(FocusShortcutTracker.hidUsage(forCommandInput: "w") == 0x1a, "w maps to 0x1a")
        check(FocusShortcutTracker.hidUsage(forCommandInput: "W") == 0x1a, "uppercase W maps to 0x1a")
        check(FocusShortcutTracker.hidUsage(forCommandInput: " ") == 0x2c, "space maps to 0x2c")
        check(FocusShortcutTracker.hidUsage(forCommandInput: "?") == nil, "unmapped input returns nil")

        // Priority command forwarding: without Command held wraps leftCommand; with Command held sends key only.
        tracker = FocusShortcutTracker()
        let cmdWrapped = tracker.processPriorityCommand(input: "w", now: 10.0)
        check(cmdWrapped == [
            KeyEdge(usage: 0xe3, down: true),
            KeyEdge(usage: 0x1a, down: true),
            KeyEdge(usage: 0x1a, down: false),
            KeyEdge(usage: 0xe3, down: false),
        ], "command wrapped when not held")

        // Duplicate pressesBegan right after priority command must be swallowed.
        let dupAfterCmd = tracker.process(usages: [0x1a], down: true, focusMode: true, allowPointerToggle: false, now: 10.02)
        check(dupAfterCmd.sendToGuest.isEmpty, "pressesBegan right after priority command must be deduped")
        let dupUp = tracker.process(usages: [0x1a], down: false, focusMode: true, allowPointerToggle: false, now: 10.04)
        check(dupUp.sendToGuest.isEmpty, "deduped key-up must also be swallowed")

        // With Command already held and pressesBegan delivered first, priority command must be skipped.
        tracker = FocusShortcutTracker()
        _ = tracker.process(usages: [FocusShortcutTracker.leftCommand], down: true, focusMode: true, allowPointerToggle: false, now: 20.0)
        let cmdOnly = tracker.processPriorityCommand(input: "t", now: 20.05)
        check(cmdOnly == [KeyEdge(usage: 0x17, down: true), KeyEdge(usage: 0x17, down: false)],
              "command already held should send only key down/up")

        _ = tracker.process(usages: [0x15], down: true, focusMode: true, allowPointerToggle: false, now: 21.0)
        check(tracker.processPriorityCommand(input: "r", now: 21.02).isEmpty,
              "priority command right after pressesBegan must be deduped")

        // releaseAll clears held and swallowed keys.
        tracker = FocusShortcutTracker()
        _ = tracker.process(usages: [0xe0, 0x04], down: true, focusMode: false, allowPointerToggle: false)
        check(tracker.hasHeldNonModifier, "non-modifier key should be tracked")
        check(tracker.releaseAll() == [0x04, 0xe0], "releaseAll returns sorted held usages")
        check(!tracker.hasHeldNonModifier && tracker.held.isEmpty, "releaseAll clears state")

        print("PASS: FocusShortcutTracker exit chord, priority command forwarding, dedupe, handoff, and cleanup")
    }
}

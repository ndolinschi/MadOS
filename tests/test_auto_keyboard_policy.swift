import Foundation

@main
struct AutoKeyboardPolicyTests {
    static func check(_ condition: Bool, _ message: String) {
        guard condition else { fatalError(message) }
    }

    static func main() {
        var policy = AutoKeyboardPolicy()

        // Opens on editable focus, ignores duplicate keepalive, closes on none.
        check(policy.applyGuestFocus(.editable, generation: 1, autoEnabled: true,
                                     hardwareKeyboardAttached: false, sessionInteractive: true, now: 1.0) == true,
              "editable focus should open keyboard")
        check(policy.applyGuestFocus(.editable, generation: 1, autoEnabled: true,
                                     hardwareKeyboardAttached: false, sessionInteractive: true, now: 2.0) == nil,
              "duplicate editable focus must be a no-op")
        check(policy.applyGuestFocus(.none, generation: 2, autoEnabled: true,
                                     hardwareKeyboardAttached: false, sessionInteractive: true, now: 2.0) == false,
              "leaving editable focus should close auto-opened keyboard")

        // Manual dismissal suppresses reopening until focus leaves or refocuses with a new generation.
        check(policy.applyGuestFocus(.editable, generation: 3, autoEnabled: true,
                                     hardwareKeyboardAttached: false, sessionInteractive: true, now: 3.0) == true,
              "new editable focus should open keyboard")
        policy.setManualVisible(false)
        check(policy.applyGuestFocus(.editable, generation: 3, autoEnabled: true,
                                     hardwareKeyboardAttached: false, sessionInteractive: true, now: 4.0) == nil,
              "manual dismiss must not reopen on same generation")
        check(policy.applyGuestFocus(.editable, generation: 4, autoEnabled: true,
                                     hardwareKeyboardAttached: false, sessionInteractive: true, now: 5.0) == true,
              "refocus (new generation) should reopen keyboard")

        // Manual open must not be auto-closed when focus leaves or goes unknown/denied.
        policy.setManualVisible(true)
        check(policy.applyGuestFocus(.none, generation: 5, autoEnabled: true,
                                     hardwareKeyboardAttached: false, sessionInteractive: true, now: 6.0) == nil,
              "manually opened keyboard must stay open on blur")
        check(policy.applyGuestFocus(.denied, generation: 6, autoEnabled: true,
                                     hardwareKeyboardAttached: false, sessionInteractive: true, now: 7.0) == nil,
              "manually opened keyboard must stay open on denied")

        // Hardware keyboard prevents auto-open and closes an auto-opened keyboard.
        policy.reset()
        check(policy.applyGuestFocus(.editable, generation: 1, autoEnabled: true,
                                     hardwareKeyboardAttached: true, sessionInteractive: true, now: 10.0) == nil,
              "hardware keyboard must suppress auto-open")
        check(policy.applyGuestFocus(.editable, generation: 1, autoEnabled: true,
                                     hardwareKeyboardAttached: false, sessionInteractive: true, now: 11.0) == true,
              "removing hardware keyboard allows auto-open")
        check(policy.hardwareKeyboardChanged(attached: true) == false,
              "attaching hardware keyboard closes auto-opened keyboard")
        policy.setManualVisible(true)
        check(policy.hardwareKeyboardChanged(attached: true) == nil,
              "attaching hardware keyboard leaves manually opened keyboard alone")

        // Disabled toggle and non-interactive state never trigger UI changes.
        policy.reset()
        check(policy.applyGuestFocus(.editable, generation: 1, autoEnabled: false,
                                     hardwareKeyboardAttached: false, sessionInteractive: true, now: 20.0) == nil,
              "disabled auto keyboard must do nothing")
        check(policy.applyGuestFocus(.editable, generation: 1, autoEnabled: true,
                                     hardwareKeyboardAttached: false, sessionInteractive: false, now: 20.0) == nil,
              "non-interactive session must do nothing")

        // Cooldown (0.35s) and sliding-window rate cap (6 per 10s).
        policy.reset()
        check(policy.applyGuestFocus(.editable, generation: 1, autoEnabled: true,
                                     hardwareKeyboardAttached: false, sessionInteractive: true, now: 100.0) == true,
              "change 1")
        check(policy.applyGuestFocus(.none, generation: 2, autoEnabled: true,
                                     hardwareKeyboardAttached: false, sessionInteractive: true, now: 100.1) == nil,
              "cooldown must suppress rapid change")
        var t = 100.5
        for i in 1..<6 {
            let expected: Bool = (i % 2 == 0)
            let focus: GuestTextFocus = expected ? .editable : .none
            check(policy.applyGuestFocus(focus, generation: UInt64(i + 2), autoEnabled: true,
                                         hardwareKeyboardAttached: false, sessionInteractive: true, now: t) == expected,
                  "change \(i + 1) should be allowed")
            t += 0.5
        }
        check(policy.applyGuestFocus(.editable, generation: 99, autoEnabled: true,
                                     hardwareKeyboardAttached: false, sessionInteractive: true, now: t) == nil,
              "7th change within 10s window must be rate limited")
        check(policy.applyGuestFocus(.editable, generation: 99, autoEnabled: true,
                                     hardwareKeyboardAttached: false, sessionInteractive: true, now: 111.0) == true,
              "window expiry should allow changes again")

        print("PASS: AutoKeyboardPolicy open/close, manual overrides, hardware keyboard, and rate limits")
    }
}

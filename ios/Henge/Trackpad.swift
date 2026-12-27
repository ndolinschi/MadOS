import SwiftUI
import UIKit

/// A surface that works like a Mac's trackpad — it is one: the engine presents it on
/// the Mac's USB bus as a Magic Trackpad 2, so the Mac's own multitouch engine sees
/// the fingers: two scroll, three swipe between Spaces and to Mission Control, four
/// show the session's hidden controls.
///
/// Clicking depends on the input mode (Settings > Trackpad):
///  - Touchscreen: the surface itself clicks. A quick tap is a left click, a quick
///    two-finger tap is a right click, and touching then holding presses the button
///    down so moving drags. These go out as mouse buttons alongside the pad's fingers.
///  - Volume buttons: the surface only points and gestures; the clicks live on the
///    volume keys (VolumeClicks), so a tap here does nothing.
/// When iPadOS refuses pointer lock outside full screen, indirect pointer events are
/// steered closed-loop against henge_vm_pointer so the guest cursor tracks the iPad cursor,
/// falling back to relative motion if the guest cursor position is unavailable.
struct Trackpad: UIViewRepresentable {
    /// Four fingers tapped together: the session shows its hidden controls.
    static let revealTap = Notification.Name("henge.trackpad.revealTap")
    /// Posted when focus is lost so active touches, holds, and indirect drags release cleanly.
    static let releaseAll = Notification.Name("henge.trackpad.releaseAll")

    /// Displayed Mac screen rect in this view's coordinate space (including zoom).
    var screenRect: CGRect = .zero
    /// Guest display size in pixels.
    var guestSize: CGSize = .zero

    func makeUIView(context: Context) -> Surface {
        let surface = Surface()
        surface.screenRect = screenRect
        surface.guestSize = guestSize
        return surface
    }

    func updateUIView(_ view: Surface, context: Context) {
        view.screenRect = screenRect
        view.guestSize = guestSize
    }

    static func dismantleUIView(_ view: Surface, coordinator: ()) {
        view.teardown()
    }

    final class Surface: UIView, UIPointerInteractionDelegate, UIGestureRecognizerDelegate {
        /// The emulated pad's sensor, in the Magic Trackpad 2's own units.
        private static let sensorW: Int32 = 8134
        private static let sensorH: Int32 = 5206
        private static let holdTime: TimeInterval = 0.4
        private static let tapTime: TimeInterval = 0.3
        private static let tapDistance: CGFloat = 8

        private final class LinkProxy: NSObject {
            weak var target: Surface?
            @objc func tick() { target?.servoTick() }
        }

        private struct Finger { var touch: UITouch; var id: Int32 }

        var screenRect: CGRect = .zero
        var guestSize: CGSize = .zero

        private var fingers: [Finger] = []
        private var freeIds = Set<Int32>(1...5) /* a touch screen reports five fingers at most */
        private var started = Date()
        private var travelled: CGFloat = 0
        private var mostFingers = 0
        private var touchesLogged = 0

        /* Touchscreen-mode clicking. */
        private var holding = false
        private var holdTimer: Timer?
        private let buzz = UIImpactFeedbackGenerator(style: .medium)
        private var tapsClick: Bool { VolumeClicks.inputMode == .touchscreen }

        /* Windowed iPad indirect pointer fallback when iPadOS refuses pointer lock. */
        private var releaseObserver: NSObjectProtocol?
        private var servo = WindowedPointerServo()
        private var displayLink: CADisplayLink?
        private var linkProxy = LinkProxy()
        private var indirectButtons = PhysicalMouseButtons(swapsRightAndMiddle: false)
        private var activeIndirectPhysical: Set<Int32> = []
        private var pendingButtonEdges: [(button: Int32, down: Bool)] = []
        private var pendingDeadline: CFTimeInterval = 0
        private var indirectLastHover: CGPoint?
        private var indirectLastTouch: CGPoint?
        private var indirectLastScroll: CGPoint = .zero
        private var indirectRestX: Float = 0, indirectRestY: Float = 0
        private var windowedIndirectActive: Bool { Device.isPad && !PointerLock.isLocked }

        override init(frame: CGRect) {
            super.init(frame: frame)
            isMultipleTouchEnabled = true
            backgroundColor = .clear
            linkProxy.target = self
            addInteraction(UIPointerInteraction(delegate: self))
            releaseObserver = NotificationCenter.default.addObserver(forName: Trackpad.releaseAll, object: nil, queue: .main) { [weak self] _ in
                self?.releaseActiveInputs()
            }
            if Device.isPad {
                let hover = UIHoverGestureRecognizer(target: self, action: #selector(indirectHovered(_:)))
                hover.delegate = self
                let scroll = UIPanGestureRecognizer(target: self, action: #selector(indirectScrolled(_:)))
                scroll.allowedScrollTypesMask = .all
                scroll.allowedTouchTypes = []
                scroll.delegate = self
                addGestureRecognizer(hover)
                addGestureRecognizer(scroll)
            }
        }

        deinit {
            if let releaseObserver { NotificationCenter.default.removeObserver(releaseObserver) }
            displayLink?.invalidate()
            holdTimer?.invalidate()
        }

        func teardown() {
            if let releaseObserver {
                NotificationCenter.default.removeObserver(releaseObserver)
                self.releaseObserver = nil
            }
            releaseActiveInputs()
        }

        override func didMoveToWindow() {
            super.didMoveToWindow()
            if window == nil {
                stopDisplayLink()
                releaseIndirectButtons(flushNow: true)
            }
        }

        func gestureRecognizer(_ gestureRecognizer: UIGestureRecognizer, shouldRecognizeSimultaneouslyWith otherGestureRecognizer: UIGestureRecognizer) -> Bool {
            if gestureRecognizer is UIHoverGestureRecognizer || otherGestureRecognizer is UIHoverGestureRecognizer { return true }
            if let pan = gestureRecognizer as? UIPanGestureRecognizer, pan.allowedTouchTypes.isEmpty { return true }
            if let pan = otherGestureRecognizer as? UIPanGestureRecognizer, pan.allowedTouchTypes.isEmpty { return true }
            return false
        }

        /// Over the Mac there is only the Mac's pointer, if iPadOS hasn't locked its own away.
        func pointerInteraction(_ interaction: UIPointerInteraction, styleFor region: UIPointerRegion) -> UIPointerStyle? { .hidden() }

        required init?(coder: NSCoder) { fatalError("made in code") }

        private func ensureDisplayLink() {
            guard displayLink == nil, window != nil else { return }
            let link = CADisplayLink(target: linkProxy, selector: #selector(LinkProxy.tick))
            link.add(to: .main, forMode: .common)
            displayLink = link
        }

        private func stopDisplayLink() {
            displayLink?.invalidate()
            displayLink = nil
        }

        private func flushPendingButtonEdges() {
            guard !pendingButtonEdges.isEmpty else { return }
            let edges = pendingButtonEdges
            pendingButtonEdges.removeAll()
            pendingDeadline = 0
            for edge in edges {
                henge_vm_mouse_button(edge.button, edge.down ? 1 : 0)
            }
        }

        fileprivate func servoTick() {
            var gx: Int32 = 0, gy: Int32 = 0
            if !servo.isConverged {
                if henge_vm_pointer(&gx, &gy) == 0 {
                    if let move = servo.step(guestPosition: CGPoint(x: Double(gx), y: Double(gy))),
                       move.dx != 0 || move.dy != 0 {
                        henge_vm_mouse_move(move.dx, move.dy)
                    }
                } else {
                    servo.clear()
                }
            }
            if servo.isConverged || CACurrentMediaTime() >= pendingDeadline {
                flushPendingButtonEdges()
            }
            if servo.isConverged && pendingButtonEdges.isEmpty {
                stopDisplayLink()
            }
        }

        private func sendRelativeIndirectMove(dx: CGFloat, dy: CGFloat) {
            let defaults = UserDefaults.standard
            let speed = defaults.object(forKey: HardwareMouse.speedKey) == nil
                ? Float(1.0) : Float(defaults.double(forKey: HardwareMouse.speedKey))
            indirectRestX += Float(dx) * speed
            indirectRestY += Float(dy) * speed
            let x = indirectRestX.rounded(), y = indirectRestY.rounded()
            guard x != 0 || y != 0 else { return }
            indirectRestX -= x
            indirectRestY -= y
            henge_vm_mouse_move(Int32(x), Int32(y))
        }

        /// Returns true when closed-loop aiming is active against henge_vm_pointer.
        @discardableResult
        private func aimIndirectPointer(at viewPoint: CGPoint, previous: CGPoint?, startLoop: Bool) -> Bool {
            var gx: Int32 = 0, gy: Int32 = 0
            if let target = WindowedPointerServo.targetGuestPoint(viewPoint: viewPoint, screenRect: screenRect, guestSize: guestSize),
               henge_vm_pointer(&gx, &gy) == 0 {
                servo.setTarget(target)
                if let move = servo.step(guestPosition: CGPoint(x: Double(gx), y: Double(gy))),
                   move.dx != 0 || move.dy != 0 {
                    henge_vm_mouse_move(move.dx, move.dy)
                }
                if startLoop && !servo.isConverged {
                    ensureDisplayLink()
                }
                return true
            }
            servo.clear()
            if let previous {
                sendRelativeIndirectMove(dx: viewPoint.x - previous.x, dy: viewPoint.y - previous.y)
            }
            return false
        }

        private static func physicalButtons(from mask: UIEvent.ButtonMask?) -> Set<Int32> {
            guard let mask else { return [] }
            var out: Set<Int32> = []
            if mask.contains(.primary) { out.insert(0) }
            if mask.contains(.secondary) { out.insert(1) }
            if mask.contains(UIEvent.ButtonMask(rawValue: 1 << 2)) { out.insert(2) } /* button 3 (middle) */
            return out
        }

        private func enqueueOrSendButton(_ guestButton: Int32, down: Bool, waitForSettle: Bool) {
            if waitForSettle && (!servo.isConverged || !pendingButtonEdges.isEmpty) {
                pendingButtonEdges.append((button: guestButton, down: down))
                if down && pendingDeadline == 0 {
                    pendingDeadline = CACurrentMediaTime() + WindowedPointerServo.settleTimeout
                }
                ensureDisplayLink()
            } else {
                henge_vm_mouse_button(guestButton, down ? 1 : 0)
            }
        }

        private func syncIndirectButtons(to desired: Set<Int32>, waitForSettle: Bool) {
            let pressed = desired.subtracting(activeIndirectPhysical).sorted()
            let released = activeIndirectPhysical.subtracting(desired).sorted()
            if !pressed.isEmpty {
                if activeIndirectPhysical.isEmpty {
                    let swap = UserDefaults.standard.bool(forKey: PhysicalMouseButtons.swapKey)
                    indirectButtons = PhysicalMouseButtons(swapsRightAndMiddle: swap)
                }
                for phys in pressed {
                    activeIndirectPhysical.insert(phys)
                    if let guest = indirectButtons.event(phys, pressed: true) {
                        enqueueOrSendButton(guest, down: true, waitForSettle: waitForSettle)
                    }
                }
            }
            for phys in released {
                activeIndirectPhysical.remove(phys)
                if let guest = indirectButtons.event(phys, pressed: false) {
                    enqueueOrSendButton(guest, down: false, waitForSettle: waitForSettle)
                }
            }
            if !released.isEmpty && activeIndirectPhysical.isEmpty {
                StickyKeys.shared.releaseAll()
            }
        }

        private func releaseIndirectButtons(flushNow: Bool) {
            activeIndirectPhysical.removeAll()
            let releases = indirectButtons.releaseAll()
            if flushNow {
                pendingButtonEdges.removeAll()
                pendingDeadline = 0
                for button in releases { henge_vm_mouse_button(button, 0) }
            } else {
                for button in releases {
                    enqueueOrSendButton(button, down: false, waitForSettle: true)
                }
            }
            indirectLastTouch = nil
        }

        private func releaseActiveInputs() {
            cancelHold()
            stopDisplayLink()
            servo.clear()
            if holding {
                holding = false
                henge_vm_mouse_button(0, 0)
            }
            releaseIndirectButtons(flushNow: true)
            indirectLastHover = nil
            indirectLastScroll = .zero
            let ts = Self.ms(CACurrentMediaTime())
            for finger in fingers {
                henge_vm_touch(finger.id, 2, 0, 0, ts)
                freeIds.insert(finger.id)
            }
            fingers.removeAll()
        }

        @objc private func indirectHovered(_ g: UIHoverGestureRecognizer) {
            guard windowedIndirectActive else {
                indirectLastHover = nil
                servo.clear()
                return
            }
            let p = g.location(in: self)
            switch g.state {
            case .began:
                aimIndirectPointer(at: p, previous: nil, startLoop: true)
                indirectLastHover = p
            case .changed:
                aimIndirectPointer(at: p, previous: indirectLastHover, startLoop: true)
                indirectLastHover = p
            default:
                indirectLastHover = nil
            }
        }

        @objc private func indirectScrolled(_ g: UIPanGestureRecognizer) {
            guard windowedIndirectActive else { indirectLastScroll = .zero; return }
            let t = g.translation(in: self)
            if g.state == .began { indirectLastScroll = .zero }
            let dx = t.x - indirectLastScroll.x
            let dy = t.y - indirectLastScroll.y
            indirectLastScroll = t
            let defaults = UserDefaults.standard
            let configured = defaults.object(forKey: HardwareMouse.scrollSpeedKey) == nil
                ? 0.3 : defaults.double(forKey: HardwareMouse.scrollSpeedKey)
            let scale = Float(configured.isFinite ? min(max(configured, 0.1), 1.5) : 0.3)
            let reverse = defaults.bool(forKey: HardwareMouse.reverseKey)
            let way: Int32 = reverse ? -1 : 1
            func units(_ raw: CGFloat) -> Int32 {
                let value = Float(raw) * 0.25
                guard value.isFinite else { return 0 }
                let mag = Int32(min(32, (22 * scale * abs(value).squareRoot()).rounded()))
                return value < 0 ? -mag : mag
            }
            let h = way * units(-dx)
            let v = way * units(dy)
            if h != 0 || v != 0 { henge_vm_mouse_scroll(h, v) }
            if g.state == .ended || g.state == .cancelled || g.state == .failed { indirectLastScroll = .zero }
        }

        /// Where the finger is on the pad's sensor, in its units.
        private func sensor(_ t: UITouch) -> (Int32, Int32) {
            let p = t.location(in: self)
            // One scale for both axes. The view and the pad's sensor are different
            // shapes, so stretching the view to fill the sensor would make a finger
            // move the pointer further on one axis than the other. Map the view to a
            // centred part of the sensor at a single scale instead.
            let w = max(Double(bounds.width), 1), h = max(Double(bounds.height), 1)
            let scale = min(Double(Self.sensorW) / w, Double(Self.sensorH) / h)
            let x = (Double(p.x) - w / 2) * scale + Double(Self.sensorW) / 2
            let y = (Double(p.y) - h / 2) * scale + Double(Self.sensorH) / 2
            return (Int32(min(max(x, 0), Double(Self.sensorW))),
                    Int32(min(max(y, 0), Double(Self.sensorH))))
        }

        /* A touch sample's own clock, in ms. The guest derives finger speed from the
           timestamp deltas, so reports must carry the sample time, not the moment we
           process the event -- otherwise a burst of samples reads as one enormous flick
           and scroll inertia goes wild on release. */
        private static func ms(_ t: TimeInterval) -> UInt32 { UInt32(truncatingIfNeeded: Int(t * 1000)) }

        override func touchesBegan(_ touches: Set<UITouch>, with event: UIEvent?) {
            let indirect = touches.filter { $0.type == .indirectPointer }
            if !indirect.isEmpty && windowedIndirectActive, let touch = indirect.first {
                let p = touch.location(in: self)
                let closedLoop = aimIndirectPointer(at: p, previous: indirectLastTouch, startLoop: true)
                indirectLastTouch = p
                var desired = Self.physicalButtons(from: event?.buttonMask)
                if desired.isEmpty { desired.insert(0) }
                pendingDeadline = closedLoop ? CACurrentMediaTime() + WindowedPointerServo.settleTimeout : 0
                syncIndirectButtons(to: desired, waitForSettle: closedLoop)
            }

            let direct = touches.filter { $0.type != .indirectPointer }
            guard !direct.isEmpty else { return }
            if fingers.isEmpty {
                started = Date()
                travelled = 0
                mostFingers = 0
                if tapsClick { buzz.prepare() }
            }
            for t in direct {
                guard let id = freeIds.min() else { break }
                freeIds.remove(id)
                fingers.append(Finger(touch: t, id: id))
                let (x, y) = sensor(t)
                henge_vm_touch(id, 0, x, y, Self.ms(t.timestamp))
                if touchesLogged < 12 {
                    touchesLogged += 1
                    HengeLog.log("input", "trackpad: finger \(id) down at \(x),\(y)")
                }
            }
            mostFingers = max(mostFingers, fingers.count)
            guard tapsClick else { return }
            if fingers.count >= 2 {
                cancelHold()
                if holding { /* a drag becomes a multi-finger gesture */
                    holding = false
                    henge_vm_mouse_button(0, 0)
                }
            } else {
                armHold()
            }
        }

        override func touchesMoved(_ touches: Set<UITouch>, with event: UIEvent?) {
            let indirect = touches.filter { $0.type == .indirectPointer }
            if !indirect.isEmpty && windowedIndirectActive, let touch = indirect.first {
                let p = touch.location(in: self)
                aimIndirectPointer(at: p, previous: indirectLastTouch, startLoop: true)
                indirectLastTouch = p
                let desired = Self.physicalButtons(from: event?.buttonMask)
                if !desired.isEmpty || !activeIndirectPhysical.isEmpty {
                    syncIndirectButtons(to: desired.isEmpty ? activeIndirectPhysical : desired, waitForSettle: false)
                }
            }

            var moved = false
            let ts = Self.ms(event?.timestamp ?? touches.first?.timestamp ?? 0)
            for t in touches where t.type != .indirectPointer {
                guard let i = fingers.firstIndex(where: { $0.touch == t }) else { continue }
                let now = t.location(in: self), before = t.previousLocation(in: self)
                travelled += abs(now.x - before.x) + abs(now.y - before.y)
                let (x, y) = sensor(t)
                henge_vm_touch(fingers[i].id, 1, x, y, ts)
                moved = true
            }
            /* Moving means pointing or a gesture, not a tap or a press-to-drag. */
            if tapsClick && travelled >= Self.tapDistance && !holding { cancelHold() }
            /* One frame with every finger that moved, so the guest sees a gesture's
               fingers move together rather than one at a time. */
            if moved { henge_vm_touch_frame(ts) }
        }

        override func touchesEnded(_ touches: Set<UITouch>, with event: UIEvent?) { lift(touches, event: event) }
        override func touchesCancelled(_ touches: Set<UITouch>, with event: UIEvent?) { lift(touches, event: event) }

        private func lift(_ touches: Set<UITouch>, event: UIEvent?) {
            let indirect = touches.filter { $0.type == .indirectPointer }
            if !indirect.isEmpty {
                let remaining = Self.physicalButtons(from: event?.buttonMask)
                if remaining.isEmpty || !windowedIndirectActive {
                    let keepSettle = !pendingButtonEdges.isEmpty && windowedIndirectActive
                    releaseIndirectButtons(flushNow: !keepSettle)
                    StickyKeys.shared.releaseAll()
                } else {
                    syncIndirectButtons(to: remaining, waitForSettle: !pendingButtonEdges.isEmpty)
                    indirectLastTouch = nil
                }
            }

            var lifted: [Int32] = []
            fingers.removeAll { finger in
                guard touches.contains(finger.touch), finger.touch.type != .indirectPointer else { return false }
                freeIds.insert(finger.id)
                lifted.append(finger.id)
                return true
            }
            guard !lifted.isEmpty else { return }
            let ts = Self.ms(touches.map(\.timestamp).max() ?? 0)
            for id in lifted { henge_vm_touch(id, 2, 0, 0, ts) }
            guard fingers.isEmpty else { return } /* fingers still down: the gesture goes on */
            /* The whole gesture is over. */
            if tapsClick {
                cancelHold()
                let quick = Date().timeIntervalSince(started) < Self.tapTime
                let still = travelled < Self.tapDistance
                if holding {
                    holding = false
                    henge_vm_mouse_button(0, 0) /* let go of the drag */
                } else if quick && still {
                    if mostFingers == 1 { click(0) }      /* a tap is a left click */
                    else if mostFingers == 2 { click(1) } /* a two-finger tap is a right click */
                }
            }
            if mostFingers >= 4, travelled < Self.tapDistance * 3, Date().timeIntervalSince(started) < Self.tapTime * 2 {
                NotificationCenter.default.post(name: Trackpad.revealTap, object: nil)
            }
            StickyKeys.shared.releaseAll()
        }

        /// A brief press of a mouse button: down then up.
        private func click(_ button: Int32) {
            henge_vm_mouse_button(button, 1)
            henge_vm_mouse_button(button, 0)
            buzz.impactOccurred()
        }

        /// A finger that stays put presses the left button down, so moving it drags.
        private func armHold() {
            cancelHold()
            let timer = Timer(timeInterval: Self.holdTime, repeats: false) { [weak self] _ in
                guard let self, self.fingers.count == 1, self.travelled < Self.tapDistance else { return }
                self.holding = true
                henge_vm_mouse_button(0, 1)
                self.buzz.impactOccurred()
            }
            RunLoop.main.add(timer, forMode: .common)
            holdTimer = timer
        }

        private func cancelHold() {
            holdTimer?.invalidate()
            holdTimer = nil
        }
    }
}

/// One mouse button you can hold: down when touched, up when let go.
struct MouseButton: View {
    let title: String
    let button: Int32
    @State private var down = false

    var body: some View {
        Text(title)
            .font(.system(size: 15))
            .foregroundStyle(down ? Desk.text : Desk.dim)
            .frame(maxWidth: .infinity, maxHeight: .infinity)
            .background(down ? Desk.raised : Color.clear)
            .contentShape(Rectangle())
            .gesture(
                DragGesture(minimumDistance: 0)
                    .onChanged { _ in
                        guard !down else { return }
                        down = true
                        henge_vm_mouse_button(button, 1)
                        UIImpactFeedbackGenerator(style: .light).impactOccurred()
                    }
                    .onEnded { _ in
                        down = false
                        henge_vm_mouse_button(button, 0)
                        StickyKeys.shared.releaseAll()
                    }
            )
            .accessibilityLabel(title)
    }
}

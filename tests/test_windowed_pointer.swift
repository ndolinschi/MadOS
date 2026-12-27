import Foundation
import CoreGraphics

@main
struct WindowedPointerTests {
    static func check(_ condition: Bool, _ message: String) {
        guard condition else { fatalError(message) }
    }

    static func simulate(gain: (Double) -> Double, latencyFrames: Int, start: CGPoint, target: CGPoint, guestSize: CGSize) -> (steps: Int, finalErr: Double, overshoots: Int) {
        var servo = WindowedPointerServo()
        servo.setTarget(target)
        var pos = start
        var queue: [CGPoint] = Array(repeating: .zero, count: latencyFrames)
        var prevSignX = (target.x - start.x) == 0 ? 0.0 : (target.x > start.x ? 1.0 : -1.0)
        var overshoots = 0

        for step in 0..<60 {
            if !queue.isEmpty {
                let move = queue.removeFirst()
                pos.x = min(max(pos.x + move.x, 0), guestSize.width - 1)
                pos.y = min(max(pos.y + move.y, 0), guestSize.height - 1)
            }
            let errX = target.x - pos.x
            if abs(errX) > 2.0 {
                let sign = errX > 0 ? 1.0 : -1.0
                if sign != prevSignX { overshoots += 1 }
                prevSignX = sign
            }
            guard let delta = servo.step(guestPosition: pos) else {
                return (step, hypot(target.x - pos.x, target.y - pos.y), overshoots)
            }
            let gx = Double(delta.dx) * gain(abs(Double(delta.dx)))
            let gy = Double(delta.dy) * gain(abs(Double(delta.dy)))
            queue.append(CGPoint(x: gx, y: gy))
            if latencyFrames == 0 {
                let move = queue.removeFirst()
                pos.x = min(max(pos.x + move.x, 0), guestSize.width - 1)
                pos.y = min(max(pos.y + move.y, 0), guestSize.height - 1)
            }
        }
        return (60, hypot(target.x - pos.x, target.y - pos.y), overshoots)
    }

    static func main() {
        let guest = CGSize(width: 1920, height: 1336)

        // Coordinate mapping normal and zoomed.
        let rect = CGRect(x: 100, y: 50, width: 960, height: 668)
        let mid = WindowedPointerServo.targetGuestPoint(viewPoint: CGPoint(x: 580, y: 384), screenRect: rect, guestSize: guest)
        check(mid != nil && abs(mid!.x - 960) < 1 && abs(mid!.y - 668) < 1, "center maps to guest center")
        let clamped = WindowedPointerServo.targetGuestPoint(viewPoint: CGPoint(x: -50, y: 9999), screenRect: rect, guestSize: guest)
        check(clamped == CGPoint(x: 0, y: 1335), "outside rect clamps to guest edges")
        let zoomedRect = CGRect(x: -400, y: -200, width: 1920, height: 1336)
        let zPt = WindowedPointerServo.targetGuestPoint(viewPoint: CGPoint(x: 100, y: 50), screenRect: zoomedRect, guestSize: guest)
        check(zPt != nil && abs(zPt!.x - 500) < 1 && abs(zPt!.y - 250) < 1, "zoomed rect maps accurately")

        // Convergence across gains 0.5, 1.0, 2.0, 3.0 with 0-frame and 1-frame latency.
        for g in [0.5, 1.0, 2.0, 3.0] {
            for latency in [0, 1] {
                let res = simulate(gain: { _ in g }, latencyFrames: latency,
                                   start: CGPoint(x: 100, y: 200), target: CGPoint(x: 900, y: 700), guestSize: guest)
                check(res.finalErr <= WindowedPointerServo.tolerance, "gain \(g) latency \(latency) failed to converge: err=\(res.finalErr)")
                check(res.overshoots <= 1, "gain \(g) latency \(latency) oscillated: overshoots=\(res.overshoots)")
            }
        }

        // Nonlinear macOS-like acceleration curve (0.7 slow up to 3.0 fast) with 1-frame latency.
        let accel = simulate(gain: { mag in min(3.0, max(0.7, 0.7 + mag * 0.03)) }, latencyFrames: 1,
                             start: CGPoint(x: 150, y: 900), target: CGPoint(x: 1450, y: 250), guestSize: guest)
        check(accel.finalErr <= WindowedPointerServo.tolerance, "nonlinear acceleration failed: err=\(accel.finalErr)")
        check(accel.overshoots <= 1, "nonlinear acceleration oscillated: overshoots=\(accel.overshoots)")

        // Terminates cleanly at maxSteps even if the guest pointer never moves (e.g. clamped).
        var stuck = WindowedPointerServo()
        stuck.setTarget(CGPoint(x: 1000, y: 1000))
        var ticks = 0
        while stuck.step(guestPosition: CGPoint(x: 0, y: 0)) != nil {
            ticks += 1
            check(ticks <= WindowedPointerServo.maxSteps + 2, "stuck servo must terminate within maxSteps")
        }
        check(stuck.isConverged, "stuck servo must finish marked converged")

        print("PASS: WindowedPointerServo mapping, convergence across gains 0.5-3.0, latency, and termination")
    }
}

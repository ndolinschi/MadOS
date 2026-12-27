import Foundation
import CoreGraphics

/// Closed-loop controller that drives the guest's accelerated relative pointer to match an iPadOS
/// pointer position inside the visible Mac screen rect. Pure Foundation/CoreGraphics for unit testing.
struct WindowedPointerServo {
    static let tolerance: Double = 1.5
    static let maxStep: Double = 120.0
    static let maxSteps = 28
    static let settleTimeout: TimeInterval = 0.15

    private(set) var target: CGPoint?
    private(set) var estimatedGain: Double = 1.6
    private(set) var prevGuest: CGPoint?
    private(set) var lastSentDelta: CGPoint = .zero
    private(set) var waitingForObservation = false
    private(set) var stepCount = 0
    private(set) var isConverged = true

    /// Maps a point in the trackpad view through the Mac's displayed rect (including zoom) into guest pixels.
    static func targetGuestPoint(viewPoint: CGPoint, screenRect: CGRect, guestSize: CGSize) -> CGPoint? {
        guard screenRect.width > 1, screenRect.height > 1, guestSize.width > 1, guestSize.height > 1 else {
            return nil
        }
        let u = (viewPoint.x - screenRect.minX) / screenRect.width
        let v = (viewPoint.y - screenRect.minY) / screenRect.height
        let gx = min(max(u * guestSize.width, 0), guestSize.width - 1)
        let gy = min(max(v * guestSize.height, 0), guestSize.height - 1)
        return CGPoint(x: gx, y: gy)
    }

    mutating func setTarget(_ point: CGPoint) {
        target = point
        stepCount = 0
        isConverged = false
    }

    mutating func clear() {
        target = nil
        prevGuest = nil
        lastSentDelta = .zero
        waitingForObservation = false
        stepCount = 0
        isConverged = true
    }

    /// Computes the next bounded relative delta from the guest's current pointer position.
    /// Returns nil when converged or out of step budget; returns (0, 0) while waiting one frame
    /// for an in-flight move to appear.
    mutating func step(guestPosition: CGPoint) -> (dx: Int32, dy: Int32)? {
        guard let target else {
            isConverged = true
            return nil
        }
        guard stepCount < Self.maxSteps else {
            isConverged = true
            return nil
        }

        if let prev = prevGuest {
            let obsX = guestPosition.x - prev.x
            let obsY = guestPosition.y - prev.y
            if waitingForObservation {
                if abs(obsX) < 0.5 && abs(obsY) < 0.5 {
                    waitingForObservation = false
                    stepCount += 1
                    return (0, 0)
                }
                if abs(lastSentDelta.x) >= 4, obsX * lastSentDelta.x > 0 {
                    let measured = abs(obsX) / abs(lastSentDelta.x)
                    estimatedGain = min(max(0.4 * estimatedGain + 0.6 * measured, 0.5), 4.0)
                }
                if abs(lastSentDelta.y) >= 4, obsY * lastSentDelta.y > 0 {
                    let measured = abs(obsY) / abs(lastSentDelta.y)
                    estimatedGain = min(max(0.4 * estimatedGain + 0.6 * measured, 0.5), 4.0)
                }
                waitingForObservation = false
            }
        }

        let ex = target.x - guestPosition.x
        let ey = target.y - guestPosition.y
        if hypot(ex, ey) <= Self.tolerance {
            prevGuest = guestPosition
            lastSentDelta = .zero
            waitingForObservation = false
            isConverged = true
            return nil
        }

        let alpha = (prevGuest == nil) ? 0.45 : 0.55
        let gain = max(estimatedGain, 0.5)
        let rx = max(-Self.maxStep, min(Self.maxStep, (alpha / gain) * ex))
        let ry = max(-Self.maxStep, min(Self.maxStep, (alpha / gain) * ey))
        var ix = rx.rounded()
        var iy = ry.rounded()
        if abs(ex) > Self.tolerance && ix == 0 { ix = ex > 0 ? 1 : -1 }
        if abs(ey) > Self.tolerance && iy == 0 { iy = ey > 0 ? 1 : -1 }

        prevGuest = guestPosition
        lastSentDelta = CGPoint(x: ix, y: iy)
        waitingForObservation = (ix != 0 || iy != 0)
        stepCount += 1
        isConverged = false
        return (Int32(ix), Int32(iy))
    }
}

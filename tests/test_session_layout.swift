import Foundation
import CoreGraphics

@main
struct SessionLayoutTests {
    static func check(_ condition: Bool, _ message: String) {
        guard condition else { fatalError(message) }
    }

    static func approx(_ a: CGFloat, _ b: CGFloat, tol: CGFloat = 0.01) -> Bool {
        abs(a - b) <= tol
    }

    static func fits(_ inner: CGRect, inside outer: CGRect, tol: CGFloat = 0.5) -> Bool {
        inner.minX >= outer.minX - tol &&
        inner.minY >= outer.minY - tol &&
        inner.maxX <= outer.maxX + tol &&
        inner.maxY <= outer.maxY + tol
    }

    static func main() {
        let aspect: CGFloat = 1920.0 / 1336.0
        let padInsets = SessionLayout.Insets(top: 24, leading: 0, bottom: 20, trailing: 0)
        let padScreen = CGSize(width: 1180, height: 820)

        // isWindowed detection.
        check(!SessionLayout.isWindowed(window: padScreen, screen: padScreen, isPad: true), "full landscape iPad is not windowed")
        check(!SessionLayout.isWindowed(window: CGSize(width: 820, height: 1180), screen: padScreen, isPad: true), "full portrait iPad is not windowed")
        check(SessionLayout.isWindowed(window: CGSize(width: 585, height: 820), screen: padScreen, isPad: true), "1/2 Split View is windowed")
        check(SessionLayout.isWindowed(window: CGSize(width: 480, height: 360), screen: padScreen, isPad: true), "floating window is windowed")
        check(!SessionLayout.isWindowed(window: CGSize(width: 393, height: 852), screen: CGSize(width: 393, height: 852), isPad: false), "iPhone is never windowed")

        // Full-screen landscape iPad matches exact upstream Layout (ignores top inset when not typing).
        let fullLand = SessionLayout(full: padScreen, insets: padInsets,
                                     isPad: true, windowed: false, zoomed: false, typing: false,
                                     centre: CGPoint(x: 0.5, y: 0.5), aspect: aspect)
        let expectedFullH = min(CGFloat(820), CGFloat(1180) / aspect)
        let expectedFullW = expectedFullH * aspect
        check(fullLand.mode == .canvas, "iPad full landscape must use canvas")
        check(approx(fullLand.screen.height, expectedFullH), "iPad full landscape height matches upstream")
        check(approx(fullLand.screen.width, expectedFullW), "iPad full landscape width matches upstream")
        check(approx(fullLand.screen.minY, (820 - expectedFullH) / 2), "iPad full landscape Y ignores top inset like upstream")

        // Full-screen upright iPad matches exact upstream uprightSplit layout.
        let fullPort = SessionLayout(full: CGSize(width: 820, height: 1180), insets: padInsets,
                                     isPad: true, windowed: false, zoomed: false, typing: false,
                                     centre: CGPoint(x: 0.5, y: 0.5), aspect: aspect)
        check(fullPort.mode == .uprightSplit, "iPad full portrait keeps upstream uprightSplit")
        check(approx(fullPort.screen.minX, 8) && approx(fullPort.screen.width, 804), "full portrait screen width matches upstream")
        check(approx(fullPort.screen.minY, 30), "full portrait screen top matches upstream")
        check(fullPort.pad.height > 400, "full portrait keeps trackpad panel")

        // Windowed 1/2 Split View in landscape (585x820) and portrait (405x1180).
        let halfLand = SessionLayout(full: CGSize(width: 585, height: 820), insets: padInsets,
                                     isPad: true, windowed: true, zoomed: false, typing: false,
                                     centre: CGPoint(x: 0.5, y: 0.5), aspect: aspect)
        check(halfLand.mode == .canvas, "windowed 1/2 landscape uses canvas")
        check(!halfLand.compactControls, "585pt width fits full controls")
        check(halfLand.screen.minY >= 24 && halfLand.barY != nil, "windowed 1/2 honors top inset")

        let halfPort = SessionLayout(full: CGSize(width: 405, height: 1180), insets: padInsets,
                                     isPad: true, windowed: true, zoomed: false, typing: false,
                                     centre: CGPoint(x: 0.5, y: 0.5), aspect: aspect)
        check(halfPort.mode == .canvas && halfPort.compactControls, "windowed 1/2 portrait uses compact canvas")

        // Windowed 1/3 Split View / Slide Over (320x820) with and without keyboard.
        let third = SessionLayout(full: CGSize(width: 320, height: 820), insets: padInsets,
                                  isPad: true, windowed: true, zoomed: false, typing: false,
                                  centre: CGPoint(x: 0.5, y: 0.5), aspect: aspect)
        check(third.mode == .canvas && third.compactControls, "1/3 Split View uses compact canvas")
        check(fits(third.screen, inside: CGRect(x: 0, y: 24, width: 320, height: 796)), "1/3 fits below top inset")

        let kbInsets = SessionLayout.Insets(top: 24, leading: 0, bottom: 320, trailing: 0)
        let thirdTyping = SessionLayout(full: CGSize(width: 320, height: 820), insets: kbInsets,
                                        isPad: true, windowed: true, zoomed: false, typing: true,
                                        centre: CGPoint(x: 0.5, y: 0.5), aspect: aspect)
        check(thirdTyping.screen.maxY <= 500.5, "typing stays above keyboard")
        check(thirdTyping.screen.minY >= 81.5, "typing clears controls bar")

        // Small floating windows (480x360 and 360x480).
        let floatWide = SessionLayout(full: CGSize(width: 480, height: 360), insets: SessionLayout.Insets(top: 20),
                                      isPad: true, windowed: true, zoomed: false, typing: false,
                                      centre: CGPoint(x: 0.5, y: 0.5), aspect: aspect)
        check(floatWide.mode == .canvas && fits(floatWide.screen, inside: CGRect(x: 0, y: 20, width: 480, height: 340)),
              "480x360 fits inside window")

        // Zoomed mode matches upstream clamping.
        let zoomed = SessionLayout(full: CGSize(width: 585, height: 820), insets: padInsets,
                                   isPad: true, windowed: true, zoomed: true, typing: false,
                                   centre: CGPoint(x: 0.0, y: 0.0), aspect: aspect)
        check(zoomed.screen.minX == 0 && zoomed.screen.minY == 0, "zoomed clamps to top-left")

        // iPhone portrait matches exact upstream numbers (typing and non-typing).
        let phonePort = SessionLayout(full: CGSize(width: 393, height: 852),
                                      insets: SessionLayout.Insets(top: 59, bottom: 34),
                                      isPad: false, zoomed: false, typing: false,
                                      centre: CGPoint(x: 0.5, y: 0.5), aspect: 16.0 / 9.0)
        check(phonePort.mode == .uprightSplit, "iPhone portrait keeps uprightSplit")
        check(approx(phonePort.screen.width, 377) && approx(phonePort.screen.height, 377 / (16.0 / 9.0)), "iPhone portrait screen exact")
        check(approx(phonePort.screen.minY, 65), "iPhone portrait screen minY exact")
        check(approx(phonePort.toolsY, phonePort.screen.maxY + 10), "iPhone portrait toolsY exact")

        let phonePortTyping = SessionLayout(full: CGSize(width: 393, height: 852),
                                            insets: SessionLayout.Insets(top: 59, bottom: 300),
                                            isPad: false, zoomed: false, typing: true,
                                            centre: CGPoint(x: 0.5, y: 0.5), aspect: 16.0 / 9.0)
        check(approx(phonePortTyping.screen.height, 377 / (16.0 / 9.0)), "iPhone portrait typing keeps exact screen height")
        check(approx(phonePortTyping.pad.minY, phonePortTyping.screen.maxY + 8), "iPhone portrait typing pad top exact")

        // Standard iPhone landscape matches exact upstream numbers.
        let phoneLand = SessionLayout(full: CGSize(width: 852, height: 393),
                                      insets: SessionLayout.Insets(top: 0, leading: 59, bottom: 21, trailing: 59),
                                      isPad: false, zoomed: false, typing: false,
                                      centre: CGPoint(x: 0.5, y: 0.5), aspect: 16.0 / 9.0)
        check(phoneLand.mode == .canvas && phoneLand.barY == nil, "iPhone landscape stays canvas with overlay controls")
        check(approx(phoneLand.screen.height, 393) && approx(phoneLand.screen.width, 393 * 16.0 / 9.0), "iPhone landscape exact")

        // Large landscape phone (iPhone Duo) with typing preserves the 200 minimum height.
        let duoTyping = SessionLayout(full: CGSize(width: 900, height: 620),
                                      insets: SessionLayout.Insets(top: 24, bottom: 380),
                                      isPad: false, zoomed: false, typing: true,
                                      centre: CGPoint(x: 0.5, y: 0.5), aspect: 16.0 / 9.0)
        check(approx(duoTyping.screen.height, 200), "large phone typing preserves exact upstream 200 minimum")
        check(approx(duoTyping.screen.minY, 86), "large phone typing preserves exact upstream y = insets.top + 62")

        print("PASS: SessionLayout matches upstream on iPhone/full-screen iPad and handles windowed iPad")
    }
}

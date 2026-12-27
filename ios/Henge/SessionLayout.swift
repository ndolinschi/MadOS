import Foundation
import CoreGraphics

/// Pure layout math for SessionView, kept independent of UIKit and SwiftUI so it can be unit tested.
struct SessionLayout: Equatable {
    struct Insets: Equatable {
        var top: CGFloat
        var leading: CGFloat
        var bottom: CGFloat
        var trailing: CGFloat

        init(top: CGFloat = 0, leading: CGFloat = 0, bottom: CGFloat = 0, trailing: CGFloat = 0) {
            self.top = top
            self.leading = leading
            self.bottom = bottom
            self.trailing = trailing
        }
    }

    enum Mode: Equatable {
        case uprightSplit
        case canvas
    }

    let mode: Mode
    let screen: CGRect
    let touch: CGRect
    let toolsY: CGFloat
    let pad: CGRect
    let barY: CGFloat?
    let compactControls: Bool
    let insets: Insets

    var fillsPhone: Bool { mode == .canvas }

    var shown: CGSize {
        CGSize(width: min(touch.width / max(screen.width, 1), 1),
               height: min(touch.height / max(screen.height, 1), 1))
    }

    /// True when an iPad app window is smaller than the display (Split View, Slide Over, or floating window).
    static func isWindowed(window: CGSize, screen: CGSize, isPad: Bool) -> Bool {
        guard isPad else { return false }
        let wLong = max(window.width, window.height)
        let wShort = min(window.width, window.height)
        let sLong = max(screen.width, screen.height)
        let sShort = min(screen.width, screen.height)
        guard sLong > 0, sShort > 0 else { return false }
        return wLong < sLong - 12 || wShort < sShort - 12
    }

    init(full: CGSize, insets: Insets, isPad: Bool, windowed: Bool = false, zoomed: Bool, typing: Bool,
         centre: CGPoint, aspect: CGFloat, controlsVisible: Bool = true) {
        self.insets = insets
        let safeW = max(full.width, 1)
        let safeH = max(full.height, 1)
        let safeAspect = max(aspect, 0.25)
        let landscape = safeW > safeH
        let big = safeH >= 600
        self.compactControls = safeW < 460

        if zoomed {
            // Exact upstream zoomed layout.
            let height = landscape ? safeH * (big ? 1.5 : 2) : max(safeH - insets.bottom, safeW / safeAspect)
            let width = height * safeAspect
            let x = min(0, max(safeW - width, safeW / 2 - centre.x * width))
            let y = min(0, max(safeH - height, safeH / 2 - centre.y * height))
            mode = .canvas
            screen = CGRect(x: x, y: y, width: width, height: height)
            touch = CGRect(origin: .zero, size: CGSize(width: safeW, height: safeH))
            toolsY = 0
            pad = .zero
            barY = nil
        } else if isPad && windowed {
            // Windowed iPad sizes stay canvas mode and honor the top inset so window controls stay off the menu bar.
            mode = .canvas
            touch = CGRect(origin: .zero, size: CGSize(width: safeW, height: safeH))
            toolsY = 0
            pad = .zero
            let side = 2 * max(insets.leading, insets.trailing)
            let availW = max(safeW - side, 80)
            let topInset = insets.top
            let bottomInset = typing ? insets.bottom : 0
            let visibleH = max(safeH - topInset - bottomInset, 80)
            if typing {
                let barReserve: CGFloat = (controlsVisible && visibleH >= 220) ? 58 : 0
                let room = max(visibleH - barReserve - 8, 80)
                let height = min(room, availW / safeAspect)
                let width = height * safeAspect
                let y = topInset + barReserve + max((room - height) / 2, 0)
                screen = CGRect(x: (safeW - width) / 2, y: y, width: width, height: height)
                barY = (barReserve > 0) ? (topInset + barReserve / 2) : nil
            } else {
                let height = min(visibleH, availW / safeAspect)
                let width = height * safeAspect
                let y = topInset + (visibleH - height) / 2
                screen = CGRect(x: (safeW - width) / 2, y: y, width: width, height: height)
                if y - topInset >= 54 {
                    barY = topInset + min((y - topInset) / 2, 32)
                } else {
                    barY = nil
                }
            }
        } else if landscape, big {
            // Exact upstream layout for full-screen landscape iPad and large phones (iPhone Duo).
            let bar: CGFloat = 62
            let room = typing ? safeH - insets.bottom - insets.top - bar - 8 : safeH
            let side = isPad ? 2 * max(insets.leading, insets.trailing) : 0
            let height = max(min(room, (safeW - side) / safeAspect), 200)
            let width = height * safeAspect
            let y = typing ? insets.top + bar : (safeH - height) / 2
            mode = .canvas
            screen = CGRect(x: (safeW - width) / 2, y: y, width: width, height: height)
            touch = CGRect(origin: .zero, size: CGSize(width: safeW, height: safeH))
            toolsY = 0
            pad = .zero
            barY = (y - insets.top >= 54) ? insets.top + (y - insets.top) / 2 : nil
        } else if landscape {
            // Exact upstream layout for standard landscape iPhone.
            let height = min(safeH, safeW / safeAspect)
            let width = height * safeAspect
            mode = .canvas
            screen = CGRect(x: (safeW - width) / 2, y: (safeH - height) / 2, width: width, height: height)
            touch = CGRect(origin: .zero, size: CGSize(width: safeW, height: safeH))
            toolsY = 0
            pad = .zero
            barY = nil
        } else {
            // Exact upstream layout for iPhone portrait and full-screen upright iPad.
            let width = safeW - 16
            let height = width / safeAspect
            mode = .uprightSplit
            screen = CGRect(x: 8, y: insets.top + 6, width: width, height: height)
            touch = screen
            toolsY = screen.maxY + 10
            let top = typing ? screen.maxY + 8 : toolsY + 54 + 10
            let bottom = safeH - insets.bottom - (typing ? 8 : 0)
            pad = CGRect(x: 8, y: top, width: width, height: max(bottom - top, 60))
            barY = nil
        }
    }
}

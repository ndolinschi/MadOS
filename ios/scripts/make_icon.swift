// make_icon.swift DIR — MadOS Icon Composer layers (1024×1024 RGBA) for
// ios/Henge/AppIcon.icon/Assets. Background gradient lives in icon.json fill;
// l1 is the iPad silhouette, l0 the front window (Liquid Glass on iOS 26+).
// Regenerate: swift ios/scripts/make_icon.swift ios/Henge/AppIcon.icon/Assets
import CoreGraphics
import Foundation
import ImageIO
import UniformTypeIdentifiers

let dir = CommandLine.arguments[1]
let srgb = CGColorSpace(name: CGColorSpace.sRGB)!
func col(_ h: UInt32, _ a: CGFloat = 1) -> CGColor {
    CGColor(
        srgbRed: CGFloat(h >> 16 & 255) / 255, green: CGFloat(h >> 8 & 255) / 255,
        blue: CGFloat(h & 255) / 255, alpha: a)
}

func save(_ file: String, _ draw: (CGContext) -> Void) {
    let c = CGContext(
        data: nil, width: 1024, height: 1024, bitsPerComponent: 8, bytesPerRow: 0, space: srgb,
        bitmapInfo: CGImageAlphaInfo.premultipliedLast.rawValue)!
    c.translateBy(x: 0, y: 1024)
    c.scaleBy(x: 1, y: -1)
    draw(c)
    let out = CGImageDestinationCreateWithURL(
        URL(fileURLWithPath: dir + "/" + file) as CFURL, UTType.png.identifier as CFString, 1, nil)!
    CGImageDestinationAddImage(out, c.makeImage()!, nil)
    CGImageDestinationFinalize(out)
}

// iPad silhouette (back layer).
save("l1.png") { c in
    let x: CGFloat = 262, y: CGFloat = 188, w: CGFloat = 500, h: CGFloat = 692, r: CGFloat = 54
    let rect = CGRect(x: x, y: y, width: w, height: h)
    c.saveGState()
    c.addPath(CGPath(roundedRect: rect, cornerWidth: r, cornerHeight: r, transform: nil))
    c.clip()
    c.drawLinearGradient(
        CGGradient(
            colorsSpace: srgb, colors: [col(0x2A3568), col(0x121A38)] as CFArray, locations: [0, 1])!,
        start: CGPoint(x: x + w * 0.5, y: y), end: CGPoint(x: x + w * 0.5, y: y + h), options: [])
    c.restoreGState()
    // Rim light
    c.setStrokeColor(col(0x6B7FD4, 0.35))
    c.setLineWidth(3)
    c.addPath(CGPath(roundedRect: rect.insetBy(dx: 1.5, dy: 1.5), cornerWidth: r, cornerHeight: r, transform: nil))
    c.strokePath()
    // Home affordance
    let hb: CGFloat = 34
    c.setStrokeColor(col(0x8A9AD8, 0.45))
    c.setLineWidth(2.5)
    c.addEllipse(in: CGRect(x: x + w * 0.5 - hb * 0.5, y: y + h - hb * 2.1, width: hb, height: hb))
    c.strokePath()
}

// Front frosted window (traffic lights); glass applied by the system.
save("l0.png") { c in
    let x: CGFloat = 318, y: CGFloat = 268, w: CGFloat = 388, h: CGFloat = 300, r: CGFloat = 64
    let rect = CGRect(x: x, y: y, width: w, height: h)
    c.saveGState()
    c.addPath(CGPath(roundedRect: rect, cornerWidth: r, cornerHeight: r, transform: nil))
    c.clip()
    c.drawLinearGradient(
        CGGradient(
            colorsSpace: srgb, colors: [col(0xF8FAFF), col(0xD8E4FF)] as CFArray, locations: [0, 1])!,
        start: CGPoint(x: x, y: y), end: CGPoint(x: x + w, y: y + h), options: [])
    c.restoreGState()
    let d: CGFloat = 20
    for (k, dot) in [UInt32(0xFF6A5C), 0xFFC23D, 0x38D26A].enumerated() {
        c.setFillColor(col(dot))
        c.fillEllipse(
            in: CGRect(
                x: x + r * 0.55 + CGFloat(k) * d * 2.85 - d, y: y + r * 0.5 - d * 0.2, width: 2 * d,
                height: 2 * d))
    }
}
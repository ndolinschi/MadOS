// SPDX-License-Identifier: GPL-2.0-or-later
import Foundation
import UIKit

enum AppIconExtractor {
    private static let maxRawIconBytes = 2 * 1024 * 1024
    private static let cacheFolderName = "AppIcons"
    private static let defaultCachedSize = 180

    static func iconImage(for app: MacApp) -> UIImage? {
        guard let data = iconPNGData(for: app, size: defaultCachedSize) else {
            return nil
        }
        return UIImage(data: data)
    }

    static func iconPNGData(for app: MacApp, size: Int = 180) -> Data? {
        guard size > 0 && size <= 1024 else {
            return nil
        }
        let launchID = app.launchID
        let cachedURL = size == defaultCachedSize ? cacheURL(forLaunchID: launchID) : nil
        if let cachedURL, let existing = try? Data(contentsOf: cachedURL), !existing.isEmpty {
            return existing
        }

        var raw = [UInt8](repeating: 0, count: maxRawIconBytes)
        var outLen: Int = 0
        let rc = app.url.path.withCString { pathPtr in
            raw.withUnsafeMutableBufferPointer { buf in
                henge_tl_extract_icon_png(pathPtr, buf.baseAddress, buf.count, &outLen)
            }
        }
        guard rc == 0, outLen > 0, outLen <= raw.count else {
            return nil
        }

        let rawData = Data(raw.prefix(outLen))
        guard let sourceImage = UIImage(data: rawData) else {
            return nil
        }

        let targetSize = CGSize(width: CGFloat(size), height: CGFloat(size))
        let format = UIGraphicsImageRendererFormat()
        format.scale = 1.0
        format.opaque = false
        let renderer = UIGraphicsImageRenderer(size: targetSize, format: format)
        let rendered = renderer.image { _ in
            let srcSize = sourceImage.size
            let scale: CGFloat
            if srcSize.width > 0 && srcSize.height > 0 {
                scale = min(targetSize.width / srcSize.width, targetSize.height / srcSize.height)
            } else {
                scale = 1.0
            }
            let drawW = srcSize.width * scale
            let drawH = srcSize.height * scale
            let rect = CGRect(
                x: (targetSize.width - drawW) * 0.5,
                y: (targetSize.height - drawH) * 0.5,
                width: drawW,
                height: drawH
            )
            sourceImage.draw(in: rect)
        }

        guard let pngData = rendered.pngData() else {
            return nil
        }

        if let cachedURL {
            let dir = cachedURL.deletingLastPathComponent()
            try? FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
            try? pngData.write(to: cachedURL, options: .atomic)
        }
        return pngData
    }

    static func iconFileURL(for app: MacApp) -> URL? {
        guard let url = cacheURL(forLaunchID: app.launchID) else {
            return nil
        }
        if FileManager.default.fileExists(atPath: url.path) {
            return url
        }
        guard iconPNGData(for: app, size: defaultCachedSize) != nil else {
            return nil
        }
        return FileManager.default.fileExists(atPath: url.path) ? url : nil
    }

    static func invalidateCache(forLaunchID launchID: String) {
        guard let url = cacheURL(forLaunchID: launchID) else {
            return
        }
        try? FileManager.default.removeItem(at: url)
    }

    private static func cacheURL(forLaunchID launchID: String) -> URL? {
        guard MacAppCatalogPolicy.isValidLaunchID(launchID) else {
            return nil
        }
        guard let caches = FileManager.default.urls(for: .cachesDirectory, in: .userDomainMask).first else {
            return nil
        }
        let dir = caches.appendingPathComponent(cacheFolderName, isDirectory: true)
        return dir.appendingPathComponent(launchID + ".png")
    }
}

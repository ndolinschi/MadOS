// SPDX-License-Identifier: GPL-2.0-or-later
import Combine
import Foundation

/// A user-selected host folder persisted with an iOS bookmark and mounted into WebDAV under /Folders/<alias>.
struct AttachedFolder: Codable, Identifiable, Hashable {
    let id: UUID
    var alias: String
    var bookmarkData: Data
    var displayPath: String
    var isActive: Bool
}

enum SharedFolderError: LocalizedError {
    case accessDenied
    case notADirectory

    var errorDescription: String? {
        switch self {
        case .accessDenied:
            return "Henge could not access the selected folder."
        case .notADirectory:
            return "The selected item is not a folder."
        }
    }
}

/// Manages user-attached host folders using iOS `.minimalBookmark` persistence and safe WebDAV mounts.
@MainActor
final class SharedFoldersManager: ObservableObject {
    static let shared = SharedFoldersManager()

    private static let storageKey = "henge.sharedFolders.v1"
    private static let maxAliasLength = 64

    @Published private(set) var folders: [AttachedFolder] = []

    private var activeURLs: [UUID: URL] = [:]
    private var securityScopedIDs: Set<UUID> = []

    private init() {
        load()
        restoreBookmarks()
    }

    var accessibleURLs: [URL] {
        var urls = [Sharing.folder, Sharing.appDataFolder]
        for folder in folders where folder.isActive {
            if let url = activeURLs[folder.id] {
                urls.append(url)
            }
        }
        return urls
    }

    func resolvedURL(for id: UUID) -> URL? {
        guard let folder = folders.first(where: { $0.id == id }), folder.isActive else { return nil }
        return activeURLs[id]
    }

    func restoreBookmarks() {
        var changed = false
        for i in folders.indices {
            let folder = folders[i]
            guard Self.isSafeAlias(folder.alias) else {
                stopAccess(for: folder.id)
                if folders[i].isActive {
                    folders[i].isActive = false
                    changed = true
                }
                continue
            }

            var stale = false
            guard let url = try? URL(
                resolvingBookmarkData: folder.bookmarkData,
                options: [],
                relativeTo: nil,
                bookmarkDataIsStale: &stale
            ) else {
                stopAccess(for: folder.id)
                if folders[i].isActive {
                    folders[i].isActive = false
                    changed = true
                }
                henge_share_unmount("/Folders/" + folder.alias)
                continue
            }

            let activeURL: URL
            if let existing = activeURLs[folder.id], existing.standardizedFileURL == url.standardizedFileURL {
                activeURL = existing
            } else {
                stopAccess(for: folder.id)
                let started = url.startAccessingSecurityScopedResource()
                if !started && !FileManager.default.isReadableFile(atPath: url.path) {
                    if folders[i].isActive {
                        folders[i].isActive = false
                        changed = true
                    }
                    henge_share_unmount("/Folders/" + folder.alias)
                    continue
                }
                if started {
                    securityScopedIDs.insert(folder.id)
                }
                activeURLs[folder.id] = url
                activeURL = url
            }

            guard Self.isDirectory(activeURL) else {
                stopAccess(for: folder.id)
                if folders[i].isActive {
                    folders[i].isActive = false
                    changed = true
                }
                henge_share_unmount("/Folders/" + folder.alias)
                continue
            }

            if stale, let refreshed = try? activeURL.bookmarkData(
                options: .minimalBookmark,
                includingResourceValuesForKeys: nil,
                relativeTo: nil
            ) {
                folders[i].bookmarkData = refreshed
                changed = true
            }

            if !folders[i].isActive {
                folders[i].isActive = true
                changed = true
            }
        }

        if changed {
            save()
        }
        syncWebDAVMounts()
    }

    func attachFolder(url: URL) throws {
        let started = url.startAccessingSecurityScopedResource()
        var keepAccess = false
        defer {
            if started && !keepAccess {
                url.stopAccessingSecurityScopedResource()
            }
        }

        var isDir: ObjCBool = false
        let exists = FileManager.default.fileExists(atPath: url.path, isDirectory: &isDir)
        if !started && !exists {
            throw SharedFolderError.accessDenied
        }
        guard exists && isDir.boolValue else {
            throw SharedFolderError.notADirectory
        }

        let bookmark = try url.bookmarkData(
            options: .minimalBookmark,
            includingResourceValuesForKeys: nil,
            relativeTo: nil
        )
        let alias = uniqueAlias(for: Self.sanitizeAlias(url.lastPathComponent))
        let id = UUID()
        let folder = AttachedFolder(
            id: id,
            alias: alias,
            bookmarkData: bookmark,
            displayPath: url.path,
            isActive: true
        )

        folders.append(folder)
        activeURLs[id] = url
        if started {
            securityScopedIDs.insert(id)
            keepAccess = true
        }
        save()
        syncWebDAVMounts()
    }

    func removeFolder(id: UUID) {
        guard let index = folders.firstIndex(where: { $0.id == id }) else { return }
        let removed = folders.remove(at: index)
        stopAccess(for: id)
        save()
        if Self.isSafeAlias(removed.alias) {
            henge_share_unmount("/Folders/" + removed.alias)
        }
        syncWebDAVMounts()
    }

    func syncWebDAVMounts() {
        let fm = FileManager.default
        try? fm.createDirectory(at: Sharing.macAppsFolder, withIntermediateDirectories: true)
        try? fm.createDirectory(at: Sharing.appDataFolder, withIntermediateDirectories: true)
        henge_share_mount("/Mac Apps", Sharing.macAppsFolder.path, UInt32(HENGE_SHARE_MOUNT_RDONLY))
        henge_share_mount("/App Data", Sharing.appDataFolder.path, 0)
        for folder in folders where folder.isActive {
            guard Self.isSafeAlias(folder.alias), let url = activeURLs[folder.id] else { continue }
            henge_share_mount("/Folders/" + folder.alias, url.path, 0)
        }
    }

    // MARK: Internals

    private func load() {
        guard let data = UserDefaults.standard.data(forKey: Self.storageKey),
              let decoded = try? JSONDecoder().decode([AttachedFolder].self, from: data) else {
            folders = []
            return
        }
        folders = decoded
    }

    private func save() {
        guard let data = try? JSONEncoder().encode(folders) else { return }
        UserDefaults.standard.set(data, forKey: Self.storageKey)
    }

    private func stopAccess(for id: UUID) {
        let wasScoped = securityScopedIDs.remove(id) != nil
        if let url = activeURLs.removeValue(forKey: id), wasScoped {
            url.stopAccessingSecurityScopedResource()
        }
    }

    private func uniqueAlias(for base: String) -> String {
        let existingLower = Set(folders.map { $0.alias.lowercased() })
        if !existingLower.contains(base.lowercased()) {
            return base
        }
        var n = 2
        while true {
            let suffix = " \(n)"
            let maxBase = max(1, Self.maxAliasLength - suffix.count)
            var stem = String(base.prefix(maxBase)).trimmingCharacters(in: CharacterSet(charactersIn: " ."))
            if stem.isEmpty || stem == "." || stem == ".." {
                stem = "Folder"
            }
            let candidate = stem + suffix
            if !existingLower.contains(candidate.lowercased()) {
                return candidate
            }
            n += 1
        }
    }

    private static func isDirectory(_ url: URL) -> Bool {
        var isDir: ObjCBool = false
        return FileManager.default.fileExists(atPath: url.path, isDirectory: &isDir) && isDir.boolValue
    }

    private static func isAllowedAliasScalar(_ scalar: Unicode.Scalar) -> Bool {
        let v = scalar.value
        return (v >= 0x41 && v <= 0x5A) ||
            (v >= 0x61 && v <= 0x7A) ||
            (v >= 0x30 && v <= 0x39) ||
            v == 0x20 || v == 0x5F || v == 0x2E || v == 0x2D
    }

    private static func isSafeAlias(_ alias: String) -> Bool {
        guard !alias.isEmpty,
              alias.utf8.count <= maxAliasLength,
              alias != ".",
              alias != "..",
              !alias.contains("..") else {
            return false
        }
        return alias.unicodeScalars.allSatisfy(isAllowedAliasScalar)
    }

    private static func sanitizeAlias(_ raw: String) -> String {
        var cleaned = String()
        cleaned.reserveCapacity(min(raw.count, maxAliasLength))
        for scalar in raw.unicodeScalars {
            cleaned.append(isAllowedAliasScalar(scalar) ? Character(scalar) : "_")
        }
        while cleaned.contains("..") {
            cleaned = cleaned.replacingOccurrences(of: "..", with: ".")
        }
        cleaned = cleaned.trimmingCharacters(in: CharacterSet(charactersIn: " ."))
        if cleaned.count > maxAliasLength {
            cleaned = String(cleaned.prefix(maxAliasLength)).trimmingCharacters(in: CharacterSet(charactersIn: " ."))
        }
        if cleaned.isEmpty || cleaned == "." || cleaned == ".." {
            return "Folder"
        }
        return cleaned
    }
}

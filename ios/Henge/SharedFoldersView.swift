// SPDX-License-Identifier: GPL-2.0-or-later
import SwiftUI
import UniformTypeIdentifiers

/// Manages iPad folders explicitly attached by the user for Apps Mode file panels and Desktop Mode WebDAV mounts.
struct SharedFoldersView: View {
    @ObservedObject private var manager = SharedFoldersManager.shared
    @State private var picking = false
    @State private var importError: String?

    var body: some View {
        ScrollView {
            VStack(alignment: .leading, spacing: 14) {
                VStack(alignment: .leading, spacing: 8) {
                    Text("Explicit Folder Access")
                        .font(.system(size: 17, weight: .semibold))
                        .foregroundStyle(Desk.text)
                    Text("Only folders you attach here are accessible to Apps Mode file panels and Desktop Mode. You can remove access at any time.")
                        .font(.system(size: 14))
                        .foregroundStyle(Desk.dim)
                }
                .frame(maxWidth: .infinity, alignment: .leading)
                .padding(16)
                .deskCard()

                VStack(spacing: 0) {
                    MacWindowChromeHeader("Built-in Shared Paths")
                    VStack(spacing: 0) {
                        mountRow(
                            symbol: "folder.fill",
                            tint: Desk.accentLight,
                            title: "~/Henge",
                            subtitle: "Shared folder (Documents/Shared, read-write)"
                        )
                        Rectangle().fill(Desk.hairline).frame(height: 0.5)
                        mountRow(
                            symbol: "square.grid.2x2.fill",
                            tint: Desk.good,
                            title: "~/Henge/Mac Apps",
                            subtitle: "Installed Mac apps (read-only in Desktop Mode)"
                        )
                        Rectangle().fill(Desk.hairline).frame(height: 0.5)
                        mountRow(
                            symbol: "externaldrive.fill",
                            tint: Desk.warn,
                            title: "~/Henge/App Data",
                            subtitle: "Per-app containers and data (read-write)"
                        )
                    }
                    .padding(.horizontal, 14)
                    .padding(.bottom, 10)
                }
                .deskCard(radius: 26)

                if let importError {
                    NoticeRow(symbol: "exclamationmark.triangle.fill", text: importError, tint: Desk.bad)
                }

                DeskGlassContainer(spacing: 10) {
                    Button {
                        importError = nil
                        picking = true
                    } label: {
                        Label("Attach iPad Folder", systemImage: "folder.badge.plus")
                    }
                    .buttonStyle(DeskProminentGlassButtonStyle())
                }

                DeskHeading("Attached Folders")

                if manager.folders.isEmpty {
                    VStack(spacing: 8) {
                        Image(systemName: "folder.badge.questionmark")
                            .font(.system(size: 32, weight: .light))
                            .foregroundStyle(Desk.faint)
                        Text("No iPad folders attached")
                            .font(.system(size: 16, weight: .semibold))
                            .foregroundStyle(Desk.text)
                        Text("Attached folders appear at ~/Henge/Folders/<name> in Desktop Mode and inside Apps Mode file pickers.")
                            .font(.system(size: 14))
                            .foregroundStyle(Desk.dim)
                            .multilineTextAlignment(.center)
                    }
                    .frame(maxWidth: .infinity)
                    .padding(24)
                    .deskCard()
                } else {
                    VStack(spacing: 10) {
                        ForEach(manager.folders) { folder in
                            attachedFolderCard(folder)
                        }
                    }
                }
            }
            .padding(.horizontal, 16)
            .padding(.vertical, 14)
            .deskColumn()
        }
        .background(DeskCanvasBackground())
        .navigationTitle("Shared Folders")
        .fileImporter(isPresented: $picking, allowedContentTypes: [.folder]) { result in
            switch result {
            case .success(let url):
                do {
                    try manager.attachFolder(url: url)
                    importError = nil
                } catch {
                    importError = error.localizedDescription
                }
            case .failure(let error):
                importError = error.localizedDescription
            }
        }
        .onAppear {
            manager.restoreBookmarks()
        }
    }

    private func mountRow(symbol: String, tint: Color, title: String, subtitle: String) -> some View {
        HStack(spacing: 12) {
            Image(systemName: symbol)
                .font(.system(size: 17))
                .foregroundStyle(tint)
                .frame(width: 26)
            VStack(alignment: .leading, spacing: 2) {
                Text(title)
                    .font(.system(size: 15, weight: .semibold, design: .monospaced))
                    .foregroundStyle(Desk.text)
                    .lineLimit(1)
                Text(subtitle)
                    .font(.system(size: 13))
                    .foregroundStyle(Desk.dim)
            }
            Spacer(minLength: 0)
        }
        .padding(.vertical, 10)
    }

    private func attachedFolderCard(_ folder: AttachedFolder) -> some View {
        let mountPath = "~/Henge/Folders/\(folder.alias)"
        let statusText = folder.isActive ? "Active" : "Unavailable"
        let statusColor = folder.isActive ? Desk.good : Desk.warn
        return HStack(spacing: 12) {
            Image(systemName: folder.isActive ? "folder.fill" : "exclamationmark.triangle.fill")
                .font(.system(size: 22))
                .foregroundStyle(folder.isActive ? Desk.accentLight : Desk.warn)
                .frame(width: 34)
            VStack(alignment: .leading, spacing: 3) {
                HStack(spacing: 8) {
                    Text(folder.alias)
                        .font(.system(size: 16, weight: .semibold))
                        .foregroundStyle(Desk.text)
                        .lineLimit(1)
                    Text(statusText)
                        .font(.system(size: 11, weight: .semibold))
                        .foregroundStyle(statusColor)
                        .padding(.horizontal, 8)
                        .padding(.vertical, 2)
                        .deskGlass(in: Capsule(), interactive: false, tint: statusColor)
                }
                Text(mountPath)
                    .font(.system(size: 12, design: .monospaced))
                    .foregroundStyle(Desk.accentLight)
                    .lineLimit(1)
                Text(folder.displayPath)
                    .font(.system(size: 12))
                    .foregroundStyle(Desk.dim)
                    .lineLimit(1)
                    .truncationMode(.middle)
            }
            Spacer(minLength: 6)
            Button(role: .destructive) {
                manager.removeFolder(id: folder.id)
            } label: {
                Image(systemName: "trash")
                    .font(.system(size: 15, weight: .semibold))
                    .foregroundStyle(Desk.bad)
                    .frame(width: 34, height: 34)
                    .deskGlass(in: Circle(), interactive: true, tint: Desk.bad)
            }
            .buttonStyle(.plain)
            .accessibilityLabel("Remove \(folder.alias)")
        }
        .padding(14)
        .deskCard()
    }
}

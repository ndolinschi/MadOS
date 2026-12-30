// SPDX-License-Identifier: GPL-2.0-or-later
import SwiftUI
import UIKit

/// Diagnostics UI for testing the optional MadOSAppWorker.appex NSExtension on iPad Air M4.
struct AppWorkerDiagnosticsView: View {
    @ObservedObject private var client = AppWorkerClient.shared
    @ObservedObject private var store = MacAppsStore.shared
    @State private var copied = false

    var body: some View {
        ScrollView {
            VStack(spacing: 14) {
                statusCard
                controlsCard
                metricsCard
                canvasCard
                appRunCard
                logCard
            }
            .padding(.horizontal, 16)
            .padding(.vertical, 14)
            .deskColumn()
        }
        .background(DeskCanvasBackground())
        .navigationTitle("App Worker R&D")
        .navigationBarTitleDisplayMode(.inline)
        .onAppear {
            store.reload()
        }
    }

    private var statusCard: some View {
        let embedded = client.isEmbedded
        let badgeColor: Color = embedded ? Desk.good : Desk.warn
        let badgeText = embedded ? "Embedded (+1 App ID)" : "Not Embedded (Default 2 App IDs)"
        let bundleText = AppWorkerClient.extensionIdentifier ?? "none"
        return VStack(alignment: .leading, spacing: 8) {
            HStack {
                Text("MadOSAppWorker.appex")
                    .font(.system(size: 16, weight: .semibold))
                    .foregroundStyle(Desk.text)
                Spacer()
                Text(badgeText)
                    .font(.system(size: 11, weight: .semibold))
                    .foregroundStyle(badgeColor)
                    .padding(.horizontal, 9)
                    .padding(.vertical, 4)
                    .deskGlass(in: Capsule(), interactive: false, tint: badgeColor)
            }
            Text("Bundle ID: \(bundleText)")
                .font(.system(size: 12, design: .monospaced))
                .foregroundStyle(Desk.dim)
            Text("Status: \(client.statusText)")
                .font(.system(size: 13))
                .foregroundStyle(Desk.text)
            if !client.pidHistory.isEmpty {
                let historyText = client.pidHistory.map(String.init).joined(separator: ", ")
                Text("Spawned PIDs: \(historyText)")
                    .font(.system(size: 12, design: .monospaced))
                    .foregroundStyle(Desk.dim)
            }
        }
        .frame(maxWidth: .infinity, alignment: .leading)
        .padding(16)
        .deskCard()
    }

    private var controlsCard: some View {
        DeskGlassContainer(spacing: 10) {
            VStack(spacing: 10) {
                HStack(spacing: 10) {
                    Button(client.isRunning ? "Stop Worker" : "Start Worker") {
                        if client.isRunning {
                            client.stopWorker()
                        } else {
                            client.startWorker()
                        }
                    }
                    .buttonStyle(DeskProminentGlassButtonStyle())
                    .disabled(!client.isEmbedded)

                    Button("Restart (New PID)") {
                        client.restartWorker()
                    }
                    .buttonStyle(DeskGlassButtonStyle())
                    .disabled(!client.isEmbedded)
                }

                HStack(spacing: 10) {
                    Button("Run Memory Probe") {
                        client.runMemoryProbe()
                    }
                    .buttonStyle(DeskGlassButtonStyle())
                    .disabled(!client.isRunning)

                    Button("Test JIT Attach") {
                        client.testJITAttach()
                    }
                    .buttonStyle(DeskGlassButtonStyle())
                    .disabled(!client.isRunning)
                }

                Button(client.isBenchmarking ? "Stop Frame Benchmark" : "Start Frame & Input Test") {
                    if client.isBenchmarking {
                        client.stopFrameBenchmark()
                    } else {
                        client.startFrameBenchmark()
                    }
                }
                .buttonStyle(DeskGlassButtonStyle())
                .disabled(!client.isRunning)
            }
        }
    }

    private var metricsCard: some View {
        let memText: String = {
            guard let p = client.probe else { return "n/a" }
            return "\(p.availableMemoryBytes >> 20) MB"
        }()
        let vasText: String = {
            guard let p = client.probe else { return "n/a" }
            return "\(p.largestReservationGB) GB"
        }()
        let debugText: String = {
            if let j = client.jitReport { return j.csDebugged ? "yes" : "no" }
            if let p = client.probe { return p.csDebugged ? "yes" : "no" }
            return "n/a"
        }()
        let jitText: String = {
            guard let j = client.jitReport else { return "n/a" }
            return j.jitPrewarmed ? "yes" : "no"
        }()
        let fpsText = String(format: "%.1f", client.currentFPS)
        let rttText = "\(client.lastInputRTTMs) ms"
        let pidText = client.workerPID > 0 ? "\(client.workerPID)" : "n/a"
        let incMemText = client.probe.map { $0.increasedMemoryLimit ? "yes" : "no" } ?? "n/a"
        let extVasText = client.probe.map { $0.extendedAddressing ? "yes" : "no" } ?? "n/a"

        return VStack(alignment: .leading, spacing: 8) {
            Text("Live Telemetry")
                .font(.system(size: 15, weight: .semibold))
                .foregroundStyle(Desk.text)
            LabeledContent("Worker PID", value: pidText)
            LabeledContent("Available Memory (Jetsam)", value: memText)
            LabeledContent("Largest PROT_NONE", value: vasText)
            LabeledContent("increased-memory-limit", value: incMemText)
            LabeledContent("extended-virtual-addressing", value: extVasText)
            LabeledContent("CS_DEBUGGED", value: debugText)
            LabeledContent("JIT Prewarmed (64 MB)", value: jitText)
            LabeledContent("Frame FPS", value: fpsText)
            LabeledContent("Input RTT", value: rttText)
            if let jitDetail = client.jitReport?.detail, !jitDetail.isEmpty {
                Text(jitDetail)
                    .font(.system(size: 12))
                    .foregroundStyle(Desk.dim)
            }
        }
        .font(.system(size: 14))
        .padding(16)
        .deskCard()
    }

    private var canvasCard: some View {
        VStack(alignment: .leading, spacing: 10) {
            Text("Frame & Input Canvas (tap or drag)")
                .font(.system(size: 15, weight: .semibold))
                .foregroundStyle(Desk.text)
            ZStack {
                RoundedRectangle(cornerRadius: 16, style: .continuous)
                    .fill(Color.black.opacity(0.45))
                if let img = client.latestFrame {
                    Image(uiImage: img)
                        .resizable()
                        .aspectRatio(contentMode: .fit)
                        .clipShape(RoundedRectangle(cornerRadius: 14, style: .continuous))
                } else {
                    Text("No frame yet. Start benchmark to stream 600x400 JPEG frames.")
                        .font(.system(size: 12))
                        .foregroundStyle(Desk.dim)
                        .multilineTextAlignment(.center)
                        .padding(16)
                }
            }
            .frame(height: 220)
            .contentShape(Rectangle())
            .gesture(
                SpatialTapGesture()
                    .onEnded { value in
                        let tx = min(max(Double(value.location.x * 2.0), 0), 600)
                        let ty = min(max(Double(value.location.y * 2.0), 0), 400)
                        client.sendInput(kind: Int32(HV_WORKER_INPUT_MOUSE_DOWN.rawValue), x: tx, y: ty)
                        client.sendInput(kind: Int32(HV_WORKER_INPUT_MOUSE_UP.rawValue), x: tx, y: ty)
                    }
            )
            Text("Last echoed input: \(client.lastInputSummary)")
                .font(.system(size: 12, design: .monospaced))
                .foregroundStyle(Desk.dim)
        }
        .padding(16)
        .deskCard()
    }

    private var appRunCard: some View {
        let runnable = store.apps.filter { $0.isRunnableInAppsMode }
        return VStack(alignment: .leading, spacing: 8) {
            Text("Optional tl/ Run in Worker")
                .font(.system(size: 15, weight: .semibold))
                .foregroundStyle(Desk.text)
            if runnable.isEmpty {
                Text("No tl/-compatible Mac apps installed.")
                    .font(.system(size: 12))
                    .foregroundStyle(Desk.dim)
            } else {
                ForEach(runnable) { app in
                    Button("Run \(app.name) in Worker") {
                        client.runInstalledAppInWorker(app)
                    }
                    .buttonStyle(DeskGlassButtonStyle())
                    .disabled(!client.isRunning || !MacAppsFeature.isAllowed)
                }
            }
            if !client.tlOutputText.isEmpty {
                Text(client.tlOutputText)
                    .font(.system(size: 11, design: .monospaced))
                    .foregroundStyle(Desk.text)
                    .textSelection(.enabled)
                    .padding(10)
                    .frame(maxWidth: .infinity, alignment: .leading)
                    .background(Desk.raised, in: RoundedRectangle(cornerRadius: 10, style: .continuous))
            }
        }
        .frame(maxWidth: .infinity, alignment: .leading)
        .padding(16)
        .deskCard()
    }

    private var logCard: some View {
        let fullText = client.logs.joined(separator: "\n")
        return VStack(alignment: .leading, spacing: 8) {
            HStack {
                Text("R&D Log")
                    .font(.system(size: 15, weight: .semibold))
                    .foregroundStyle(Desk.text)
                Spacer()
                Button(copied ? "Copied" : "Copy Log") {
                    UIPasteboard.general.string = fullText
                    copied = true
                    DispatchQueue.main.asyncAfter(deadline: .now() + 2) {
                        copied = false
                    }
                }
                .font(.system(size: 12, weight: .semibold))
                .foregroundStyle(Desk.accentLight)
            }
            Text(fullText.isEmpty ? "(empty)" : fullText)
                .font(.system(size: 11, design: .monospaced))
                .foregroundStyle(Desk.dim)
                .textSelection(.enabled)
                .frame(maxWidth: .infinity, alignment: .leading)
        }
        .padding(16)
        .deskCard()
    }
}

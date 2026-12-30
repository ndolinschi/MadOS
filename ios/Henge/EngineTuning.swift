import Foundation

/// Engine settings, without a rebuild. Defaults below, then the Performance settings,
/// then (when opted in) Documents/henge-env.txt with a performance-only allowlist.
/// Applied at launch and again before each Mac starts, so changes need no relaunch.
enum EngineTuning {
    static let refreshKey = "henge.perf.hz"
    static let superblocksKey = "henge.perf.superblocks"
    static let wfiSpinKey = "henge.perf.wfiSpin"
    static let fastFlushKey = "henge.perf.fastFlush"
    /// When on, release builds read Documents/henge-env.txt but only allowlisted performance keys.
    static let perfFileKey = "henge.perf.allowEnvFile"
    static let lanKey = "henge.net.allowLAN"
    static let idleMemoryReclaimKey = "henge.vm.idleMemoryReclaim"

    /// Keys a release build may take from henge-env.txt (no network/debug knobs).
    private static let perfFileAllowlist: Set<String> = [
        "HV_HZ", "HV_WFI_SPIN", "HV_FLUSH", "HV_STATS", "HV_SUPERBLOCKS",
        "HV_BALLOON", "HV_KICKER_US", "HV_QOS", "HV_SWITCH_FLUSH", "HV_PVG_TRACE_FILE", "HV_PVG_VBLANK",
    ]

    static let defaults: [String: String] = [
        "HV_HZ": "60",
        "HV_WFI_SPIN": "0",
        "HV_FLUSH": "2",
        "HV_STATS": "10",
        "HV_PVG_VBLANK": "1",
    ]

    static func apply() {
        unsetenv("HV_WRITE_CACHE")
        var env = defaults
        let d = UserDefaults.standard
        if [30, 120].contains(d.integer(forKey: refreshKey)) { env["HV_HZ"] = String(d.integer(forKey: refreshKey)) }
        if d.bool(forKey: superblocksKey) { env["HV_SUPERBLOCKS"] = "1" } else { unsetenv("HV_SUPERBLOCKS") }
        if d.bool(forKey: wfiSpinKey) { env["HV_WFI_SPIN"] = "50" }
        if d.object(forKey: fastFlushKey) as? Bool == false { env["HV_FLUSH"] = "0" }
        if d.object(forKey: idleMemoryReclaimKey) as? Bool ?? true {
            env["HV_BALLOON"] = "0"
        } else {
            unsetenv("HV_BALLOON")
        }
        let lanEnabled = d.bool(forKey: lanKey)
        setenv("HV_NET_LAN", lanEnabled ? "1" : "0", 1)
        henge_net_set_lan_enabled(lanEnabled ? 1 : 0)
        MacAppsFeature.applyGate()
        let docs = FileManager.default.urls(for: .documentDirectory, in: .userDomainMask)[0]
        env["HV_PVG_TRACE_FILE"] = docs.appendingPathComponent("trace-on").path
        mergePerfFile(into: &env, docs: docs, allowAll: {
            #if DEBUG
            return true
            #else
            return d.bool(forKey: perfFileKey)
            #endif
        }())
        for (k, v) in env.sorted(by: { $0.key < $1.key }) {
            setenv(k, v, 1)
            HengeLog.log("tuning", "\(k)=\(v)")
        }
    }

    private static func mergePerfFile(into env: inout [String: String], docs: URL, allowAll: Bool) {
        guard allowAll else { return }
        let url = docs.appendingPathComponent("henge-env.txt")
        guard let text = try? String(contentsOf: url, encoding: .utf8) else { return }
        for raw in text.split(whereSeparator: \.isNewline) {
            let line = raw.split(separator: "#", maxSplits: 1, omittingEmptySubsequences: false).first.map(String.init)?
                .trimmingCharacters(in: .whitespaces) ?? ""
            guard let eq = line.firstIndex(of: "="), eq != line.startIndex else { continue }
            let key = String(line[..<eq]).trimmingCharacters(in: .whitespaces)
            #if !DEBUG
            if !perfFileAllowlist.contains(key) { continue }
            #endif
            let value = String(line[line.index(after: eq)...])
                .trimmingCharacters(in: .whitespaces).replacingOccurrences(of: "{Documents}", with: docs.path)
            env[key] = value
        }
    }
}
import SwiftUI
import UIKit

/// The Desk: a quiet page, cards on it with a hairline edge, and one blue for what you press.
/// A Mac's screen is the only colourful thing here. Dark, or light (Settings › Appearance);
/// a running Mac's session is always dark.
enum Desk {
    static let page = tone(light: (242, 243, 247), dark: (11, 12, 16))
    static let card = tone(light: (255, 255, 255), dark: (22, 24, 31))
    static let raised = tone(light: (228, 230, 236), dark: (35, 38, 47))
    static let text = tone(light: (17, 19, 24), dark: (242, 243, 247))
    static let dim = tone(light: (92, 97, 112), dark: (144, 149, 164))
    static let faint = tone(light: (138, 143, 157), dark: (106, 111, 126))
    static let accent = Color(red: 46 / 255, green: 107 / 255, blue: 1)
    /// Blue for tints and text: lighter on the dark page, deeper on the light one.
    static let accentLight = tone(light: (31, 91, 235), dark: (91, 141, 255))
    static let good = tone(light: (20, 145, 90), dark: (57, 217, 138))
    static let warn = tone(light: (184, 119, 0), dark: (255, 188, 46))
    static let bad = tone(light: (210, 56, 43), dark: (255, 122, 112))
    static let hairline = Color(UIColor { $0.userInterfaceStyle == .dark ? UIColor(white: 1, alpha: 0.1) : UIColor(white: 0, alpha: 0.1) })

    private static func tone(light: (Int, Int, Int), dark: (Int, Int, Int)) -> Color {
        func ui(_ c: (Int, Int, Int)) -> UIColor {
            UIColor(red: CGFloat(c.0) / 255, green: CGFloat(c.1) / 255, blue: CGFloat(c.2) / 255, alpha: 1)
        }
        let l = ui(light), d = ui(dark)
        return Color(UIColor { $0.userInterfaceStyle == .dark ? d : l })
    }
}

/// Settings › Appearance.
enum DeskAppearance: String, CaseIterable, Identifiable {
    case system, light, dark
    static let key = "appearance"
    var id: String { rawValue }
    var title: String {
        switch self {
        case .system: return "System"
        case .light: return "Light"
        case .dark: return "Dark"
        }
    }
    var style: UIUserInterfaceStyle {
        switch self {
        case .system: return .unspecified
        case .light: return .light
        case .dark: return .dark
        }
    }
}

/// Sets its own window's style directly, so System follows iOS's setting as it changes and a
/// running Mac's session (in the same window) can stay dark over a light page.
struct WindowStyle: UIViewRepresentable {
    let style: UIUserInterfaceStyle

    final class Probe: UIView {
        var style = UIUserInterfaceStyle.unspecified { didSet { apply() } }
        override func didMoveToWindow() { super.didMoveToWindow(); apply() }
        private func apply() {
            if let window, window.overrideUserInterfaceStyle != style { window.overrideUserInterfaceStyle = style }
        }
    }

    func makeUIView(context: Context) -> Probe {
        let probe = Probe()
        probe.isUserInteractionEnabled = false
        probe.style = style
        return probe
    }

    func updateUIView(_ probe: Probe, context: Context) { probe.style = style }
}

extension View {
    /// Liquid Glass where iOS has it, for controls floating over a Mac's screen or ambient canvas.
    @ViewBuilder func deskGlass<S: Shape>(in shape: S) -> some View {
        deskGlass(in: shape, interactive: false, tint: nil)
    }

    /// Liquid Glass with optional interactivity and tint on iOS 26+, frosted material + hairline fallback on iOS 17-25.
    @ViewBuilder func deskGlass<S: Shape>(in shape: S, interactive: Bool, tint: Color? = nil) -> some View {
        #if compiler(>=6.2)
        if #available(iOS 26.0, *) {
            if let tint {
                glassEffect(interactive ? .regular.tint(tint).interactive() : .regular.tint(tint), in: shape)
            } else {
                glassEffect(interactive ? .regular.interactive() : .regular, in: shape)
            }
        } else {
            deskGlassFallback(in: shape, tint: tint)
        }
        #else
        deskGlassFallback(in: shape, tint: tint)
        #endif
    }

    @ViewBuilder private func deskGlassFallback<S: Shape>(in shape: S, tint: Color?) -> some View {
        if let tint {
            background(.ultraThinMaterial, in: shape)
                .background(tint.opacity(0.18), in: shape)
                .overlay(shape.stroke(Desk.hairline, lineWidth: 0.75))
        } else {
            background(.ultraThinMaterial, in: shape)
                .overlay(shape.stroke(Desk.hairline, lineWidth: 0.75))
        }
    }

    /// Keeps a page's content a readable width on a big screen.
    func deskColumn() -> some View {
        frame(maxWidth: 680).frame(maxWidth: .infinity)
    }

    /// Adaptive tab bar / sidebar on iPadOS 18+ (renders floating Liquid Glass bar on iPadOS 26), classic tabs on iOS 17.
    @ViewBuilder func deskAdaptiveTabs() -> some View {
        if #available(iOS 18.0, *), Device.isPad {
            tabViewStyle(.sidebarAdaptable)
        } else {
            self
        }
    }

    /// A card on the page, with a subtle macOS-style hairline bezel and depth.
    func deskCard(radius: CGFloat = 22) -> some View {
        background(Desk.card.opacity(0.92), in: RoundedRectangle(cornerRadius: radius, style: .continuous))
            .overlay(RoundedRectangle(cornerRadius: radius, style: .continuous).stroke(Desk.hairline, lineWidth: 0.75))
            .shadow(color: Color.black.opacity(0.06), radius: 14, y: 6)
    }
}

/// Groups neighboring Liquid Glass controls on iOS 26+ so they morph smoothly; passthrough on iOS 17-25.
struct DeskGlassContainer<Content: View>: View {
    var spacing: CGFloat = 12
    @ViewBuilder let content: () -> Content

    var body: some View {
        #if compiler(>=6.2)
        if #available(iOS 26.0, *) {
            GlassEffectContainer(spacing: spacing) {
                content()
            }
        } else {
            content()
        }
        #else
        content()
        #endif
    }
}

/// Secondary translucent glass button style (native Liquid Glass on iOS 26+, ultraThinMaterial capsule fallback on iOS 17-25).
struct DeskGlassButtonStyle: ButtonStyle {
    var foreground: Color = Desk.text

    func makeBody(configuration: Configuration) -> some View {
        configuration.label
            .font(.system(size: 15, weight: .semibold))
            .foregroundStyle(foreground)
            .padding(.horizontal, 18)
            .padding(.vertical, 12)
            .deskGlass(in: Capsule(), interactive: true, tint: nil)
            .opacity(configuration.isPressed ? 0.85 : 1)
            .scaleEffect(configuration.isPressed ? 0.98 : 1)
            .animation(.easeOut(duration: 0.12), value: configuration.isPressed)
    }
}

/// Primary prominent tinted glass button style (native tinted Liquid Glass on iOS 26+, accent capsule fallback on iOS 17-25).
struct DeskProminentGlassButtonStyle: ButtonStyle {
    var enabled = true

    func makeBody(configuration: Configuration) -> some View {
        let base = configuration.label
            .font(.system(size: 17, weight: .bold))
            .foregroundStyle(enabled ? Color.white : Desk.dim)
            .frame(maxWidth: .infinity)
            .frame(height: 54)
        return Group {
            #if compiler(>=6.2)
            if #available(iOS 26.0, *) {
                base.glassEffect(enabled ? .regular.tint(Desk.accent).interactive() : .regular, in: Capsule())
            } else {
                base.background(enabled ? Desk.accent : Desk.raised, in: Capsule())
            }
            #else
            base.background(enabled ? Desk.accent : Desk.raised, in: Capsule())
            #endif
        }
        .opacity(configuration.isPressed ? 0.88 : 1)
        .scaleEffect(configuration.isPressed ? 0.985 : 1)
        .animation(.easeOut(duration: 0.12), value: configuration.isPressed)
    }
}

/// Subtle ambient macOS/iPadOS studio backdrop so Liquid Glass refracts gentle depth in both light and dark modes.
struct DeskCanvasBackground: View {
    @Environment(\.colorScheme) private var scheme

    var body: some View {
        ZStack {
            Desk.page
            RadialGradient(
                colors: scheme == .dark
                    ? [Desk.accent.opacity(0.18), Color.clear]
                    : [Desk.accent.opacity(0.11), Color.clear],
                center: .topLeading,
                startRadius: 40,
                endRadius: 560
            )
            RadialGradient(
                colors: scheme == .dark
                    ? [Color.indigo.opacity(0.14), Color.clear]
                    : [Color.cyan.opacity(0.08), Color.clear],
                center: .bottomTrailing,
                startRadius: 60,
                endRadius: 520
            )
        }
        .ignoresSafeArea()
    }
}

/// Subtle macOS-inspired window titlebar strip with muted traffic-light indicators, title, and optional trailing badge.
struct MacWindowChromeHeader<Trailing: View>: View {
    let title: String
    @ViewBuilder var trailing: () -> Trailing

    init(_ title: String, @ViewBuilder trailing: @escaping () -> Trailing) {
        self.title = title
        self.trailing = trailing
    }

    var body: some View {
        HStack(spacing: 8) {
            HStack(spacing: 6) {
                Circle().fill(Color(red: 1.0, green: 0.37, blue: 0.34).opacity(0.85)).frame(width: 10, height: 10)
                Circle().fill(Color(red: 1.0, green: 0.74, blue: 0.18).opacity(0.85)).frame(width: 10, height: 10)
                Circle().fill(Color(red: 0.15, green: 0.79, blue: 0.25).opacity(0.85)).frame(width: 10, height: 10)
            }
            .accessibilityHidden(true)
            Text(title)
                .font(.system(size: 13, weight: .semibold))
                .foregroundStyle(Desk.dim)
                .lineLimit(1)
            Spacer(minLength: 4)
            trailing()
        }
        .padding(.horizontal, 12)
        .padding(.vertical, 8)
    }
}

extension MacWindowChromeHeader where Trailing == EmptyView {
    init(_ title: String) {
        self.title = title
        self.trailing = { EmptyView() }
    }
}

/// macOS System Settings-style rounded SF Symbol icon badge for Settings section headers.
struct SettingsIconBadge: View {
    let title: String
    let symbol: String
    let color: Color

    var body: some View {
        HStack(spacing: 8) {
            Image(systemName: symbol)
                .font(.system(size: 11, weight: .semibold))
                .foregroundStyle(.white)
                .frame(width: 22, height: 22)
                .background(color, in: RoundedRectangle(cornerRadius: 6, style: .continuous))
            Text(title)
        }
    }
}

/// The one action a screen is for.
struct DeskButtonStyle: ButtonStyle {
    var enabled = true
    func makeBody(configuration: Configuration) -> some View {
        configuration.label
            .font(.system(size: 19, weight: .bold))
            .foregroundStyle(enabled ? Color.white : Desk.dim)
            .frame(maxWidth: .infinity)
            .frame(height: 58)
            .background(enabled ? Desk.accent : Desk.raised, in: Capsule())
            .opacity(configuration.isPressed ? 0.85 : 1)
            .scaleEffect(configuration.isPressed ? 0.985 : 1)
            .animation(.easeOut(duration: 0.12), value: configuration.isPressed)
    }
}

/// Labelled the way the page's other headings are.
struct DeskHeading: View {
    let title: String
    init(_ title: String) { self.title = title }
    var body: some View {
        Text(title)
            .font(.system(size: 14, weight: .semibold))
            .foregroundStyle(Desk.dim)
            .padding(.horizontal, 18)
            .padding(.top, 18)
            .padding(.bottom, 8)
            .frame(maxWidth: .infinity, alignment: .leading)
    }
}

/// A row of a card.
struct DeskBar: View {
    let fraction: Double
    var height: CGFloat = 8
    var body: some View {
        GeometryReader { geo in
            ZStack(alignment: .leading) {
                Capsule().fill(Desk.raised)
                Capsule().fill(Desk.accent).frame(width: max(height, geo.size.width * min(max(fraction, 0), 1)))
            }
        }
        .frame(height: height)
    }
}

/// The picture of a Mac as it was last seen, kept beside its disk.
enum MacPreview {
    static func file(for mac: VirtualMac) -> URL { mac.directory.appendingPathComponent("preview.jpg") }

    static func capture(width: Int, height: Int) -> CGImage? {
        var pixels = [UInt8](repeating: 0, count: width * height * 4)
        guard henge_vm_snapshot(&pixels, Int32(width), Int32(height)) == 0 else { return nil }
        guard let provider = CGDataProvider(data: Data(pixels) as CFData) else { return nil }
        let info = CGBitmapInfo(rawValue: CGImageAlphaInfo.noneSkipFirst.rawValue | CGBitmapInfo.byteOrder32Little.rawValue)
        return CGImage(width: width, height: height, bitsPerComponent: 8, bitsPerPixel: 32, bytesPerRow: width * 4,
                       space: CGColorSpaceCreateDeviceRGB(), bitmapInfo: info, provider: provider, decode: nil,
                       shouldInterpolate: true, intent: .defaultIntent)
    }

    /// Off the main thread.
    static func save(for mac: VirtualMac) {
        let url = file(for: mac), height = Int(640 / mac.aspect)
        Task.detached(priority: .utility) { write(to: url, height: height) }
    }

    /// Before the machine stops, while there is still a screen to read.
    static func saveNow(for mac: VirtualMac) { write(to: file(for: mac), height: Int(640 / mac.aspect)) }

    private static func write(to url: URL, height: Int) {
        guard let image = capture(width: 640, height: height), let data = UIImage(cgImage: image).jpegData(compressionQuality: 0.8) else { return }
        try? data.write(to: url, options: .atomic)
    }
}

enum ByteText {
    static func string(_ bytes: Int64) -> String {
        let formatter = ByteCountFormatter()
        formatter.countStyle = .file
        formatter.allowedUnits = [.useGB, .useMB]
        formatter.includesUnit = true
        return formatter.string(fromByteCount: bytes)
    }

    static func string(_ bytes: UInt64) -> String {
        string(Int64(clamping: bytes))
    }
}

/// The names the JIT setup screens (from Husk) use, in Henge's colours.
enum Theme {
    static let accent = Desk.accent
    static let accentSoft = Desk.accent.opacity(0.18)
    static let backdrop = Desk.page
    static let text = Desk.text
    static let textDim = Desk.dim
}

extension View {
    /// high: a card raised above the others (a result, an outcome).
    func hengeCard(high: Bool = false) -> some View {
        background(high ? Desk.raised : Desk.card, in: RoundedRectangle(cornerRadius: 22, style: .continuous))
            .overlay(RoundedRectangle(cornerRadius: 22, style: .continuous).stroke(Desk.hairline, lineWidth: 1))
    }
}

/// The one action a screen is for (the JIT setup screens use it).
struct PrimaryButtonStyle: ButtonStyle {
    var enabled = true

    func makeBody(configuration: Configuration) -> some View {
        configuration.label
            .font(.system(size: 16, weight: .semibold))
            .foregroundStyle(enabled ? Color.white : Desk.dim)
            .frame(maxWidth: .infinity)
            .padding(.vertical, 15)
            .background(enabled ? Desk.accent : Desk.raised, in: RoundedRectangle(cornerRadius: 15, style: .continuous))
            .opacity(configuration.isPressed ? 0.85 : 1)
            .scaleEffect(configuration.isPressed ? 0.985 : 1)
            .animation(.easeOut(duration: 0.12), value: configuration.isPressed)
    }
}

/// A card that is also a button: it moves a little under the finger.
struct CardButtonStyle: ButtonStyle {
    func makeBody(configuration: Configuration) -> some View {
        configuration.label
            .scaleEffect(configuration.isPressed ? 0.96 : 1)
            .opacity(configuration.isPressed ? 0.9 : 1)
            .animation(.easeOut(duration: 0.14), value: configuration.isPressed)
    }
}

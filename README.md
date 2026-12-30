<p align="center">
  <img src="docs/mados-icon.png" width="96" height="96" alt="MadOS app icon">
</p>

<h1 align="center">MadOS</h1>

<p align="center"><strong>A second desktop on your iPad</strong> — and iPhone.<br>Run macOS on your device without a Mac or jailbreak.</p>

<p align="center">
  <a href="docs/mados-hero.png"><img src="docs/mados-hero.png" width="720" alt="MadOS concept illustration — not a device screenshot"></a>
</p>
<p align="center"><sub>Concept art (not a screenshot).</sub></p>

<p align="center">
  <a href="#install-on-ipad">Install</a>
  ·
  <a href="#features">Features</a>
  ·
  <a href="docs/architecture.md">How it works</a>
  ·
  <a href="#security--privacy">Security</a>
  ·
  <a href="#building">Building</a>
</p>

<p align="center">
  <a href="https://github.com/ndolinschi/MadOS/actions/workflows/build-henge.yml"><img src="https://img.shields.io/github/actions/workflow/status/ndolinschi/MadOS/build-henge.yml?branch=main&style=flat-square&label=Build%20IPA&labelColor=111111&color=2E6BFF" alt="Build MadOS IPA workflow"></a>
  <a href="LICENSE"><img src="https://img.shields.io/github/license/ndolinschi/MadOS?style=flat-square&color=2E6BFF&labelColor=111111" alt="GPL-2.0-or-later"></a>
  <a href="https://github.com/ndolinschi/MadOS"><img src="https://img.shields.io/badge/platform-iPadOS%2017%2B%20·%20iOS%2017%2B-2E6BFF?style=flat-square&labelColor=111111" alt="iPadOS / iOS 17+"></a>
</p>

**MadOS** is a security-focused fork of **[Henge](https://github.com/Leviidev/Henge)** ([Leviidev](https://github.com/Leviidev)) — an emulator that installs and runs macOS on iPhone and iPad using its own arm64 JIT and Metal graphics. MadOS keeps upstream’s engine and iOS app (`com.henge.app`); this repository is **ndolinschi/MadOS**, not Leviidev/Henge.

> **Testing status:** Much of upstream development has been exercised on recent iPhones. **iPad support is newer and has not been widely tested on real iPad hardware yet** (including this fork’s primary device target, iPad Air M4). Treat performance and edge cases as evolving.

Download Apple’s macOS restore image inside the app, install a virtual Mac on-device, and use it with touch, keyboard, mouse, and optional external display — no Mac required.

## Features

| | |
| --- | --- |
| **Own emulator** | No hypervisor on iOS — guest arm64 runs through MadOS’s JIT with its own MMU and devices (not QEMU or Virtualization.framework). |
| **On-device install** | Downloads Apple’s restore image and restores it like a Mac. Nothing is decrypted or patched by the app. |
| **Metal graphics** | The guest draws through a virtual GPU; commands are replayed with Metal (`pvg_lite` / PVG). |
| **Touch as trackpad** | The screen acts as a Magic Trackpad 2: two-finger scroll, macOS gestures, volume buttons as click / right-click / drag; modifier keys above the software keyboard. |
| **Keyboard & mouse** | Magic Keyboard, Bluetooth keyboard, and mouse on iPad drive the Mac’s USB HID devices. |
| **External display** | USB-C display or dock during a Mac session: monitor shows the Mac; the iPad/iPhone keeps trackpad and keyboard. *Experimental on iPadOS; the iOS 17–26 path is largely untested on hardware.* |
| **Clipboard & shared folder** | Bidirectional clipboard (via `henge-agent`) and a **Shared** folder in Files, mounted on the guest at `~/Henge`. |
| **iPad multitasking** | Split View, Stage Manager–style floating windows: the Mac can keep running while inactive in a window; compact controls when narrow; pointer steering when not fullscreen. Full-screen sessions still pause on inactive (Instant Resume). |
| **Focus Mode** | Hides system bars, defers edge gestures, maps supported Command shortcuts; Exit Focus control and **Control-Option-Esc**. Ordinary apps cannot fully lock you in — use Guided Access if needed. |
| **Auto keyboard** | With `henge-agent` installed and Accessibility permission, the on-screen keyboard follows editable fields (focus only — never field contents). Respects hardware keyboards and manual open/close. |
| **Liquid Glass UI** | Native glass materials on iOS 26+ with fallbacks on iOS 17–25 (`Theme.swift`). |
| **Guest app windows** | *Experimental:* open individual macOS app windows in separate iPadOS window scenes (`GuestAppWindowView`). |
| **Installer → desktop** | After first install, the app can transition from the installer into the new Mac automatically (`InstallTransitionPolicy`). |
| **Network isolation** | By default the guest cannot reach your LAN, private ranges, or typical VPN DNS space; only internet egress via NAT. Optional toggle: **Let macOS reach your local network and VPN** (off by default). |

<details>
<summary><strong>Known limits</strong> (tap to expand)</summary>

- Signing in to an Apple Account inside the guest usually fails with a verification error (unless you enable **Apple Account compatibility** — high ban risk; keep it off on a daily account).
- Graphics are best tested on Apple apps, Chrome, Firefox, VS Code, and Discord; other apps may render incorrectly.
- Sonoma dynamic wallpapers can stall updates until an app opens; Ventura’s Calendar dock icon may miss the date.
- macOS is busy for a few minutes after login; apps open slowly at first.
- One Mac start per app launch — quit and reopen MadOS to start another or after guest restart/shutdown.
- iPadOS keeps **Command-Tab**, **Command-H**, and **Command-Space** for itself.
- Auto keyboard depends on an updated `henge-agent` with Accessibility; Electron/web focus can be inconsistent.
- Pointer lock needs fullscreen; in Split View, indirect pointer events are steered toward the Mac cursor instead.
- Windowed Instant Resume saves on background only if GPU readback is allowed; otherwise the save is discarded.
- **Translation layer (`tl/`)** — running some Mac binaries inside the app without a guest is experimental; windowed Mac apps there are experimental.
- Emulation is slower than native Apple silicon on a real Mac.

</details>

## Install on iPad

You can install **without a Mac**. Every successful **`main`** build publishes a **[GitHub Release](https://github.com/ndolinschi/MadOS/releases)** (nightly prerelease with `Henge.ipa`, `Henge.tipa`, checksums, and a source tarball). Pushing a **`v*`** tag produces a stable non-prerelease build.

### 1. Get the IPA

**Recommended:** open **[Releases](https://github.com/ndolinschi/MadOS/releases)**, pick the latest nightly or version tag, verify **`SHA256SUMS.txt`**, and download **`Henge.ipa`**.

**Manual / pinned commit:** use **[Actions → Build MadOS IPA](https://github.com/ndolinschi/MadOS/actions/workflows/build-henge.yml)** (Run workflow, optional “Create a GitHub Release”), or download artifacts from a run:

- **`MadOS-ipa-<sha>`** — `Henge.ipa` (internal product name is still Henge).
- **`MadOS-checksums-<sha>`** — `SHA256SUMS.txt`.

> **Trust:** Only install IPAs from commits you have checked. Sideloaded builds with JIT are a full trust decision for your device.

### 2. Sideload the app

| Method | Notes |
| --- | --- |
| **[SideStore](https://sidestore.io/)** | One-time pairing file from any PC, then refresh on Wi‑Fi. Add MadOS source: `https://raw.githubusercontent.com/ndolinschi/MadOS/sidestore-repo/repo.json` (CI updates this branch after each release so updates appear in the app while `main` stays protected). |
| **[AltStore](https://altstore.io/)** | Same source URL as SideStore, or install the IPA directly. |
| **TrollStore** | On supported firmware, build **`MadOS-tipa-<sha>`** from the same workflow (`Henge.tipa`). |

### 3. Requirements

| Requirement | Detail |
| --- | --- |
| **OS / chip** | iPadOS or iOS **17+** on **A14, M1**, or newer. |
| **JIT** | Required for the installer and guest. **iOS 26+:** built-in **StikJIT** helper in the app, or **StikDebug**. Older: StikDebug, jailbreak, or TrollStore variants (see in-app JIT setup). |
| **Storage** | ~**43 GB** free for **macOS Sequoia** (~17 GB download, deletable after install, plus ~26 GB for the guest disk). |
| **Memory** | Guest RAM **4, 6, or 8 GB**. Sign with the **increased memory limit** entitlement if your certificate includes it. |
| **Developer Mode** | Enable on the device for sideloading and JIT. |

### 4. Install macOS

1. Enable JIT using the in-app guide (**StikJIT** on iOS 26+ is recommended on iPad).
2. Open the **Install** tab.
3. Choose **macOS Sequoia 15.6.1** (recommended), keep the app open and the device plugged in until finished.
4. Other releases (Tahoe, Sonoma, Ventura, etc.) may be offered; newer or older versions can be slower or less tested.

### 5. Shared folder & clipboard (once per Mac)

On the Mac guest, open **Terminal**. In MadOS, open session **Details** → **Type the Set Up Command**, paste on the Mac, press **Return**, and allow `henge-agent` and local network access when prompted. The Mac keyboard layout should be **U.S.**

`~/Henge` on the guest matches **Files → Henge → Shared**. Use the paste control in MadOS to send the device clipboard into the guest.

## Security & privacy

MadOS is a **high-privilege sideloaded emulator** (JIT, debugger attach, large memory). That is required for the product, not a hidden backdoor.

**Isolated by default**

- Guest **egress filtering** blocks private LAN, link-local, multicast, and common VPN DNS ranges unless you enable **Let macOS reach your local network and VPN** in Settings (`HV_NET_LAN` off by default).
- The guest shares a **NAT** internet path through libslirp; it does not receive arbitrary LAN traffic by default.
- **Apple boot ROM** is not shipped in the IPA; it is fetched on-device from Apple with integrity checks.
- **Pairing material** for on-device JIT may live in app storage — treat SideStore/AltStore pairing files and RPPairing data as secrets.

**Recommendations**

- Do **not** sign into your primary Apple Account in the guest; keep **Apple Account compatibility** off unless you accept ban risk.
- Keep **LAN/VPN access** disabled unless you need guest access to local services.
- Enable **clipboard** and **shared folder** only when you need them; both bridge data between iPad and guest.
- Install **only trusted** restore images (from Apple via the in-app installer) and **only trusted** imported disks or DMGs.
- Verify **SHA-256** of CI IPAs before install; do not use **Leviidev/Henge** `repo.json` or release IPAs when you intend to run this fork.

**Remaining limitations**

- Guest `curl | sh` setup for `henge-agent` runs on the Mac with user confirmation — understand what you execute.
- IPSW integrity relies on HTTPS and size checks, not an embedded Apple hash in the app.
- Preliminary notes: [`dev-harness/docs/SECURITY-NOTES.md`](dev-harness/docs/SECURITY-NOTES.md).

## Screenshots

Real **iPad Air** screenshots from hardware are not in this repository yet — they will be added here after on-device capture.

<details>
<summary>Development previews (Mac-hosted UI snapshots, not iPad photos)</summary>

These images show the app’s own SwiftUI screens with sample data, rendered on a Mac for layout review — **not** photos of macOS running on a physical iPad.

<table>
  <tr>
    <td align="center" colspan="3"><img src="Screenshots/ipad.jpg" alt="App layout preview at iPad size"><br><sub>Layout preview (iPad size)</sub></td>
  </tr>
  <tr>
    <td align="center" width="33%"><img src="Screenshots/macs.png" alt="Mac library screen"><br><sub>Macs</sub></td>
    <td align="center" width="33%"><img src="Screenshots/trackpad.png" alt="Trackpad session controls"><br><sub>Session</sub></td>
    <td align="center" width="33%"><img src="Screenshots/install.png" alt="Install macOS screen"><br><sub>Install</sub></td>
  </tr>
</table>

</details>

## How it works

See **[docs/architecture.md](docs/architecture.md)** — arm64 JIT, devices, on-device restore, Metal PVG replay, sharing bridge, and networking.

## Building

**On GitHub (no local Mac):** run **[Build MadOS IPA](https://github.com/ndolinschi/MadOS/actions/workflows/build-henge.yml)** on `ndolinschi/MadOS`. Needs Xcode **27+** and **xcodegen** on the runner; fetches/builds Husk dependencies per the workflow.

**On your own Mac** (optional):

```bash
ios/scripts/fetch_deps.sh
tools/build_ios_restore.sh   # optional: export helper
make ios-lib
ios/scripts/package_ipa.sh     # → ~/Desktop/Henge.ipa
```

`package_ipa.sh --trollstore` writes `Henge.tipa`. Engine tests: `ulimit -s 65520 && make test` (macOS).

Every change lands on `main` between IPAs; prefer a known workflow commit and checksum when sideloading.

## Contributing

Contributions go to **[ndolinschi/MadOS](https://github.com/ndolinschi/MadOS)** only — **not** upstream Leviidev/Henge. Read [`AGENTS.md`](AGENTS.md) for scope, licensing, and harness rules. Open a PR with a focused change; CI runs Linux engine tests and policy checks.

## Upstream credit

**MadOS** is based on **[Henge](https://github.com/Leviidev/Henge)** by the Henge authors, licensed under **GPL-2.0-or-later**. We thank upstream for the emulator, iOS app, and documentation foundation. This fork focuses on iPad usability, security defaults, and independent CI builds.

## License

GPL-2.0-or-later. The shipped binary combines GPL and LGPL components (usbmuxd, Husk, libslirp, etc.) and cannot go on the App Store. See **[docs/licensing.md](docs/licensing.md)**.

macOS and the Mac boot ROM are **Apple’s**; MadOS downloads them from Apple when you install. They are not part of this repository.
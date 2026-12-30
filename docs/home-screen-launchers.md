<!-- SPDX-License-Identifier: GPL-2.0-or-later -->
# iPadOS Home Screen Launchers for Mac Apps

iPadOS does not allow a sideloaded app to add native Home Screen icons programmatically. This document compares the seven practical options evaluated for launching Mac apps installed in MadOS Apps Mode, documents what was prototyped in this repository, and explains the recommendation.

## Comparison

| Option | UX / Icon Fidelity | Extra App IDs | 7-Day Free Limit | Background Behavior | License Fit vs GPL-2.0-or-later | Security Model | Status |
| --- | --- | --- | --- | --- | --- | --- | --- |
| 1. App Intents + Shortcuts ("Add to Home Screen") | Real `.icns` PNG icon, no Safari flash, Spotlight & Siri support | 0 | No extra slots | Launches MadOS directly | Native Apple API | Routes through `AppLaunchRouter` consent gates | **Recommended primary** (prototyped) |
| 2. WebClip `.mobileconfig` profile | Real embedded 180x180 PNG icon, familiar profile flow | 0 | No extra slots | Safari bounce via `henge://`; profile lingers in Settings after deleting icon | Pure XML plist generated in-repo | Served over ephemeral `127.0.0.1` one-time token path (120s timeout); no silent install | Prototyped secondary |
| 3. Local Web Page / PWA ("Add to Home Screen") | Custom `apple-touch-icon`, no Settings profile | 0 | No extra slots | Safari tab / standalone shell launches `henge://` link | Pure HTML generated in-repo | Served over ephemeral `127.0.0.1` one-time token path; user-initiated link only | Prototyped secondary |
| 4. Authenticated Localhost Web UI Server (`127.0.0.1`) | App UI streamed in Safari or standalone Home Screen PWA | 0 | No extra slots | **Suspended when MadOS leaves foreground** unless kept active in Split View / Stage Manager | Pure C/Swift in-repo (`host/web_ui_auth.c`, `LocalWebUIServer.swift`) | Opt-in OFF by default; loopback-only; 256-bit random token, constant-time compare, `HttpOnly; SameSite=Strict` cookie, strict `Host`/`Origin` & endpoint allowlist | Prototyped opt-in experiment |
| 5. LiveContainer-style Relaunch Handoff | Queues next app when `tl/` already ran in this launch | 0 | No extra slots (solves multi-app inside 1 slot) | Single `tl/` app per process launch; reopening MadOS auto-opens queued app | Own clean-room helper; **do NOT vendor LiveContainer (AGPL-3.0)** | Still enforces consent, browser trust, and JIT checks on reopen | Prototyped UX helper |
| 6. Home Screen Widgets (WidgetKit) | Live glanceable launcher grid on Home Screen | **+1** (consumes 3rd App ID) | Hits free-account 3-app / 10-App-ID ceiling immediately (MadOS already uses `Henge` + `HengeJITHelper`) | Static snapshots / timeline updates | Native Apple API | Needs App Groups (absent from `Henge.personal.entitlements`) | Evaluated, deferred |
| 7. Per-app SideStore-style Client IPAs | True separate app icon and app switcher entry | **+1 per Mac app** | **Unusable on free Apple IDs**: 3 active apps and 10 App IDs per 7 days (SideStore + MadOS + `HengeJITHelper` already consume slots) | Each client IPA would be suspended in background if talking to a host server | **SideStore is AGPL-3.0**; vendoring/linking pulls AGPL-3.0 obligations onto GPL-2.0-or-later MadOS | Requires signing credentials / pairing plist management | Evaluated, **not recommended** |

## Details & Rationale

### Why Shortcuts + App Intents is Recommended
- Zero extra App IDs or entitlements, works on free personal Apple IDs (`Henge.personal.entitlements`).
- No configuration profile left behind in Settings when a user deletes a Home Screen icon (matching the conclusion reached by LiveContainer, which deprecated `.mobileconfig` WebClips in favor of App Intents + Shortcuts).
- Works across Home Screen, Spotlight, Siri, and Shortcuts automations via `LaunchMacAppIntent`, `MacAppEntity`, and `HengeShortcuts` (`ios/Henge/SwitchToMacIntent.swift`).
- Uses `AppIconExtractor` to export a 180x180 PNG extracted from the app bundle's `.icns` via `tl_icns_find_best_png`.

### Why SideStore-style Per-App IPAs and LiveContainer Code Are Not Used
- **Apple free-account limits**: Apple restricts free developer accounts to 3 active signed apps (including app extensions in practice) and 10 App IDs per 7-day rolling window. MadOS already ships two targets (`Henge` and `HengeJITHelper`). Generating a client IPA per Mac app hits those limits immediately and adds 7-day re-signing overhead for every shortcut.
- **License compatibility**: Both SideStore and LiveContainer are licensed under **AGPL-3.0**. Although MadOS is `GPL-2.0-or-later` (and GPL-3.0 §13 allows combining with AGPL-3.0), vendoring AGPL-3.0 code imposes AGPL-3.0 obligations on the combined work. MadOS implements its own clean-room `GPL-2.0-or-later` relaunch handoff (`AppLaunchRouter`) without vendoring external AGPL-3.0 code.
- **Runtime model difference**: LiveContainer hosts iOS `.ipa` binaries in one container; MadOS Apps Mode loads macOS arm64 binaries through `tl/` in-process (one `tl/` app per MadOS launch, mutually exclusive with booting the macOS VM in the same launch).

### Localhost Web UI Experiment & iPadOS Suspension Limits
`LocalWebUIServer.swift` (gated behind an explicit OFF-by-default toggle in Settings > Mac Apps) experiments with rendering `hk_visible_windows()` JPEG snapshots in Safari or a Home Screen web app over loopback:
- Binds strictly to `127.0.0.1` (`NWEndpoint.Host.ipv4(.loopback)`), ephemeral port.
- Generates a 256-bit random session token via `SecRandomCopyBytes` per start (never logged or written to disk).
- Enforces `hv_webui_host_valid`, `hv_webui_origin_valid`, `hv_webui_endpoint_allowed`, `hv_webui_extract_bearer`, `hv_webui_extract_cookie`, and constant-time `hv_webui_token_equal` (`host/web_ui_auth.{h,c}`, tested under Linux GCC ASan/UBSan).
- Passes the token in the URL `#token=` fragment, immediately clears it with `history.replaceState`, and exchanges it over `POST /api/auth` for an `HttpOnly; SameSite=Strict` cookie.
- Exposes **no** install, arbitrary launch, file-browsing, or consent-bypass endpoints.
- **Honest iPadOS limit**: iPadOS suspends backgrounded apps quickly after leaving foreground. A local HTTP server inside MadOS works reliably side-by-side in **Split View** or **Stage Manager** (keeping MadOS active), not when MadOS is pushed fully into the background. Audio background mode should not be abused solely to keep a local web server alive.

## Shared Storage Paths Between Modes
- Apps Mode stores imported bundles in `Documents/Mac Apps` and isolated per-app homes/preferences in `Documents/App Data/<safe-id>`.
- Desktop Mode's `henge-agent` mounts WebDAV at `~/Henge` inside macOS:
  - `~/Henge/Mac Apps` (read-only mount so the VM cannot modify `tl/` binaries)
  - `~/Henge/App Data` (read-write)
  - `~/Henge/Folders/<alias>` (user-attached iPad Files folders via persistent `.minimalBookmark` access)

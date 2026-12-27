# MadOS agent instructions

**MadOS** ([ndolinschi/MadOS](https://github.com/ndolinschi/MadOS)) is a fork of [Leviidev/Henge](https://github.com/Leviidev/Henge) (GPL-2.0-or-later): a sideloaded iOS app that emulates macOS on iPhone/iPad using JIT, without jailbreak. The primary maintainer device is **iPad Air 11-inch (M4)**. There is **no Mac in the loop** for day-to-day work; IPAs are built on **GitHub Actions** (`xcode-27` runners) or Bitrise, with **Xcode 27+** and **xcodegen**.

This file is loaded by **Cursor**, **Grok Build Cloud Agents**, and **Google Antigravity** (workspace rules). Detailed harness docs live under `dev-harness/`.

## Scope

| In scope | Out of scope |
|----------|----------------|
| Harness, docs, CI, scripts under `dev-harness/`, `.agents/`, `.cursor/` | Changing emulator core unless explicitly requested |
| iOS app wiring, packaging scripts when asked | PRs or releases to Leviidev/Henge |
| Explaining build/test/perf workflows | Shipping Apple boot ROM, IPSW blobs, or decrypted macOS |

The **IPA does not include** agent skills or harness files (`ios/project.yml` only packages `ios/Henge`).

## Agent skills (installed)

Skills are vendored under **`.agents/skills/`** (also visible as **`.cursor/skills`** via symlink). Pins and licenses: `dev-harness/MANIFEST.json`, `dev-harness/SOURCES.md`.

| Collection | Skills | Source commit |
|------------|--------|---------------|
| superpowers | 14 | [obra/superpowers@b36e082](https://github.com/obra/superpowers/commit/b36e0829c6d0140e93cfef2ca599b1b07d4a7797) (MIT) |
| pstack | 60 | [cursor/plugins pstack@bcb1b6a](https://github.com/cursor/plugins/commit/bcb1b6a7e2ff21ce0adcc5810bf5fbfb5879805a) (MIT) |
| ponytail | 6 | [DietrichGebert/ponytail@2ed6c52](https://github.com/DietrichGebert/ponytail/commit/2ed6c52c9d7e5e56942508591085fd45dea277d3) (MIT) |
| mados (project) | 1 | `mados-dev` in-repo |

Refresh skills: `dev-harness/scripts/install-skills.sh`. Verify: `dev-harness/scripts/verify-harness.sh`.

Use **obra/superpowers** for disciplined workflows (TDD, debugging, plans). Use **pstack** (`setup-pstack`, `poteto-mode`) for rigorous multi-step engineering. Use **ponytail** for minimal diffs and over-engineering review. Use **`mados-dev`** for fork-specific build/iPad/CI context.

## Hard stops (security & licensing)

1. **No Apple boot software in git or IPA** — Boot ROM is fetched on device (`ios/Henge/BootROM.swift`); `ios/scripts/package_ipa.sh` rejects bundled `AVPBooter*`. Do not commit IPSW, kernel caches, or `tools/export_ios.sh` output.
2. **No credentials** — pairing plists, Apple IDs, signing keys, or tokens in repo/chat/CI logs.
3. **Account compatibility** stays off unless the user explicitly accepts the ban risk (`ios/Henge/AccountCompatibility.swift`).
4. **Supply chain** — do not add unpinned `curl | sh` skill installers; bump skills only via `MANIFEST.json` + `install-skills.sh`.
5. **Fork only** — open PRs on **ndolinschi/MadOS**, never upstream Henge.

Full audit: `dev-harness/docs/SECURITY-AUDIT.md`.

## Build IPA (no local Mac)

1. GitHub → **Actions** → **Build Henge IPA** → `workflow_dispatch` on the target commit.
2. Requires checkout of [Leviidev/Husk](https://github.com/Leviidev/Husk) on the runner (see workflow). For iPad JIT reliability, compare with Bitrise path (`ci/build-stikjit.sh`, `ci/stikjit-high-address.patch`).
3. Download artifact; record **SHA-256** before sideloading.
4. Install with SideStore/AltStore; enable JIT (StikDebug or built-in StikJIT on iPadOS 26+).

Details: `ios/README.md`, `.github/workflows/build-henge.yml`, `dev-harness/README.md`.

## Test & performance (macOS)

Engine tests need **Apple Silicon macOS** (`mach`, `MAP_JIT`, Metal):

```bash
ulimit -s 65520
make test
make test-display-routing test-jit-advice test-identity
zsh ios/scripts/check_display.sh   # Swift + renderer compile
```

Optional benches: `dev-harness/scripts/run-mac-tests.sh` with `RUN_BENCH=1`.

Performance notes: `dev-harness/docs/PERFORMANCE-AUDIT.md` (graphics replay, JIT/memory, iPad checklist).

## iPad M4 focus

- Chip: A14/M1 or newer (M4 OK). Test landscape fullscreen, Magic Keyboard/trackpad, Performance vs Retina display modes, external USB-C display during session.
- Storage: ~43 GB free for Sequoia install; delete IPSW after install if needed.
- Do not leave Autopilot enabled on a daily device (`Documents/henge-autopilot*.txt`).

## Project layout

```
core/ host/ devices/   # Engine
ios/                   # App + package_ipa.sh
tests/                 # make test, benches
tools/                 # Restore stack, export (Mac-only ROM copy)
dev-harness/           # Audits, scripts, skill sources
.agents/skills/        # Vendored skills (Antigravity + Cursor)
.cursor/rules/         # Cursor rule files (.mdc)
```

## Colour probe (hardware)

When the user reports display colour issues, follow `docs/agents/colorprobe.md` and get consent before binding a LAN HTTP server.
---
name: mados-dev
description: MadOS (Henge fork) development workflow for the iOS macOS emulator — engine (core/host/devices), graphics, JIT, stability, iPad M4, and no-Mac IPA builds. Use when working on performance, Metal replay, tests, CI, or upstream merges. Do not use for unrelated Agent SDK or web app work.
---

# MadOS development harness

MadOS is **ndolinschi/MadOS**, a fork of **Leviidev/Henge** (GPL-2.0-or-later). **Developing the emulator** (performance, graphics, stability, iPad usability) is the main purpose of this repository. This skill adds fork-specific CI and harness context; it does not replace obra/superpowers or cursor/pstack skills.

## Hard stops (security and licensing)

Read `dev-harness/docs/SECURITY-NOTES.md` (preliminary checklist) and obey:

- Never commit, bundle, or redistribute Apple boot ROM (`AVPBooter*`), IPSW contents, decrypted macOS images, or exported Mac folders.
- Never weaken `ios/scripts/package_ipa.sh` boot-ROM checks.
- Do not run `tools/export_ios.sh` unless the user has a Mac and accepts licensing in `docs/licensing.md`.
- Do not paste pairing private keys or Apple IDs into chat or git.
- Agent skills under `.agents/skills/<name>/` are instructions only: never run bundled scripts that fetch Apple IP or exfiltrate secrets.

## Repository map

| Area | Purpose |
|------|---------|
| `core/`, `host/`, `devices/` | **Engine** — CPU/JIT, MMU, GPU replay (primary MadOS work) |
| `ios/` | SwiftUI app, Xcode project (`project.yml`), IPA packaging |
| `tests/` | Engine and display tests (`make test`, benches) |
| `tools/` | Restore stack build, export helpers |
| `.github/workflows/build-henge.yml` | Manual IPA build on `xcode-27` runners |
| `dev-harness/` | Skill pins, preliminary notes, scripts |
| `.agents/skills/<skill-name>/` | Flat vendored skills (Antigravity + Cursor) |

Harness files are **not** part of the iOS app target (`ios/project.yml` only lists `ios/Henge`).

## No Mac workflow (Nikita / iPad Air 11" M4)

1. Enable GitHub Actions on the fork if needed; run **Build Henge IPA** (`workflow_dispatch`) on a pinned commit.
2. Before trusting a fork IPA on iPad, read security notes: pin Husk, apply iPad StikJIT patch (`ci/stikjit-high-address.patch` / `ci/build-stikjit.sh` as in Bitrise).
3. Verify artifact SHA-256 against the workflow commit summary.
4. Sideload with SideStore/AltStore; use built-in StikJIT or StikDebug on iPadOS 26+.

## Build and test

**macOS (Apple Silicon + Xcode 27+)** for engine tests:

```bash
ulimit -s 65520
make test
ios/scripts/check_display.sh
make test-display-routing test-jit-advice test-identity
```

**Linux/CI:** `dev-harness/scripts/verify-harness.sh` only.

## Performance focus

See `dev-harness/docs/PERFORMANCE-NOTES.md`. Prioritize `devices/pvg_lite.c`, `devices/pvg_metal.m`, JIT/memory (`host/jit_region.c`), iPad display modes, and device logs (`HV_STATS`, `henge.log`).

## Skills layout

Skills are **flat**: `.agents/skills/setup-pstack/SKILL.md` (not nested collection folders). pstack package docs: `.agents/skills/_vendor/pstack/docs/`.

## Upstream Henge merges

Keep harness in `dev-harness/`, `.agents/`, `.cursor/`, `AGENTS.md`. Re-run `dev-harness/scripts/install-skills.sh` after bumping `dev-harness/MANIFEST.json`.
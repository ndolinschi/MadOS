---
name: mados-dev
description: MadOS (Henge fork) development workflow on iOS emulator code without a local Mac. Use when building IPAs, running engine tests, merging upstream Henge, iPad M4 validation, graphics/JIT performance, or CI. Do not use for unrelated Agent SDK or web app work.
---

# MadOS development harness

MadOS is **ndolinschi/MadOS**, a fork of **Leviidev/Henge** (GPL-2.0-or-later): macOS on iPhone/iPad via sideloaded IPA and JIT. This skill is project-specific; it does not replace obra/superpowers or cursor/pstack skills.

## Hard stops (security and licensing)

Read `dev-harness/docs/SECURITY-AUDIT.md` and obey:

- Never commit, bundle, or redistribute Apple boot ROM (`AVPBooter*`), IPSW contents, decrypted macOS images, or exported Mac folders.
- Never weaken `ios/scripts/package_ipa.sh` boot-ROM checks.
- Do not run `tools/export_ios.sh` unless the user has a Mac and accepts licensing in `docs/licensing.md`.
- Do not enable Apple Account compatibility by default; do not paste Apple IDs or pairing private keys into chat or git.
- Do not open PRs to Leviidev/Henge; work only on **ndolinschi/MadOS**.
- Agent skills in `.agents/skills/` are instructions only: never run bundled scripts that fetch Apple IP or exfiltrate secrets.

## Repository map

| Area | Purpose |
|------|---------|
| `core/`, `host/`, `devices/` | Engine (do not change unless the task explicitly asks) |
| `ios/` | SwiftUI app, Xcode project (`project.yml`), IPA packaging |
| `tests/` | Engine and display tests (`make test`, benches) |
| `tools/` | Restore stack build, export helpers |
| `.github/workflows/build-henge.yml` | Manual IPA build on `xcode-27` runners |
| `dev-harness/` | Skills install pins, audits, scripts |
| `.agents/skills/` | Vendored agent skills (not in IPA) |

Harness files are **not** part of the iOS app target (`ios/project.yml` only lists `ios/Henge`).

## No Mac workflow (Nikita / iPad Air 11" M4)

1. Enable GitHub Actions on the fork if needed; run **Build Henge IPA** (`workflow_dispatch`) on a pinned commit.
2. Before trusting a fork IPA on iPad, read security notes: pin Husk, apply iPad StikJIT patch (`ci/stikjit-high-address.patch` / `ci/build-stikjit.sh` as in Bitrise).
3. Verify artifact SHA-256 against the workflow commit summary.
4. Sideload with SideStore/AltStore; use built-in StikJIT or StikDebug on iPadOS 26+.
5. Prefer documented macOS versions (Sequoia 15.6.1) for stability; keep ~43 GB free for install.

## Build and test (macOS required for engine)

From repo root on Apple Silicon with Xcode 27+:

```bash
# Engine unit tests (raise stack limit first)
ulimit -s 65520
make test

# Display routing (Swift + Metal compile checks)
ios/scripts/check_display.sh

# Extended targets (not in default `make test`)
make test-display-routing test-jit-advice test-identity

# Benchmarks (manual today; see dev-harness/scripts/run-mac-tests.sh)
make build/test_bench
./build/test_bench
```

Linux/CI can only run harness verification: `dev-harness/scripts/verify-harness.sh`.

## Performance focus

When investigating slowness or iPad UX, read `dev-harness/docs/PERFORMANCE-AUDIT.md`. Prioritize:

- Graphics replay (`devices/pvg_lite.c`, `devices/pvg_metal.m`) and display modes (Fit / Performance / Retina).
- JIT region size and guest RAM footprint after debugger attach.
- `HV_STATS`, `henge.log` / `perf` lines on device.

Do not enable `Documents/henge-autopilot*.txt` on a daily-use iPad without explicit user consent.

## Upstream Henge merges

- Keep harness under `dev-harness/`, `.agents/`, `.cursor/`, and `AGENTS.md` in a thin layer.
- Re-run `dev-harness/scripts/install-skills.sh` after bumping pins in `dev-harness/MANIFEST.json`.
- Run `verify-harness.sh` before pushing harness changes.
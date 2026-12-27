# MadOS agent instructions

**MadOS** ([ndolinschi/MadOS](https://github.com/ndolinschi/MadOS)) is a fork of [Leviidev/Henge](https://github.com/Leviidev/Henge) (GPL-2.0-or-later): a sideloaded iOS app that emulates macOS on iPhone/iPad using JIT, without jailbreak. **The project goal is developing that emulator** — performance, graphics (Metal PVG replay), stability, and iPad usability — plus the iOS app shell. The primary maintainer device is **iPad Air 11-inch (M4)**. There is **no Mac in the loop** for day-to-day work; IPAs are built on **GitHub Actions** (`xcode-27` runners) or Bitrise, with **Xcode 27+** and **xcodegen**.

This file is loaded by **Cursor**, **Grok Build Cloud Agents**, and **Google Antigravity** (workspace rules). Harness docs: `dev-harness/`.

## Scope

| In scope | Out of scope |
|----------|----------------|
| `core/`, `host/`, `devices/`, `ios/`, `tests/` — emulator and app | PRs or releases to **Leviidev/Henge** (upstream) |
| Harness: `dev-harness/`, `.agents/`, `.cursor/`, CI scripts | Shipping Apple boot ROM, IPSW blobs, or decrypted macOS in git/IPA |
| Agent skills and preliminary security/perf checklists | Unpinned skill packs from the network |

The **IPA does not include** agent skills or harness files (`ios/project.yml` only packages `ios/Henge`).

## Agent skills (installed, flat layout)

Each skill is **`.agents/skills/<skill-name>/SKILL.md`** (one directory level) so **Antigravity** and **Cursor** both discover it. Symlink: **`.cursor/skills`** → `.agents/skills`. Pins: `dev-harness/MANIFEST.json`, `dev-harness/SOURCES.md`.

| Collection | Skills | Source |
|------------|-------:|--------|
| obra/superpowers | 14 | [b36e082](https://github.com/obra/superpowers/commit/b36e0829c6d0140e93cfef2ca599b1b07d4a7797) MIT |
| cursor/**pstack** | 60 | [plugins@bcb1b6a](https://github.com/cursor/plugins/commit/bcb1b6a7e2ff21ce0adcc5810bf5fbfb5879805a) MIT |
| **cursor-team-kit** (subset) | 10 | same commit MIT |
| **orchestrate** | 1 | same commit MIT |
| **continual-learning** | 1 | same commit MIT |
| **thermos** | 3 | same commit MIT |
| **pr-review-canvas** | 1 | same commit MIT |
| DietrichGebert/**ponytail** | 6 | [2ed6c52](https://github.com/DietrichGebert/ponytail/commit/2ed6c52c9d7e5e56942508591085fd45dea277d3) MIT |
| **mados-dev** (project) | 1 | in-repo |

**97 skills total.** Refresh: `dev-harness/scripts/install-skills.sh`. Verify: `dev-harness/scripts/verify-harness.sh`.

Workflow hints: **superpowers** (TDD, debugging), **pstack** (`setup-pstack`, `poteto-mode`), **ponytail** (minimal diffs), **cursor-team-kit** (`fix-ci`, `verify-this`, `review-and-ship`), **mados-dev** (fork/iPad/CI).

Antigravity loads user skill **descriptions** into a shared ~20k-token budget — invoke skills on demand rather than enabling unrelated plugins.

## Hard stops (security & licensing)

1. **No Apple boot software in git or IPA** — `ios/Henge/BootROM.swift` + `ios/scripts/package_ipa.sh` guards.
2. **No credentials** in repo, chat, or CI logs (pairing plists, signing keys).
3. **Account compatibility** off unless the user accepts ban risk.
4. **Pinned harness deps** — skills and CI pins via `MANIFEST.json` + `install-skills.sh`.
5. **Fork only** — PRs to **ndolinschi/MadOS**, not upstream Henge.

Preliminary checklist: `dev-harness/docs/SECURITY-NOTES.md`. Antigravity rule: `.agents/rules/mados-safety.md` (`trigger: always_on`).

## Build IPA (no local Mac)

GitHub → **Build Henge IPA** → `workflow_dispatch`. See `ios/README.md`, `.github/workflows/build-henge.yml`, Bitrise iPad StikJIT patch (`ci/build-stikjit.sh`). Record artifact **SHA-256** before sideload.

## Test & performance (macOS)

```bash
ulimit -s 65520
make test
zsh ios/scripts/check_display.sh
```

`dev-harness/scripts/run-mac-tests.sh` — extended targets; `RUN_BENCH=1` for benches.

Preliminary perf checklist: `dev-harness/docs/PERFORMANCE-NOTES.md`.

## iPad M4 focus

Engine + app work should consider fullscreen layout, Magic Keyboard/trackpad, Performance vs Retina, external USB-C display, JIT paths, and `henge.log` telemetry.

## Colour probe

Display colour issues: `docs/agents/colorprobe.md` (user consent before LAN HTTP).

## Layout

```
core/ host/ devices/   # Engine (primary MadOS development)
ios/                   # App
tests/
dev-harness/
.agents/skills/<name>/ # Flat skills + _vendor/ licenses & pstack docs
.cursor/rules/
```
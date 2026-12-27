# Performance notes (preliminary checklist) — MadOS / Henge harness

**Preliminary agent checklist** — not a final performance audit. A separate detailed audit may still be in progress.

Date: 2026-12-27. This document guides **measurement, CI, and iPad validation** without prescribing emulator rewrites.

## Hotspots (where time goes)

| Area | Files | Notes |
|------|--------|------|
| GPU replay | `devices/pvg_lite.c`, `devices/pvg_metal.m` | Serial Metal worker; barrier stalls; IOSurface hashing; log every 2000 execs (`pvg-metal` lines). |
| JIT / MMU | `core/`, `host/jit_region.c` | Split JIT region (iOS); slow mem helpers (`HV_RECHECK`); guest RAM outside footprint after debugger attach else file-backed. |
| App defaults | `ios/Henge/*` | 60 Hz default; Performance vs Retina; still wallpaper ~30% win on phone tests. |

## Existing benchmarks & tests

| Artifact | Purpose | In `make test`? |
|----------|---------|-----------------|
| `tests/test_bench.c` + `bench_programs.S` | JIT vs native microbench | No — run `./build/test_bench` manually |
| `tests/test_pvg_replay_cost.m` | Submit latency budget (20 µs) | No — needs GPU |
| `tests/test_pvg_lifecycle.m` | Metal teardown stress | No |
| `make test` | Engine correctness battery | Yes — **macOS Apple Silicon only** |
| `make test-display-routing` | Swift display routing | Separate target |
| `ios/scripts/check_display.sh` | Compile Swift + renderer | Manual |

CI (`.github/workflows/build-henge.yml`, Bitrise) builds IPA only — **no engine tests today**.

## Harness scripts

| Script | Platform | Role |
|--------|----------|------|
| `dev-harness/scripts/run-mac-tests.sh` | macOS | `make test`, extended targets, `check_display.sh`; optional `RUN_BENCH=1` |
| `dev-harness/scripts/verify-harness.sh` | Linux/macOS | Skill count, symlinks, no harness in `project.yml` |

Linux cannot run `make test` (requires `mach`, `MAP_JIT`, Metal).

## iPad Air 11" (M4) checklist

**Setup:** Record iPadOS version, JIT path, entitlements (increased-memory-limit?), guest RAM choice, display mode (Fit/Performance/Retina), refresh (30/60/120 Hz).

**Boot / memory:** Time to lock screen; jetsam during Setup/Safari; 1 GB vs 1.5 GB JIT claim; file-backed RAM fallback.

**Graphics:** Compare Performance vs Retina thermals over 20–30 min; external USB-C display plug/unplug during session; Safari + video; collect `pvg-metal` encoding vs GPU wait from `henge.log`.

**Input:** Magic Keyboard + trackpad fullscreen pointer lock; Stage Manager behavior; scroll tuning from first logged scroll values.

**Engine log knobs:** `Documents/henge-env.txt` — e.g. `HV_STATS=10`; short `HV_PROF_IOS=1` sessions; colour issues → `docs/agents/colorprobe.md`.

## Low-risk harness wins

- Document `run-mac-tests.sh` and optional `RUN_BENCH=1` in PR/CI (macOS job).
- Parser script for `stats` / `pvg-metal` / `perf` lines from pulled logs (future).
- Align README iPad testing claims with CHANGELOG/hardware notes.

## Needs hardware

iPad-specific timings, Retina thermal cost, 4 vs 3 guest CPUs on M4, external display + AirPlay acceptance tests, file-backed RAM speed comparisons.
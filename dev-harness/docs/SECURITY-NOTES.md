# Security notes (preliminary checklist) — MadOS dev harness

**Preliminary agent checklist** — not a final security audit. A separate detailed audit may still be in progress.

Date: 2026-12-27. Scope: fork **ndolinschi/MadOS** (Henge emulator + iOS app + CI), including the agent harness.

## Executive summary

MadOS is a **high-privilege sideloaded emulator** (JIT, debugger attach, large memory). That is inherent to the product, not a hidden backdoor. The tree does **not** currently ship Apple boot ROM, IPSW, or signing secrets. Boot ROM is fetched on device with SHA-256 checks; `ios/scripts/package_ipa.sh` refuses bundled `AVPBooter*`.

**Harness-specific risk:** vendored **agent skills** are executable *instructions* and optional scripts. They are pinned by commit in `dev-harness/MANIFEST.json`, kept out of the IPA, and documented with licenses. Do not add unpinned “latest skills” from the network.

**No-Mac iPad workflow gaps to track:** GitHub Actions IPA build should pin Husk, pin Action SHAs, and apply the iPad StikJIT address patch used on Bitrise (`ci/stikjit-high-address.patch`). Install from **ndolinschi/MadOS** releases or `repo.json`, not Leviidev/Henge artifacts, when running this fork.

## Severity-ranked findings

### High

| ID | Topic | Notes |
|----|--------|------|
| H1 | Unpinned GHA supply chain | `.github/workflows/build-henge.yml` checks out `Leviidev/Husk` without `ref:`; floating `actions/*@v4`; `curl \| sh` rustup fallback. Bitrise pins Husk (`ci/build-bitrise.sh`). |
| H2 | iPad JIT on GHA | GHA copies stock StikJIT from Husk; Bitrise rebuilds with `ci/stikjit-high-address.patch` for mappings above `0xfffffffff`. |
| H3 | Pairing file exposure | RPPairing plist in Documents with file sharing enabled — treat as credential. |
| H4 | Sideload + JIT trust model | Only install IPAs from known commits with SHA-256 verification; unofficial builds are full device-trust decisions. |
| H5 | IPSW download integrity | Size heuristic only; no IPSW hash in app (transport is HTTPS to Apple CDN). |

### Medium

| ID | Topic | Notes |
|----|--------|------|
| M1 | Narrow `.gitignore` | Was only `build/`; harness adds ignores for IPA/IPSW/ROM/deps (see repo `.gitignore`). |
| M2 | `tools/export_ios.sh` | Copies boot ROM from a real Mac — agents must not run/commit output. |
| M3 | Guest `curl \| sh` setup helper | Documented in `docs/architecture.md`; user must confirm on Mac guest. |
| M7 | JIT helper private APIs + port scan | Expected for on-device debugger pairing. |
| M9 | `repo.json` upstream URLs | MadOS users may still pull Leviidev release IPAs. |
| M11 | Agent skills supply chain | Mitigated by pinning + `mados-safety` rules; review on bump. |

### Positive controls

- Manual-only IPA workflow (`workflow_dispatch`).
- Boot ROM not in IPA; on-device fetch + hash.
- `HAVE_LIMERA1N` unset; exploit source not vendored.
- GPL / third-party notices in `docs/licensing.md`.

## Agent hard stops

See `AGENTS.md` and `.agents/rules/mados-safety.md`. Summary: no Apple boot software or credentials in git; no upstream Henge PRs; no weakening packager checks; pin harness dependencies.

## Safe workflow (iPad Air M4, no Mac)

1. Prefer official **Leviidev/Henge** release IPAs unless a **pinned, hash-verified** MadOS CI artifact is required.
2. Enable Actions on the fork only when ready; run **Build Henge IPA** on a known commit; record SHA-256.
3. Sideload via SideStore/AltStore; enable Developer Mode and JIT (StikDebug or built-in StikJIT).
4. Keep Apple Account compatibility **off** unless accepting ban risk.
5. Install macOS from in-app Apple CDN; keep ~43 GB free; delete IPSW after install if needed.
6. Never commit `pairingFile.plist`, Autopilot toggles on a daily device without reason, or exported Mac folders.

## Harness recommendations (docs/CI only)

- Pin Husk + Actions SHAs in GHA; add `permissions: contents: read`.
- Run StikJIT iPad patch step in GHA to match Bitrise.
- Publish IPA SHA-256 in workflow summary.
- Re-run `dev-harness/scripts/verify-harness.sh` on harness changes.

Full line-level references were collected in the cloud agent security review (2026-12-27); cite paths under `ios/`, `tools/`, `.github/`, and `third_party/` when investigating.
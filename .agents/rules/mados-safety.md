---
trigger: always_on
description: MadOS licensing and safety constraints for agents (no Apple boot ROM or credentials in git, pinned harness deps, fork-only PRs).
---

# MadOS agent safety (Antigravity / shared rules)

These rules supplement `AGENTS.md`. They apply to every agent turn in this repository.

## Forbidden actions

- Downloading, storing, or redistributing Apple boot ROM, IPSW payloads, or decrypted macOS images.
- Running `tools/export_ios.sh` or committing its output.
- Enabling restore exploit paths (`HAVE_LIMERA1N`, `limera1n.c`) or weakening TLS/boot-ROM guards.
- Pasting or committing pairing private keys, Apple IDs, provisioning profiles, or signing certificates.
- Installing random unsigned IPAs or skill packs not pinned in `dev-harness/MANIFEST.json`.

## Required practices

- Pin third-party harness dependencies (Husk commit, skill commits) when changing CI.
- Treat `pairingFile.plist` as a secret; never copy into git or chat.
- Keep Apple Account compatibility disabled unless the user explicitly accepts account ban risk.
- Run `dev-harness/scripts/verify-harness.sh` after skill or harness updates.

See `dev-harness/docs/SECURITY-NOTES.md` for preliminary checklist and severity-ranked findings.
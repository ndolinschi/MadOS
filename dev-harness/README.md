# MadOS development harness

Agent-oriented tooling for **ndolinschi/MadOS** without touching the emulator core. Keeps upstream Henge merges manageable: harness lives beside the engine, not inside `ios/`.

## Quick start

```bash
# Refresh vendored skills from pinned commits (needs git + network)
dev-harness/scripts/install-skills.sh

# Validate layout (Linux or macOS)
dev-harness/scripts/verify-harness.sh

# Engine tests (macOS Apple Silicon only)
dev-harness/scripts/run-mac-tests.sh
# RUN_BENCH=1 dev-harness/scripts/run-mac-tests.sh
```

Read **`AGENTS.md`** at the repo root for agent policies. Audits: `docs/SECURITY-AUDIT.md`, `docs/PERFORMANCE-AUDIT.md`. Skill pins: `MANIFEST.json`, `SOURCES.md`.

## IDE support

| Tool | Discovery |
|------|-----------|
| Cursor / Grok Build | `AGENTS.md`, `.cursor/rules/`, `.cursor/skills` → `.agents/skills` |
| Google Antigravity | `AGENTS.md`, `.agents/skills/`, `.agents/rules/` |

Skills are **not** packaged into the IPA.

## Updating skills

1. Choose new commits upstream (verify licenses unchanged).
2. Update `MANIFEST.json` commits and counts.
3. Run `install-skills.sh`.
4. Run `verify-harness.sh`.
5. Commit `.agents/skills/` and manifest changes together.

## CI

- **Build IPA:** `.github/workflows/build-henge.yml` (manual, `xcode-27`).
- **Verify harness:** `.github/workflows/verify-harness.yml` (Ubuntu, on harness path changes).
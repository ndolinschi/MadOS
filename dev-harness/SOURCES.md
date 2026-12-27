# Vendored agent skills — sources and licenses

Installed copies live under **`.agents/skills/`** (Cursor: `.cursor/skills` symlink). Do not edit vendored trees by hand; refresh with `dev-harness/scripts/install-skills.sh` after updating `dev-harness/MANIFEST.json`.

## Collections

### obra/superpowers (14 skills)

- **Repository:** https://github.com/obra/superpowers
- **Commit:** `b36e0829c6d0140e93cfef2ca599b1b07d4a7797` (release v6.3.0)
- **License:** MIT — see `.agents/skills/superpowers/LICENSE`
- **Cursor marketplace:** `superpowers-dev`

### cursor/plugins — pstack (60 skills)

- **Repository:** https://github.com/cursor/plugins (path `pstack/`)
- **Commit:** `bcb1b6a7e2ff21ce0adcc5810bf5fbfb5879805a`
- **License:** MIT — see `.agents/skills/pstack/LICENSE`
- **Cursor marketplace:** `cursor-public` plugin **pstack** (author poteto / Cursor engineering)

### DietrichGebert/ponytail (6 skills)

- **Repository:** https://github.com/DietrichGebert/ponytail
- **Commit:** `2ed6c52c9d7e5e56942508591085fd45dea277d3`
- **License:** MIT — see `.agents/skills/ponytail/LICENSE`
- **Cursor marketplace:** `ponytail`

### MadOS project (1 skill)

- **Skill:** `mados-dev` — source in `dev-harness/skills/mados-dev/`, installed to `.agents/skills/mados/mados-dev/`
- **License:** same as repository (GPL-2.0-or-later for engine; harness docs/scripts as part of repo)

## Not vendored in this repository

| Item | Reason | Alternative |
|------|--------|-------------|
| `~/.cursor/skills-cursor/*` (Agent SDK) | Shipped with Cursor/Grok Build environment, not part of MadOS GPL distribution | Use Cursor Cloud agent for SDK work |
| Atlassian MCP skills | Require live Atlassian credentials; noisy for emulator repo | Install `atlassian` plugin from Cursor marketplace when needed |
| Grok terminal `.grok/skills/` | Separate install target for Grok Build CLI | `npx skills add … -a grok` on developer machine if needed |

## Antigravity discovery

Google Antigravity loads workspace skills from **`.agents/skills/<name>/SKILL.md`**. Cursor loads the same tree plus **`.cursor/rules/*.mdc`**. Shared safety rules: **`.agents/rules/mados-safety.md`** and root **`AGENTS.md`**.
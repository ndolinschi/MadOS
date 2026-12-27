# Vendored agent skills — sources and licenses

Installed skills use a **flat layout**: `.agents/skills/<skill-name>/SKILL.md` (required for [Antigravity one-level discovery](https://antigravity.google/docs/skills)). Cursor uses the same tree via `.cursor/skills` → `.agents/skills`.

Refresh: `dev-harness/scripts/install-skills.sh` (runs `_flatten_skills.py`). Do not hand-edit vendored skill trees.

## Collections (pinned)

| Collection | Skills | Upstream | Commit | License |
|------------|-------:|----------|--------|---------|
| superpowers | 14 | [obra/superpowers](https://github.com/obra/superpowers) | `b36e0829…` | MIT — `_vendor/superpowers/LICENSE` |
| pstack | 60 | [cursor/plugins/pstack](https://github.com/cursor/plugins/tree/main/pstack) | `bcb1b6a7…` | MIT — `_vendor/pstack/LICENSE` |
| ponytail | 6 | [DietrichGebert/ponytail](https://github.com/DietrichGebert/ponytail) | `2ed6c52c…` | MIT — `_vendor/ponytail/LICENSE` |
| cursor-team-kit | 10 (subset) | [cursor/plugins/cursor-team-kit](https://github.com/cursor/plugins/tree/main/cursor-team-kit) | `bcb1b6a7…` | MIT — `_vendor/cursor-team-kit/LICENSE` |
| orchestrate | 1 | [cursor/plugins/orchestrate](https://github.com/cursor/plugins/tree/main/orchestrate) | `bcb1b6a7…` | MIT |
| continual-learning | 1 | [cursor/plugins/continual-learning](https://github.com/cursor/plugins/tree/main/continual-learning) | `bcb1b6a7…` | MIT |
| thermos | 3 | [cursor/plugins/thermos](https://github.com/cursor/plugins/tree/main/thermos) | `bcb1b6a7…` | MIT |
| pr-review-canvas | 1 | [cursor/plugins/pr-review-canvas](https://github.com/cursor/plugins/tree/main/pr-review-canvas) | `bcb1b6a7…` | MIT |
| mados-dev | 1 | in-repo `dev-harness/skills/mados-dev/` | — | GPL (repo) |

**97 skills total** — see `MANIFEST.json`.

### pstack cross-links

pstack skills reference each other as `../other-skill/SKILL.md` (preserved when flat). Package README and guides are vendored under `.agents/skills/_vendor/pstack/`; `poteto-help` links are patched on install.

### cursor-team-kit subset

Installed: `fix-merge-conflicts`, `get-pr-comments`, `verify-this`, `review-and-ship`, `loop-on-ci`, `fix-ci`, `check-compiler-errors`, `make-pr-easy-to-review`, `new-branch-and-pr`, `deslop`.

Skipped duplicates: `pr-review-canvas`, `thermo-nuclear-code-quality-review` (provided by dedicated plugins).

## Not vendored

| Item | Reason |
|------|--------|
| `cursor/plugins/harness` | Generated duplicate of pstack for Claude Code |
| `~/.cursor/skills-cursor` | Cursor Cloud Agent SDK — not redistributed here |
| Atlassian MCP skills | Require credentials; install via Cursor marketplace |

## Antigravity rules

`.agents/rules/mados-safety.md` uses YAML frontmatter with `trigger: always_on` per [Antigravity rules docs](https://antigravity.google/docs/rules).
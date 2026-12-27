#!/usr/bin/env bash
# Validate dev harness layout and skill pins (runs on Linux or macOS).
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
cd "${ROOT}"

fail() { echo "verify-harness: $*" >&2; exit 1; }

[[ -f AGENTS.md ]] || fail "missing AGENTS.md"
[[ -f dev-harness/MANIFEST.json ]] || fail "missing MANIFEST.json"
[[ -d .agents/skills ]] || fail "missing .agents/skills"

count="$(find .agents/skills -name SKILL.md | wc -l | tr -d ' ')"
expected=81
[[ "${count}" -eq "${expected}" ]] || fail "expected ${expected} SKILL.md files, found ${count}"

for dir in superpowers pstack ponytail; do
  [[ -f ".agents/skills/${dir}/LICENSE" ]] || fail "missing LICENSE in ${dir}"
done

[[ -f .agents/skills/mados/mados-dev/SKILL.md ]] || fail "missing mados-dev skill"

# Cursor + Antigravity discovery symlinks
[[ -L .cursor/skills ]] || fail ".cursor/skills should symlink to .agents/skills"
[[ "$(readlink .cursor/skills)" == "../.agents/skills" ]] || fail "unexpected .cursor/skills target"

[[ -d .cursor/rules ]] || fail "missing .cursor/rules"

# Ensure harness is not referenced by iOS target
if grep -qE 'agents|dev-harness|\.cursor' ios/project.yml 2>/dev/null; then
  fail "ios/project.yml must not reference harness paths"
fi

# Frontmatter sanity on a sample
grep -q '^name:' .agents/skills/superpowers/using-superpowers/SKILL.md || fail "bad superpowers frontmatter"
grep -q '^description:' .agents/skills/pstack/setup-pstack/SKILL.md || fail "bad pstack frontmatter"

echo "verify-harness: OK (${count} skills, symlinks, AGENTS.md)"
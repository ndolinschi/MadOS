#!/usr/bin/env bash
# Validate dev harness layout, flat skill discovery, and pins (Linux or macOS).
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
cd "${ROOT}"

fail() { echo "verify-harness: $*" >&2; exit 1; }

[[ -f AGENTS.md ]] || fail "missing AGENTS.md"
[[ -f dev-harness/MANIFEST.json ]] || fail "missing MANIFEST.json"
[[ -d .agents/skills ]] || fail "missing .agents/skills"

expected="$(python3 -c "import json; print(json.load(open('dev-harness/MANIFEST.json'))['totalSkills'])")"

skill_files=()
while IFS= read -r -d '' f; do
  skill_files+=("$f")
done < <(find .agents/skills -name SKILL.md -print0)

count="${#skill_files[@]}"
[[ "${count}" -eq "${expected}" ]] || fail "expected ${expected} SKILL.md files, found ${count}"

# Antigravity scans .agents/skills one level deep — each skill is <name>/SKILL.md only.
for f in "${skill_files[@]}"; do
  rel="${f#.agents/skills/}"
  if [[ "${rel}" == _vendor/* ]]; then
    fail "SKILL.md under _vendor: ${f}"
  fi
  if [[ ! "${rel}" =~ ^[^/]+/SKILL\.md$ ]]; then
    fail "skill not flat (want .agents/skills/<name>/SKILL.md): ${f}"
  fi
done

[[ -f .agents/skills/mados-dev/SKILL.md ]] || fail "missing mados-dev"
[[ -f .agents/skills/_vendor/pstack/LICENSE ]] || fail "missing pstack vendor LICENSE"
[[ -d .agents/skills/_vendor/pstack/docs ]] || fail "missing pstack vendor docs for cross-links"

# Antigravity rules: .agents/rules/*.md need YAML frontmatter with valid trigger
rules_file=".agents/rules/mados-safety.md"
[[ -f "${rules_file}" ]] || fail "missing ${rules_file}"
grep -q '^trigger:' "${rules_file}" || fail "${rules_file} missing trigger frontmatter (Antigravity)"
grep -q '^description:' "${rules_file}" || fail "${rules_file} missing description frontmatter"

# Cursor + Antigravity discovery symlinks
[[ -L .cursor/skills ]] || fail ".cursor/skills should symlink to .agents/skills"
[[ "$(readlink .cursor/skills)" == "../.agents/skills" ]] || fail "unexpected .cursor/skills target"

[[ -d .cursor/rules ]] || fail "missing .cursor/rules"

if grep -qE 'agents|dev-harness|\.cursor' ios/project.yml 2>/dev/null; then
  fail "ios/project.yml must not reference harness paths"
fi

# Cross-skill relative links in poteto-help (flattened layout)
grep -q '_vendor/pstack/docs/' .agents/skills/poteto-help/SKILL.md || fail "poteto-help not patched for flat layout"
grep -q '\.\./poteto-mode/' .agents/skills/poteto-help/SKILL.md || fail "poteto-help lost sibling skill links"

[[ -f .agents/skills/using-superpowers/SKILL.md ]] || fail "missing using-superpowers skill"
[[ -f .agents/skills/setup-pstack/SKILL.md ]] || fail "missing setup-pstack"

echo "verify-harness: OK (${count} flat skills, Antigravity rules, symlinks)"
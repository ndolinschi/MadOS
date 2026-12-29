#!/usr/bin/env bash
# Write GitHub Release notes to a file. Args: REPO OUTPUT_PATH BASE_REF HEAD_SHA
set -euo pipefail

REPO="${1:?repo}"
OUT="${2:?output}"
BASE_REF="${3:?base ref tag or sha}"
HEAD_SHA="${4:?head sha}"

export GH_TOKEN="${GH_TOKEN:?}"

mkdir -p "$(dirname "$OUT")"

{
  echo "<!-- mados-app-version: ${MADOS_APP_VERSION:?} -->"
  echo "<!-- mados-app-build: ${MADOS_APP_BUILD:?} -->"
  echo
  echo "## MadOS build"
  echo
  echo "- **Commit:** [\`${HEAD_SHA:0:12}\`](https://github.com/${REPO}/commit/${HEAD_SHA})"
  echo "- **Source (GPL-2.0-or-later):** [\`${HEAD_SHA}\`](https://github.com/${REPO}/archive/${HEAD_SHA}.tar.gz)"
  echo "- **Workflow run:** [Actions](https://github.com/${REPO}/actions/runs/${GITHUB_RUN_ID:-unknown})"
  echo
  echo "### Changes since ${BASE_REF}"
  echo
} >"$OUT"

if ! gh api "repos/${REPO}/compare/${BASE_REF}...${HEAD_SHA}" --jq '.commits[] | "- \(.commit.message | split("\n")[0]) (\(.sha[0:7]))"' >>"$OUT" 2>/dev/null; then
  gh api "repos/${REPO}/commits?sha=${HEAD_SHA}&per_page=20" \
    --jq '.[] | "- \(.commit.message | split("\n")[0]) (\(.sha[0:7]))"' >>"$OUT" || true
fi

echo >>"$OUT"
echo "_Verify \`SHA256SUMS.txt\` before installing. IPAs are ad-hoc signed; SideStore/AltStore re-sign on install._" >>"$OUT"
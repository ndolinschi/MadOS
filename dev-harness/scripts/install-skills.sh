#!/usr/bin/env bash
# Copy pinned third-party agent skills into flat .agents/skills/<name>/ (Antigravity + Cursor).
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
UPSTREAM="${ROOT}/dev-harness/upstream"
PLUGIN_COMMIT="bcb1b6a7e2ff21ce0adcc5810bf5fbfb5879805a"
SUP_COMMIT="b36e0829c6d0140e93cfef2ca599b1b07d4a7797"
PONYTAIL_COMMIT="2ed6c52c9d7e5e56942508591085fd45dea277d3"

PLUGIN_PATHS=(
  pstack
  cursor-team-kit
  orchestrate
  continual-learning
  thermos
  pr-review-canvas
)

clone_at() {
  local dir="$1" url="$2" commit="$3"
  if [[ ! -d "${dir}/.git" ]]; then
    git clone --filter=blob:none "${url}" "${dir}"
  fi
  git -C "${dir}" fetch --depth 1 origin "${commit}"
  git -C "${dir}" checkout --detach "${commit}"
}

mkdir -p "${UPSTREAM}"

clone_at "${UPSTREAM}/superpowers" "https://github.com/obra/superpowers.git" "${SUP_COMMIT}"

if [[ ! -d "${UPSTREAM}/cursor-plugins/.git" ]]; then
  git clone --filter=blob:none --sparse "https://github.com/cursor/plugins.git" "${UPSTREAM}/cursor-plugins"
fi
git -C "${UPSTREAM}/cursor-plugins" fetch --depth 1 origin "${PLUGIN_COMMIT}"
git -C "${UPSTREAM}/cursor-plugins" checkout --detach "${PLUGIN_COMMIT}"
git -C "${UPSTREAM}/cursor-plugins" sparse-checkout set "${PLUGIN_PATHS[@]}"

clone_at "${UPSTREAM}/ponytail" "https://github.com/DietrichGebert/ponytail.git" "${PONYTAIL_COMMIT}"

python3 "${ROOT}/dev-harness/scripts/_flatten_skills.py"

echo "Done. Licenses under .agents/skills/_vendor/<collection>/LICENSE"
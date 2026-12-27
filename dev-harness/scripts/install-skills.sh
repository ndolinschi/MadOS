#!/usr/bin/env bash
# Copy pinned third-party agent skills into .agents/skills/ (see dev-harness/MANIFEST.json).
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
UPSTREAM="${ROOT}/dev-harness/upstream"
MANIFEST="${ROOT}/dev-harness/MANIFEST.json"
DEST="${ROOT}/.agents/skills"

SUP_COMMIT="b36e0829c6d0140e93cfef2ca599b1b07d4a7797"
PSTACK_COMMIT="bcb1b6a7e2ff21ce0adcc5810bf5fbfb5879805a"
PONYTAIL_COMMIT="2ed6c52c9d7e5e56942508591085fd45dea277d3"

clone_at() {
  local dir="$1" url="$2" commit="$3"
  if [[ ! -d "${dir}/.git" ]]; then
    git clone --filter=blob:none --sparse "${url}" "${dir}"
  fi
  git -C "${dir}" fetch --depth 1 origin "${commit}"
  git -C "${dir}" checkout --detach "${commit}"
}

mkdir -p "${UPSTREAM}" "${DEST}"

clone_at "${UPSTREAM}/superpowers" "https://github.com/obra/superpowers.git" "${SUP_COMMIT}"

if [[ ! -d "${UPSTREAM}/cursor-plugins/.git" ]]; then
  git clone --filter=blob:none --sparse "https://github.com/cursor/plugins.git" "${UPSTREAM}/cursor-plugins"
fi
git -C "${UPSTREAM}/cursor-plugins" sparse-checkout set pstack
git -C "${UPSTREAM}/cursor-plugins" fetch --depth 1 origin "${PSTACK_COMMIT}"
git -C "${UPSTREAM}/cursor-plugins" checkout --detach "${PSTACK_COMMIT}"

clone_at "${UPSTREAM}/ponytail" "https://github.com/DietrichGebert/ponytail.git" "${PONYTAIL_COMMIT}"

install_tree() {
  local src="$1" sub="$2"
  mkdir -p "${DEST}/${sub}"
  rm -rf "${DEST}/${sub:?}/"*
  cp -a "${src}/." "${DEST}/${sub}/"
}

install_tree "${UPSTREAM}/superpowers/skills" "superpowers"
cp "${UPSTREAM}/superpowers/LICENSE" "${DEST}/superpowers/LICENSE"

install_tree "${UPSTREAM}/cursor-plugins/pstack/skills" "pstack"
cp "${UPSTREAM}/cursor-plugins/pstack/LICENSE" "${DEST}/pstack/LICENSE"

install_tree "${UPSTREAM}/ponytail/skills" "ponytail"
cp "${UPSTREAM}/ponytail/LICENSE" "${DEST}/ponytail/LICENSE"

mkdir -p "${DEST}/mados"
cp -a "${ROOT}/dev-harness/skills/mados-dev" "${DEST}/mados/mados-dev"

echo "Installed skills under ${DEST}. See ${MANIFEST} for pins."
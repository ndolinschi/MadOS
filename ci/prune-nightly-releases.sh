#!/usr/bin/env bash
# Delete nightly-* GitHub releases beyond KEEP most recent (never touches v* tags).
set -euo pipefail

REPO="${1:?repo}"
KEEP="${2:-10}"

export GH_TOKEN="${GH_TOKEN:?}"

mapfile -t TAGS < <(
  gh api "repos/${REPO}/releases?per_page=100" \
    --jq '.[] | select(.tag_name | startswith("nightly-")) | .tag_name' \
    | sort -r
)

if ((${#TAGS[@]} <= KEEP)); then
  echo "prune: ${#TAGS[@]} nightly release(s); nothing to delete (keep=${KEEP})"
  exit 0
fi

for tag in "${TAGS[@]:KEEP}"; do
  echo "prune: deleting release ${tag}"
  gh release delete "$tag" --repo "$REPO" --yes --cleanup-tag
done
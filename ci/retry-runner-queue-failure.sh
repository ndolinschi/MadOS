#!/usr/bin/env bash
# Re-run a failed Build MadOS IPA workflow when the macOS job never acquired a runner.
set -euo pipefail

REPO="${1:?repo}"
RUN_ID="${2:?run id}"

export GH_TOKEN="${GH_TOKEN:?}"

mapfile -t JOBS < <(gh api "repos/${REPO}/actions/runs/${RUN_ID}/jobs" --jq '.jobs[] | [.id, .name, .conclusion, .runner_id, (.steps | length)] | @tsv')

retry=0
for line in "${JOBS[@]}"; do
  IFS=$'\t' read -r job_id name conclusion runner_id steps <<<"$line"
  [[ "$name" == "build" ]] || continue
  if [[ "$conclusion" == "cancelled" || "$conclusion" == "failure" ]] && [[ "${runner_id:-0}" == "0" ]] && [[ "${steps:-0}" == "0" ]]; then
    retry=1
    break
  fi
done

if [[ "$retry" != "1" ]]; then
  echo "retry: run ${RUN_ID} does not look like a macOS runner queue failure; skipping"
  exit 0
fi

# Avoid infinite loops: only auto-retry once per failing run (attempt 1 -> rerun creates attempt 2).
ATTEMPTS="$(gh api "repos/${REPO}/actions/runs/${RUN_ID}" --jq '.run_attempt')"
if [[ "$ATTEMPTS" -ge 2 ]]; then
  echo "retry: run ${RUN_ID} already on attempt ${ATTEMPTS}; not retrying again"
  exit 0
fi

echo "retry: re-running workflow ${RUN_ID} (macOS runner was not acquired)"
gh run rerun "${RUN_ID}" --repo "${REPO}" --failed
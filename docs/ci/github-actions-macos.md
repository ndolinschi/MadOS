# GitHub Actions macOS runners (MadOS IPA)

MadOS builds IPAs on GitHub-hosted **Xcode 27** runners.

## Choosing the image

| Workflow label | Meaning |
| --- | --- |
| `xcode-27` | Standard arm64 runner with Xcode 27.x (default **27.1** on the GA image). Free on public repos. |
| `xcode-27-xlarge` | Larger paid pool; separate capacity from standard runners. |

Software list: [runner-images `xcode-27-arm64` Readme](https://github.com/actions/runner-images/blob/main/images/macos/xcode-27-arm64-Readme.md).

The legacy `macos-26` / `macos-latest` labels are OS-version images; MadOS requires **Xcode 27+**, so the workflow pins `xcode-27` rather than selecting Xcode via `xcode-select` on an older OS image.

## Queue timeouts (runner_id 0)

Since late 2026, hosted **arm64 macOS** jobs sometimes sit in queue ~15 minutes, then cancel with **no steps** and `runner_id: 0`. Annotations mention capacity constraints or that the job was "not acquired by Runner of type hosted". This is platform capacity, not a wrong `runs-on` label.

Mitigations in this repository:

1. **Concurrency** (`build-henge.yml`): `cancel-in-progress: false` so a near-finished IPA build is not aborted when `main` moves again.
2. **Retry** (`retry-macos-build.yml`): one automatic `gh run rerun --failed` when a `main` push failed with a zero-step `build` job.

Manual recovery: re-run the failed job from the Actions UI or `gh run rerun <run-id> --failed` after a short wait.

## Permissions for releases

Publishing needs **Settings → Actions → General → Workflow permissions → Read and write permissions** (or a fine-grained token policy that allows `contents: write` for `GITHUB_TOKEN`). To keep the `Protect main` ruleset strict with no bot bypasses, the publish job writes regenerated SideStore metadata (`repo.json`) to the dedicated `sidestore-repo` branch (`https://raw.githubusercontent.com/ndolinschi/MadOS/sidestore-repo/repo.json`) with `continue-on-error: true` so a source update failure never breaks a GitHub Release.
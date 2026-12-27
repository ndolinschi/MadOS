## Summary
<!-- Briefly explain what this PR changes and why. Target branch must be ndolinschi/MadOS main. -->

## Blast-Radius Review
- Affected subsystems/files:
- Potential regressions checked:
- Rollback plan (if needed):

## Verification
- [ ] Local/CI checks run (`PR Checks`: Policy & Harness Checks, Linux C/ASan & JIT Tests)
- [ ] `Build MadOS IPA` / Xcode 27 status noted accurately (do not claim a macOS/iPad build passed unless it actually ran)

## Security, Licensing & Compatibility Checklist
- [ ] Target repository is `ndolinschi/MadOS` (not upstream `Leviidev/Henge`)
- [ ] GPL-2.0-or-later license notices preserved (`SPDX-License-Identifier: GPL-2.0-or-later` on new files)
- [ ] No Apple boot ROM (`AVPBooter*`), IPSW, macOS images, signing keys, or pairing plists committed
- [ ] `ios/scripts/package_ipa.sh` guards and `tl/` consent requirements are intact
- [ ] Any iOS 18+ / iOS 26+ APIs remain guarded for iOS 17 minimum deployment target

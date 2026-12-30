# MadOS App Worker R&D Guide (iPad Air M4)

This document covers how to test the experimental `MadOSAppWorker.appex` (`NSExtension`) worker prototype on an iPad Air 11-inch (M4) running iPadOS 26/27.

## Default 2-App-ID Safety

The default build (`ios/project.yml`, `include_app_worker=false`) does **not** include `MadOSAppWorker.appex`. It stays at 2 App IDs (`Henge` + `HengeJITHelper`) so free-account SideStore installs are unaffected.

## Building the Experimental Worker IPA

In GitHub Actions, run **Build MadOS IPA** (`workflow_dispatch`) on your branch with:
- `include_app_worker`: `true`

This switches `ios/scripts/package_ipa.sh` to `--with-worker`, generating the Xcode project from `ios/project.worker.yml` and embedding `PlugIns/MadOSAppWorker.appex` (**3 App IDs total** out of the free Apple ID 10-App-ID weekly limit).

All `AVPBooter` absence checks and `codesign -d --entitlements` verification stay enabled.

## Testing on iPad Air M4

Open **Settings -> Mac Apps -> App Worker R&D Diagnostics** (requires Apps Mode consent enabled).

Verify all three hypotheses and copy the plain-text R&D log:

1. **Jetsam Memory & Virtual Address Limit**:
   - Tap **Start Worker**, then **Run Memory Probe**.
   - Record `Worker PID`, `Available Memory (Jetsam)`, `Largest PROT_NONE`, `increased-memory-limit`, and `extended-virtual-addressing`.
2. **TXM JIT Attach by Worker PID**:
   - Ensure Built-in StikJIT pairing is set up (or attach StikDebug manually to the displayed `Worker PID`).
   - Tap **Test JIT Attach**.
   - Record `CS_DEBUGGED` and `JIT Prewarmed (64 MB)`.
3. **Frame/Input Transfer & Multi-Worker Switching**:
   - Tap **Start Frame & Input Test**. Tap inside the canvas to verify round-trip input echo, `Frame FPS`, and `Input RTT`.
   - Tap **Restart (New PID)** and confirm `Spawned PIDs` shows a second PID without restarting MadOS.

## Intel / Rosetta 2 Note

Intel-only (`x86_64`) Mac apps cannot run in `tl/` and are also unlikely to run reliably inside MadOS's macOS VM: `core/sysreg.c` exposes `ID_AA64ISAR0` with `TS=1` (`FEAT_FlagM` only, not `FEAT_FlagM2`) and does not implement hardware TSO (`ACTLR_EL1` is stored without changing memory ordering). Rosetta 2 depends on `FEAT_FlagM2` and TSO. Apps Mode warns explicitly before attempting to open an Intel-only app in a macOS window.

## Security Boundaries

- The host <-> worker loopback socket binds to `127.0.0.1:0` only and requires a fresh 256-bit hex token verified in constant time (`hv_worker_ipc_token_equal`).
- Frame headers, JPEG SOF dimensions, and input coordinates are validated and clamped by `host/worker_ipc.c`.
- In-process `tl/` libc path guards (`tl_guest_path_blocked`) remain defense-in-depth only; direct `svc #0x80` syscalls require process isolation (`MadOSAppWorker.appex` if viable) or the macOS VM.

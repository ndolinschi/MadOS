#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Static manifest checks for Apps mode, document types, bridging header, and iOS 17 safety."""
import pathlib
import plistlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parents[1]
errors = []


def check(cond: bool, msg: str) -> None:
    if not cond:
        errors.append(msg)


# 1. Info.plist checks
info_path = ROOT / "ios" / "Henge" / "Info.plist"
with info_path.open("rb") as f:
    plist = plistlib.load(f)

scenes = plist.get("UIApplicationSceneManifest", {}).get("UISceneConfigurations", {})
ext = scenes.get("UIWindowSceneSessionRoleExternalDisplayNonInteractive", [])
check(
    any("ExternalDisplaySceneDelegate" in str(item.get("UISceneDelegateClassName", "")) for item in ext),
    "Info.plist missing ExternalDisplaySceneDelegate",
)

url_types = plist.get("CFBundleURLTypes", [])
schemes = [s for ut in url_types for s in ut.get("CFBundleURLSchemes", [])]
check("henge" in schemes, "Info.plist missing henge URL scheme")

doc_types = plist.get("CFBundleDocumentTypes", [])
doc_content_types = {
    ct for dt in doc_types for ct in dt.get("LSItemContentTypes", [])
}
for required_ut in ("com.apple.disk-image-udif", "public.zip-archive", "com.apple.application-bundle"):
    check(required_ut in doc_content_types, f"Info.plist missing CFBundleDocumentTypes entry for {required_ut}")
for dt in doc_types:
    check(dt.get("LSHandlerRank") == "Alternate", f"CFBundleDocumentTypes entry should use LSHandlerRank=Alternate: {dt}")

# 2. Makefile & tl/Makefile checks
makefile = (ROOT / "Makefile").read_text(encoding="utf-8")
check("host/web_ui_auth.c" in makefile, "Makefile IOS_SRC missing host/web_ui_auth.c")
check("tl/dmg/tl_policy.c" in makefile, "Makefile TL_SRC missing tl/dmg/tl_policy.c")
check("tl/dmg/zip_import.c" in makefile, "Makefile TL_SRC missing tl/dmg/zip_import.c")
check("test_web_ui_auth" in makefile, "Makefile missing test_web_ui_auth target")
check("test_apps_mode_policy" in makefile, "Makefile missing test_apps_mode_policy target")
check("test_hybrid_launch_policy" in makefile, "Makefile missing test_hybrid_launch_policy target")
policy_swift = (ROOT / "ios" / "Henge" / "MacAppCatalogPolicy.swift").read_text(encoding="utf-8")
check('"open-app"' in policy_swift, "MacAppCatalogPolicy.swift missing open-app URL route")
check((ROOT / "ios" / "Henge" / "HybridLaunchPolicy.swift").is_file(), "HybridLaunchPolicy.swift missing")
check((ROOT / "ios" / "Henge" / "VMRuntimeCoordinator.swift").is_file(), "VMRuntimeCoordinator.swift missing")

tl_makefile = (ROOT / "tl" / "Makefile").read_text(encoding="utf-8")
check("dmg/tl_policy.c" in tl_makefile, "tl/Makefile missing dmg/tl_policy.c")
check("dmg/zip_import.c" in tl_makefile, "tl/Makefile missing dmg/zip_import.c")

# 3. HengeBridge.h checks
bridge = (ROOT / "ios" / "Henge" / "HengeBridge.h").read_text(encoding="utf-8")
check("web_ui_auth.h" in bridge, "HengeBridge.h missing web_ui_auth.h")
check("henge-tl.h" in bridge, "HengeBridge.h missing henge-tl.h")
check("henge-vm.h" in bridge, "HengeBridge.h missing henge-vm.h")

# 4. Single AppShortcutsProvider & Swift API hygiene
swift_dir = ROOT / "ios" / "Henge"
providers = []
new_swift_files = {
    "MacAppCatalogPolicy.swift",
    "AppIconExtractor.swift",
    "AppLaunchRouter.swift",
    "HomeScreenLauncher.swift",
    "LocalWebUIServer.swift",
    "AppsModeView.swift",
    "SharedFoldersView.swift",
    "SharedFoldersManager.swift",
    "MacScreen.swift",
}
for sf in sorted(swift_dir.rglob("*.swift")):
    text = sf.read_text(encoding="utf-8")
    if re.search(r":\s*AppShortcutsProvider\b", text):
        providers.append(str(sf.relative_to(ROOT)))
    if ".withSecurityScope" in text:
        errors.append(f"{sf.relative_to(ROOT)}: macOS-only .withSecurityScope found")
    if re.search(r"\bOpenIntent\b", text):
        errors.append(f"{sf.relative_to(ROOT)}: iOS 18+ OpenIntent found")
    if sf.name in new_swift_files and "UIScreen.main" in text:
        errors.append(f"{sf.relative_to(ROOT)}: deprecated UIScreen.main found")

check(len(providers) == 1, f"Expected exactly 1 AppShortcutsProvider, found {len(providers)}: {providers}")

# 5. No unprefixed SecItem* definitions in tl/shim/appkit/
for mf in sorted((ROOT / "tl" / "shim" / "appkit").glob("*.m")):
    text = mf.read_text(encoding="utf-8")
    if re.search(r"\bSecItem(CopyMatching|Add|Update|Delete)\b", text):
        errors.append(f"{mf.relative_to(ROOT)}: unprefixed SecItem* symbol found")

# 6. Default 2-App-ID invariant & optional MadOSAppWorker overlay checks
proj_default = (ROOT / "ios" / "project.yml").read_text(encoding="utf-8")
check("MadOSAppWorker" not in proj_default, "ios/project.yml must NOT include MadOSAppWorker (default stays 2 App IDs)")

proj_worker = (ROOT / "ios" / "project.worker.yml").read_text(encoding="utf-8")
check("MadOSAppWorker" in proj_worker, "ios/project.worker.yml missing MadOSAppWorker")
check("HengeJITHelper" in proj_worker, "ios/project.worker.yml must keep HengeJITHelper")

worker_info = ROOT / "ios" / "MadOSAppWorker" / "Info.plist"
with worker_info.open("rb") as f:
    wplist = plistlib.load(f)
check(
    wplist.get("NSExtension", {}).get("NSExtensionPointIdentifier") == "com.apple.ar.viewer",
    "MadOSAppWorker Info.plist missing com.apple.ar.viewer",
)
check(wplist.get("XPCService", {}).get("_MultipleInstances") is True, "MadOSAppWorker missing _MultipleInstances")
check(wplist.get("XPCService", {}).get("_ProcessType") == "App", "MadOSAppWorker missing _ProcessType=App")

build_wf = (ROOT / ".github" / "workflows" / "build-henge.yml").read_text(encoding="utf-8")
check("include_app_worker" in build_wf and "default: false" in build_wf, "build-henge.yml must default include_app_worker to false")
check("publish_release" in build_wf, "build-henge.yml missing publish_release input")
check("inputs.include_app_worker != true" in build_wf, "build-henge.yml must never auto-publish experimental worker builds")
check("github.repository == 'ndolinschi/MadOS'" in build_wf, "build-henge.yml must gate releases on ndolinschi/MadOS")
check("refs/heads/main" in build_wf and "refs/tags/v" in build_wf, "build-henge.yml must restrict releases to main and v* tags")
check("AVPBooter" in build_wf, "build-henge.yml missing AVPBooter verification before release")

if errors:
    for e in errors:
        print(f"FAIL: {e}", file=sys.stderr)
    sys.exit(1)

print("test_apps_manifest: OK")

#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Static verification for iOS 17 deployment compatibility, syntax balance, and preserved PR #2/#3 controls."""
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parents[2]
SWIFT_DIR = ROOT / "ios" / "Henge"

IOS26_TOKENS = re.compile(r"\b(glassEffect|GlassEffectContainer)\s*\(|\.buttonStyle\(\.(glass|glassProminent)\b")
IOS18_TOKENS = re.compile(r"\.sidebarAdaptable\b")

errors = []


def check_balance(path: pathlib.Path, text: str) -> None:
    pairs = {"{": "}", "(": ")", "[": "]"}
    closing = {v: k for k, v in pairs.items()}
    stack = []
    i = 0
    n = len(text)
    in_line_comment = False
    block_comment = 0
    in_string = False
    in_multi = False
    while i < n:
        ch = text[i]
        nxt = text[i : i + 2]
        if in_line_comment:
            if ch == "\n":
                in_line_comment = False
            i += 1
            continue
        if block_comment:
            if nxt == "/*":
                block_comment += 1
                i += 2
            elif nxt == "*/":
                block_comment -= 1
                i += 2
            else:
                i += 1
            continue
        if in_multi:
            if text[i : i + 3] == '"""':
                in_multi = False
                i += 3
            elif ch == "\\":
                i += 2
            else:
                i += 1
            continue
        if in_string:
            if ch == "\\":
                i += 2
            elif ch == '"':
                in_string = False
                i += 1
            elif ch == "\n":
                errors.append(f"{path.relative_to(ROOT)}: unterminated string literal")
                return
            else:
                i += 1
            continue
        if nxt == "//":
            in_line_comment = True
            i += 2
            continue
        if nxt == "/*":
            block_comment += 1
            i += 2
            continue
        if text[i : i + 3] == '"""':
            in_multi = True
            i += 3
            continue
        if ch == '"':
            in_string = True
            i += 1
            continue
        if ch in pairs:
            stack.append(ch)
        elif ch in closing:
            if not stack or stack[-1] != closing[ch]:
                errors.append(f"{path.relative_to(ROOT)}: mismatched delimiter '{ch}' at offset {i}")
                return
            stack.pop()
        i += 1
    if stack:
        errors.append(f"{path.relative_to(ROOT)}: unclosed delimiters: {''.join(stack[-5:])}")


def check_guards(path: pathlib.Path, text: str) -> None:
    lines = text.splitlines()
    for idx, line in enumerate(lines):
        stripped = line.strip()
        if stripped.startswith("//"):
            continue
        if IOS26_TOKENS.search(line):
            window = "\n".join(lines[max(0, idx - 10) : idx + 1])
            if "#if compiler(>=6.2)" not in window or "#available(iOS 26.0" not in window:
                errors.append(f"{path.relative_to(ROOT)}:{idx+1}: unguarded iOS 26 API: {stripped}")
        if IOS18_TOKENS.search(line):
            window = "\n".join(lines[max(0, idx - 6) : idx + 1])
            if "#available(iOS 18.0" not in window:
                errors.append(f"{path.relative_to(ROOT)}:{idx+1}: unguarded iOS 18 API: {stripped}")


for swift_file in sorted(SWIFT_DIR.rglob("*.swift")):
    content = swift_file.read_text(encoding="utf-8")
    check_balance(swift_file, content)
    check_guards(swift_file, content)

# Verify critical PR #2 security and PR #3 usability controls remain in SettingsView & SessionView.
settings = (SWIFT_DIR / "SettingsView.swift").read_text(encoding="utf-8")
for sym in (
    "allowGuestLAN",
    "syncClipboardFromMac",
    "macAppsConsent",
    "macAppsBrowserTrust",
    "perfEnvFile",
    "autoKeyboard",
    "guidedAccessEnabled",
    "Focus Mode",
):
    if sym not in settings:
        errors.append(f"SettingsView.swift missing required control: {sym}")

session = (SWIFT_DIR / "SessionView.swift").read_text(encoding="utf-8")
for sym in ("Exit Focus", "Focus Mode", "EngineTuning.apply()"):
    if sym not in session:
        errors.append(f"SessionView.swift missing required control: {sym}")

if errors:
    for err in errors:
        print(f"FAIL: {err}", file=sys.stderr)
    sys.exit(1)

print("check-ios17-guards: OK (all iOS 26/18 APIs guarded, delimiters balanced, PR #2/#3 controls preserved)")

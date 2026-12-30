#!/usr/bin/env python3
"""
Regenerate MadOS SideStore/AltStore source (repo.json) from ndolinschi/MadOS releases.

    python3 tools/update-mados-source.py

Release bodies must include metadata comments (written by CI):

    <!-- mados-app-version: 0.3.0 -->
    <!-- mados-app-build: 101 -->

AltStore and SideStore compare app version and build to the installed bundle.
"""
from __future__ import annotations

import argparse
import json
import os
import re
import sys
import urllib.error
import urllib.request

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT = os.path.join(ROOT, "repo.json")
REPO = "ndolinschi/MadOS"
RAW = f"https://raw.githubusercontent.com/{REPO}/sidestore-repo"
KEEP = 10

META_VERSION = re.compile(r"<!--\s*mados-app-version:\s*([^>]+?)\s*-->")
META_BUILD = re.compile(r"<!--\s*mados-app-build:\s*([^>]+?)\s*-->")


def gh(path: str):
    url = "https://api.github.com" + path
    req = urllib.request.Request(
        url,
        headers={"User-Agent": "mados-source", "Accept": "application/vnd.github+json"},
    )
    token = (os.environ.get("GITHUB_TOKEN") or os.environ.get("GH_TOKEN") or "").strip()
    if token:
        req.add_header("Authorization", f"Bearer {token}")
    with urllib.request.urlopen(req, timeout=60) as resp:
        return json.load(resp)


def meta(body: str | None) -> tuple[str, str] | None:
    body = body or ""
    ver = META_VERSION.search(body)
    build = META_BUILD.search(body)
    if not ver or not build:
        return None
    return ver.group(1).strip(), build.group(1).strip()


def versions() -> list[dict]:
    out: list[dict] = []
    page = 1
    while len(out) < KEEP and page <= 5:
        batch = gh(f"/repos/{REPO}/releases?per_page=100&page={page}")
        if not batch:
            break
        for rel in batch:
            if rel.get("draft"):
                continue
            ipa = next((a for a in rel["assets"] if a["name"].lower().endswith(".ipa")), None)
            if not ipa:
                continue
            parsed = meta(rel.get("body"))
            if parsed is None:
                print(
                    f"update-mados-source: skipping release {rel.get('tag_name')} (missing mados-app-version/build comments)",
                    file=sys.stderr,
                )
                continue
            version, build = parsed
            notes = (rel.get("body") or "").strip()
            # Strip CI metadata comments from user-visible description.
            notes = META_VERSION.sub("", notes)
            notes = META_BUILD.sub("", notes).strip()
            if not notes:
                notes = f"MadOS build {rel['tag_name']}."
            out.append(
                {
                    "version": version,
                    "buildVersion": build,
                    "date": rel["published_at"],
                    "localizedDescription": notes[:4000],
                    "downloadURL": ipa["browser_download_url"],
                    "size": ipa["size"],
                    "minOSVersion": "17.0",
                }
            )
            if len(out) >= KEEP:
                break
        page += 1
    return out


def load_base(path: str) -> dict:
    with open(path, encoding="utf-8") as f:
        return json.load(f)


def main() -> int:
    parser = argparse.ArgumentParser(description="Regenerate MadOS SideStore/AltStore repo.json from GitHub Releases.")
    parser.add_argument("--base", default=OUT, help="Path to template/base repo.json")
    parser.add_argument("--output", default=OUT, help="Path to write regenerated repo.json")
    args = parser.parse_args()

    try:
        vers = versions()
    except urllib.error.HTTPError as exc:
        print(f"update-mados-source: GitHub API error: {exc}", file=sys.stderr)
        return 1
    if not vers:
        print("update-mados-source: no releases with .ipa assets yet; leaving versions empty", file=sys.stderr)
        vers = []

    base = load_base(args.base)
    if not base.get("apps"):
        raise SystemExit("repo.json missing apps[]")
    base["apps"][0]["versions"] = vers

    new_text = json.dumps(base, indent=2) + "\n"
    if os.path.exists(args.output):
        with open(args.output, encoding="utf-8") as f:
            old_text = f.read()
        if new_text == old_text:
            print("update-mados-source: repo.json unchanged")
            return 0
    with open(args.output, "w", encoding="utf-8") as f:
        f.write(new_text)
    labels = ", ".join(f"{v['version']} ({v['buildVersion']})" for v in vers[:3])
    print(f"update-mados-source: wrote {args.output} ({len(vers)} versions; latest: {labels})")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
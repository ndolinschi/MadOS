#!/usr/bin/env python3
"""Flatten vendored skill trees into .agents/skills/<name>/ for Antigravity one-level discovery."""
from __future__ import annotations

import os
import re
import shutil
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
DEST = ROOT / ".agents/skills"
VENDOR = DEST / "_vendor"

# plugin_path -> list of skill dir names relative to plugin, or "*" for all under skills/
CURSOR_PLUGINS_COMMIT = "bcb1b6a7e2ff21ce0adcc5810bf5fbfb5879805a"
UPSTREAM = ROOT / "dev-harness/upstream"

SOURCES: list[tuple[str, Path, str | list[str]]] = [
    ("superpowers", UPSTREAM / "superpowers/skills", "*"),
    ("ponytail", UPSTREAM / "ponytail/skills", "*"),
    ("pstack", UPSTREAM / "cursor-plugins/pstack/skills", "*"),
    ("orchestrate", UPSTREAM / "cursor-plugins/orchestrate/skills", ["orchestrate"]),
    ("continual-learning", UPSTREAM / "cursor-plugins/continual-learning/skills", ["continual-learning"]),
    ("thermos", UPSTREAM / "cursor-plugins/thermos/skills", "*"),
    ("pr-review-canvas", UPSTREAM / "cursor-plugins/pr-review-canvas/skills", ["pr-review-canvas"]),
    (
        "cursor-team-kit",
        UPSTREAM / "cursor-plugins/cursor-team-kit/skills",
        [
            "fix-merge-conflicts",
            "get-pr-comments",
            "verify-this",
            "review-and-ship",
            "loop-on-ci",
            "fix-ci",
            "check-compiler-errors",
            "make-pr-easy-to-review",
            "new-branch-and-pr",
            "deslop",
        ],
    ),
]

# Skip duplicates already installed from dedicated plugins
SKIP_NAMES = frozenset()  # resolved at install time via seen set; team-kit excludes dup names in list


def copy_skill(src: Path, name: str, seen: dict[str, str]) -> None:
    if name in seen:
        if seen[name] != str(src):
            print(f"skip duplicate skill {name} from {src} (have {seen[name]})", file=sys.stderr)
        return
    out = DEST / name
    if out.exists():
        shutil.rmtree(out)
    shutil.copytree(src, out)
    seen[name] = str(src)


def install_collection(
    collection: str, skills_root: Path, spec: str | list[str], seen: dict[str, str]
) -> int:
    n = 0
    if not skills_root.is_dir():
        raise SystemExit(f"missing skills root: {skills_root}")
    if spec == "*":
        names = sorted(p.name for p in skills_root.iterdir() if (p / "SKILL.md").is_file())
    else:
        names = list(spec)
    for name in names:
        src = skills_root / name
        if not (src / "SKILL.md").is_file():
            raise SystemExit(f"missing {src}/SKILL.md")
        copy_skill(src, name, seen)
        n += 1
    return n


def patch_poteto_help(text: str) -> str:
    text = text.replace("../../README.md", "../_vendor/pstack/README.md")
    text = text.replace("../../docs/", "../_vendor/pstack/docs/")
    return text


def patch_pstack_docs(text: str) -> str:
    # pstack/docs/... used ../../skills/foo -> flat ../../../foo
    return re.sub(r"\]\(\.\./\.\./skills/([^)]+)\)", r"](../../../\1)", text)


def vendor_pstack_docs() -> None:
    pstack_root = UPSTREAM / "cursor-plugins/pstack"
    vend = VENDOR / "pstack"
    vend.mkdir(parents=True, exist_ok=True)
    for item in ("README.md", "LICENSE"):
        src = pstack_root / item
        if src.is_file():
            shutil.copy2(src, vend / item)
    docs_src = pstack_root / "docs"
    docs_dst = vend / "docs"
    if docs_dst.exists():
        shutil.rmtree(docs_dst)
    if docs_src.is_dir():
        shutil.copytree(docs_src, docs_dst)
        for md in docs_dst.rglob("*.md"):
            md.write_text(patch_pstack_docs(md.read_text(encoding="utf-8")), encoding="utf-8")

    help_md = DEST / "poteto-help" / "SKILL.md"
    if help_md.is_file():
        help_md.write_text(patch_poteto_help(help_md.read_text(encoding="utf-8")), encoding="utf-8")


def copy_licenses(seen_collections: set[str]) -> None:
    VENDOR.mkdir(parents=True, exist_ok=True)
    mapping = {
        "superpowers": UPSTREAM / "superpowers/LICENSE",
        "ponytail": UPSTREAM / "ponytail/LICENSE",
        "pstack": UPSTREAM / "cursor-plugins/pstack/LICENSE",
        "orchestrate": UPSTREAM / "cursor-plugins/orchestrate/LICENSE",
        "continual-learning": UPSTREAM / "cursor-plugins/continual-learning/LICENSE",
        "thermos": UPSTREAM / "cursor-plugins/thermos/LICENSE",
        "pr-review-canvas": UPSTREAM / "cursor-plugins/pr-review-canvas/LICENSE",
        "cursor-team-kit": UPSTREAM / "cursor-plugins/cursor-team-kit/LICENSE",
    }
    for coll in seen_collections:
        src = mapping.get(coll)
        if src and src.is_file():
            d = VENDOR / coll
            d.mkdir(parents=True, exist_ok=True)
            shutil.copy2(src, d / "LICENSE")


def install_mados_dev(seen: dict[str, str]) -> None:
    src = ROOT / "dev-harness/skills/mados-dev"
    copy_skill(src, "mados-dev", seen)


def main() -> None:
    if DEST.exists():
        shutil.rmtree(DEST)
    DEST.mkdir(parents=True)

    seen: dict[str, str] = {}
    counts: dict[str, int] = {}
    collections_used: set[str] = set()
    for collection, root, spec in SOURCES:
        counts[collection] = install_collection(collection, root, spec, seen)
        collections_used.add(collection)

    install_mados_dev(seen)
    counts["mados"] = 1
    vendor_pstack_docs()
    copy_licenses(collections_used)

    # Antigravity / Cursor: only one level of skill folders
    for skill_md in DEST.rglob("SKILL.md"):
        rel = skill_md.relative_to(DEST)
        if rel.parts[0] == "_vendor":
            continue
        if len(rel.parts) != 2:
            raise SystemExit(f"skill not flat: {skill_md}")

    print(f"flattened {len(seen)} skills into {DEST}")
    for k, v in counts.items():
        print(f"  {k}: {v}")


if __name__ == "__main__":
    main()
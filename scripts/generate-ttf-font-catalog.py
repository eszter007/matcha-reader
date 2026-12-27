#!/usr/bin/env python3
"""Generate src/TtfFontCatalogData.h from scripts/ttf-font-catalog.yaml.

For each family the script reads METADATA.pb from google/fonts at the pinned
commit, picks the files to download (variable: roman and italic files; static:
Regular and Bold), downloads them with OFL.txt and records each file's size and
SHA-256. The device checks both before it installs a file.

Usage:
    python3 scripts/generate-ttf-font-catalog.py [--cache DIR]

Downloads go to --cache (default: .ttf-catalog-cache in the system temp folder),
so a second run only fetches files it does not have yet.
"""

from __future__ import annotations

import argparse
import hashlib
import re
import sys
import tempfile
import urllib.parse
import urllib.request
from pathlib import Path

import yaml

ROOT = Path(__file__).resolve().parent.parent
CATALOG_YAML = ROOT / "scripts" / "ttf-font-catalog.yaml"
OUTPUT = ROOT / "src" / "TtfFontCatalogData.h"
RAW_BASE = "https://raw.githubusercontent.com/google/fonts/{commit}/ofl/"
NAME_RE = re.compile(r"^[A-Za-z0-9_-]+$")
# Must match TtfFontCatalog::MAX_FILES_PER_FAMILY.
MAX_FILES_PER_FAMILY = 3


def parse_metadata(text: str) -> tuple[str, list[dict]]:
    """Read the family name and the fonts { } blocks of a METADATA.pb text proto."""
    name_match = re.search(r'^name:\s*"([^"]+)"', text, re.M)
    if not name_match:
        raise ValueError("METADATA.pb has no name")
    fonts = []
    for block in re.finditer(r"^fonts\s*\{(.*?)^\}", text, re.M | re.S):
        body = block.group(1)
        filename = re.search(r'filename:\s*"([^"]+)"', body)
        style = re.search(r'style:\s*"([^"]+)"', body)
        weight = re.search(r"weight:\s*(\d+)", body)
        if not filename or not style or not weight:
            raise ValueError("METADATA.pb fonts entry without filename, style or weight")
        fonts.append({"filename": filename.group(1), "style": style.group(1), "weight": int(weight.group(1))})
    return name_match.group(1), fonts


def pick_files(fonts: list[dict], regular_weight: int = 400) -> list[str]:
    """Variable fonts: roman and italic files. Static fonts: the file nearest regular_weight and one nearest Bold."""
    variable = [f for f in fonts if "[" in f["filename"]]
    if variable:
        picked = []
        for style in ("normal", "italic"):
            match = sorted({f["filename"] for f in variable if f["style"] == style})
            if len(match) > 1:
                raise ValueError(f"several variable {style} files: {match}")
            picked += match
        if not any(f["style"] == "normal" for f in variable):
            raise ValueError("no variable roman file")
        return picked

    upright = [f for f in fonts if f["style"] == "normal"]
    if not upright:
        raise ValueError("no upright static file")
    regular = min(upright, key=lambda f: (abs(f["weight"] - regular_weight), f["weight"]))
    heavier = [f for f in upright if f["weight"] >= regular["weight"] + 150]
    picked = [regular["filename"]]
    if heavier:
        bold = min(heavier, key=lambda f: (abs(f["weight"] - 700), -f["weight"]))
        picked.append(bold["filename"])
    return picked


def save_name(filename: str) -> str:
    """Drop the axis list: "Literata-Italic[opsz,wght].ttf" is saved as "Literata-Italic.ttf"."""
    stem, ext = filename.rsplit(".", 1)
    stem = re.sub(r"\[[^\]]*\]$", "", stem)
    if not NAME_RE.match(stem):
        raise ValueError(f"unexpected file name {filename}")
    return f"{stem}.{ext}"


def fetch(url: str, dest: Path) -> Path:
    if dest.exists():
        return dest
    dest.parent.mkdir(parents=True, exist_ok=True)
    tmp = dest.with_suffix(dest.suffix + ".part")
    print(f"  fetch {url}", flush=True)
    with urllib.request.urlopen(url, timeout=120) as response, open(tmp, "wb") as out:
        while True:
            chunk = response.read(1 << 20)
            if not chunk:
                break
            out.write(chunk)
    tmp.rename(dest)
    return dest


def digest(path: Path) -> tuple[int, str]:
    sha = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            sha.update(chunk)
    return path.stat().st_size, sha.hexdigest()


def c_string(text: str) -> str:
    if any(c in text for c in '"\\') or not text.isascii():
        raise ValueError(f"text needs escaping: {text}")
    return f'"{text}"'


def c_bytes(hex_digest: str) -> str:
    return "{" + ", ".join(f"0x{hex_digest[i:i + 2]}" for i in range(0, 64, 2)) + "}"


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--cache", default=str(Path(tempfile.gettempdir()) / ".ttf-catalog-cache"))
    args = parser.parse_args()

    config = yaml.safe_load(CATALOG_YAML.read_text())
    commit = config["commit"]
    if not re.fullmatch(r"[0-9a-f]{40}", commit):
        raise SystemExit("commit must be a full 40-digit SHA")
    base = RAW_BASE.format(commit=commit)
    cache = Path(args.cache) / commit

    names: set[str] = set()
    files_out: list[str] = []
    families_out: list[str] = []
    for family in config["families"]:
        folder, name = family["folder"], family["name"]
        if not NAME_RE.match(folder) or not NAME_RE.match(name) or len(name) > 40:
            raise SystemExit(f"bad folder or name: {folder} {name}")
        if name.lower() in names:
            raise SystemExit(f"duplicate name {name}")
        names.add(name.lower())
        print(f"{folder} -> {name}")
        metadata = fetch(base + f"{folder}/METADATA.pb", cache / folder / "METADATA.pb").read_text()
        display_name, fonts = parse_metadata(metadata)
        picked = pick_files(fonts, family.get("regular", 400))
        if len(picked) + 1 > MAX_FILES_PER_FAMILY:
            raise SystemExit(f"{folder}: too many files {picked}")

        first = len(files_out)
        total = 0
        for filename in picked + ["OFL.txt"]:
            local = fetch(base + f"{folder}/{urllib.parse.quote(filename)}", cache / folder / filename)
            size, sha = digest(local)
            total += size
            source = f"{folder}/{urllib.parse.quote(filename, safe='')}"
            saved = "OFL.txt" if filename == "OFL.txt" else save_name(filename)
            files_out.append(f"    {{{c_string(source)}, {c_string(saved)}, {size}u, {c_bytes(sha)}}},")
        scripts = ",".join(family["scripts"])
        description = family["description"]
        families_out.append(
            f"    {{{c_string(name)}, {c_string(description)}, {c_string(scripts)}, {first}, "
            f"{len(files_out) - first}{', true' if family.get('gothic') else ''}}},  // {display_name}, {total / 1048576:.1f} MB"
        )

    text = "\n".join(
        [
            "// Generated by scripts/generate-ttf-font-catalog.py from scripts/ttf-font-catalog.yaml. Do not edit.",
            "#pragma once",
            "",
            '#include "TtfFontCatalog.h"',
            "",
            "namespace ttf_catalog {",
            "",
            "// clang-format off",
            f"inline constexpr char COMMIT[] = {c_string(commit)};",
            "",
            "inline constexpr File FILES[] = {",
            *files_out,
            "};",
            "",
            "inline constexpr Family FAMILIES[] = {",
            *families_out,
            "};",
            "// clang-format on",
            "",
            "}  // namespace ttf_catalog",
            "",
        ]
    )
    OUTPUT.write_text(text)
    print(f"Wrote {OUTPUT.relative_to(ROOT)}: {len(families_out)} families, {len(files_out)} files")


if __name__ == "__main__":
    sys.exit(main())

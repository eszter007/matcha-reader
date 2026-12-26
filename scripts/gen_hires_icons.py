#!/usr/bin/env python3
"""Artwork at three times the size of Matcha's own icons, for boards with a UI scale.

Writes src/components/icons/matchaHiResIcons.h: the bitmaps, and the rows of the table in
hiResIcons.h that pair each one with its 1x icon. Run it from the repository root after one of
the manifests below, or an icon in EXTRA, has changed:

    python3 scripts/gen_hires_icons.py && ./bin/clang-format-fix -g

Needs rsvg-convert and Pillow. Each bitmap is compared with its 1x icon, so a wrong source or a
wrong direction stops the script.
"""

import io
import re
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from convert_icon import DERIVATIONS, pack_bits, parse_manifest, repack_bits, unpack_bits  # noqa: E402

ROOT = Path(__file__).resolve().parents[1]
ICONS = ROOT / "src/components/icons"
TABLER = ROOT / "assets/icons/tabler"
LUCIDE = ROOT / "freeink-sdk/libs/assets/Icons/lucide/icons"
OUT = ICONS / "matchaHiResIcons.h"
FACTOR = 3

# Manifest, SVG folder, sizes, drawn upright. gen_icons.py names its arrays icon_<alias>_<size>_bits.
MANIFESTS = [
    ("dictionaryIcons", TABLER, [24], False),
    ("eobIcons", TABLER, [32], False),
    ("panelIcons", TABLER, [32], False),
    ("tabBarIcons", TABLER, [32], False),
    ("readerDockIcons", TABLER, [24], True),
    ("readerDockToolIcons", TABLER, [32], True),
    ("clipActionIcons", ICONS, [32], True),
    ("libraryMenuIcons", LUCIDE, [24, 32], True),
    ("libraryMenuTablerIcons", TABLER, [24, 32], True),
    ("settingsTablerIcons", TABLER, [32, 20], True),
]
# Header, array, SVG, size, drawn upright.
EXTRA = [
    ("flame", "FlameIcon", TABLER / "flame.svg", 32, False),
    ("search32", "icon_search_32_bits", LUCIDE / "search.svg", 32, True),
    ("customListIcons", "icon_checkbox_on_32_bits", ICONS / "checkbox-on.svg", 32, True),
]


def render(svg, size, upright):
    from PIL import Image

    png = subprocess.run(["rsvg-convert", "-w", str(size), "-h", str(size), str(svg)], capture_output=True, check=True)
    image = Image.open(io.BytesIO(png.stdout)).convert("RGBA")
    page = Image.new("RGBA", image.size, (255, 255, 255, 255))
    page.paste(image, mask=image.split()[3])
    return page if upright else page.rotate(90, expand=True)


def array(header, name):
    match = re.search(r"\b%s\[\] = \{(.*?)\}" % re.escape(name), (ICONS / f"{header}.h").read_text(), re.S)
    return [int(v, 16) for v in re.findall(r"0x([0-9A-Fa-f]{2})", match.group(1))] if match else None


def differing_share(small, big, size):
    """Pixels of the 1x icon that the big one does not cover the same way, as a share of its ink."""
    wrong = ink = 0
    for y in range(size):
        for x in range(size):
            covered = sum(big[y * FACTOR + dy][x * FACTOR + dx] for dy in range(FACTOR) for dx in range(FACTOR))
            ink += small[y][x]
            wrong += (small[y][x] and covered == 0) or (not small[y][x] and covered == FACTOR * FACTOR)
    return wrong / max(ink, 1)


def icons():
    for manifest, folder, sizes, upright in MANIFESTS:
        for alias, source, op in parse_manifest(ICONS / f"{manifest}.manifest"):
            for size in sizes:
                names = [alias, f"icon_{re.sub('[^A-Za-z0-9]', '_', alias)}_{size}_bits"]
                name = next((n for n in names if array(manifest, n)), None)
                if name:
                    yield manifest, name, folder / f"{source}.svg", size, upright, op
    for header, name, svg, size, upright in EXTRA:
        yield header, name, svg, size, upright, ""


def main():
    arrays, rows, headers = [], [], []
    for header, name, svg, size, upright, op in icons():
        big = size * FACTOR
        # Rows are whole bytes: the bitmap is padded with white on the right.
        stride = (big + 7) // 8 * 8
        packed, _, _ = pack_bits(render(svg, big, upright))
        grid = [[0 if (packed[y * (stride // 8) + x // 8] >> (7 - x % 8)) & 1 else 1 for x in range(big)]
                for y in range(big)]
        if op:
            grid = DERIVATIONS[op](grid, big)
        for y in range(big):
            for x in range(big, stride):
                packed[y * (stride // 8) + x // 8] |= 1 << (7 - x % 8)
        if op:
            packed = repack_bits(grid, big)
        small_stride = (size + 7) // 8
        source = array(header, name)
        small = [[0 if (source[y * small_stride + x // 8] >> (7 - x % 8)) & 1 else 1 for x in range(size)]
                 for y in range(size)]
        share = differing_share(small, grid, size)
        if share > 0.12:
            sys.exit(f"{name}: {svg.name} does not match the 1x icon ({share:.0%} differs)")
        stem = name[: -len("_bits")] if name.endswith("_bits") else name
        body = ", ".join(f"0x{v:02X}" for v in packed)
        arrays.append(f"static const uint8_t {stem}_{big}px[] = {{{body}}};\n")
        rows.append(f"  {{{name}, {stem}_{big}px, {size}, {big}}}")
        if header not in headers:
            headers.append(header)
    OUT.write_text("#pragma once\n\n// Generated by scripts/gen_hires_icons.py. Do not edit.\n\n"
                   + "".join(f'#include "{h}.h"\n' for h in sorted(headers))
                   + "\n" + "\n".join(arrays)
                   + "\n// Rows for the table in hiResIcons.h.\n#define MATCHA_HIRES_ICONS \\\n"
                   + ", \\\n".join(rows) + "\n")
    print(f"{len(rows)} icons, {sum(a.count('0x') for a in arrays)} bytes")


if __name__ == "__main__":
    main()

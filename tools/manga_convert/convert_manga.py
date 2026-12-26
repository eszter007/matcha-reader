#!/usr/bin/env python3
"""Convert manga (image folder / CBZ / EPUB) into CrossPoint Reader format.

Replaces the Mokuro-based pipeline (tools/mokuro_convert/). Mokuro infers
panel boundaries by clustering OCR text-box positions, which only
approximates real panels and produces nothing for panels without text. This
tool instead:

  1. Detects actual panel RECTANGLES geometrically (white-gutter grid
     detection -- no ML model required).
  2. Reads the page's text: by default on this computer with PP-OCRv6_manga
     (Japanese and Chinese, see ppocr.py), or with --ocr gemini by sending each
     panel crop to Gemini (gemini-3.8-flash), which also translates it.
  3. Writes the same panels.idx/panels.dat binary format the device already
     reads, plus page images renamed to a canonical page_NNNN.<ext> sequence
     so the device's natural-sort-based page scan can never misorder pages
     (no dependency on a distributor's arbitrary source filenames).

Page images are copied as-is (JPG/PNG) -- the device renders them directly,
no BMP conversion needed.

Usage:
    # Text read on this computer (Japanese or Chinese; needs onnxruntime and numpy), the
    # default when no Gemini key is given:
    python3 convert_manga.py --input ./manga_pages/ --output-dir /path/to/sd/manga/Book/ --language ja

    # Text read and translated by Gemini, any language (the key is read at runtime, never embedded):
    python3 convert_manga.py --input ./manga_pages/ --output-dir ./out/ \\
        --gemini-key-file ./gemini.key
    # or: export GEMINI_API_KEY=$(cat ~/path/to/gemini.key)

    # Explicit page order, for sources whose filenames don't sort correctly
    # (one source filename per line, in the order pages should be read):
    python3 convert_manga.py --input ./manga_pages/ --output-dir ./out/ \\
        --page-order-file ./order.txt

    # A volume already OCR'd by Mokuro (vol1.mokuro beside its vol1/ image folder): its own
    # text is used, nothing is read again:
    python3 convert_manga.py --input ./Series/vol1.mokuro --output-dir ./out/

    # Skip text recognition entirely (panels only, no text/lookup data):
    python3 convert_manga.py --input ./manga_pages/ --output-dir ./out/ --no-ocr

Output: <output-dir>.matcha, one file holding everything below (see scripts/pack_matcha.py;
renamed to .zip it unzips back into the folder). With --legacy, the folder itself:
    page_0000.jpg, page_0001.jpg, ...   canonical, trivially-sortable page
                                         images (device scans these directly)
    panels/p<page>_<panel>.jpg          cropped panel images for panel-zoom, in their own
                                         subfolder so the book folder holds only page images:
                                         the device walks every entry of the book folder when
                                         opening a book, and a crop per panel dominated that
                                         scan (measured 6499ms for 2396 entries, of which 219
                                         were pages and 974 were crops). The firmware still
                                         reads the older flat layout, so books converted before
                                         this keep working -- re-convert to get the faster open.
    panels.idx / panels.dat             panel layout data
    meta.bin                            book title + author + language (auto-extracted
                                         from source, or set via --title/--author/--language)

Binary format (meta.bin):
    Header (8 bytes):
        uint32  version         (currently 1)
        uint16  titleLen        UTF-8 byte length of title
        uint16  authorLen       UTF-8 byte length of author
    char[]  title               UTF-8 title (titleLen bytes)
    char[]  author              UTF-8 author (authorLen bytes)
    Optional trailer (only present when a language or series is known):
        uint16  languageLen     UTF-8 byte length of language tag (0 when only the series is known)
        char[]  language        UTF-8 BCP-47/ISO-639 tag, e.g. "ja", "en"
    Optional series trailer (only present when a series is known), after the language trailer:
        uint16  seriesLen       UTF-8 byte length of series name
        char[]  series          UTF-8 series name
        float32 seriesIndex     volume number in the series, NaN when unknown

    The trailer is appended WITHOUT bumping the version: firmware predating it reads
    exactly the header + title + author and never looks further, so it ignores the extra
    bytes rather than rejecting the file. Newer firmware detects the trailer by checking
    whether any bytes remain after the author. Any future field must follow the same
    rule -- append only, never reorder or resize what comes before.

Binary format (panels.idx):
    Header:
        uint32  version         (currently 1)
        uint32  pageCount
    Per page (pageCount records, 12 bytes each):
        uint32  dataOffset      byte offset into panels.dat
        uint32  dataLength      byte length of this page's data
        uint16  imgWidth        source image width (pixels)
        uint16  imgHeight       source image height (pixels)

Binary format (panels.dat, per page at dataOffset):
    uint8   panelCount
    uint8   reserved
    Per panel (panelCount entries):
        uint16  x, y, w, h        panel bounding box (pixels)
        uint8   textCount         text blocks in this panel
        uint8   reserved
        uint16  translationLen    UTF-8 length of the panel's English translation
        bytes   translation[]     UTF-8 translation (translationLen bytes), empty if none
        -- v3 and later --
        uint16  cropX, cropY, cropW, cropH
                                  the page region the panel's crop image shows (the panel
                                  plus its margin), so a point on a zoomed panel can be
                                  mapped back to page coordinates
        Per text block (textCount entries):
            uint16  x, y, w, h    text block bounding box (pixels)
            uint16  textLen       UTF-8 text length
            bytes   text[]        UTF-8 text (textLen bytes, not null-terminated)
            -- v3 and later --
            uint8   lineCount     printed lines (columns, for vertical text) in the block;
                                  0 when the OCR gave no usable line geometry
            uint8   flags         bit 0: vertical (lines are columns, read top to bottom)
            Per line (lineCount entries), in reading order -- line i is the i-th
            '\n'-separated segment of text[]:
                uint16  x, y, w, h  the line's own bounding box (pixels)

Line boxes let the device find the word under a finger: within a printed line, manga
lettering advances one cell per character (an upright run such as "360" or "!!" sharing
one cell), so a point along the line maps to a character of the block text.
"""

from __future__ import annotations

import argparse
import base64
import json
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import time
import zipfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

FORMAT_VERSION = 3  # v2: per-panel translation string. v3: per-block line boxes + flags

# Panel crops go in this subfolder of --output-dir. Must match MangaReaderActivity's
# PANEL_CROP_SUBDIR; see the Output section above for why they are not loose in the book folder.
PANEL_CROP_SUBDIR = "panels"

IDX_HEADER = "<II"  # version(4) + pageCount(4) = 8 bytes
IDX_RECORD = "<IIHH"  # dataOffset(4) + dataLength(4) + imgWidth(2) + imgHeight(2) = 12 bytes
PANEL_BOX = "<HHHHBBH"  # x(2)+y(2)+w(2)+h(2)+textCount(1)+pad(1)+translationLen(2) = 12 bytes
TEXT_BLOCK = "<HHHHH"  # x(2) + y(2) + w(2) + h(2) + textLen(2) = 10 bytes
LINE_HEADER = "<BB"  # lineCount(1) + flags(1)
LINE_BOX = "<HHHH"  # x(2) + y(2) + w(2) + h(2) = 8 bytes
LINE_FLAG_VERTICAL = 0x01
CROP_BOX = "<HHHH"  # cropX(2) + cropY(2) + cropW(2) + cropH(2) = 8 bytes

TOC_FORMAT_VERSION = 1
TOC_HEADER = "<II"  # version(4) + entryCount(4) = 8 bytes
TOC_ENTRY_HEADER = "<IH"  # pageIndex(4) + titleLen(2) = 6 bytes

IMAGE_EXTS = {".jpg", ".jpeg", ".png", ".webp", ".avif", ".bmp"}

GEMINI_MODEL = "gemini-3.8-flash"
OCR_ENGINES = ("builtin", "gemini", "none")
GEMINI_URL = f"https://generativelanguage.googleapis.com/v1beta/models/{GEMINI_MODEL}:generateContent"

# Language the panel translations are produced in. The device shows them alongside the
# original text as a reading aid, so a panel already in this language gets no translation.
TRANSLATION_TARGET = "English"

# Names for the --language tag, used to tell the OCR model what it is looking at. Only the
# primary subtag is looked up ("zh-Hant" -> "zh"), and an unlisted tag just yields a prompt
# that doesn't name a language, which reads fine and still works.
OCR_LANGUAGE_NAMES = {
    "ja": "Japanese", "en": "English", "de": "German", "fr": "French", "es": "Spanish",
    "it": "Italian", "pt": "Portuguese", "nl": "Dutch", "sv": "Swedish", "fi": "Finnish",
    "da": "Danish", "no": "Norwegian", "pl": "Polish", "cs": "Czech", "hu": "Hungarian",
    "ru": "Russian", "uk": "Ukrainian", "tr": "Turkish", "ko": "Korean", "zh": "Chinese",
    "ar": "Arabic", "he": "Hebrew", "th": "Thai", "vi": "Vietnamese", "id": "Indonesian",
}

PANEL_OCR_PROMPT_TEMPLATE = """This image is a single panel cropped from {page_desc}.
List every piece of text/dialogue visible in this panel, in the order a
reader would read them ({reading_order}). {translation_instruction}

Also give every printed line inside each block separately -- for vertical text
each column is one line -- with its own tight box around just that line's
glyphs. Exclude furigana (small reading aids beside kanji) from text and boxes.

Return ONLY a JSON object, no other text:
{{"blocks": [{{"text": "<the {text_desc}, its lines joined by \\n>",
             "bbox_2d": [ymin, xmin, ymax, xmax],
             "vertical": <true if the lines are vertical columns>,
             "lines": [{{"text": "<one printed line>",
                        "bbox_2d": [ymin, xmin, ymax, xmax]}}, ...]}}, ...],
 "translation": {translation_field}}}

bbox_2d is each text region's bounding box normalized to a 0-1000 scale
(0,0 = top-left of the panel image, 1000,1000 = bottom-right). If you
cannot determine a precise box, omit bbox_2d for that entry.
If there is no text in the panel, return {{"blocks": [], "translation": ""}}."""


def build_panel_ocr_prompt(language: str = "", rtl: bool = True) -> str:
    """The OCR prompt for a book in `language`, read right-to-left or not.

    Telling the model which language to expect matters: asked for "the Japanese text",
    it will hallucinate Japanese out of a German speech bubble rather than transcribe
    what is there. A book already in the translation target gets no translation asked
    for at all -- the device shows translations as a reading aid, and "Oh no!" rendered
    into English is noise.

    An unknown language yields a prompt that names none, which the model handles fine.
    Reading order follows the panel order (--ltr), not the language: it is a property of
    the layout, and the same language appears in books of both conventions.
    """
    primary = language.strip().lower().replace("_", "-").partition("-")[0]
    name = OCR_LANGUAGE_NAMES.get(primary, "")
    # "manga" only for Japanese (and for an unset language, where right-to-left panel order
    # is the strong hint). Chinese and Korean comics are manhua and manhwa; calling them manga
    # tells the model something false about the page for no gain.
    if primary == "ja":
        page_desc = "a Japanese manga page"
    elif not primary and rtl:
        page_desc = "a manga page"
    elif name:
        page_desc = f"a comic page in {name}"
    else:
        page_desc = "a comic page"

    reading_order = "top-to-bottom, right-to-left" if rtl else "left-to-right, top-to-bottom"
    text_desc = f"{name} text" if name else "text exactly as it appears"

    if name == TRANSLATION_TARGET:
        # Nothing to translate -- say so explicitly, or the model invents a paraphrase.
        translation_instruction = (
            f"The text is already in {TRANSLATION_TARGET}, so no translation is needed."
        )
        translation_field = '""'
    else:
        target_phrase = f"a {name} comic" if name else "this comic"
        translation_instruction = (
            f"Then give\na single natural {TRANSLATION_TARGET} translation of all of it combined, in the same\n"
            f"reading order, as it would read in an {TRANSLATION_TARGET} localization of {target_phrase}."
        )
        translation_field = (
            f'"<natural {TRANSLATION_TARGET} translation of all the panel\'s text combined, in reading order>"'
        )

    return PANEL_OCR_PROMPT_TEMPLATE.format(
        page_desc=page_desc,
        reading_order=reading_order,
        translation_instruction=translation_instruction,
        text_desc=text_desc,
        translation_field=translation_field,
    )


# ── Page collection / ordering ───────────────────────────────────


def is_image(path: str) -> bool:
    return Path(path).suffix.lower() in IMAGE_EXTS


def _natural_sort_key(path: str):
    """Natural sort key matching FsHelpers::sortFileList() on the device.

    Case-insensitive; numeric substrings compared by integer value.

    Cover and copyright pages are pinned to the very front (positions 0
    and 1) regardless of their filename digits, since digital manga
    exports commonly use a distributor product-code prefix (a long
    unbroken digit blob, NOT a page-sequence number) that pure natural
    sort pushes to the very end. Standard book structure is always:
    cover first, copyright second, then all other content.
    """
    name = os.path.basename(path)
    lower = name.lower()
    if 'cover' in lower:
        return [(-2, 0, '')]
    if 'copyright' in lower:
        return [(-1, 0, '')]
    # Built from the WHOLE path given, not just the basename: archives that put each
    # chapter in its own folder restart page numbering inside it, so "ch01/001.jpg" and
    # "ch08/001.jpg" share a basename and sorting on that interleaves the chapters.
    # Callers pass a path relative to the extraction root, which for a flat book is
    # exactly the basename -- so nothing changes for those.
    parts: list[tuple] = []
    i = 0
    while i < len(path):
        if path[i].isdigit():
            j = i
            while j < len(path) and path[j].isdigit():
                j += 1
            num_str = path[i:j].lstrip("0") or ""
            parts.append((0, len(num_str), num_str))
            i = j
        else:
            parts.append((1, 0, path[i].lower()))
            i += 1
    return parts


def _safe_archive_path(name: str) -> str | None:
    """An archive member's path as a relative POSIX path, or None if it escapes.

    Preserving the archive's folder structure means the member name now reaches the
    filesystem, so absolute paths and ".." components have to be rejected here (zip
    slip). The old basename-only extraction was inherently safe and needed no check.
    """
    norm = name.replace("\\", "/")
    if norm.startswith("/") or (len(norm) > 1 and norm[1] == ":"):
        return None
    parts = []
    for seg in norm.split("/"):
        if seg in ("", "."):
            continue
        if seg == "..":
            return None
        parts.append(seg)
    return "/".join(parts) if parts else None


def _sort_path(img: str, root: str | None) -> str:
    """The path to sort an image by: relative to its extraction root, POSIX separators.

    For a flat book this is just the basename, so ordering is unchanged; for a
    chapter-foldered one it keeps the folder in the key, which is what puts ch01's
    pages before ch02's.
    """
    if root:
        try:
            rel = os.path.relpath(img, root)
        except ValueError:
            rel = os.path.basename(img)
        if not rel.startswith(".."):
            return rel.replace(os.sep, "/")
    return os.path.basename(img)


# ── Mokuro input ─────────────────────────────────────────────────


def load_mokuro(mokuro_path: str) -> dict:
    """Read a Mokuro volume: the .mokuro JSON and the image folder beside it.

    Mokuro (https://github.com/kha-white/mokuro) writes <volume>.mokuro next to the <volume>/
    folder of page images. Pages are listed in reading order, each with its text blocks in
    the source image's pixels: a block box, a vertical flag, and one quad and one string per
    printed line. Returns {"title", "volume", "pages": [{"path", "width", "height", "blocks"}]}.
    """
    p = Path(mokuro_path)
    with open(p, "r", encoding="utf-8") as f:
        data = json.load(f)
    pages = data.get("pages")
    if not isinstance(pages, list) or not pages:
        print(f"Error: {p} lists no pages", file=sys.stderr)
        sys.exit(1)
    # <volume>/ beside <volume>.mokuro; some mokuro setups write <volume>.mo.mokuro for the same folder.
    stem = p.name[: -len(".mokuro")]
    candidates = [p.parent / stem] + ([p.parent / stem[: -len(".mo")]] if stem.endswith(".mo") else [])
    image_dir = next((d for d in candidates if d.is_dir()), candidates[0])
    if not image_dir.is_dir():
        print(f"Error: Mokuro image folder not found: {image_dir} (it must sit next to {p.name})", file=sys.stderr)
        sys.exit(1)
    out = []
    for page in pages:
        rel = page.get("img_path", "")
        path = image_dir / rel
        if not rel or not path.is_file():
            print(f"Warning: page image {rel!r} not found in {image_dir}, skipped", file=sys.stderr)
            continue
        out.append({
            "path": str(path),
            "width": int(page.get("img_width") or 0),
            "height": int(page.get("img_height") or 0),
            "blocks": page.get("blocks") or [],
        })
    if not out:
        print(f"Error: none of the pages in {p} were found in {image_dir}", file=sys.stderr)
        sys.exit(1)
    return {"title": str(data.get("title") or ""), "volume": str(data.get("volume") or p.stem), "pages": out}


def mokuro_text_blocks(blocks: list, to_page) -> list[dict]:
    """Mokuro blocks as this tool's text blocks, mapped into output page space by `to_page`.

    `to_page(x, y)` maps a source-image point to the written page. A block keeps its line
    boxes only when every line has a quad and some text, as block_lines_from_ocr() requires.
    """
    result = []
    for block in blocks:
        raw_lines = block.get("lines") or []
        texts = [str(t).replace("\n", "").strip() for t in raw_lines]
        if not any(texts):
            continue
        box = block.get("box") or []
        if len(box) != 4:
            continue
        x1, y1 = to_page(box[0], box[1])
        x2, y2 = to_page(box[2], box[3])
        lines = []
        quads = block.get("lines_coords") or []
        if len(quads) == len(texts) and all(texts):
            for quad in quads:
                xs = [pt[0] for pt in quad]
                ys = [pt[1] for pt in quad]
                lx1, ly1 = to_page(min(xs), min(ys))
                lx2, ly2 = to_page(max(xs), max(ys))
                if lx2 <= lx1 or ly2 <= ly1:
                    lines = []
                    break
                lines.append([lx1, ly1, lx2, ly2])
        text = "\n".join(t for t in texts if t) if lines else "".join(texts)
        result.append({"box": [x1, y1, x2, y2], "text": text, "lines": lines[:255],
                       "vertical": bool(block.get("vertical"))})
    return result


def assign_blocks_to_panels(blocks: list[dict], panels: list[list[int]]) -> list[list[dict]]:
    """Give each text block to the panel holding its centre, else the one it overlaps most,
    else the nearest. Blocks keep their Mokuro order within a panel."""
    owned = [[] for _ in panels]
    if not panels:
        return owned
    for b in blocks:
        bx1, by1, bx2, by2 = b["box"]
        cx, cy = (bx1 + bx2) / 2, (by1 + by2) / 2
        best = None
        for i, (x1, y1, x2, y2) in enumerate(panels):
            if x1 <= cx < x2 and y1 <= cy < y2:
                best = i
                break
        if best is None:
            overlaps = [_overlap_area(b["box"], p) for p in panels]
            if max(overlaps) > 0:
                best = overlaps.index(max(overlaps))
            else:
                best = min(range(len(panels)), key=lambda i: (
                    ((panels[i][0] + panels[i][2]) / 2 - cx) ** 2 + ((panels[i][1] + panels[i][3]) / 2 - cy) ** 2))
        owned[best].append(b)
    return owned


def collect_pages(input_path: str, work_dir: str, page_order_file: str | None) -> list[str]:
    """Return an ordered list of source page image paths."""
    p = Path(input_path)

    sort_root: str | None = None

    if p.suffix.lower() == ".mokuro":
        # The .mokuro file already lists the pages in reading order.
        return [page["path"] for page in load_mokuro(str(p))["pages"]]

    if p.is_dir():
        # Recursive: a folder of chapter subfolders used to yield nothing at all.
        images = [str(f) for f in p.rglob("*") if f.is_file() and is_image(str(f))]
        sort_root = str(p)
    elif p.suffix.lower() in (".cbz", ".zip"):
        extract_dir = os.path.join(work_dir, "extracted")
        os.makedirs(extract_dir, exist_ok=True)
        # The archive's folders are preserved. Extracting everything into one directory
        # by basename silently dropped pages: a chapter-foldered book repeats 001.jpg in
        # every chapter, so each one overwrote the last and only the final chapter's
        # numbering survived, interleaved into what reads as jumbled chapters.
        with zipfile.ZipFile(str(p), "r") as zf:
            for info in zf.infolist():
                if info.is_dir() or not is_image(info.filename):
                    continue
                rel = _safe_archive_path(info.filename)
                if rel is None:
                    print(f"Warning: skipping unsafe archive path {info.filename!r}", file=sys.stderr)
                    continue
                target = os.path.join(extract_dir, *rel.split("/"))
                os.makedirs(os.path.dirname(target), exist_ok=True)
                with zf.open(info) as src, open(target, "wb") as dst:
                    shutil.copyfileobj(src, dst)
        images = [str(f) for f in Path(extract_dir).rglob("*") if f.is_file() and is_image(str(f))]
        sort_root = extract_dir
    elif p.suffix.lower() == ".epub":
        images = _extract_epub_pages(str(p), work_dir)
        sort_root = os.path.join(work_dir, "epub_extracted")
    elif p.suffix.lower() == ".pdf":
        images = _extract_pdf_pages(str(p), work_dir)
        sort_root = os.path.dirname(images[0]) if images else None
    else:
        print(f"Error: unsupported input: {p}", file=sys.stderr)
        sys.exit(1)

    if not images:
        print(f"Error: no image files found in {p}", file=sys.stderr)
        sys.exit(1)

    if page_order_file:
        with open(page_order_file, "r", encoding="utf-8") as f:
            order_names = [line.strip() for line in f if line.strip()]
        # Listed by path relative to the archive root, so a chapter-foldered book can
        # name "ch01/001.jpg". A bare basename still works when it is unambiguous.
        by_rel = {_sort_path(img, sort_root): img for img in images}
        base_counts: dict[str, int] = {}
        for img in images:
            base_counts[os.path.basename(img)] = base_counts.get(os.path.basename(img), 0) + 1
        by_base = {os.path.basename(img): img for img in images
                   if base_counts[os.path.basename(img)] == 1}
        ordered = []
        used = set()
        for name in order_names:
            key = name.replace(os.sep, "/")
            img = by_rel.get(key) or by_base.get(key)
            if img is None:
                print(f"Warning: {name} from --page-order-file not found among extracted images", file=sys.stderr)
                continue
            ordered.append(img)
            used.add(img)
        missing = [img for img in images if img not in used]
        if missing:
            print(f"Warning: {len(missing)} images not listed in --page-order-file are dropped", file=sys.stderr)
        return ordered

    images.sort(key=lambda img: _natural_sort_key(_sort_path(img, sort_root)))
    return images


def _extract_epub_pages(epub_path: str, work_dir: str) -> list[str]:
    """Extract page images from an EPUB in true spine reading order."""
    extract_dir = os.path.join(work_dir, "epub_extracted")
    os.makedirs(extract_dir, exist_ok=True)

    with zipfile.ZipFile(epub_path, "r") as zf:
        container = zf.read("META-INF/container.xml").decode("utf-8")
        m = re.search(r'full-path="([^"]+)"', container)
        if not m:
            print("Error: could not find OPF in EPUB container.xml", file=sys.stderr)
            sys.exit(1)
        opf_path = m.group(1)
        opf_dir = os.path.dirname(opf_path)
        opf = zf.read(opf_path).decode("utf-8")

        manifest = dict(re.findall(r'<item[^>]*id="([^"]+)"[^>]*href="([^"]+)"', opf))
        # href may appear before id -- also try the reverse attribute order
        manifest.update(dict((b, a) for a, b in re.findall(r'<item[^>]*href="([^"]+)"[^>]*id="([^"]+)"', opf)))
        spine_ids = re.findall(r'<itemref[^>]*idref="([^"]+)"', opf)

        images = []
        spine_map = []  # (extracted_basename, spine_item_href) -- for TOC resolution
        for idx, item_id in enumerate(spine_ids):
            href = manifest.get(item_id)
            if not href:
                continue
            full_href = os.path.normpath(os.path.join(opf_dir, href)) if opf_dir else href
            full_href = full_href.replace(os.sep, "/")
            if is_image(full_href):
                src_in_zip = full_href
            else:
                # Spine item is an XHTML wrapper page -- find the embedded image.
                try:
                    xhtml = zf.read(full_href).decode("utf-8", "ignore")
                except KeyError:
                    continue
                # Take the first src-like attribute that is an IMAGE. Kobo-processed EPUBs
                # inject <script src=".../kobo.js"> (and style links) BEFORE the page's <img>,
                # so grabbing the first src outright extracted kobo.js as the "page image" and
                # the conversion died on an unidentifiable image.
                xhtml_dir = os.path.dirname(full_href)
                src_in_zip = None
                for attr_m in re.finditer(r'(?:src|xlink:href)="([^"]+)"', xhtml):
                    # hrefs may carry a fragment/query ("page.jpg#frag"); strip both
                    # so the extension check and the zip lookup see the real path.
                    candidate = attr_m.group(1).split("#", 1)[0].split("?", 1)[0]
                    if not candidate or not is_image(candidate):
                        continue
                    # Only accept a candidate that resolves to a real ZIP member, so a
                    # missing/external image href falls through to the next candidate
                    # instead of dropping the whole spine page.
                    resolved = os.path.normpath(os.path.join(xhtml_dir, candidate)).replace(os.sep, "/")
                    try:
                        zf.getinfo(resolved)
                    except KeyError:
                        continue
                    src_in_zip = resolved
                    break
                if not src_in_zip:
                    continue

            try:
                data = zf.read(src_in_zip)
            except KeyError:
                print(f"Warning: image not found in EPUB: {src_in_zip}", file=sys.stderr)
                continue
            target_basename = f"spine_{idx:04d}_{os.path.basename(src_in_zip)}"
            # TOC entries reference the SPINE item's own href (the XHTML
            # wrapper, when there is one) -- record that, not the resolved
            # embedded-image href, so _extract_epub_native_toc can match.
            spine_map.append((target_basename, full_href))
            target = os.path.join(extract_dir, target_basename)
            with open(target, "wb") as f:
                f.write(data)
            images.append(target)

        # Sidecar map for _extract_epub_native_toc to resolve TOC hrefs
        # against extracted filenames without changing this function's
        # return type (still a plain list of image paths).
        with open(os.path.join(extract_dir, "_spine_map.tsv"), "w", encoding="utf-8") as f:
            for basename, spine_href in spine_map:
                f.write(f"{basename}\t{spine_href}\n")

    return images


# ── Webtoon / manhwa re-pagination ──────────────────────────────
#
# A webtoon is one continuous vertical strip. Distributors ship it pre-sliced into
# fixed-height tiles, and those cuts land wherever the slicer's counter happened to
# reach -- straight through a face as often as not. Treating a tile as a page inherits
# every one of those cuts, so the strip is reassembled and re-cut at its own gutters.

WEBTOON_BLANK_LEVEL = 244  # a row this bright across its width is gutter, not art
WEBTOON_MIN_GUTTER = 10  # px; shorter blank runs are spacing inside a panel
WEBTOON_MIN_PAGE_FRAC = 0.45  # never cut earlier than this fraction of a full screen


def _blank_rows(img, sample_step: int = 8) -> list[bool]:
    """Which rows of img are blank across their full width."""
    gray = img.convert("L")
    px = gray.load()
    xs = range(0, gray.width, sample_step)
    return [all(px[x, y] > WEBTOON_BLANK_LEVEL for x in xs) for y in range(gray.height)]


def _webtoon_cut_points(rows: list[bool], page_h: int) -> list[int]:
    """Cut offsets for a strip whose blank rows are `rows`, one screenful apart.

    Walks down the strip taking the LAST gutter that falls within a screen's reach,
    so a page ends on a panel break wherever the art allows one. A stretch of art
    taller than the screen has no gutter to find and is cut at the screen height --
    unavoidable, and better than shrinking the page until the whole run fits.
    """
    height = len(rows)
    cuts = [0]
    y = 0
    while height - y > page_h:
        lo, hi = y + int(page_h * WEBTOON_MIN_PAGE_FRAC), y + page_h
        best = None
        run_start = None
        for i in range(lo, hi):
            if rows[i] and run_start is None:
                run_start = i
            elif not rows[i] and run_start is not None:
                if i - run_start >= WEBTOON_MIN_GUTTER:
                    best = (run_start + i) // 2
                run_start = None
        # A gutter still open at the window's end reaches past it: cut at the edge,
        # which is inside that gutter and so still a clean break.
        if run_start is not None and hi - run_start >= WEBTOON_MIN_GUTTER:
            best = hi
        y = best if best is not None else hi
        cuts.append(y)
    cuts.append(height)
    return cuts


def assemble_webtoon_pages(paths: list[str], work_dir: str, target) -> list[str]:
    """Re-cut a pre-sliced webtoon into screen-shaped pages at its own gutters.

    Returns paths to the new page images, in reading order. Tiles are scaled to the
    most common width first, since a chapter's title banner often arrives at another
    size and would otherwise offset every row below it.

    ponytail: holds only the tiles overlapping the page being written, so peak memory
    is a screenful rather than the whole strip; the row profile for a 50,000px chapter
    is ~50KB of bools. A second decode pass is the price. Cache the decoded tiles if
    conversion time ever matters more than memory.
    """
    from PIL import Image

    out_dir = os.path.join(work_dir, "webtoon_pages")
    os.makedirs(out_dir, exist_ok=True)

    widths: dict[int, int] = {}
    for p in paths:
        with Image.open(p) as im:
            widths[im.width] = widths.get(im.width, 0) + 1
    width = max(widths, key=lambda w: widths[w])

    def load(idx: int):
        img = normalize_for_output(Image.open(paths[idx]))
        if img.width != width:
            img = img.resize((width, max(1, round(img.height * width / img.width))), Image.LANCZOS)
        return img

    # Pass 1: row profile and tile offsets, one tile in memory at a time.
    rows: list[bool] = []
    offsets = []
    for idx in range(len(paths)):
        img = load(idx)
        offsets.append((len(rows), img.height))
        rows.extend(_blank_rows(img))
        img.close()

    tw, th = target if target else DEVICE_TARGETS["x4"]
    page_h = max(1, round(width * th / tw))
    cuts = _webtoon_cut_points(rows, page_h)

    # Pass 2: paste each page from the tiles it spans.
    out_paths = []
    cache: dict[int, object] = {}
    for n in range(len(cuts) - 1):
        top, bottom = cuts[n], cuts[n + 1]
        # Blank rows at a page's head are the tail of the gutter it was cut from; keeping
        # them would open every page with a band of empty paper.
        while top < bottom and rows[top]:
            top += 1
        if top >= bottom:
            continue
        page = Image.new("RGB", (width, bottom - top), (255, 255, 255))
        for idx, (start, height) in enumerate(offsets):
            if start >= bottom or start + height <= top:
                continue
            if idx not in cache:
                cache[idx] = load(idx)
            page.paste(cache[idx], (0, start - top))
        for idx in [i for i in cache if offsets[i][0] + offsets[i][1] <= bottom]:
            cache.pop(idx).close()
        out = os.path.join(out_dir, f"webtoon_{len(out_paths):04d}.png")
        page.save(out, "PNG")
        page.close()
        out_paths.append(out)

    for img in cache.values():
        img.close()

    snapped = sum(1 for c in cuts[1:-1] if rows[c - 1] or rows[min(c, len(rows) - 1)])
    print(f"Webtoon: {len(paths)} tiles ({len(rows)}px tall) re-cut into {len(out_paths)} pages "
          f"of up to {page_h}px, {snapped} of {max(0, len(cuts) - 2)} cuts landing in a gutter")
    return out_paths


def detect_webtoon_panels(img) -> list[list[int]]:
    """Panels of a re-cut webtoon page: the art blocks between its gutters.

    A webtoon is a single column, so a panel is a band of full-width rows with blank
    rows above and below it. That is exactly what the format guarantees, and it needs
    no model -- the manga panel detector looks for bordered rectangles in a grid and
    has nothing to find here. Returns the whole page when it has no internal gutter.
    """
    rows = _blank_rows(img)
    blocks = []
    start = None
    for y, blank in enumerate(rows):
        if not blank and start is None:
            start = y
        elif blank and start is not None:
            blocks.append((start, y))
            start = None
    if start is not None:
        blocks.append((start, len(rows)))
    # Blocks under a gutter's height are stray specks, not panels: fold them into the
    # block above so no artwork is left out of every panel.
    merged: list[list[int]] = []
    for top, bottom in blocks:
        if merged and (top - merged[-1][1] < WEBTOON_MIN_GUTTER or bottom - top < WEBTOON_MIN_GUTTER):
            merged[-1][1] = bottom
        else:
            merged.append([top, bottom])
    if not merged:
        return [[0, 0, img.width, img.height]]
    return [[0, top, img.width, bottom] for top, bottom in merged]


def _extract_pdf_pages(pdf_path: str, work_dir: str) -> list[str]:
    """Rasterize each PDF page to a PNG, in document order (page 1 first)."""
    try:
        import fitz  # PyMuPDF
    except ImportError:
        print(
            "Error: PDF input requires PyMuPDF. Run: pip install pymupdf",
            file=sys.stderr,
        )
        sys.exit(1)

    extract_dir = os.path.join(work_dir, "pdf_extracted")
    os.makedirs(extract_dir, exist_ok=True)

    images = []
    doc = fitz.open(pdf_path)
    try:
        # 2x zoom for reasonable resolution -- most manga PDFs embed pages
        # around 72-150 DPI; this brings them closer to typical e-ink
        # screen resolution without an excessive file size.
        matrix = fitz.Matrix(2, 2)
        for i, page in enumerate(doc):
            pix = page.get_pixmap(matrix=matrix)
            target = os.path.join(extract_dir, f"pdfpage_{i:04d}.png")
            pix.save(target)
            images.append(target)
    finally:
        doc.close()

    return images


# ── Panel detection ────────────────────────────────────────────
#
# Primary: a YOLO26-nano model fine-tuned on Manga109-s for panel/text
# detection (leoxs22/manga-panel-detector-yolo26n, mAP50 0.985 for panels).
# Falls back to a pure-Pillow white-gutter grid heuristic if `ultralytics`
# isn't installed, so this tool still runs with zero extra dependencies
# when ML deps aren't available -- just with lower detection quality.

_YOLO_MODEL = None
_YOLO_REPO = "leoxs22/manga-panel-detector-yolo26n"
_YOLO_FILENAME = "manga_panel_detector_fp32.pt"


def _load_yolo_model():
    global _YOLO_MODEL
    if _YOLO_MODEL is not None:
        return _YOLO_MODEL
    try:
        from huggingface_hub import hf_hub_download
        from ultralytics import YOLO
    except ImportError:
        return None
    try:
        weights_path = hf_hub_download(repo_id=_YOLO_REPO, filename=_YOLO_FILENAME)
        _YOLO_MODEL = YOLO(weights_path)
    except Exception as e:
        print(f"Warning: could not load YOLO panel detector ({e}); falling back to grid heuristic", file=sys.stderr)
        _YOLO_MODEL = False
    return _YOLO_MODEL if _YOLO_MODEL else None


def _box_area(b: list[int]) -> int:
    return max(0, b[2] - b[0]) * max(0, b[3] - b[1])


def _overlap_area(a: list[int], b: list[int]) -> int:
    ox1, oy1 = max(a[0], b[0]), max(a[1], b[1])
    ox2, oy2 = min(a[2], b[2]), min(a[3], b[3])
    return max(0, ox2 - ox1) * max(0, oy2 - oy1)


def _union_box(a: list[int], b: list[int]) -> list[int]:
    return [min(a[0], b[0]), min(a[1], b[1]), max(a[2], b[2]), max(a[3], b[3])]


def _dedupe_boxes(boxes_with_conf: list[tuple], overlap_thresh: float = 0.6) -> list[list[int]]:
    """Collapse boxes that substantially overlap into their union.

    The detector sometimes emits two overlapping boxes for the same panel
    region at different confidences/scales. Simply dropping the
    lower-confidence one can lose real page coverage when that box was
    actually larger and extended into area the kept box didn't cover (e.g.
    a small high-confidence box fully inside a larger, lower-confidence
    one that also reaches further) -- merging into the bounding union
    keeps all detected panel area while still collapsing the duplicate.

    Overlap is measured relative to the SMALLER of the two boxes so
    containment is caught regardless of which box gets processed first.
    """
    ordered = sorted(boxes_with_conf, key=lambda bc: -bc[1])
    kept: list[list[int]] = []
    for box, _conf in ordered:
        area = _box_area(box)
        if area == 0:
            continue
        merged_into = None
        for i, k in enumerate(kept):
            k_area = _box_area(k)
            if k_area > 0 and _overlap_area(box, k) / min(area, k_area) > overlap_thresh:
                merged_into = i
                break
        if merged_into is not None:
            kept[merged_into] = _union_box(kept[merged_into], box)
        else:
            kept.append(box)
    return kept


def is_full_page_panel(box: list[int], page_w: int, page_h: int, threshold: float = 0.95) -> bool:
    """True when the panel covers almost the entire page in both dimensions,
    making a pre-cropped panel image essentially identical to the full page.
    No panel-crop file is generated for these -- the renderer falls back to
    full-page display, which is already identical, avoiding a redundant file."""
    w = max(1, box[2] - box[0])
    h = max(1, box[3] - box[1])
    return (w / max(1, page_w)) >= threshold and (h / max(1, page_h)) >= threshold




def is_sliver_panel(box: list[int], page_w: int, page_h: int) -> bool:
    """True for degenerate detections: a thin strip cropped from a panel
    edge/corner rather than a real panel. These are small relative to the
    page AND extremely elongated -- a legitimate small reaction-shot panel
    is usually close to square, while a false detection from a border line
    or torn-off panel edge is a long thin sliver."""
    w = max(1, box[2] - box[0])
    h = max(1, box[3] - box[1])
    area_frac = (w * h) / max(1, page_w * page_h)
    aspect = max(w / h, h / w)
    return area_frac < 0.025 and aspect > 4.0


# Fraction of a text box's area that must fall inside a panel before that panel
# is grown to cover it. A bubble straddling a gutter belongs to whichever panel
# holds most of it; anything below this is page furniture (page numbers, credits,
# a caption sitting in the margin) that no panel should be stretched to reach.
TEXT_OWNERSHIP_MIN_FRAC = 0.25

# Breathing room added around a text box before a panel is grown over it, as a
# fraction of the page's short side (with a floor for thumbnail-sized scans).
# The detector boxes the GLYPHS, not the balloon holding them: unioning on the
# bare box lands the crop edge on the bubble's own outline, which reads as a
# second cut. Measured on a 1024px-wide page, the drawn caption border sits
# 12-18px outside the detected text, so 2% clears it and leaves a visible gap.
TEXT_PAD_FRAC_OF_PAGE = 0.02
TEXT_PAD_MIN = 6


def text_pad_px(page_w: int, page_h: int) -> int:
    """Padding to put around a text box before growing a panel over it. Scaled
    to the page so it behaves the same on a 290px thumbnail and a 2000px scan."""
    return max(TEXT_PAD_MIN, round(min(page_w, page_h) * TEXT_PAD_FRAC_OF_PAGE))


def expand_panels_over_text(panels: list[list[int]], texts: list[list[int]], page_w: int,
                            page_h: int) -> list[list[int]]:
    """Grow each panel box to cover the speech bubbles and caption boxes that
    belong to it.

    Manga bubbles routinely overhang the frame they are spoken in -- they are
    drawn on top of the border, or pushed out into the gutter. Cropping on the
    detected frame rectangle alone slices the text off mid-word, which is exactly
    what panel zoom must not do. Each text box is assigned to the panel it
    overlaps most and that panel's box is unioned with it.

    Ownership is decided against the ORIGINAL panel boxes, so one panel's growth
    can never make it the owner of the next panel's bubbles. Ownership also uses
    the bare text box, so the padding can never drag in a bubble that would
    otherwise belong to a neighbour.
    """
    if not texts:
        return panels

    pad = text_pad_px(page_w, page_h)
    expanded = [list(p) for p in panels]
    for text in texts:
        text_area = _box_area(text)
        if text_area <= 0:
            continue
        owner, best_overlap = -1, 0
        for i, panel in enumerate(panels):
            overlap = _overlap_area(panel, text)
            if overlap > best_overlap:
                owner, best_overlap = i, overlap
        if owner < 0 or best_overlap < text_area * TEXT_OWNERSHIP_MIN_FRAC:
            continue
        # Grow only on the sides the bubble actually breaches, and clear it by
        # `pad` when doing so. A bubble sitting just inside the border must not
        # push the crop out into the gutter.
        base, box = panels[owner], expanded[owner]
        if text[0] < base[0]:
            box[0] = min(box[0], text[0] - pad)
        if text[1] < base[1]:
            box[1] = min(box[1], text[1] - pad)
        if text[2] > base[2]:
            box[2] = max(box[2], text[2] + pad)
        if text[3] > base[3]:
            box[3] = max(box[3], text[3] + pad)

    for box in expanded:
        box[0] = max(0, box[0])
        box[1] = max(0, box[1])
        box[2] = min(page_w, box[2])
        box[3] = min(page_h, box[3])
    return expanded


# Confidence floor the panel model is queried at. Detections between this and
# the caller's `conf` are corroboration only, never panels in their own right.
PANEL_WEAK_CONF = 0.15

# A second pass at a larger input when the first one barely finds anything. The model's panel
# head is scale-sensitive: a small, sparsely inked page (a hand-drawn 4-koma, say) letterboxed
# into the default 640 can come back as a single box covering a tenth of the page, while the
# same page at 1600 is fully panelled -- measured 1 panel at 9% against 8 panels at 77%. Pages
# the model already reads well (75-97% across every sample tried, test fixtures included) never
# reach the retry, and a genuine full-page splash keeps its single box: one panel covering the
# page is high coverage, not low.
PANEL_IMGSZ = 640
PANEL_RETRY_IMGSZ = 1600
PANEL_RETRY_COVER_FRAC = 0.5

# A frame is replaced by the sub-panels found inside it only when the split is
# convincing on every count: each child is meaningfully smaller than the frame,
# sits almost entirely within it, the children between them account for most of
# the frame, and they tile rather than restate each other. A frame the model saw
# twice at different scales fails the first test; a lone weak box inside a real
# panel fails the third.
SUBPANEL_MAX_AREA_FRAC = 0.7
SUBPANEL_INSIDE_FRAC = 0.85
SUBPANEL_COVER_FRAC = 0.7
SUBPANEL_SIBLING_OVERLAP_FRAC = 0.3


def split_frames_over_subpanels(frames: list[list[int]],
                                candidates: list[list[int]]) -> list[list[int]]:
    """Replace a frame with the sub-panels the model also found inside it.

    Neighbouring panels come back as one frame when their shared border is faint
    or their artwork runs across it -- a whole row of a western strip can arrive
    as a single box. The model usually does see the individual panels, just below
    the confidence bar, and _dedupe_boxes() then folds those weaker boxes into the
    frame that contains them. This recovers them: a weak box is trusted only where
    a set of siblings tiles a confident frame, so nothing is admitted that the
    model did not propose and no frame is split on the strength of one stray box.
    """
    out: list[list[int]] = []
    for frame in frames:
        frame_area = _box_area(frame)
        children = [
            box for box in candidates
            if 0 < _box_area(box) <= SUBPANEL_MAX_AREA_FRAC * frame_area
            and _overlap_area(box, frame) >= SUBPANEL_INSIDE_FRAC * _box_area(box)
        ]
        if len(children) < 2 or sum(_box_area(c) for c in children) < SUBPANEL_COVER_FRAC * frame_area:
            out.append(frame)
            continue
        tiles = all(
            _overlap_area(a, b) <= SUBPANEL_SIBLING_OVERLAP_FRAC * min(_box_area(a), _box_area(b))
            for i, a in enumerate(children) for b in children[i + 1:]
        )
        out.extend(children if tiles else [frame])
    return out


def _panel_cover_frac(boxes: list[list[int]], width: int, height: int) -> float:
    """Fraction of the page the given boxes cover, overlaps counted twice.

    Only ever compared against a threshold to judge whether a detection pass saw the page at
    all, so double-counting an overlap is not worth the cost of a union.
    """
    return sum(_box_area(b) for b in boxes) / max(1, width * height)


# Art the confident panels leave uncovered is recovered as extra panels. The model misses whole
# panels on some pages -- a splash under a chapter title, a large panel beside a column of small
# ones -- while still proposing them below the confidence bar. Ink is measured on a coarse grid of
# cells about this fraction of the page's short side; a cell counts as ink when this fraction of
# its pixels is darker than INK_LEVEL.
GAP_CELL_FRAC = 0.016
GAP_CELL_INK_FRAC = 0.04
INK_LEVEL = 200
# A gap is only worth filling when it holds at least this much inked area (in cells, as a
# fraction of the page). Page numbers, a caption in the margin, a bubble over a gutter never do.
GAP_MIN_INK_FRAC = 0.04
# A new panel may overlap the existing ones by at most this fraction of its own area, and be at
# most this elongated.
GAP_MAX_OVERLAP_FRAC = 0.25
GAP_MAX_ASPECT = 4.0
# A cluster of uncovered ink becomes a panel of its own (when no weak proposal covers it) only if
# its bounding box is at least this fraction of the page and at least this densely inked: large
# sound effects drawn across the gutters are sparse, art is not.
GAP_MIN_REGION_FRAC = 0.06
GAP_MIN_REGION_DENSITY = 0.35


def _ink_grid(img):
    """Coarse ink map of the page: (grid as a list of rows of bools, cell size in pixels)."""
    from PIL import Image

    gray = img.convert("L")
    cell = max(4, round(min(img.width, img.height) * GAP_CELL_FRAC))
    cols, rows = max(1, img.width // cell), max(1, img.height // cell)
    # Fraction of dark pixels per cell: threshold first, then box-average down to the grid.
    dark = gray.point(lambda v: 255 if v < INK_LEVEL else 0)
    small = dark.resize((cols, rows), Image.BOX)
    level = 255 * GAP_CELL_INK_FRAC
    px = small.load()
    return [[px[x, y] >= level for x in range(cols)] for y in range(rows)], cell


def _cells_in(box: list[int], cell: int, rows: int, cols: int) -> tuple[int, int, int, int]:
    """Grid cell range [c1, c2) x [r1, r2) a pixel box covers (any cell it touches)."""
    return (max(0, box[0] // cell), max(0, box[1] // cell),
            min(cols, -(-box[2] // cell)), min(rows, -(-box[3] // cell)))


def fill_uncovered_art(frames: list[list[int]], candidates: list[tuple[list[int], float]],
                       img) -> list[list[int]]:
    """Add panels over inked areas that no frame covers.

    First choice is a weak proposal from the model itself: the strongest one that adds enough
    uncovered ink while barely overlapping the frames already kept. What no proposal accounts
    for is clustered on the ink grid, and a large, dense cluster becomes a panel on its own.
    """
    grid, cell = _ink_grid(img)
    rows, cols = len(grid), len(grid[0])
    pad = text_pad_px(img.width, img.height)
    covered = [[False] * cols for _ in range(rows)]

    def cover(box):
        c1, r1, c2, r2 = _cells_in([box[0] - pad, box[1] - pad, box[2] + pad, box[3] + pad],
                                   cell, rows, cols)
        for r in range(r1, r2):
            covered[r][c1:c2] = [True] * (c2 - c1)

    def new_ink(box) -> int:
        c1, r1, c2, r2 = _cells_in(box, cell, rows, cols)
        return sum(1 for r in range(r1, r2) for c in range(c1, c2) if grid[r][c] and not covered[r][c])

    def unfit(box, kept) -> bool:
        w, h = max(1, box[2] - box[0]), max(1, box[3] - box[1])
        if max(w / h, h / w) > GAP_MAX_ASPECT:  # a strip of art bleeding past a frame's edge
            return True
        return sum(_overlap_area(box, k) for k in kept) > GAP_MAX_OVERLAP_FRAC * _box_area(box)

    for f in frames:
        cover(f)
    min_ink = GAP_MIN_INK_FRAC * rows * cols
    out = [list(f) for f in frames]
    for box, _conf in sorted(candidates, key=lambda bc: -bc[1]):
        if new_ink(box) >= min_ink and not unfit(box, out):
            out.append(list(box))
            cover(box)

    seen = [[False] * cols for _ in range(rows)]
    for r0 in range(rows):
        for c0 in range(cols):
            if seen[r0][c0] or covered[r0][c0] or not grid[r0][c0]:
                continue
            stack, cells = [(r0, c0)], []
            seen[r0][c0] = True
            while stack:
                r, c = stack.pop()
                cells.append((r, c))
                for nr, nc in ((r + 1, c), (r - 1, c), (r, c + 1), (r, c - 1)):
                    if (0 <= nr < rows and 0 <= nc < cols and not seen[nr][nc]
                            and grid[nr][nc] and not covered[nr][nc]):
                        seen[nr][nc] = True
                        stack.append((nr, nc))
            if len(cells) < min_ink:
                continue
            rs, cs = [r for r, _ in cells], [c for _, c in cells]
            box = [min(cs) * cell, min(rs) * cell,
                   min(img.width, (max(cs) + 1) * cell), min(img.height, (max(rs) + 1) * cell)]
            box_cells = (max(rs) - min(rs) + 1) * (max(cs) - min(cs) + 1)
            if (box_cells < GAP_MIN_REGION_FRAC * rows * cols
                    or len(cells) < GAP_MIN_REGION_DENSITY * box_cells or unfit(box, out)):
                continue
            out.append(box)
            cover(box)
    return out


def _detect_panels_yolo_at(model, img, conf: float, imgsz: int) -> tuple[list[list[int]], list[list[int]], float,
                                                                         list[tuple[list[int], float]]]:
    """One pass of the model at one input size. Returns (frames, text boxes, page coverage,
    weak proposals with their confidence).

    Coverage is measured on the CONFIDENT boxes, not on the full-page frame the empty case
    falls back to: that frame covers the page by construction and would mask a failed pass.
    """
    results = model.predict(img, conf=PANEL_WEAK_CONF, iou=0.5, imgsz=imgsz, verbose=False)
    boxes_with_conf = []
    candidates = []
    weak = []
    text_boxes = []
    for box in results[0].boxes:
        cls = int(box.cls)  # 0=panel, 1=text
        confidence = float(box.conf)
        x1, y1, x2, y2 = box.xyxy[0].tolist()
        xy_box = [int(x1), int(y1), int(x2), int(y2)]
        if cls == 1:
            if confidence >= conf:  # a weak text box must not grow a crop
                text_boxes.append(xy_box)
            continue
        if cls != 0:
            continue
        if is_sliver_panel(xy_box, img.width, img.height):
            continue
        candidates.append(xy_box)
        if confidence >= conf:
            boxes_with_conf.append((xy_box, confidence))
        else:
            weak.append((xy_box, confidence))

    boxes = _dedupe_boxes(boxes_with_conf)
    cover = _panel_cover_frac(boxes, img.width, img.height)
    if not boxes:
        return [[0, 0, img.width, img.height]], text_boxes, cover, weak
    return split_frames_over_subpanels(boxes, candidates), text_boxes, cover, weak


def _detect_panels_yolo(img, conf: float = 0.4) -> tuple[list[list[int]], list[list[int]]] | None:
    """Detect panels with the YOLO26-nano Manga109 model. Returns
    (frames, text boxes), or None if the model isn't available (caller should
    fall back to the grid heuristic).

    The model is queried well below `conf`. A box under that bar is never a
    panel on its own -- it is only kept as corroboration that a confident frame
    is really several panels; see split_frames_over_subpanels().

    A pass that leaves most of the page uncovered is retried at a larger input; the retry wins
    only if it sees the page well, since a retry that also fails tends to see it in scattered
    fragments. See PANEL_RETRY_IMGSZ. Art still left outside every frame is then recovered by
    fill_uncovered_art().
    """
    model = _load_yolo_model()
    if model is None:
        return None

    frames, texts, cover, weak = _detect_panels_yolo_at(model, img, conf, PANEL_IMGSZ)
    if cover < PANEL_RETRY_COVER_FRAC:
        retry = _detect_panels_yolo_at(model, img, conf, PANEL_RETRY_IMGSZ)
        if retry[2] >= PANEL_RETRY_COVER_FRAC:
            frames, texts, cover, weak = retry
    if cover == 0:  # nothing confident: the page-sized fallback frame already covers it all
        return frames, texts
    return fill_uncovered_art(frames, weak, img), texts


def _merge_small_gaps(splits: list[int], min_size: int) -> list[int]:
    """Collapse boundary points that would create a too-small segment.

    Walks left to right keeping a boundary only if it's far enough from the
    last kept one; a rejected boundary isn't a content drop -- the segment
    it would have started simply gets absorbed into its neighbor. The final
    page-edge boundary is always preserved.
    """
    if len(splits) <= 2:
        return splits
    merged = [splits[0]]
    for s in splits[1:]:
        if s - merged[-1] < min_size:
            continue
        merged.append(s)
    if merged[-1] != splits[-1]:
        merged[-1] = splits[-1]
    return merged


def scale_panel_boxes(boxes: list[list[int]], source_size: tuple[int, int],
                      target_size: tuple[int, int]) -> list[list[int]]:
    """Map boxes from one image size to another (detection at full size, pages stored smaller)."""
    sw, sh = source_size
    tw, th = target_size
    kx, ky = tw / sw, th / sh
    scaled = []
    for x1, y1, x2, y2 in boxes:
        nx1 = min(tw - 1, max(0, round(x1 * kx)))
        ny1 = min(th - 1, max(0, round(y1 * ky)))
        scaled.append([nx1, ny1, min(tw, max(nx1 + 1, round(x2 * kx))), min(th, max(ny1 + 1, round(y2 * ky)))])
    return scaled


def _detect_panels_grid(img) -> list[list[int]]:
    """Detect panel rectangles by recursively cutting the page along its gutters.

    Each region is cut along the widest gutter that spans it from edge to edge, light (paper) or
    dark (a black page), and each half is cut again on its own. A tall panel beside two stacked
    ones is found that way: the vertical gutter isolates it before the stacked pair is split.
    Art that crosses a gutter, insets and borderless pages have no clean full-span gutter and stay
    one region. (Recursive grid and dark gutters after FortyX5/matcha-reader.)
    """
    gray = img.convert("L")
    w, h = gray.size
    pixels = gray.load()

    light, dark, purity = 215, 40, 0.97
    min_gutter = max(6, int(min(w, h) * 0.013))
    min_panel_w = max(40, int(w * 0.06))
    min_panel_h = max(40, int(h * 0.05))

    def gutter_fraction(values) -> float:
        values = list(values)
        if not values:
            return 0.0
        lights = sum(1 for v in values if v > light)
        darks = sum(1 for v in values if v < dark)
        return max(lights, darks) / len(values)

    def interior_gutters(start: int, end: int, is_gutter) -> list[tuple[int, int]]:
        gutters, run = [], None
        for pos in range(start, end):
            if is_gutter(pos):
                if run is None:
                    run = pos
            elif run is not None:
                if pos - run >= min_gutter and run > start:
                    gutters.append((run, pos))
                run = None
        return gutters  # a run reaching the region's edge is margin, not a gutter

    def split_region(box: list[int], depth: int = 0) -> list[list[int]]:
        x1, y1, x2, y2 = box
        if depth >= 12 or x2 - x1 < min_panel_w * 2 or y2 - y1 < min_panel_h * 2:
            return [box]
        vertical = interior_gutters(
            x1, x2, lambda x: gutter_fraction(pixels[x, y] for y in range(y1, y2, 2)) >= purity)
        horizontal = interior_gutters(
            y1, y2, lambda y: gutter_fraction(pixels[x, y] for x in range(x1, x2, 2)) >= purity)
        widest_v = max(vertical, key=lambda g: g[1] - g[0], default=None)
        widest_h = max(horizontal, key=lambda g: g[1] - g[0], default=None)
        width_v = widest_v[1] - widest_v[0] if widest_v else 0
        width_h = widest_h[1] - widest_h[0] if widest_h else 0
        if width_v == 0 and width_h == 0:
            return [box]
        if width_v >= width_h:
            cut = (widest_v[0] + widest_v[1]) // 2
            children = ([x1, y1, cut, y2], [cut, y1, x2, y2])
        else:
            cut = (widest_h[0] + widest_h[1]) // 2
            children = ([x1, y1, x2, cut], [x1, cut, x2, y2])
        result = []
        for child in children:
            if child[2] - child[0] >= min_panel_w and child[3] - child[1] >= min_panel_h:
                result.extend(split_region(child, depth + 1))
        return result or [box]

    return split_region([0, 0, w, h])


# A panel holding no detected text and next to no ink is page furniture the model boxed: the
# margin around a page number, the tail of a bubble crossing the page edge, a blank gap. Each
# would be a zoom step showing nothing. Real art is far darker, and a text-only panel (a
# narration box, a lone bubble) keeps its text box. Thin strips along the top or bottom edge --
# the footer and page-number band -- go at a higher ink level, since a bubble edge or a stray
# line puts some ink there.
BLANK_PANEL_MAX_INK = 0.035
EDGE_STRIP_MAX_INK = 0.08
EDGE_STRIP_MAX_HEIGHT_FRAC = 0.1
EDGE_STRIP_MARGIN_FRAC = 0.02


def _ink_frac(img, box: list[int]) -> float:
    hist = img.crop(box).convert("L").histogram()
    return sum(hist[:INK_LEVEL]) / max(1, sum(hist))


def drop_blank_panels(frames: list[list[int]], texts: list[list[int]],
                      img) -> tuple[list[list[int]], list[list[int]]]:
    """Remove panels that show nothing: no text inside and almost no ink. A page whose every
    panel is blank keeps its frames, so a page always has at least one."""
    def blank(box):
        if is_full_page_panel(box, img.width, img.height):
            return False
        if any(_overlap_area(t, box) >= 0.5 * max(1, _box_area(t)) for t in texts):
            return False
        ink = _ink_frac(img, box)
        if ink < BLANK_PANEL_MAX_INK:
            return True
        margin = img.height * EDGE_STRIP_MARGIN_FRAC
        at_edge = box[1] <= margin or box[3] >= img.height - margin
        return at_edge and box[3] - box[1] < EDGE_STRIP_MAX_HEIGHT_FRAC * img.height and ink < EDGE_STRIP_MAX_INK

    kept = [f for f in frames if not blank(f)]
    return (kept or frames), texts


# The grid replaces a page-sized frame only when it finds a few real cells. A title line, a
# credits list or a page of sketches cuts into dozens of strips, each a pointless zoom step,
# and a nearly blank page (a disclaimer, a colophon) into empty cells. Every cell must cover
# this fraction of the page, span this fraction of its width and height, and hold this much ink.
GRID_FALLBACK_MAX_CELLS = 8
GRID_FALLBACK_MIN_CELL_FRAC = 0.06
GRID_FALLBACK_MIN_SIDE_FRAC = 0.12
GRID_FALLBACK_MIN_INK_FRAC = 0.03


def _grid_cell_is_panel(img, cell: list[int]) -> bool:
    w, h = cell[2] - cell[0], cell[3] - cell[1]
    if (w * h < GRID_FALLBACK_MIN_CELL_FRAC * img.width * img.height
            or w < GRID_FALLBACK_MIN_SIDE_FRAC * img.width or h < GRID_FALLBACK_MIN_SIDE_FRAC * img.height):
        return False
    hist = img.crop(cell).convert("L").histogram()
    return sum(hist[:INK_LEVEL]) >= GRID_FALLBACK_MIN_INK_FRAC * w * h


def detect_panels(img, page=None) -> tuple[list[list[int]], list[list[int]]]:
    """Detect panel rectangles -- YOLO model if available, else grid heuristic.

    Returns (frames, text boxes) in the pixels of `page`, the page as it is stored (default
    `img`). YOLO looks at `img`, the full-resolution page: thin gutters can vanish once a page
    is reduced to the device screen. The gutter grid samples pixels one by one, so it runs on
    the stored page.

    The frames are the borders as drawn, which is what reading order must be derived from; the
    text boxes are what expand_panels_over_text() then grows the CROP rectangles over. Keeping the
    two apart matters: a bubble pulling a panel's box sideways across a gutter would otherwise
    move its centre and could retier the page. The grid heuristic has no text detection, so it
    returns no text boxes.

    A page the manga-trained model doesn't recognize as panelled art at all -- a prose novel
    page, most often -- comes back as a single frame covering the page: real content, but
    nothing to zoom into. The grid heuristic still applies there, and finds real gutters where
    one exists (the whitespace between a novel's text columns behaves exactly like the
    whitespace between panels), so it gets a try whenever YOLO gives up -- kept only when it
    yields a few panel-sized cells.
    """
    page = page or img
    detected = _detect_panels_yolo(img)
    if detected is None:
        return _detect_panels_grid(page), []
    frames, texts = drop_blank_panels(*detected, img)
    if img.size != page.size:
        frames = scale_panel_boxes(frames, img.size, page.size)
        texts = scale_panel_boxes(texts, img.size, page.size)
    if len(frames) == 1 and is_full_page_panel(frames[0], page.width, page.height):
        grid = _detect_panels_grid(page)
        if (1 < len(grid) <= GRID_FALLBACK_MAX_CELLS
                and all(_grid_cell_is_panel(page, c) for c in grid)):
            return grid, []
    return frames, texts


def _y_overlap_frac(a: list[int], b: list[int]) -> float:
    """Fraction of the shorter panel's height that the two panels' vertical
    extents overlap. Used to decide whether two panels are in the same
    reading "tier" -- center-distance clustering breaks down when one tall
    panel spans the same vertical range as two shorter stacked panels (a
    very common manga layout); overlap is the geometrically correct test."""
    overlap = min(a[3], b[3]) - max(a[1], b[1])
    min_h = min(a[3] - a[1], b[3] - b[1])
    return max(0.0, overlap) / max(1, min_h)


def _x_overlap_frac(a: list[int], b: list[int]) -> float:
    """Fraction of the narrower panel's width that the two panels' horizontal extents overlap.
    The column equivalent of _y_overlap_frac, for yonkoma ordering."""
    overlap = min(a[2], b[2]) - max(a[0], b[0])
    min_w = min(a[2] - a[0], b[2] - b[0])
    return max(0.0, overlap) / max(1, min_w)


# A 4-koma strip is a column of equally sized panels with the same left and right edges.
# Edges count as "the same" within this fraction of the page width.
YONKOMA_EDGE_TOL_FRAC = 0.04
# A column is a strip only with this many panels or more; at least two strips side by side
# are needed before the page is read column by column. One stacked column reads the same
# either way, and an ordinary page rarely lines three panels up exactly in two columns.
YONKOMA_MIN_STRIP_PANELS = 3
YONKOMA_MIN_STRIPS = 2
# No strip is wider than this fraction of the page, and its panels' heights differ by at most
# this ratio -- an ordinary page's rows vary far more.
YONKOMA_MAX_STRIP_WIDTH_FRAC = 0.55
YONKOMA_MAX_HEIGHT_RATIO = 1.6


def yonkoma_reading_order(panels: list[list[int]], page_w: int,
                          rtl: bool = True) -> list[list[int]] | None:
    """The panels in 4-koma reading order if the page is laid out as side-by-side strips,
    else None.

    Strip collections are often bound into an ordinary volume as extras (a 4-koma page between
    two chapters), so the layout has to be recognized per page rather than set for the whole
    book. A page qualifies when at least two columns are strips -- three or more stacked panels
    of similar height sharing their left and right edges, each column narrower than the page's
    half-and-a-bit -- and nothing else on the page lines up into a column of its own. A single
    panel down the side (a strip page's title panel) is allowed alongside them.

    The detector sometimes cuts one strip panel in two where a sound effect or a figure breaks
    its art. Such a fragment lies within a strip's edges without matching them; it is merged
    back into the strip panel it overlaps, or with the other fragments of the same row. A strip
    panel always spans the strip, so a cut is never a real panel boundary there.

    The strips are then read top to bottom, right to left (left to right when rtl=False).
    """
    if len(panels) < YONKOMA_MIN_STRIPS * YONKOMA_MIN_STRIP_PANELS:
        return None
    tol = page_w * YONKOMA_EDGE_TOL_FRAC
    columns: list[list[list[int]]] = []
    for p in panels:
        for col in columns:
            ref = col[0]
            if abs(p[0] - ref[0]) <= tol and abs(p[2] - ref[2]) <= tol:
                col.append(list(p))
                break
        else:
            columns.append([list(p)])

    strips: list[list[list[int]]] = []
    rest: list[list[int]] = []
    for col in columns:
        if len(col) < YONKOMA_MIN_STRIP_PANELS:
            rest.extend(col)
            continue
        width = max(p[2] for p in col) - min(p[0] for p in col)
        heights = [p[3] - p[1] for p in col]
        ordered = sorted(col, key=lambda p: p[1])
        if (width > page_w * YONKOMA_MAX_STRIP_WIDTH_FRAC
                or max(heights) > YONKOMA_MAX_HEIGHT_RATIO * max(1, min(heights))
                or any(_y_overlap_frac(a, b) > 0.3 for a, b in zip(ordered, ordered[1:]))):
            return None
        strips.append(ordered)
    if len(strips) < YONKOMA_MIN_STRIPS:
        return None

    spans = [(min(p[0] for p in s), max(p[2] for p in s)) for s in strips]
    for i, a in enumerate(spans):  # strips never share horizontal space
        for b in spans[i + 1:]:
            if min(a[1], b[1]) - max(a[0], b[0]) > tol:
                return None

    lone: list[list[int]] = []
    for p in rest:
        home = next((i for i, (x1, x2) in enumerate(spans)
                     if p[0] >= x1 - tol and p[2] <= x2 + tol), None)
        if home is None:
            if any(min(p[2], x2) - max(p[0], x1) > tol for x1, x2 in spans):
                return None  # straddles a strip: not a strip page
            lone.append(p)
            continue
        strip = strips[home]
        owner = max(strip, key=lambda s: _y_overlap_frac(s, p))
        if _y_overlap_frac(owner, p) > 0.5:
            owner[:] = _union_box(owner, p)
        else:
            strip.append(p)
            strip.sort(key=lambda s: s[1])
    for s in strips:  # fragments of a row with no full panel: merge them with each other
        i = 0
        while i < len(s) - 1:
            if _y_overlap_frac(s[i], s[i + 1]) > 0.5:
                s[i] = _union_box(s[i], s.pop(i + 1))
            else:
                i += 1
    for i, a in enumerate(lone):  # two loose panels lined up: an ordinary page after all
        if any(_x_overlap_frac(a, b) > 0.3 for b in lone[i + 1:]):
            return None

    units = strips + [[p] for p in lone]
    units.sort(key=lambda u: (u[0][0] + u[0][2]) / 2, reverse=rtl)
    return [p for u in units for p in u]


# Panels may overlap across a gutter and still be cut apart there: a slanted border pushes a
# detected box past the gutter. The overlap allowed is this fraction of the group's extent, or
# of the smaller of the two panels meeting at the gutter, whichever is larger.
GUTTER_CUT_TOL_FRAC = 0.03
GUTTER_CUT_PANEL_FRAC = 0.25


def _gutter_groups(panels: list[list[int]], axis: int) -> list[list[list[int]]]:
    """Split panels at every gutter running the full extent of the group along `axis`
    (0 = vertical gutters, splitting columns; 1 = horizontal gutters, splitting rows).
    Groups come back in increasing coordinate order; a single group means no such gutter."""
    lo, hi = axis, axis + 2
    ordered = sorted(panels, key=lambda p: (p[lo], p[hi]))
    extent = max(p[hi] for p in panels) - min(p[lo] for p in panels)
    tol = extent * GUTTER_CUT_TOL_FRAC
    groups = [[ordered[0]]]
    reacher = ordered[0]  # the panel reaching furthest so far
    for p in ordered[1:]:
        smaller = min(p[hi] - p[lo], reacher[hi] - reacher[lo])
        if p[lo] >= reacher[hi] - max(tol, smaller * GUTTER_CUT_PANEL_FRAC):
            groups.append([p])
        else:
            groups[-1].append(p)
        if p[hi] > reacher[hi]:
            reacher = p
    return groups


def sort_panels_reading_order(panels: list[list[int]], rtl: bool = True,
                              column_major: bool = False) -> list[list[int]]:
    """Sort panel boxes in reading order by cutting the page along its gutters.

    A gutter running the whole width splits the page into rows, read top to bottom; a gutter
    running the whole height of a row splits it into columns, read right to left (left to right
    when rtl=False); each piece is cut again the same way. This is how a page is read, and it
    handles layouts the pairwise rule cannot order at all -- a tall panel between two stacked
    columns reads after the right column and before the left one, which no comparison of two
    panels alone can establish.

    column_major=True is yonkoma order: columns first, each read top to bottom.

    A group with no full-length gutter -- slanted borders, overlapping boxes -- falls back to
    the pairwise reads-before graph in _sort_panels_graph().
    """
    if len(panels) <= 1:
        return list(panels)
    axes = (0, 1) if column_major else (1, 0)
    for axis in axes:
        groups = _gutter_groups(panels, axis)
        if len(groups) > 1:
            if axis == 0 and rtl:
                groups.reverse()
            return [p for g in groups for p in sort_panels_reading_order(g, rtl, column_major)]
    return _sort_panels_graph(panels, rtl, column_major)


def _sort_panels_graph(panels: list[list[int]], rtl: bool = True,
                       column_major: bool = False) -> list[list[int]]:
    """Sort panel boxes in reading order via a "reads-before" graph, then a
    topological sort -- robust to mixed-size grids (e.g. one tall panel
    beside two stacked shorter ones), which simple row-clustering by
    Y-center gets wrong.

    For every pair of panels: if their vertical extents overlap
    substantially, they're in the same tier and read horizontally; if not,
    whichever is higher up reads first (the other dimension doesn't matter
    once there's no vertical overlap). This produces a partial order;
    topological sort resolves the full reading sequence, with same-rank
    ties broken top-to-bottom then along the horizontal direction.

    rtl=True is manga order (right-to-left within a tier); rtl=False is
    western comics and strips -- Moomin, Peanuts -- which read left-to-right.
    The direction only affects within-tier ordering: tiers themselves always
    run top-to-bottom, in both conventions.

    column_major=True is yonkoma (4-koma) order: the same rule with the axes
    swapped. A tier is a COLUMN -- panels whose horizontal extents overlap --
    read top to bottom, and the columns run right to left, or left to right when
    rtl=False. A strip page is read down one column and then down the next,
    never across, so the row-major rule above interleaves the two columns. A
    column whose panels differ in height (a title page's full-height panel
    beside four short ones) falls out of the same overlap test that makes the
    row-major case robust.
    """
    n = len(panels)
    if n <= 1:
        return panels

    OVERLAP_THRESHOLD = 0.3
    edges: list[list[int]] = [[] for _ in range(n)]
    in_degree = [0] * n

    for i in range(n):
        for j in range(n):
            if i == j:
                continue
            a, b = panels[i], panels[j]
            a_cx, b_cx = (a[0] + a[2]) / 2, (b[0] + b[2]) / 2
            a_cy, b_cy = (a[1] + a[3]) / 2, (b[1] + b[3]) / 2
            if column_major:
                if _x_overlap_frac(a, b) > OVERLAP_THRESHOLD:  # same column
                    reads_first = a_cy < b_cy  # down the column
                else:  # different columns: right-to-left, or left-to-right
                    reads_first = (a_cx > b_cx) if rtl else (a_cx < b_cx)
            elif _y_overlap_frac(a, b) > OVERLAP_THRESHOLD:  # same tier
                reads_first = (a_cx > b_cx) if rtl else (a_cx < b_cx)
            else:  # different tiers: top-to-bottom
                reads_first = a_cy < b_cy
            if reads_first:
                edges[i].append(j)
                in_degree[j] += 1

    def tie_break_key(i: int):
        x1, y1, x2, y2 = panels[i]
        cx, cy = (x1 + x2) / 2, (y1 + y2) / 2
        if column_major:
            return (-cx if rtl else cx, cy)
        return (cy, -cx if rtl else cx)

    available = [i for i in range(n) if in_degree[i] == 0]
    result: list[int] = []
    while available:
        available.sort(key=tie_break_key)
        node = available.pop(0)
        result.append(node)
        for j in edges[node]:
            in_degree[j] -= 1
            if in_degree[j] == 0:
                available.append(j)

    if len(result) != n:
        # The pairwise rules contradict each other (a cycle): read the rest by position.
        done = set(result)
        result += sorted((i for i in range(n) if i not in done), key=tie_break_key)

    return [panels[i] for i in result]


# ── Gemini OCR (invoked via curl, key never embedded in code) ───


def call_gemini_panel_ocr(image_path: str, api_key: str, prompt: str,
                          timeout: int = 60, retries: int = 3) -> dict:
    """Ask Gemini what text appears in a panel image, plus an English
    translation of it. Returns {"blocks": [{"text", "bbox_2d"}, ...],
    "translation": str}. Retries on transient errors (503/429/network) with
    exponential backoff; returns {"blocks": [], "translation": ""} if all
    attempts fail, so callers fall back to a panel with no text/translation
    rather than aborting the whole run.
    """
    for attempt in range(retries):
        result = _call_gemini_panel_ocr_once(image_path, api_key, prompt, timeout)
        if result is not None:
            return result
        if attempt < retries - 1:
            time.sleep(2 ** attempt)
    return {"blocks": [], "translation": ""}


def _call_gemini_panel_ocr_once(image_path: str, api_key: str, prompt: str, timeout: int) -> dict | None:
    """Single attempt. Returns None (not the empty dict) on a transient
    failure so the retry loop above can distinguish "retry" from "this
    panel genuinely has no text" (the latter is a successful empty result)."""
    with open(image_path, "rb") as f:
        image_b64 = base64.b64encode(f.read()).decode("ascii")

    mime = "image/png" if image_path.lower().endswith(".png") else "image/jpeg"

    payload = {
        "contents": [{
            "parts": [
                {"text": prompt},
                {"inline_data": {"mime_type": mime, "data": image_b64}},
            ]
        }],
        "generationConfig": {"responseMimeType": "application/json"},
    }

    with tempfile.NamedTemporaryFile(mode="w", suffix=".json", delete=False, encoding="utf-8") as tf:
        json.dump(payload, tf)
        payload_path = tf.name

    try:
        result = subprocess.run(
            [
                "curl", "-s", "-X", "POST", GEMINI_URL,
                "-H", "Content-Type: application/json",
                "-H", f"x-goog-api-key: {api_key}",
                "-d", f"@{payload_path}",
            ],
            capture_output=True, text=True, timeout=timeout,
        )
    except (subprocess.TimeoutExpired, subprocess.SubprocessError, OSError):
        return None  # network-level failure -- retry
    finally:
        os.unlink(payload_path)

    if result.returncode != 0:
        return None  # network-level failure -- retry

    try:
        response = json.loads(result.stdout)
    except json.JSONDecodeError:
        return None  # malformed response -- retry

    if "error" in response:
        status = response["error"].get("status", "")
        if status in ("UNAVAILABLE", "RESOURCE_EXHAUSTED", "DEADLINE_EXCEEDED", "INTERNAL"):
            return None  # transient API error -- retry
        print(f"  Warning: Gemini error: {response['error'].get('message', status)[:200]}", file=sys.stderr)
        return {"blocks": [], "translation": ""}  # non-transient -- give up on this panel

    try:
        text_out = response["candidates"][0]["content"]["parts"][0]["text"]
        parsed = json.loads(text_out)
        if not isinstance(parsed, dict):
            return {"blocks": [], "translation": ""}
        blocks = parsed.get("blocks", [])
        if not isinstance(blocks, list):
            blocks = []
        blocks = [b for b in blocks if isinstance(b, dict) and "text" in b]
        translation = parsed.get("translation", "")
        if not isinstance(translation, str):
            translation = ""
        return {"blocks": blocks, "translation": translation}
    except (KeyError, IndexError, json.JSONDecodeError) as e:
        snippet = result.stdout[:200]
        print(f"  Warning: could not parse Gemini response ({e}): {snippet}", file=sys.stderr)
        return {"blocks": [], "translation": ""}


# ── Binary output (same format the device already reads) ────────


def block_lines_from_ocr(block: dict, origin_x: int, origin_y: int,
                         panel_w: int, panel_h: int) -> tuple[str | None, list, bool]:
    """Page-pixel line boxes for one OCR block, or none when they cannot be trusted.

    Returns (text, lines, vertical). `text` is the block text rebuilt from its lines (so line i
    is exactly the i-th '\n' segment, which is how the device finds a line's characters), or
    None to keep the block's own text. Lines are kept only when every one has a box and a
    non-empty text -- a partial set would shift every later line onto the wrong segment, which
    is worse than none: the device then falls back to looking the whole block up.
    """
    raw = block.get("lines")
    if not isinstance(raw, list) or not raw:
        return None, [], False
    lines = []
    texts = []
    for line in raw:
        if not isinstance(line, dict):
            return None, [], False
        text = str(line.get("text", "")).strip()
        box = line.get("bbox_2d")
        if not text or "\n" in text or not (isinstance(box, list) and len(box) == 4):
            return None, [], False
        try:
            ymin, xmin, ymax, xmax = (float(v) for v in box)
        except (TypeError, ValueError):
            return None, [], False
        if ymax <= ymin or xmax <= xmin:
            return None, [], False
        lines.append([
            origin_x + int(xmin / 1000 * panel_w), origin_y + int(ymin / 1000 * panel_h),
            origin_x + int(xmax / 1000 * panel_w), origin_y + int(ymax / 1000 * panel_h),
        ])
        texts.append(text)
    # Trust the model's flag when it gave one; otherwise the shape of the lines decides.
    vertical = block.get("vertical")
    if not isinstance(vertical, bool):
        tall = sum(1 for x1, y1, x2, y2 in lines if (y2 - y1) > (x2 - x1))
        vertical = tall * 2 >= len(lines)
    return "\n".join(texts), lines[:255], vertical


def encode_page(panels_with_text: list[dict]) -> bytes:
    """Encode one page's panel+text data to binary."""
    buf = bytearray()
    panel_count = min(len(panels_with_text), 255)
    buf += struct.pack("BB", panel_count, 0)

    for panel in panels_with_text[:panel_count]:
        x1, y1, x2, y2 = panel["box"]
        w, h = x2 - x1, y2 - y1
        text_blocks = panel.get("text_blocks", [])
        text_count = min(len(text_blocks), 255)

        translation_bytes = panel.get("translation", "").encode("utf-8")
        if len(translation_bytes) > 0xFFFF:
            translation_bytes = translation_bytes[:0xFFFF]

        buf += struct.pack(
            PANEL_BOX, max(0, x1), max(0, y1), max(0, w), max(0, h), text_count, 0, len(translation_bytes)
        )
        buf += translation_bytes
        cx1, cy1, cx2, cy2 = panel.get("crop", panel["box"])
        buf += struct.pack(CROP_BOX, max(0, cx1), max(0, cy1), max(0, cx2 - cx1), max(0, cy2 - cy1))

        for tb in text_blocks[:text_count]:
            # Blocks carry corners (x1, y1, x2, y2); the format stores x, y, w, h. Before v3 the
            # corners were written straight into the w/h fields -- harmless while nothing on the
            # device read block boxes, but v3's line hit test does, so write the size.
            tx, ty, tx2, ty2 = tb["box"]
            tw, th = tx2 - tx, ty2 - ty
            text_bytes = tb["text"].encode("utf-8")
            if len(text_bytes) > 0xFFFF:
                text_bytes = text_bytes[:0xFFFF]
            buf += struct.pack(TEXT_BLOCK, max(0, tx), max(0, ty), max(0, tw), max(0, th), len(text_bytes))
            buf += text_bytes
            lines = tb.get("lines", [])[:255]
            flags = LINE_FLAG_VERTICAL if tb.get("vertical") else 0
            buf += struct.pack(LINE_HEADER, len(lines), flags)
            for lx1, ly1, lx2, ly2 in lines:
                buf += struct.pack(LINE_BOX, max(0, lx1), max(0, ly1), max(0, lx2 - lx1), max(0, ly2 - ly1))

    return bytes(buf)


def _write_panel_index(output_dir: str, idx_records: list[tuple], dat_chunks: list[bytes]):
    """Write panels.idx + panels.dat covering exactly the pages processed so
    far. Called after every page during conversion (not just once at the
    end) so a crash partway through never loses already-completed pages."""
    idx_path = os.path.join(output_dir, "panels.idx")
    dat_path = os.path.join(output_dir, "panels.dat")
    with open(idx_path, "wb") as f:
        f.write(struct.pack(IDX_HEADER, FORMAT_VERSION, len(idx_records)))
        for off, length, w, h in idx_records:
            f.write(struct.pack(IDX_RECORD, off, length, w, h))
    with open(dat_path, "wb") as f:
        for chunk in dat_chunks:
            f.write(chunk)


def write_toc(output_dir: str, entries: list[tuple], add_cover: bool = True):
    """Write toc.idx: a simple (pageIndex, title) chapter list.

    entries: list of (page_index: int, title: str), in any order -- sorted
    by page_index before writing. Device-side: lib/MangaPanel/MangaPanel.cpp
    loadToc(). Optional -- a manga folder without toc.idx just falls back
    to percent-based navigation (see MangaReaderActivity::SELECT_CHAPTER).

    Binary format (toc.idx):
        uint32  version       (currently 1)
        uint32  entryCount
        Per entry (entryCount records):
            uint32  pageIndex
            uint16  titleLen
            bytes   title[titleLen]   UTF-8, not null-terminated
    """
    entries = sorted(entries, key=lambda e: e[0])
    # Always prepend a Cover entry at page 0 unless one already exists there.
    if add_cover and (not entries or entries[0][0] != 0):
        entries = [(0, "Cover")] + entries
    toc_path = os.path.join(output_dir, "toc.idx")
    with open(toc_path, "wb") as f:
        f.write(struct.pack(TOC_HEADER, TOC_FORMAT_VERSION, len(entries)))
        for page_index, title in entries:
            title_bytes = title.encode("utf-8")
            if len(title_bytes) > 0xFFFF:
                title_bytes = title_bytes[:0xFFFF]
            f.write(struct.pack(TOC_ENTRY_HEADER, page_index, len(title_bytes)))
            f.write(title_bytes)
    print(f"  {toc_path}: {len(entries)} chapter(s)")


META_FORMAT_VERSION = 1
META_HEADER = "<IHH"  # version(4) + titleLen(2) + authorLen(2) = 8 bytes
META_LANGUAGE_TRAILER = "<H"  # optional, appended after author: languageLen(2) + language bytes
META_SERIES_TRAILER = "<H"  # optional, after the language trailer: seriesLen(2) + series bytes + float32 index


# Country codes commonly typed in place of the language code. The device normalises these too,
# but correcting here keeps meta.bin itself honest and tells the user what was written.
LANGUAGE_ALIASES = {"jp": "ja", "cn": "zh", "kr": "ko"}


def normalize_language(language: str) -> str:
    """Lowercase the tag and correct common country-code mistakes ('jp' -> 'ja').

    Region/script subtags are preserved ('zh-Hant' stays intact): the device buckets stats by
    primary subtag on its own, so there is no reason to throw that detail away on disk.
    """
    if not language:
        return ""
    tag = language.strip()
    primary, sep, rest = tag.partition("-") if "-" in tag else tag.partition("_")
    primary = primary.lower()  # only the language subtag is case-normalised; 'zh-Hant' keeps its script
    corrected = LANGUAGE_ALIASES.get(primary, primary) + ("-" + rest if sep and rest else "")
    if corrected != tag:
        print(f"  Note: language {language!r} normalised to {corrected!r}")
    return corrected


def write_meta(output_dir: str, title: str, author: str, language: str = "", series: str = "",
               series_index: float | None = None) -> None:
    """Write meta.bin: book title, author and (optionally) language and series for the CrossPoint library."""
    if not title and not author and not language and not series:
        return
    language = normalize_language(language)
    title_bytes = title.encode("utf-8")[:0xFFFF]
    author_bytes = author.encode("utf-8")[:0xFFFF]
    language_bytes = language.encode("utf-8")[:0xFFFF]
    series_bytes = series.encode("utf-8")[:255].decode("utf-8", "ignore").encode("utf-8")  # whole characters
    meta_path = os.path.join(output_dir, "meta.bin")
    with open(meta_path, "wb") as f:
        f.write(struct.pack(META_HEADER, META_FORMAT_VERSION, len(title_bytes), len(author_bytes)))
        f.write(title_bytes)
        f.write(author_bytes)
        if language_bytes or series_bytes:
            f.write(struct.pack(META_LANGUAGE_TRAILER, len(language_bytes)))
            f.write(language_bytes)
        if series_bytes:
            f.write(struct.pack(META_SERIES_TRAILER, len(series_bytes)))
            f.write(series_bytes)
            in_range = series_index is not None and abs(series_index) < 3.0e38  # float32
            f.write(struct.pack("<f", series_index if in_range else float("nan")))
    print(f"  {meta_path}: title={title!r}, author={author!r}, language={language!r}, series={series!r} "
          f"#{series_index}")


_XML_ENTITIES = {"amp": "&", "lt": "<", "gt": ">", "quot": '"', "apos": "'"}
_XML_ENTITY_RE = re.compile(r"&(#[0-9]+|#[xX][0-9a-fA-F]+|[a-zA-Z]+);")


def xml_unescape(text: str) -> str:
    """Decode the five predefined XML entities plus numeric character references.

    Metadata and chapter titles are pulled out of XML with regexes rather than a
    parser, so whatever the file escaped arrives still escaped: a ComicInfo
    <Title>Tom &amp; Jerry</Title> would otherwise reach meta.bin -- and the output
    folder name -- as the literal "Tom &amp; Jerry".

    Deliberately NOT html.unescape's full HTML5 named-entity set: matcha-reader-tools'
    JS port decodes exactly this set, and the two have to agree byte for byte. A
    single pass is what makes "&amp;lt;" come back as "&lt;" rather than "<".
    Mirror of matcha-reader-tools js/manga-core.js:xmlUnescape.
    """
    def _sub(m):
        ent = m.group(1)
        if ent[0] == "#":
            try:
                cp = int(ent[2:], 16) if ent[1] in "xX" else int(ent[1:])
            except ValueError:
                return m.group(0)
            if 0 <= cp <= 0x10FFFF:
                try:
                    return chr(cp)
                except (ValueError, OverflowError):
                    return m.group(0)
            return m.group(0)
        return _XML_ENTITIES.get(ent, m.group(0))

    return _XML_ENTITY_RE.sub(_sub, text)


def calibre_meta(opf: str, name: str):
    """The content="..." of <meta name="NAME" .../>, whichever order its attributes come in."""
    for tag in re.findall(r'<meta\b[^>]*>', opf):
        if re.search(r'\bname="' + re.escape(name) + '"', tag):
            return re.search(r'\bcontent="([^"]*)"', tag)
    return None


def parse_series_index(text: str) -> float | None:
    try:
        return float(text.strip())
    except ValueError:
        return None


def extract_metadata(input_path: str, work_dir: str) -> tuple[str, str, str, str, float | None]:
    """Best-effort extraction of (title, author, language, series, series index) from EPUB OPF, CBZ
    ComicInfo.xml, or PDF metadata.

    PDF has no standard language or series field, so those stay empty -- use --language/--series there.
    """
    p = Path(input_path)
    title, author, language, series, series_index = "", "", "", "", None

    if p.suffix.lower() == ".mokuro":
        # Mokuro names the series and the volume; it only reads Japanese.
        volume = load_mokuro(str(p))
        series = volume["title"]
        title = f"{series} {volume['volume']}".strip() if series else volume["volume"]
        number = re.search(r"\d+(?:\.\d+)?", volume["volume"])
        series_index = float(number.group(0)) if number and series else None
        return title, author, "ja", series, series_index

    if p.suffix.lower() == ".epub":
        try:
            with zipfile.ZipFile(str(p), "r") as zf:
                container = zf.read("META-INF/container.xml").decode("utf-8")
                m = re.search(r'full-path="([^"]+)"', container)
                if m:
                    opf = zf.read(m.group(1)).decode("utf-8", "ignore")
                    t = re.search(r'<dc:title[^>]*>([^<]+)</dc:title>', opf)
                    if t:
                        title = xml_unescape(t.group(1)).strip()
                    a = re.search(r'<dc:creator[^>]*>([^<]+)</dc:creator>', opf)
                    if a:
                        author = xml_unescape(a.group(1)).strip()
                    lang = re.search(r'<dc:language[^>]*>([^<]+)</dc:language>', opf)
                    if lang:
                        language = xml_unescape(lang.group(1)).strip()
                    # Calibre's series meta, else EPUB 3's belongs-to-collection.
                    sm = calibre_meta(opf, "calibre:series")
                    im = calibre_meta(opf, "calibre:series_index")
                    if not sm:
                        sm = re.search(r'<meta[^>]*property="belongs-to-collection"[^>]*>([^<]+)</meta>', opf)
                        im = re.search(r'<meta[^>]*property="group-position"[^>]*>([^<]+)</meta>', opf)
                    if sm:
                        series = xml_unescape(sm.group(1)).strip()
                        series_index = parse_series_index(im.group(1)) if im else None
        except Exception:
            pass

    elif p.suffix.lower() in (".cbz", ".zip"):
        try:
            with zipfile.ZipFile(str(p), "r") as zf:
                names = [n for n in zf.namelist() if os.path.basename(n).lower() == "comicinfo.xml"]
                if names:
                    xml = zf.read(names[0]).decode("utf-8", "ignore")
                    t = re.search(r'<Title>([^<]+)</Title>', xml)
                    if t:
                        title = xml_unescape(t.group(1)).strip()
                    a = re.search(r'<Writer>([^<]+)</Writer>', xml)
                    if a:
                        author = xml_unescape(a.group(1)).strip()
                    lang = re.search(r'<LanguageISO>([^<]+)</LanguageISO>', xml)
                    if lang:
                        language = xml_unescape(lang.group(1)).strip()
                    sm = re.search(r'<Series>([^<]+)</Series>', xml)
                    if sm:
                        series = xml_unescape(sm.group(1)).strip()
                        nm = re.search(r'<Number>([^<]+)</Number>', xml)
                        series_index = parse_series_index(nm.group(1)) if nm else None
        except Exception:
            pass

    elif p.suffix.lower() == ".pdf":
        try:
            import fitz  # PyMuPDF
            doc = fitz.open(str(p))
            meta = doc.metadata
            title = (meta.get("title") or "").strip()
            author = (meta.get("author") or "").strip()
        except Exception:
            pass

    return title, author, language, series, series_index


def parse_toc_file(toc_file: str) -> list[tuple]:
    """Parse a --toc-file: one chapter per line, "<page_index><TAB><title>".
    page_index is 0-based, referring to the final digital page order (the
    page_NNNN.<ext> numbering this tool produces) -- not a source filename
    or a printed page number, since those vary by source format and don't
    necessarily match the final page sequence (e.g. front matter, dropped
    duplicate/blank pages).
    """
    entries = []
    with open(toc_file, "r", encoding="utf-8") as f:
        for line_no, line in enumerate(f, 1):
            line = line.rstrip("\n")
            if not line.strip():
                continue
            parts = line.split("\t", 1)
            if len(parts) != 2:
                print(f"Warning: --toc-file line {line_no} not in '<page_index>\\t<title>' format, skipping",
                     file=sys.stderr)
                continue
            try:
                page_index = int(parts[0].strip())
            except ValueError:
                print(f"Warning: --toc-file line {line_no} has a non-integer page index, skipping", file=sys.stderr)
                continue
            entries.append((page_index, parts[1].strip()))
    return entries


def _extract_epub_native_toc(epub_path: str, pages: list[str], work_dir: str) -> list[tuple]:
    """Best-effort: read an EPUB's native table of contents (EPUB3 nav.xhtml
    or EPUB2 toc.ncx) and map each entry to a final digital page index.

    TOC entries reference each spine item's OWN href (the XHTML wrapper
    page, when there is one) -- not the embedded image inside it. Resolve
    against the "_spine_map.tsv" sidecar _extract_epub_pages writes
    (extracted_basename -> original spine href), not the image's own
    basename, which would never match.

    Returns [] if the EPUB has no nav/ncx, or the sidecar map is missing
    (e.g. input wasn't an EPUB), or nothing could be resolved -- callers
    should fall back to --toc-file in that case.
    """
    spine_map_path = os.path.join(work_dir, "epub_extracted", "_spine_map.tsv")
    if not os.path.exists(spine_map_path):
        return []
    href_to_basename = {}
    with open(spine_map_path, "r", encoding="utf-8") as f:
        for line in f:
            parts = line.rstrip("\n").split("\t", 1)
            if len(parts) == 2:
                basename, spine_href = parts
                href_to_basename[spine_href] = basename
    try:
        with zipfile.ZipFile(epub_path, "r") as zf:
            container = zf.read("META-INF/container.xml").decode("utf-8")
            m = re.search(r'full-path="([^"]+)"', container)
            if not m:
                return []
            opf_path = m.group(1)
            opf_dir = os.path.dirname(opf_path)
            opf = zf.read(opf_path).decode("utf-8")

            # EPUB3: <item properties="nav" href="...">
            nav_href = None
            nav_m = re.search(r'<item[^>]*properties="[^"]*\bnav\b[^"]*"[^>]*href="([^"]+)"', opf)
            if nav_m:
                nav_href = nav_m.group(1)
            else:
                rev_nav_m = re.search(r'<item[^>]*href="([^"]+)"[^>]*properties="[^"]*\bnav\b[^"]*"', opf)
                if rev_nav_m:
                    nav_href = rev_nav_m.group(1)

            toc_entries_raw = []  # list of (href_with_optional_anchor, title)

            if nav_href:
                nav_path = os.path.normpath(os.path.join(opf_dir, nav_href)).replace(os.sep, "/")
                nav_xhtml = zf.read(nav_path).decode("utf-8", "ignore")
                nav_dir = os.path.dirname(nav_path)
                toc_m = re.search(r'<nav[^>]*epub:type="toc"[^>]*>(.*?)</nav>', nav_xhtml, re.DOTALL)
                if toc_m:
                    for a_m in re.finditer(r'<a[^>]*href="([^"]+)"[^>]*>(.*?)</a>', toc_m.group(1), re.DOTALL):
                        href = os.path.normpath(os.path.join(nav_dir, a_m.group(1))).replace(os.sep, "/")
                        title = xml_unescape(re.sub(r'<[^>]+>', '', a_m.group(2))).strip()
                        if title:
                            toc_entries_raw.append((href, title))
            else:
                # EPUB2: <spine toc="ncx-id"> + <item id="ncx-id" href="...">
                ncx_m = re.search(r'<spine[^>]*toc="([^"]+)"', opf)
                if ncx_m:
                    ncx_id = ncx_m.group(1)
                    href_m = re.search(rf'<item[^>]*id="{re.escape(ncx_id)}"[^>]*href="([^"]+)"', opf)
                    if not href_m:
                        href_m = re.search(rf'<item[^>]*href="([^"]+)"[^>]*id="{re.escape(ncx_id)}"', opf)
                    if href_m:
                        ncx_path = os.path.normpath(os.path.join(opf_dir, href_m.group(1))).replace(os.sep, "/")
                        ncx = zf.read(ncx_path).decode("utf-8", "ignore")
                        ncx_dir = os.path.dirname(ncx_path)
                        for np_m in re.finditer(r'<navPoint\b.*?</navPoint>', ncx, re.DOTALL):
                            block = np_m.group(0)
                            text_m = re.search(r'<text>(.*?)</text>', block, re.DOTALL)
                            src_m = re.search(r'<content[^>]*src="([^"]+)"', block)
                            if text_m and src_m:
                                href = os.path.normpath(os.path.join(ncx_dir, src_m.group(1))).replace(os.sep, "/")
                                title = xml_unescape(text_m.group(1)).strip()
                                if title:
                                    toc_entries_raw.append((href, title))

            if not toc_entries_raw:
                return []

            basename_to_index = {os.path.basename(p): idx for idx, p in enumerate(pages)}

            resolved = []
            for href, title in toc_entries_raw:
                # TOC entries may include a #fragment (anchor within the
                # page) -- we can only point at a whole page, so drop it.
                href_no_anchor = href.split("#", 1)[0]
                extracted_basename = href_to_basename.get(href_no_anchor)
                if extracted_basename and extracted_basename in basename_to_index:
                    resolved.append((basename_to_index[extracted_basename], title))

            return resolved
    except (KeyError, zipfile.BadZipFile, OSError):
        return []


# ── Main pipeline ─────────────────────────────────────────────────


# Device screen sizes (portrait width x height) for --x3 / --x4 downscaling.
DEVICE_TARGETS = {"x3": (528, 792), "x4": (480, 800)}
# Every device the firmware supports, by --device name, with its portrait screen size. Same names
# as the browser tool's device menu.
DEVICE_SCREENS = {
    "x4": (480, 800), "x4c": (480, 800), "x4pro": (480, 800), "sticky": (480, 800),
    "papermono": (480, 800), "picco": (480, 800), "metalio": (480, 800), "onepage": (480, 800),
    "x3": (528, 792), "eego": (552, 768), "metalio4plus": (684, 1216),
    "m5paper": (540, 960), "lilygo": (540, 960), "papers3": (540, 960),
}


def normalize_for_output(img):
    """Put an image into a mode that resizes and dithers predictably.

    Palette/1-bit/alpha modes resize poorly (palette indices get interpolated). Sources WITH
    transparency are composited onto WHITE -- that is exactly what the firmware's PNG renderer
    does with alpha (convertLineToGray blends toward 255), and what e-ink paper looks like --
    whereas a bare convert("RGB") would composite onto black and turn transparent regions into
    black blobs. Grayscale sources stay grayscale.
    """
    from PIL import Image  # deferred like main()'s import, so --help works without Pillow

    has_alpha = img.mode in ("RGBA", "LA", "PA") or (img.mode == "P" and "transparency" in img.info)
    if has_alpha:
        rgba = img.convert("RGBA")
        background = Image.new("RGB", img.size, (255, 255, 255))
        background.paste(rgba, mask=rgba.getchannel("A"))
        return background
    if img.mode not in ("RGB", "L"):
        return img.convert("RGB")
    return img


def trim_page_margins(img, threshold: int = 230, pad: int = 2):
    """Crop the blank paper border off a scanned page, keeping the artwork.

    Printed comics and manga carry a white margin plus a page number that the
    device has no reason to render: it eats screen area on a page that is
    already small, and it is the difference between a page filling the display
    and floating in the middle of it. The crop happens before panel detection,
    so every coordinate downstream already lives in the trimmed page's space.

    Detects content as "pixels darker than `threshold`" and keeps `pad` pixels
    of paper around the result. Returns img unchanged when the page is blank or
    has no margin to remove.

    ponytail: a single global threshold, so a dark scan edge or heavy dust
    along one border blocks the trim on that side. That fails safe (no crop),
    and per-side row/column voting is the upgrade if real scans need it.
    """
    gray = img.convert("L")
    bbox = gray.point(lambda p: 255 if p < threshold else 0, mode="1").getbbox()
    if not bbox:
        return img
    x1 = max(0, bbox[0] - pad)
    y1 = max(0, bbox[1] - pad)
    x2 = min(img.width, bbox[2] + pad)
    y2 = min(img.height, bbox[3] + pad)
    if (x1, y1, x2, y2) == (0, 0, img.width, img.height):
        return img
    cropped = img.crop((x1, y1, x2, y2))
    cropped.info["trim_origin"] = (x1, y1)  # lets coordinates from the source page follow the crop
    return cropped


def fit_to_device(img, target):
    """Downscale img to fit the device screen box; never upscale, never change aspect.

    The firmware rotates a page/panel whose aspect doesn't match the screen so it fills the
    display (a landscape image on the portrait screen renders rotated), so landscape images are
    fitted against the swapped box. The result keeps every pixel the device can actually show and
    drops the ones it never could -- the ESP32-C3 then decodes far fewer pixels per page/panel.

    Returns img unchanged when target is None (default: keep original resolution) or the image
    already fits.
    """
    if target is None:
        return img
    from PIL import Image  # deferred like main()'s import, so --help works without Pillow

    tw, th = target
    w, h = img.size
    if w > h:
        tw, th = th, tw
    scale = min(tw / w, th / h)
    if scale >= 1.0:
        return img
    img = normalize_for_output(img)
    # Clamp to the box as belt-and-braces. Mathematically round() cannot exceed it (the binding
    # axis rounds onto the target within float precision; the other axis is strictly below), but
    # an explicit clamp makes "never exceeds the screen box" obvious rather than subtle.
    new_w = min(tw, max(1, round(w * scale)))
    new_h = min(th, max(1, round(h * scale)))
    return img.resize((new_w, new_h), Image.LANCZOS)


def pack_into_matcha(output_dir):
    """Replaces the converted folder with <output_dir>.matcha."""
    sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "scripts"))
    from pack_matcha import pack

    folder = os.path.normpath(output_dir)
    try:
        pack(folder, folder + ".matcha")
    except ValueError as e:
        sys.exit(f"Could not pack {folder}: {e}. The folder is kept; it also works on the device.")
    shutil.rmtree(folder)


def split_spread_image(img, rtl: bool = True) -> list:
    """A landscape page as its two portrait halves, in reading order; a portrait page as itself."""
    width, height = img.size
    if width <= height:
        return [img]
    mid = width // 2
    left, right = img.crop((0, 0, mid, height)), img.crop((mid, 0, width, height))
    return [right, left] if rtl else [left, right]


def split_spread_pages(pages: list[str], work_dir: str, rtl: bool = True) -> tuple[list[str], list[int]]:
    """Splits every landscape page into halves (split_spread_image), written to the work folder.

    Returns the new page list and, per source page, the index of its first output page, so a
    table of contents can be moved along. (After FortyX5/matcha-reader.)
    """
    from PIL import Image

    split_dir = os.path.join(work_dir, "split_spreads")
    os.makedirs(split_dir, exist_ok=True)
    expanded, first_output = [], []
    for index, path in enumerate(pages):
        first_output.append(len(expanded))
        with Image.open(path) as opened:
            if opened.width <= opened.height:
                expanded.append(path)
                continue
            for part, half in enumerate(split_spread_image(normalize_for_output(opened), rtl)):
                out = os.path.join(split_dir, f"page_{index:06d}_{part}.png")
                half.save(out, "PNG")
                expanded.append(out)
    return expanded, first_output


def main():
    parser = argparse.ArgumentParser(
        description="Convert manga (image folder / CBZ / EPUB) into CrossPoint Reader format.",
        formatter_class=argparse.RawDescriptionHelpFormatter,
    )
    parser.add_argument("--input", required=True,
                        help="Image folder, .cbz/.zip, .epub, .pdf, or a Mokuro volume's .mokuro file")
    parser.add_argument("--output-dir", required=True, help="Book folder to write pages, panels and panels.idx/dat into; packed into <output-dir>.matcha "
                        "afterwards unless --legacy")
    parser.add_argument("--page-order-file", help="Text file listing source filenames in reading order, one per line")
    parser.add_argument("--gemini-key-file", help="Path to a file containing the Gemini API key")
    parser.add_argument("--ocr", choices=OCR_ENGINES,
                        help="How the text is read: builtin (on this computer, Japanese and Chinese; the default), "
                             "gemini (any language, with translations; the default when a Gemini key is given "
                             "by --gemini-key-file or GEMINI_API_KEY) or none")
    parser.add_argument("--no-ocr", action="store_true", help="Same as --ocr none: panel boxes only, no text")
    parser.add_argument("--panel-margin", type=int, default=10, help="Pixels of margin added around cropped panels")
    parser.add_argument("--max-pages", type=int, help="Only process the first N pages (for testing)")
    parser.add_argument(
        "--webtoon",
        action="store_true",
        help="Treat the input as a vertical-scroll webtoon (manhwa, manhua, webcomic): reassemble "
             "the distributor's fixed-height tiles into one strip and re-cut it at the artwork's "
             "own gutters into screen-shaped pages, so no page starts or ends mid-panel. Panels "
             "are then the art blocks between gutters, read top to bottom.",
    )
    parser.add_argument(
        "--trim-margins",
        action="store_true",
        help="Crop the blank paper border (and the page number sitting in it) off every page "
             "before anything else, so the artwork fills the screen instead of floating in the "
             "middle of it. Scanned print comics and manga usually have one; digital-native "
             "releases usually don't, and are left alone.",
    )
    parser.add_argument(
        "--yonkoma",
        action="store_true",
        help="4-koma layout: read each column top to bottom, then the next column to the left "
             "(to the right with --ltr). Without it a strip page is read across the columns, "
             "interleaving the two strips. Without it, pages laid out as 4-koma strips are "
             "still recognized one by one and read this way (see --no-yonkoma-detect).",
    )
    parser.add_argument(
        "--no-yonkoma-detect",
        action="store_true",
        help="Don't recognize 4-koma pages on their own; read every page row by row unless "
             "--yonkoma is given.",
    )
    parser.add_argument(
        "--split-spreads",
        action="store_true",
        help="Cut every landscape page (a scanned two-page spread) into its two halves, in reading "
             "order, before panels are found.",
    )
    parser.add_argument(
        "--ltr",
        action="store_true",
        help="Order panels left-to-right within a row, for western comics and newspaper strips "
             "(Moomin, Peanuts). Default is manga order, right-to-left. Page order is unaffected; "
             "set the device's Reverse page turn setting for that.",
    )
    parser.add_argument(
        "--toc-file",
        help='Chapter list: one per line, "<page_index>\\t<title>" (0-based, referring to the FINAL '
             "page order this tool produces -- not a source filename or printed page number). "
             "For EPUB input, the EPUB's own table of contents is used automatically when present; "
             "--toc-file overrides/supplements that.",
    )
    parser.add_argument("--title", help="Book title written to meta.bin (overrides value auto-detected from source)")
    parser.add_argument("--author", help="Book author written to meta.bin (overrides value auto-detected from source)")
    parser.add_argument("--series", help="Series name written to meta.bin (overrides a CBZ's ComicInfo <Series> or an "
                                          "EPUB's calibre:series); sent to the sync server with the book")
    parser.add_argument("--series-index", type=float, help="Volume number in the series (overrides ComicInfo <Number>)")
    parser.add_argument(
        "--language",
        help="Book language tag written to meta.bin, e.g. 'ja' or 'en' (overrides the value auto-detected from "
             "an EPUB's <dc:language> or a CBZ's ComicInfo <LanguageISO>). Used to break reading stats down by "
             "language; PDF sources carry no language field, so set it here for those.",
    )
    parser.add_argument(
        "--legacy",
        action="store_true",
        help="Write the legacy folder instead of one <output-dir>.matcha file. The .matcha file needs firmware "
             "2.0.0-rc-4 or later; use this for older firmware.",
    )
    parser.add_argument(
        "--mono",
        action="store_true",
        help="Write pages and panel crops as 1-bit (black/white) Floyd-Steinberg-dithered BMP instead of JPEG. "
             "The device renders 1-bit BMP with a single fast black-and-white refresh (no 4-level gray pass), so "
             "pages and panels paint noticeably faster. Best for pure line-art manga; screentone gradients become "
             "dither patterns. Pairs naturally with --no-ocr: when OCR is enabled the (dithered) panel crop is what "
             "gets sent to Gemini, so text recognition on toned pages is less accurate than from a JPEG crop.",
    )
    size_group = parser.add_mutually_exclusive_group()
    size_group.add_argument(
        "--x3",
        action="store_true",
        help="Downscale pages and panel crops to fit the Xteink X3 screen (528x792; landscape images fit the "
             "rotated box). The device never displays more pixels than its screen, so this shrinks files and "
             "makes on-device decoding much faster with no visible quality loss. Never upscales. Applies to "
             "every output format (JPEG/PNG/BMP). Default without --x3/--x4: keep original resolution.",
    )
    size_group.add_argument(
        "--x4",
        action="store_true",
        help="Downscale pages and panel crops to fit the Xteink X4 screen (480x800). See --x3.",
    )
    size_group.add_argument(
        "--device",
        choices=sorted(DEVICE_SCREENS),
        help="Downscale to this device's screen, like --x3/--x4: 480x800 for x4, x4c, x4pro, sticky, papermono, "
             "picco, metalio (Metalio E-Ink 4) and onepage; 528x792 for x3; 540x960 for m5paper (M5Paper v1.1), "
             "lilygo (LilyGo T5 S3) and papers3 (M5Stack PaperS3); 552x768 for eego (EEGO Reader A4); 684x1216 "
             "for metalio4plus (Metalio E-Ink 4 Plus).",
    )
    args = parser.parse_args()

    device_target = (DEVICE_TARGETS["x3"] if args.x3 else DEVICE_TARGETS["x4"] if args.x4
                     else DEVICE_SCREENS[args.device] if args.device else None)

    mokuro = load_mokuro(args.input) if Path(args.input).suffix.lower() == ".mokuro" else None
    if args.split_spreads and (mokuro or args.webtoon):
        print("Error: --split-spreads changes the page count, which Mokuro's pages and --webtoon "
              "re-cutting depend on", file=sys.stderr)
        sys.exit(1)
    if mokuro and args.webtoon:
        print("Error: --webtoon re-cuts pages, which would separate Mokuro's text from its page", file=sys.stderr)
        sys.exit(1)

    if args.no_ocr and args.ocr not in (None, "none"):
        print("Error: --no-ocr and --ocr " + args.ocr + " contradict each other", file=sys.stderr)
        sys.exit(1)
    has_key = bool(args.gemini_key_file or os.environ.get("GEMINI_API_KEY"))
    ocr_engine = "none" if args.no_ocr else args.ocr or ("gemini" if has_key else "builtin")
    if mokuro:
        ocr_engine = "none"  # the volume brings its own text

    api_key = None
    ppocr_engine = None
    if ocr_engine == "builtin":
        try:
            import ppocr
            ppocr_engine = ppocr.load_engine()
        except ImportError as e:
            print(f"Error: text recognition needs {e.name}: `pip install onnxruntime numpy`, "
                  "or pass --ocr gemini or --no-ocr.", file=sys.stderr)
            sys.exit(1)
        except Exception as e:
            print(f"Error: text recognition could not load ({e}). Pass --ocr gemini or --no-ocr to convert "
                  "without it.", file=sys.stderr)
            sys.exit(1)
    elif ocr_engine == "gemini":
        if args.gemini_key_file:
            with open(args.gemini_key_file, "r", encoding="utf-8") as f:
                api_key = f.read().strip()
        else:
            api_key = os.environ.get("GEMINI_API_KEY")
        if not api_key:
            print(
                "Error: no Gemini API key. Pass --gemini-key-file or set GEMINI_API_KEY, "
                "or pass --ocr builtin or --no-ocr.",
                file=sys.stderr,
            )
            sys.exit(1)

    from PIL import Image

    work_dir = tempfile.mkdtemp(prefix="manga_convert_")
    try:
        print(f"Collecting pages from: {args.input}")
        pages = collect_pages(args.input, work_dir, args.page_order_file)

        # Resolve a table of contents before any --max-pages truncation, so
        # chapter page indices refer to the full book even when testing
        # with a truncated run (entries past the truncated range just won't
        # be reachable, but the index numbering stays correct).
        toc_entries = []
        if Path(args.input).suffix.lower() == ".epub":
            toc_entries = _extract_epub_native_toc(args.input, pages, work_dir)
            if toc_entries:
                print(f"Found {len(toc_entries)} chapter(s) in the EPUB's table of contents")
        if args.split_spreads:
            original_count = len(pages)
            pages, first_output = split_spread_pages(pages, work_dir, rtl=not args.ltr)
            toc_entries = [(first_output[i], title) for i, title in toc_entries if 0 <= i < len(first_output)]
            print(f"Split landscape spreads: {original_count} source pages became {len(pages)} pages")
        if args.toc_file:
            toc_entries = parse_toc_file(args.toc_file)
            print(f"Using {len(toc_entries)} chapter(s) from --toc-file")

        if args.webtoon:
            # Re-cutting changes how many pages there are, so a TOC resolved above now
            # points at the wrong ones. Dropping it beats shipping wrong chapter marks.
            if toc_entries:
                print("Warning: --webtoon re-cuts the pages, so the source table of contents no "
                      "longer matches and is dropped", file=sys.stderr)
                toc_entries = []
            pages = assemble_webtoon_pages(pages, work_dir, device_target)

        if args.max_pages:
            pages = pages[: args.max_pages]
        print(f"Found {len(pages)} pages")

        os.makedirs(args.output_dir, exist_ok=True)

        # Extract and write book metadata (title + author + language).
        auto_title, auto_author, auto_language, auto_series, auto_series_index = extract_metadata(args.input, work_dir)
        meta_title = args.title if args.title else auto_title
        meta_author = args.author if args.author else auto_author
        # Normalised here rather than only inside write_meta, because the OCR prompt is built
        # from the same tag and 'jp' must reach it as 'ja'. normalize_language is idempotent,
        # so write_meta's own call is a no-op and prints no second note.
        meta_language = normalize_language(args.language if args.language else auto_language)
        meta_series = args.series if args.series else auto_series
        meta_series_index = args.series_index if args.series_index is not None else auto_series_index
        if meta_title or meta_author or meta_language or meta_series:
            write_meta(args.output_dir, meta_title, meta_author, meta_language, meta_series, meta_series_index)

        # Webtoon panels are a single top-to-bottom column with horizontal text, so the
        # right-to-left hint that suits a manga page is wrong for them however the book
        # is tagged.
        ocr_prompt = build_panel_ocr_prompt(meta_language, rtl=not (args.ltr or args.webtoon))
        if api_key and not meta_language:
            print("Note: no --language set; the OCR prompt will not name a source language. "
                  "Pass --language for better text recognition.", file=sys.stderr)
        if ppocr_engine and meta_language and meta_language.split("-")[0] not in ("ja", "zh", "yue"):
            print(f"Warning: built-in text recognition reads Japanese and Chinese, not {meta_language!r}. "
                  "Use --ocr gemini for this book, or --no-ocr.", file=sys.stderr)

        idx_records = []
        dat_chunks = []
        dat_offset = 0
        total_panels = 0
        total_text_blocks = 0

        for page_idx, src_path in enumerate(pages):
            print(f"[{page_idx + 1}/{len(pages)}] {os.path.basename(src_path)}")

            img = Image.open(src_path)
            # Re-encoding is a SIDE EFFECT of resizing here -- Pillow's JPEG writer emits baseline
            # -- and that is the only reason running a book through this script fixes a
            # progressive page the device decodes poorly or not at all (issue #16). A page that
            # already fits the target is copied through verbatim below and keeps whatever encoding
            # it arrived with, so a progressive JPEG small enough to skip the resize stays
            # progressive even though the user passed --x4 precisely to avoid that. Note it here,
            # while `img` is still the file as opened.
            src_is_progressive = bool(img.info.get("progressive") or img.info.get("progression"))
            src_w, src_h = img.size
            if args.trim_margins:
                trimmed = trim_page_margins(img)
                if trimmed is not img:
                    trim_x, trim_y = trimmed.info.get("trim_origin", (0, 0))
                    # The cropped page no longer matches the source file, so the verbatim
                    # copy below must not be taken -- force a re-encode by the same route a
                    # resize does.
                    was_trimmed = True
                    img = trimmed
                else:
                    was_trimmed = False
            else:
                was_trimmed = False
            # Downscale FIRST, before panel detection: every coordinate downstream (panel boxes,
            # crop rects, OCR text boxes, the page dims in panels.idx) then lives in the resized
            # space, matching the page/crop files actually written -- nothing needs rescaling.
            orig_size = img.size
            # ...but keep the full-resolution page for the panel crops. A panel is shown zoomed to
            # fill the screen, so cropping it out of the already-reduced page spends most of the
            # pixel budget before the zoom even starts -- a quarter-page panel keeps a quarter of
            # the reduced pixels and is then magnified, dither dots and all. Cropping at full
            # resolution and fitting each panel to the screen afterwards gives every panel the
            # whole budget, and dithers once at the size it is actually displayed at.
            source_img = normalize_for_output(img)
            img = fit_to_device(img, device_target)
            was_resized = img.size != orig_size
            img_w, img_h = img.size
            page_text = None
            if mokuro:
                # Mokuro's boxes are in its source image's pixels: undo the trim, then scale to
                # the written page.
                mp = mokuro["pages"][page_idx]
                ox, oy = (trim_x, trim_y) if was_trimmed else (0, 0)
                kx = src_w / mp["width"] if mp["width"] else 1.0
                ky = src_h / mp["height"] if mp["height"] else 1.0
                sx, sy = img_w / orig_size[0], img_h / orig_size[1]

                def to_page(x, y, kx=kx, ky=ky, ox=ox, oy=oy, sx=sx, sy=sy):
                    px = min(max((x * kx - ox) * sx, 0), img_w)
                    py = min(max((y * ky - oy) * sy, 0), img_h)
                    return int(px), int(py)
                page_text = mokuro_text_blocks(mp["blocks"], to_page)
            elif ppocr_engine:
                # Read on the full-resolution page, then scaled to the written one like Mokuro's.
                record = ppocr.read_page(ppocr_engine, source_img, rtl=not (args.ltr or args.webtoon))
                rx, ry = img_w / source_img.width, img_h / source_img.height

                def to_page(x, y, rx=rx, ry=ry):
                    return int(min(max(x * rx, 0), img_w)), int(min(max(y * ry, 0), img_h))
                page_text = mokuro_text_blocks(record["blocks"], to_page)
            # Panel boxes stay in resized page space (panels.idx records the page at that size);
            # only the crop is taken from the original, so map the rect back across.
            panel_scale_x = source_img.width / img_w
            panel_scale_y = source_img.height / img_h

            # Write the page to a canonical, trivially-sortable filename.
            if args.mono:
                # 1-bit Floyd-Steinberg-dithered BMP (convert("1") defaults to FS dithering). The
                # device renders these BW-only, in a single fast refresh.
                img.convert("L").convert("1").save(os.path.join(args.output_dir, f"page_{page_idx:04d}.bmp"), "BMP")
            else:
                ext = Path(src_path).suffix.lower()
                if ext not in (".jpg", ".jpeg", ".png"):
                    ext = ".jpg"
                    img.convert("RGB").save(
                        os.path.join(args.output_dir, f"page_{page_idx:04d}{ext}"), "JPEG", quality=92
                    )
                elif was_resized or was_trimmed or src_is_progressive:
                    # Resized: the source file no longer matches -- re-encode in the source's own
                    # format so the output keeps its extension (PNG stays PNG, JPEG stays JPEG).
                    # Progressive: the bytes still match, but re-encode anyway so the page lands on
                    # the device as baseline. The firmware decodes progressive JPEGs from their DC
                    # coefficients alone -- a one-eighth-resolution preview scaled back up -- and
                    # refuses the subsampled split-DC variant outright, so passing one through
                    # costs detail at best and the whole page at worst.
                    if ext == ".png":
                        img.save(os.path.join(args.output_dir, f"page_{page_idx:04d}{ext}"), "PNG", optimize=True)
                    else:
                        img.convert("RGB").save(
                            os.path.join(args.output_dir, f"page_{page_idx:04d}{ext}"), "JPEG", quality=92
                        )
                else:
                    shutil.copy(src_path, os.path.join(args.output_dir, f"page_{page_idx:04d}{ext}"))

            if args.webtoon:
                # Already one top-to-bottom column, cut at its own gutters -- reordering a
                # single column can only move boxes away from what the cut established.
                boxes = detect_webtoon_panels(img)
            else:
                # The model looks at the full-resolution page; the boxes come back in the stored
                # page's pixels, like everything downstream.
                frames, text_boxes = detect_panels(source_img, img)
                if page_text:
                    # Mokuro's or PP-OCR's blocks mark the bubbles too, so panel crops grow over them.
                    text_boxes = list(text_boxes) + [b["box"] for b in page_text]
                if not frames:
                    frames = [[0, 0, img_w, img_h]]
                # Order on the frames as drawn, then grow the crops over the
                # bubbles -- expand_panels_over_text() is index-preserving, so
                # the reading order established here survives the expansion.
                strip_order = (None if args.no_yonkoma_detect
                               else yonkoma_reading_order(frames, img_w, rtl=not args.ltr))
                if strip_order is not None:
                    frames = strip_order
                else:
                    frames = sort_panels_reading_order(frames, rtl=not args.ltr, column_major=args.yonkoma)
                boxes = expand_panels_over_text(frames, text_boxes, img_w, img_h)

            # Crop and save every panel first (fast, local) before dispatching
            # the slow network calls concurrently -- OCR is I/O-bound (network
            # latency dominated), so running a page's panels in parallel turns
            # ~N x call_latency into ~call_latency per page.
            panel_paths = []
            panel_rects = []
            ocr_temp_paths = []
            for panel_idx, box in enumerate(boxes):
                x1, y1, x2, y2 = box
                mx1 = max(0, x1 - args.panel_margin)
                my1 = max(0, y1 - args.panel_margin)
                mx2 = min(img_w, x2 + args.panel_margin)
                my2 = min(img_h, y2 + args.panel_margin)

                # Skip saving a panel crop when it covers essentially the
                # whole page -- the renderer falls back to displaying the
                # full-page image anyway, so the crop is a redundant copy.
                panel_path = None
                if not is_full_page_panel(box, img_w, img_h):
                    cropped = source_img.crop((
                        max(0, round(mx1 * panel_scale_x)),
                        max(0, round(my1 * panel_scale_y)),
                        min(source_img.width, round(mx2 * panel_scale_x)),
                        min(source_img.height, round(my2 * panel_scale_y)),
                    ))
                    # Fit the panel itself to the screen, exactly as the page was fitted: the
                    # firmware zooms a panel to fill the display, so this is the size it is
                    # actually shown at -- and the one it should be dithered at.
                    cropped = fit_to_device(cropped, device_target)
                    panel_dir = os.path.join(args.output_dir, PANEL_CROP_SUBDIR)
                    os.makedirs(panel_dir, exist_ok=True)
                    if args.mono:
                        panel_path = os.path.join(panel_dir, f"p{page_idx}_{panel_idx}.bmp")
                        cropped.convert("L").convert("1").save(panel_path, "BMP")
                    else:
                        panel_path = os.path.join(panel_dir, f"p{page_idx}_{panel_idx}.jpg")
                        cropped.convert("RGB").save(panel_path, "JPEG", quality=90)
                ocr_path = panel_path
                if ocr_path is None and api_key:
                    # A full-page panel has no crop, but its text still needs reading: a splash page,
                    # or every page when detection finds no borders (the grid fallback without YOLO),
                    # used to come through with no text and so no word lookup at all. OCR the same
                    # margin rect a crop would have covered, from a temp file that is not kept.
                    ocr_img = fit_to_device(source_img.crop((
                        max(0, round(mx1 * panel_scale_x)),
                        max(0, round(my1 * panel_scale_y)),
                        min(source_img.width, round(mx2 * panel_scale_x)),
                        min(source_img.height, round(my2 * panel_scale_y)),
                    )), device_target)
                    fd, ocr_path = tempfile.mkstemp(suffix=".jpg")
                    os.close(fd)
                    ocr_img.convert("RGB").save(ocr_path, "JPEG", quality=90)
                    ocr_temp_paths.append(ocr_path)
                panel_paths.append(ocr_path)
                panel_rects.append((mx1, my1, mx2, my2))

            if api_key:
                # Every panel is read: cropped panels from their crop, full-page panels from the
                # temp copy made above.
                def _ocr_or_empty(p):
                    return call_gemini_panel_ocr(p, api_key, ocr_prompt) if p else {"blocks": [], "translation": ""}
                with ThreadPoolExecutor(max_workers=min(8, max(1, len(panel_paths)))) as pool:
                    ocr_results = list(pool.map(_ocr_or_empty, panel_paths))
                for temp_path in ocr_temp_paths:
                    os.unlink(temp_path)
            else:
                ocr_results = [{"blocks": [], "translation": ""} for _ in panel_paths]

            mokuro_owned = assign_blocks_to_panels(page_text, boxes) if page_text else None
            panels_with_text = []
            for panel_idx, box in enumerate(boxes):
                x1, y1, x2, y2 = box
                mx1, my1, mx2, my2 = panel_rects[panel_idx]
                ocr_result = ocr_results[panel_idx]
                translation = ocr_result.get("translation", "")
                panel_w, panel_h = mx2 - mx1, my2 - my1

                text_blocks = list(mokuro_owned[panel_idx]) if mokuro_owned else []
                for b in ocr_result.get("blocks", []):
                    text = b.get("text", "").strip()
                    if not text:
                        continue
                    bbox = b.get("bbox_2d")
                    if bbox and len(bbox) == 4:
                        ymin, xmin, ymax, xmax = bbox
                        # Relative to the margin crop Gemini was shown (mx1, my1), not the panel
                        # frame: offsetting from the frame shifted every box by the margin, a third
                        # of a character on the page -- enough to land a tap on the wrong one.
                        tx1 = mx1 + int(xmin / 1000 * panel_w)
                        ty1 = my1 + int(ymin / 1000 * panel_h)
                        tx2 = mx1 + int(xmax / 1000 * panel_w)
                        ty2 = my1 + int(ymax / 1000 * panel_h)
                    else:
                        tx1, ty1, tx2, ty2 = x1, y1, x2, y2
                    line_text, lines, vertical = block_lines_from_ocr(b, mx1, my1, panel_w, panel_h)
                    text_blocks.append({"box": [tx1, ty1, tx2, ty2], "text": line_text or text,
                                        "lines": lines, "vertical": vertical})

                panels_with_text.append({"box": box, "text_blocks": text_blocks, "translation": translation,
                                         "crop": [mx1, my1, mx2, my2]})
                total_panels += 1
                total_text_blocks += len(text_blocks)

            page_data = encode_page(panels_with_text)
            idx_records.append((dat_offset, len(page_data), min(img_w, 0xFFFF), min(img_h, 0xFFFF)))
            dat_chunks.append(page_data)
            dat_offset += len(page_data)

            # Rewrite panels.idx/panels.dat after every page so a crash (or a
            # single panel's API call hanging) never loses already-completed
            # pages' work -- each rewrite is a small, self-consistent index
            # covering exactly the pages processed so far.
            _write_panel_index(args.output_dir, idx_records, dat_chunks)

        idx_path = os.path.join(args.output_dir, "panels.idx")
        dat_path = os.path.join(args.output_dir, "panels.dat")
        idx_size = os.path.getsize(idx_path)
        dat_size = os.path.getsize(dat_path)
        print(f"\nOutput in {args.output_dir}:")
        print(f"  {idx_path}: {idx_size:,} bytes ({len(pages)} pages)")
        print(f"  {dat_path}: {dat_size:,} bytes")
        print(f"  Total: {(idx_size + dat_size) / 1024:.1f} KB")
        print(f"  Panels: {total_panels} ({total_panels / max(len(pages), 1):.1f}/page avg)")
        print(f"  Text blocks: {total_text_blocks}")
        if toc_entries:
            write_toc(args.output_dir, toc_entries)
        if not args.legacy:
            pack_into_matcha(args.output_dir)
        print("Done.")
    finally:
        shutil.rmtree(work_dir, ignore_errors=True)


if __name__ == "__main__":
    main()

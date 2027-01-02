# File Formats

These formats describe the SD-card cache files under
`/.crosspoint/epub_<hash>_<size>_<mtime>/`.
All POD fields are written in the ESP32 little-endian representation used by
`Serialization.h`; strings are length-prefixed UTF-8.

## `book.bin`

### Version 12

`book.bin` stores EPUB metadata plus lookup tables for spine and TOC entries.
The current firmware writes this version from `BookMetadataCache`.

Version 12 stores TOC titles without soft hyphens (U+00AD). The layout is
unchanged from version 11.

`toc_read`, a one-byte file beside `book.bin`, records reads of a table of contents that left `book.bin` without
one. The byte is the number of failed reads, or 3 once no more reads are made. When a book is opened, a
`book.bin` with no table of contents is built again while `toc_read` is missing or holds less than 3: older
firmware missed a nav document written in capitals (`<NAV EPUB:TYPE="toc">`). Only `book.bin` is built again;
the CSS cache and cached pages stay.

A build that finishes with an empty table of contents writes 3 when the read completed: the book has no nav or
NCX, or one of them was parsed. When the nav and NCX both failed to parse (heap, card or parse error), the count
goes up by one. A reread that fails before it writes `book.bin` also adds one; one that fails while writing it
removes `book.bin`, and the book is built as a new one. A cancelled build changes nothing. Building a new
`book.bin` (a new book, or a `book.bin` that could not be used) removes `toc_read` first. So a book that really
has no table of contents is read once, and a failing one at most 3 times.

Version 11 appends one byte to the metadata block: `pageProgressionRtl`, 1 when
the OPF spine declares `page-progression-direction="rtl"`. The reader opens a
Chinese book vertically when it is set; Japanese books are vertical regardless.

ImHex pattern:

```c++
import std.mem;
import std.string;
import std.core;

#define EXPECTED_VERSION 12
#define MAX_STRING_LENGTH 65535

struct String {
    u32 length [[hidden, comment("String byte length")]];
    if (length > MAX_STRING_LENGTH) {
        std::warning(std::format("Unusually large string length: {} bytes", length));
    }
    char data[length] [[comment("UTF-8 string data")]];
} [[sealed, format("format_string"), comment("Length-prefixed UTF-8 string")]];

fn format_string(String s) {
    return s.data;
};

struct Metadata {
    String title [[comment("Book title")]];
    String author [[comment("Book author")]];
    String language [[comment("Book language code")]];
    String coverItemHref [[comment("Path to cover image")]];
    String textReferenceHref [[comment("Path to guided first text reference")]];
    u8 pageProgressionRtl [[comment("1 when the spine is page-progression-direction=\"rtl\"")]];
};

struct SpineEntry {
    String href [[comment("Resource path")]];
    u32 cumulativeSize [[comment("Cumulative uncompressed spine size through this entry")]];
    s16 tocIndex [[comment("Index into TOC, or inherited/previous TOC index when no direct entry exists")]];
};

struct TocEntry {
    String title [[comment("Chapter/section title")]];
    String href [[comment("Resource path")]];
    String anchor [[comment("Fragment identifier")]];
    u8 level [[comment("Nesting level")]];
    s16 spineIndex [[comment("Index into spine (-1 if none)")]];
};

struct BookBin {
    u8 version;
    if (version != EXPECTED_VERSION) {
        std::error(std::format("Unsupported version: {} (expected {})", version, EXPECTED_VERSION));
    }

    u32 lutOffset [[comment("Offset to lookup tables")]];
    u16 spineCount;
    u16 tocCount;

    Metadata metadata;

    u32 currentOffset = $;
    if (currentOffset != lutOffset) {
        std::warning(std::format("LUT offset mismatch: expected 0x{:X}, got 0x{:X}", lutOffset, currentOffset));
    }

    u32 spineLut[spineCount] [[comment("Spine entry offsets")]];
    u32 tocLut[tocCount] [[comment("TOC entry offsets")]];

    SpineEntry spines[spineCount];
    TocEntry toc[tocCount];
};

BookBin book @ 0x00;

u32 fileSize = std::mem::size();
u32 parsedSize = $;
if (parsedSize != fileSize) {
    std::warning(std::format("Unparsed data detected: {} bytes remaining at offset 0x{:X}", fileSize - parsedSize, parsedSize));
}
```

## `pageglyphs.bin`

PSRAM boards only. Lives in the book's cache directory and holds the TTF glyph bitmaps of the page the
book was closed on (`PageGlyphSnapshot`). Reopening the book loads them into the font caches, so the
first page draws without FreeType. It is rewritten on every close. At most 128 KB.

### Version 1

All values little-endian.

- `u32` magic `PGS1`, `u16` version (1), `u16` section count
- One section per font:
  - `i32` font ID, `u32` font content key (`TtfEpdFont::contentKey()`), `u32` size in 26.6 pixels,
    `u8` 1 for 2-bit glyphs, `u16` record count
  - Per record: `u8` style, `u32` codepoint, `u16` advanceX, `u8` width, `u8` height, `i16` left,
    `i16` top, `u16` bitmap length, then the bitmap packed as the glyph cache stores it

A section whose font is not loaded, or whose content key, size or bit depth differs, is skipped. Bump the
version when glyph rasterization or packing in `TtfEpdFont` changes.

## `chapter_css/<spine>.bin`

The CSS rules that one chapter can use, so that a new layout after a change of text size does not read the whole
stylesheets and the chapter's HTML again. The format and version are those of `css_rules.cache`, with no stylesheet
table. The rules of the book's stylesheets come first, then those of the chapter's own `<style>` blocks. Rules for both
text directions are in the file. It does not depend on any setting.

The file is written at the first layout of the chapter, through a temp file that is renamed. A damaged file or one of
another version is written again. The folder is deleted before a new `css_rules.cache` is put in place. Nothing is saved
when the memory runs out or a card read fails.

## `section.bin`

### Version 152 (fork numbering)

No change to the records. Words with a dash or a word joiner at an edge (`word—`, `—word`, `word&#x2060;—`) are
hyphenated. The edge character stopped this before. Cached pages are rebuilt.

### Version 151 (fork numbering)

No change to the records. Headings follow the `font-weight` of the book's CSS and are bold when it sets none. The weight
of a block also applies to the blocks inside it. Cached pages are rebuilt.

CSS cache version 38: a `font-weight` above 500 is stored as bold. Before, it was 700 and above in rules and 600 and
above in `@font-face`. Unknown values and numbers outside 1 to 1000 are ignored. The record layout is the same. Older
CSS caches and their sections are rebuilt.

CSS cache version 37: `auto` for an image's `width` or `height` is stored as length unit 6, so it replaces the size set
by a less specific rule. The record layout is the same. Older CSS caches and their sections are rebuilt.

### Version 150 (fork numbering)

No change to the records. Each footnote is stored on the page its reference is drawn on. Before, words hyphenated
earlier in the paragraph could put it one page too early. Cached pages are rebuilt.

### Version 149 (fork numbering)

No change to the records. A line of a heading ends where the next word does not fit. The lines were made as even as
possible before. Cached pages are rebuilt.

### Version 148 (fork numbering)

No change to the records. The spaces U+2000 to U+2005, `&ensp;` and `&emsp;` are saved as one or more ordinary spaces of
about the same width. A line can end there when the gap is wider than one ordinary space. U+3000 is saved the same way,
except in Chinese, Japanese and Korean books and in books with no language set. Cached pages are rebuilt.

### Version 147 (fork numbering)

No change to the records. An inline element puts more kinds of space in the line: what its text leaves free of a fixed
`width` (`display: inline-block` or `float`), its `letter-spacing` after the last letter, and white space from
`::before` and `::after`. Cached pages are rebuilt.

CSS cache version 36: rules for `::before` and `::after` with a `content` are stored. A record has one more byte, after
the font family: 0 = no `content`, 1 to 254 = white space, 1 plus its width in eighths of an em, 255 = anything else.

### Version 146 (fork numbering)

No change to the records. An inline element with `display: block`, such as each `<span>` of
`<h1><span>Chapter 1</span><span>Title</span></h1>`, has lines of its own. The left and right margin and padding of an
inline element are saved as spaces in the line. Headings are not justified. Cached pages are rebuilt.

CSS cache version 35: `display` has a new value 3 for `inline` and other values that are not a block. `float: left` or
`right` is bit 5 of the text flags, with bit 31 of the defined flags. The record layout is the same. Older CSS caches
are rebuilt.

### Version 144 (fork numbering)

No change to the records. The anchors of a chapter now point to the page their text is on, also inside a long paragraph,
after a heading that moved to the next page and in table cells. Cached pages are rebuilt.

CSS cache version 34: the lowest bit of a rule's `font-family` key is 1 when the list names a sans-serif family
(`CSS_FONT_SANS_BIT`), so one key can match a book font and the separate Gothic font. The signature of the publisher
fonts in the header also covers the Gothic font. `font-family: inherit` and `unset` are no longer stored. The record
layout is the same. Older CSS caches are rebuilt.

### Version 143 (fork numbering)

`PageLink` ends with a new byte, `note`: 1 when the link is a reference to a footnote, else 0. A tap on such a link
shows the note in the footnote panel. Text with `vertical-align: top` or `text-top` and a font size of 0.85 em or less
is superscript. Cached pages are rebuilt.

The file now starts with a state byte: 255 for a whole chapter, 141 for a build that stopped early, 0 for a build that
was cut off. The version follows it as the first header value. Before, the first byte was the version, or 282 minus the
version for a build that stopped early. Each number was then used twice: such a file of version 139 started with 143.
The values 141 and 255 were never used, so no older file is read as a new one, whatever the next version is.

### Version 140 (fork numbering)

Bit 3 of the TextBlock flags byte marks a line without a reading guideline: the text of an `h1` to `h6` and of table
cells. Upstream marks headings only, with bit 2, which is the display text here.

### Version 139 (fork numbering)

No change to the records. A picture counts as a gaiji (a picture of a rare character inside the text) when its class
contains `gaiji`, in upper or lower case, with no letter (A-Z) directly before or after it: `gaiji`, `gaiji-line`,
`gaiji01`, `img_gaiji`. Before, any class with `gaiji` in lower case counted, also `gaijin`. Vertical text uses the same
rule (version 182). Cached pages are rebuilt.

`sections/<name>.bin.deg` and `vsections/<spine>.bin.deg` mark a chapter that was saved on low memory without all of its
CSS. In vertical text some characters can also be missing. The file holds one u32: the largest free memory block, in
bytes, measured before the chapter was laid out. For a horizontal chapter laid out in the background it is at most
24 KB. When the reader opens the chapter with at least 16 KB more, it lays the chapter out again. A complete layout
deletes the file. Horizontal chapters have this file since this version.

While such a chapter is laid out again, its old file is renamed to `sections/<name>.bin.old` or
`vsections/<spine>.bin.old`. It is deleted once the whole new chapter is saved. It gets its name back when the layout
fails or stops before the end, or, after a power loss, when the reader next opens the chapter. After a failed layout,
the `.deg` file holds the largest free block measured before that layout.

### Version 138 (fork numbering)

No change to the records. A printed page number (`role="doc-pagebreak"`, `epub:type="pagebreak"`) is left out everywhere,
also in a table cell or when it is a picture, and is not counted in text offsets. An element with the `hidden` attribute
that has other elements inside it no longer splits the word before it. A place saved
before, after such a page number in a table, now points too far on by the length of the number. Cached pages are
rebuilt.

### Version 137 (fork numbering)

Binary layout unchanged. A chapter gets the CSS rules of all the classes it uses. With more than 64 different class
names, or a name longer than 48 characters, rules were missing and the chapter was saved without them. When all of them
leave too little memory for the layout, only the first 64 names count, as before. Cached pages are rebuilt.

### Version 136 (fork numbering)

The drop cap trailer of every text block ends with a `u8`: 1 when the letter starts the first word of the text ("T" of
"THE"), 0 when it is a word of its own ("A man") or the line has no drop cap. Dictionary lookup and clippings use it to
put the letter back. The source range of a first word that was cut after its letter now ends at the end of the word;
it was one character short.

Text with letter spacing, from the book or from Character Spacing, is laid out again: every character, the spaces
included, is wider by the spacing once. Before, the spacing counted almost twice in the width of a word, except with
an SD card font, Character Spacing also counted a second time between joined characters (all of Japanese and
Chinese), and the built-in 16 and 18 pt sizes left out the spacing after a word's last letter. The tap area of a link follows its word: it sat too low on a
line with hidden furigana and too high on a line with an enlarged word. The frame of an inline-block element is wide
enough for an enlarged last word. Cached pages are rebuilt.

### Version 135 (fork numbering)

Binary layout unchanged. A character that the reader font lacks is laid out with its width in the font that draws it.
In a Japanese `.cpfont` without Latin letters (UD Digi Kyokasho) every Latin and Hebrew word had an estimated width,
which left large gaps; a font with a replacement glyph gave each such character the width of that glyph. For a reader
font without Latin letters, the `u32` for the publisher fonts is combined with the id of the companion font that
supplies them, here and in the vertical section cache: a different companion rebuilds the pages. Cached pages are
rebuilt.

### Version 134 (fork numbering)

Binary layout unchanged. In a font drawn at a fixed scale (built-in Noto Serif at 16 and 18 pt, an SD card font that
lacks some kanji), `font-variant: small-caps` words are laid out with the width of their small capitals. They had the
width of the lowercase letters. Cached pages are rebuilt.

### Version 133 (fork numbering)

Binary layout unchanged. Under `white-space: pre` or `pre-wrap` a line end in a table is a space, as under
`pre-line`: it started a new line, which split the cell's text out of its row. A `lower-greek` list shows Greek
letters (β.) when the face of the block's font has every letter of the marker, and numbers when it does not: the
page is laid out with what its font, which keys the cache, can draw. CSS cache version 32 keeps the type. Cached
pages are rebuilt.

### Version 132 (fork numbering)

Binary layout unchanged. A chapter whose class attributes are in single quotes (`class='note'`) gets the CSS rules
of those classes; they were filtered out. A list with `list-style-type` `lower-alpha`, `upper-alpha`,
`lower-latin`, `upper-latin`, `lower-roman` or `upper-roman` shows its own markers (b., IV.), not numbers.
`lower-greek` counts in numbers, as the built-in fonts have no Greek letters. A `pre-line` line end in a table
cell is a space. Under `white-space: pre-line` a line end in the source starts a new line, and runs of spaces
collapse. CSS cache version 31 keeps these types, and `pre-line` in bit 4 of the text flags byte. Cached pages
are rebuilt.

### Version 131 (fork numbering)

Binary layout unchanged. Attribute names in capitals (`CLASS=`, `STYLE=`, `ID=`, `HREF=`, `SRC=`, `START=`,
`VALUE=`) are read like lower case. Text hidden by such a class or style is no longer counted in text offsets,
as in vertical books. A list with a Japanese or Chinese `list-style-type` (`cjk-decimal`, `cjk-ideographic`,
`japanese-informal`, `japanese-formal`, `hiragana`, `katakana`, `hiragana-iroha`, `katakana-iroha`) shows
its own numbers with 、 after them, such as 十一、 or い、. Cached pages are rebuilt.

### Version 130 (fork numbering)

Binary layout unchanged. A numbered list starts at the number in its `start` attribute, and an item with a
`value` attribute has that number; the items after it count on from it. Cached pages are rebuilt.

### Version 129 (fork numbering)

Binary layout unchanged. These chapters are laid out differently, so cached pages are rebuilt:

- The Character Spacing setting is added once to a paragraph. Before, it grew down a long paragraph.
- Parts joined without any space (bold and italic letters inside a word, or a web address with Focus
  Reading on) that are wider than a line fill their lines. Before, each part had a line of its own.
- In a `<ruby>` with a hidden and a visible `<rt>`, the visible reading sits over its own characters only.

### Version 128 (fork numbering)

Binary layout unchanged. These chapters are laid out differently, so cached pages are rebuilt:

- Furigana hidden by CSS no longer hides text after it, and a hidden list no longer changes the
  numbers of the list around it.
- Tag names in capital letters (`<P>`, `<H1>`) are the same tags as in lower case.
- A block inside a body with the other text direction keeps its own direction (`dir` or CSS
  `direction`), e.g. `dir="ltr"` inside a right-to-left body.
- Character spacing between the parts of a word counts in the line width, so right-aligned and
  justified lines end at the right edge.
- Words joined by no-break spaces that are wider than a line break at the last no-break space that
  fits.

### Version 127 (fork numbering)

Binary layout unchanged. Arabic ae (U+06D5) now joins the letter before it, so words change and cached
pages are rebuilt.

### Version 126 (fork numbering)

Binary layout unchanged. A footnote label whose text arrived in several pieces lost the spaces
between them ("ChapterII"), so cached labels are rebuilt.

### Version 125 (fork numbering)

Binary layout unchanged. With an SD card font, the capitals that small caps draws are now in the
layout's advance table, so small-caps words laid out at version 124 had widths that were too small.

### Version 124 (fork numbering)

Binary layout unchanged. Words in `font-variant: small-caps` keep their letters, and their style
has SUP and SUB set together (`EpdFontFamily::SMALL_CAPS`). Lowercase letters draw as capitals at
3/4 size, so cached words are rebuilt.

### Version 123 (fork numbering)

Binary layout unchanged. Joiners, variation selectors and soft hyphens draw nothing and take no width,
and a CJK line no longer breaks before them, so cached lines are rebuilt.

### Version 122 (fork numbering)

Binary layout unchanged. CSS `text-transform` now changes the case of Latin, Greek and Cyrillic
letters, not only ASCII, so cached words are rebuilt.

### Version 121 (fork numbering)

Binary layout unchanged. Upstream merge (their v79): closing punctuation after an explicit hyphen
or em dash stays attached to it, so cached line breaks are rebuilt.

### Version 119 (fork numbering)

The furigana byte (after `honorBookInsets`) is 0 when furigana is off and half the ruby scale
when it is on (8.8 fixed point, so 64 at the default 50 %); it was 1 for on. The ruby scale
comes from the Furigana Size setting. The size sets the room above a line with ruby and the
ruby widths, so changing it rebuilds the section. The header length is unchanged. Completed
and partial sections are rebuilt. Book metadata and saved progress are kept.

### Version 118 (fork numbering)

A `u8 hyphenationPatterns` follows `wordSpacingPercent`: 1 when the book's language had
hyphenation patterns while the section was laid out (built in, or its `.cphyph` pack loaded).
Patterns change where words break, so a pack installed, removed or failing to load after a
build makes the section rebuild. Completed and partial sections are rebuilt. Book metadata and
saved progress are kept.

### Version 117 (fork numbering)

Upstream's version 76, merged. Indic text (Devanagari, Bengali, Gurmukhi, Gujarati, Oriya, Tamil,
Telugu, Kannada, Malayalam, Sinhala) is shaped in the book's language. Fonts with shaping data form
conjuncts, reph and positioned marks from the font's OpenType tables (lib/OtShaper), and other
fonts reorder pre-base vowel signs. Both change word widths, so older cached word positions no
longer match. TextBlock flags bit 2 (upstream uses bit 1, which is the per-word font array here)
adds a `displayBytes` count after `paragraphStartWord`, a `displayOff[]` table and a `display[]`
blob. They hold each complex-script word in the form layout measured it in (ShapingTokens.h glyph,
advance and offset tokens, or reordered vowel signs from a font without shaping data), so page
renders draw exactly that without running the shaper. Words without a display entry are resolved
from `text[]` when drawn. Completed and partial sections are rebuilt. Book metadata and saved
progress are kept.

### Version 116 (fork numbering)

Two `u32` chapter text totals are written ahead of the visible-offset LUT and read back from
`visibleLutOffset - 8`: the chapter's visible codepoints (the unit of the page offsets), then the
same count without furigana (`<rt>`) and whitespace. A partial section stores zeros. The status
bar's character count is built from them. Completed and partial sections are rebuilt. Book
metadata and saved progress are kept.

### Version 115 (fork numbering)

The binary layout is unchanged and completed and partial sections are rebuilt. IPA letters, the
bullet operator (∙) and stars (★ ☆) that no reader font has are drawn from a built-in symbol face
instead of a replacement glyph, which changes their width. Book metadata and saved progress are
kept.

### Version 114 (fork numbering)

Upstream's version 75, merged. The binary layout is unchanged and completed and partial sections
are rebuilt. Headings are no longer hyphenated, so a heading that broke inside a word now wraps
whole. Book metadata and saved progress are kept.

### Version 113 (fork numbering)

Upstream's version 74, merged. The binary layout is unchanged and completed and partial sections
are rebuilt. Runtime TrueType advances no longer round up before the final pixel snap, which can
change cached line breaks and word positions. Bitmap fonts and `.cpfont` files are unchanged.
Book metadata and saved progress are kept.

### Version 112 (fork numbering)

The header gains a `u32` after the word spacing: the signature of the publisher fonts (`@font-face`)
the book was laid out with, 0 for none. A section built with other fonts, or with them turned off, is
rebuilt. CSS cache version 29 adds the `font-family` key to each rule record (two bytes after the
per-side borders, defined bit 30), and the book's `@font-face` rules are saved beside it in
`css_fonts.cache`: a version byte, a count, then per face its family key (`u16`), a flags byte (1 bold,
2 italic) and its font path in the EPUB (`u16` length and the bytes).

### Version 111 (fork numbering)

Upstream merge (their versions 72 and 73). The layout format is unchanged. Ruby layout now
follows Chromium's defaults (`ruby-align: space-around; ruby-overhang: auto`): an annotation may
overhang its neighbours by at most half its edge character and a quarter of the neighbouring
word, and a base narrower than its annotation is spaced out to the annotation's width. TrueType
fonts draw and advance `.notdef` for missing glyphs. Lines move, so older sections are rebuilt;
book metadata and progress are kept.

### Version 110 (fork numbering)

Upstream merge (their versions 69 to 71). The layout format is unchanged. Line spacing now
multiplies the font size instead of the font's newline distance (`advanceY`), SD-font layout
rounds each glyph advance to pixels as drawing does, and focus-reading split offsets follow the
visual run order in RTL words. Lines move, so older sections are rebuilt; book metadata and
progress are kept.

### Version 109 (fork numbering)

The layout format is unchanged. CSS text-emphasis marks (bouten) are now stored on each
character of an emphasised CJK run instead of all on the last one. Older sections are rebuilt so
the marks line up with their characters.

### Version 108 (fork numbering)

Upstream merge (their versions 65 to 67). The layout format is unchanged. Justification now
stretches a literal space after a hyphen or ellipsis, and after visual reordering only a space
that continues into a word. A no-break space carried across a soft line wrap no longer indents
the next line. Older sections are rebuilt; book metadata and progress are kept.

### Version 107 (fork numbering)

The layout format is unchanged. A block whose CSS sets `font-size` (a heading, for example) now
stores a per-word scale tag when the reader font is an SD-card font, so it draws at the book's size
instead of body size. Older sections are rebuilt so those headings pick it up.

### Version 106 (fork numbering)

Upstream merge (their versions 63 and 64). The layout is unchanged. Static GIF images are laid out
like JPEG and PNG instead of being skipped, and `font-weight: inherit` / `font-style: inherit` keep
the parent's emphasis. CSS cache version 27 stores `inherit` as value 2 in the existing font-style
and font-weight bytes, so older CSS caches are rebuilt too.

### Version 105 (fork numbering)

`PageBox` stores one border spec per side, top, right, bottom and left, in place of its single
spec byte; each is the `CssStyle` packed spec for that side alone, or 0 for no line. The record is
three bytes longer. Older sections are rebuilt; book metadata and progress are kept.

### Version 104 (fork numbering)

The serialized layout is unchanged. A bordered block inside another bordered block now draws its
own frame, inset within the outer one, and the lines around it move to make room for it. Older
sections are rebuilt; book metadata and progress are kept.

### Version 103 (fork numbering)

Absorbs upstream's version 60. The serialized layout is unchanged. Text that runs straight into a
block or heading start (`text<div>…`) now stays in its own paragraph instead of being joined to the
first word of the new block. Older sections are rebuilt; book metadata and progress are kept.

### Version 102 (fork numbering)

Absorbs upstream's version 57 and the layout parts of upstream #3891 that Matcha ports. The framing
is unchanged except for `PageBox`: its final byte, previously a `filled` bool, is now a fill kind
(0 none, 1 black under an inverted block, 2 light gray under a shaded block). Pagination changes
with widow/orphan control, headings kept with the following block, forced CSS page breaks,
preformatted text, nested `em` font sizes, repeated `<br>` lines and bordered table cells, so older
sections are rebuilt; book metadata and progress are kept.

### Version 99 (fork numbering)

Absorbs upstream's versions 52 to 55. Each TextBlock arena starts with one 8-byte source range per
word (two uint32 chapter-visible codepoint offsets, start inclusive and end exclusive, codepoints
absorbed by NFC composition included), and the block header gains a uint16 `paragraphStartWord`
after `textBytes` (the visual index of the paragraph's first logical word, or `UINT16_MAX`). Both
anchor clippings. The high bit of a word's style byte marks a discretionary hyphen. Older sections
are rebuilt; book metadata and progress are kept.

### Version 98 (fork numbering)

Absorbs upstream's version 51. The layout is unchanged: a long paragraph laid out in several
chunks no longer repeats its first-line indent and top spacing mid-paragraph, so lines move and
older sections are rebuilt.

### Version 97 (fork numbering)

Absorbs upstream's version 50. The header adds `paragraphIndentSpaces` after
`extraParagraphSpacing`. The value participates in cache validation, so sections with different
indentation settings are rebuilt.

### Version 94 (fork numbering)

Carries upstream's v45 to v48. Internal EPUB links keep CSS superscript and
subscript positioning; ordered lists number their items and
`list-style-type: none` suppresses markers; the section header gains signed
`characterSpacing` (pixels) and unsigned `wordSpacingPercent`, both part of cache
validation, with each TextBlock's BlockStyle storing only `characterSpacing`; and
Hangul no longer has implicit break opportunities between syllables — Korean
wraps at spaces, justification stretches word spaces only, and with hyphenation
enabled a word may split where the CJK line-breaking rules allow, without an
inserted hyphen. The header grew and line breaking moved, so v93 caches neither
parse nor match.

### Version 92 (fork numbering)

Each file in `sections/*.bin` stores one laid-out spine section. The header is
also the cache-busting key: if any layout-affecting setting differs from the
current reader settings, the section is discarded and rebuilt.

Version 92 keeps the version 91 framing unchanged. A drop cap is now sized
against the vertical advance the lines beside it are actually emitted with —
the reader's line-spacing factor and the block's CSS `line-height` — instead of
the font's raw leading. Under tighter leading the enlarged letter came out
taller than the column it reserved, so it ran through the first full-width line
below the reserved lines. The reserved column and the opening lines' breaks
change with it, so cached sections must be rebuilt.

Version 91 keeps the version 90 framing unchanged. Only the geometry stored in
`PageBox` changes: a bordered block's closing edge is no longer allowed above
the bottom of the last line inside it. The edge is still pulled up toward the
text to absorb trailing block spacing, but a block carrying little or none used
to have that pull-up land inside the final line's glyphs, drawing the border
through the text. Because the box height is computed at build time and stored,
existing caches keep the old geometry and must be rebuilt — hence the version
bump rather than a pure code fix.

Version 90 kept the version 89 framing unchanged. An inline `font-size`
that the built-in font ladder cannot serve — a single-size SD-card reader font
has no 12/14/16/18pt siblings to snap to — is now honoured by scaling the
glyph bitmap instead of being dropped, at a scale snapped to an eighth. The
per-word font slot carries that scale as a negative tag rather than a font id.
`<small>` runs that previously rendered at body size are now narrower, so any
line containing one breaks and positions differently.

Version 89 extends the drop cap trailer with the opening mark's codepoint
(u32, zero when there is none), so the record is 4 bytes longer than version
88's and the two framings are not interchangeable. Punctuation a paragraph
opens with before its initial — the em dash of a French chapter opening —
now leaves the text flow together with the letter and is drawn at body size
immediately left of it. Left in the flow it appeared to the *right* of the
initial, because the flow begins where the reserved column ends.

Version 88 keeps the version 85 serialized layout unchanged. It was bumped
because the initial no longer has to be the paragraph's first token: a French
chapter opening (`—&#160;<span class="let">L</span>…`) tokenizes the em dash
and the no-break space ahead of the lettrine, and those paragraphs now get the
reserved column and reflowed opening lines as well.

Version 87 keeps the version 85 serialized layout unchanged. It was bumped
because a paragraph opened by an enlarged single-letter span
(`<p><span class="lettrine">L</span>…`) is now treated as an initial as well,
which is how many trade EPUBs mark a drop cap up instead of using a
pseudo-element at all. Those paragraphs gain the reserved column and the
reflowed opening lines a version 86 cache was built without.

Version 86 keeps the version 85 serialized layout unchanged. It was bumped
because the drop cap selector is now also recognised in its CSS 2.1 one-colon
spelling (`p:first-letter`, alongside `p::first-letter`), so a book written
that way gains drop caps — and with them the reserved column and the reflowed
opening lines a version 85 cache was built without.

Version 85 extends each text block's record with a drop cap trailer — the
enlarged letter's codepoint (u32), its ink origin relative to the block (two
i16), its glyph magnification (u8) and the face it is drawn in (u8, bits 0-1),
all zero on the lines that have none.
The layout changes with it: a paragraph whose stylesheet declares
`::first-letter { font-size: ... }` at 2x or more now takes that letter out of
the text flow and reserves a column for it, so the opening lines are broken to
a narrower width and their words sit at new x positions.

Version 84 keeps the version 83 serialized layout unchanged. It was bumped
because, in French books, a word ending in a hyphenated subject pronoun
("songeai-je", "pense-t-il", "dit-elle") is now split into extra word tokens
so the verb and the pronoun are each independently selectable for dictionary
lookup, while a lexicalized compound like "rendez-vous" stays one token. This
changes the token count and positions on any page cached under v83 that
contains such a word.

Version 83 merges upstream's v43 and v44 changes into the fork's format:
paragraph base direction no longer follows a direction change on an inline
element, and each serialized page now carries the internal-link rectangles the
reader uses for touch navigation. Older caches neither match the new line
positions nor parse the extended page body.

Version 81 merges upstream's v41 change into the fork's format: simple HTML
table rows are laid out as positioned columns rather than flattened paragraphs
with synthetic row/cell labels, so any cached page holding a table has the wrong
geometry.

Version 76 merges upstream's v37 change into the fork's format: the fixed-size
footnote href field grows from 96 to 256 bytes for long calibre paths, taking
each serialized footnote record from 128 to 288 bytes. Older section caches
cannot be read under the new framing and are rebuilt.

Version 75 is binary-identical to version 74. The version was bumped because a
`font-size` on `<html>` or `<body>` is no longer applied to layout: it restates
the base text size, and the reader's own font already *is* that base (every
declaration resolves against it), so applying it sized whole books away from the
user's setting. Pages cached by v74 hold the publisher-sized layout.

Version 41 keeps the version 40 serialized layout unchanged. It was bumped
because simple HTML table rows are now laid out as positioned columns rather
than flattened paragraphs with synthetic row/cell labels.

Version 40 keeps the version 39 serialized layout unchanged. It was bumped
because ruby groups now remain intact when large text blocks are soft-flushed.

Version 39 keeps the version 38 serialized layout unchanged. It was bumped
because image top margins are now clamped to keep full-height images within the
page viewport.

Version 38 keeps the version 37 serialized layout unchanged. It was bumped
because Focus Reading now permits line breaks at visible hyphens and dashes
and hyphenates focus-split words as a whole, changing cached page layout.

Version 37 increases the fixed-size footnote href field from 96 to 256 bytes.
This changes each serialized footnote record from 128 to 288 bytes, so older
section caches must be discarded and rebuilt.

Version 36 keeps the version 35 serialized layout unchanged. It was bumped
because ruby and justified text positioning and CJK line breaking now use
corrected word measurements, so version 35 cached page layouts no longer match.

Version 70 merges upstream's v35 change into the fork's format: the header
gains a fifth `uint32_t` offset and a `uint32_t` entry per page for the
visible-text offset LUT. The fork additionally appends a section-wide footnote
table whose offset sits in the file's final 4 bytes. The other section LUTs
remain unchanged.

Version 34 is binary-identical to version 33. The version was bumped because
word-gap suppression was narrowed to tokens glued together in the source: v33
dropped the gap between any two words meeting at a CJK break opportunity, which
collapsed the spaces between Hangul words, so v33 word positions no longer match
what the layout engine now produces.

Version 30 is binary-identical to version 29. The version was bumped because
Arabic contextual shaping changed text measurement (`getTextAdvanceX` now
measures the shaped visual text), so word positions cached by v29 no longer
match what `drawText` renders.

Version 28 introduced serialized word style bits for underline, strikethrough,
superscript, and subscript. The format also includes:

- cache-busting fields for paragraph alignment, hyphenation, embedded CSS,
  image rendering mode, and Focus Reading
- page offset LUT
- per-page visible-text offset LUT (zero-based Unicode codepoints in `<body>`)
- anchor-to-page map for fragment and footnote navigation
- paragraph and list-item LUTs retained for navigation and legacy sync fallback
- optional per-word Focus Reading split metadata
- per-page footnote entries
- serialized word style bits for underline, strikethrough, superscript, and
  subscript
- flat TextBlock word storage (v29): per-word arrays plus one shared
  NUL-terminated text blob, replacing v28's length-prefixed word strings. The
  on-disk order mirrors the in-RAM arena so the firmware reads a whole block
  payload with a single allocation and a single SD read

ImHex pattern:

```c++
import std.mem;
import std.string;
import std.core;

#define STATE_WHOLE 255
#define STATE_PARTIAL 141
#define EXPECTED_VERSION 144
#define MAX_STRING_LENGTH 65535
#define FOOTNOTE_NUMBER_LEN 32
#define FOOTNOTE_HREF_LEN 256

struct String {
    u32 length [[hidden, comment("String byte length")]];
    if (length > MAX_STRING_LENGTH) {
        std::warning(std::format("Unusually large string length: {} bytes", length));
    }
    char data[length] [[comment("UTF-8 string data")]];
} [[sealed, format("format_string"), comment("Length-prefixed UTF-8 string")]];

fn format_string(String s) {
    return s.data;
};

enum PageElementTag : u8 {
    TAG_PageLine = 1,
    TAG_PageImage = 2,
    TAG_PageHorizontalRule = 3,
    TAG_PageBox = 4
};

enum WordStyle : u8 {
    REGULAR = 0,
    BOLD = 1,
    ITALIC = 2,
    BOLD_ITALIC = 3,
    UNDERLINE = 4,
    STRIKETHROUGH = 8,
    SUP = 16,
    SUB = 32,
    RUBY_CONTINUE = 64
};

enum TextAlign : u8 {
    JUSTIFIED = 0,
    LEFT_ALIGN = 1,
    CENTER_ALIGN = 2,
    RIGHT_ALIGN = 3,
    NONE = 4
};

enum InkMode : u8 {
    Normal = 0,
    Inverted = 1,
    Shaded = 2
};

struct BlockStyle {
    TextAlign alignment;
    bool textAlignDefined;
    s16 marginTop;
    s16 marginBottom;
    s16 marginLeft;
    s16 marginRight;
    s16 paddingTop;
    s16 paddingBottom;
    s16 paddingLeft;
    s16 paddingRight;
    s16 textIndent;
    bool textIndentDefined;
    bool isRtl;
    bool directionDefined;
    s32 fontId [[comment("0 = the reader's font")]];
    s8 letterSpacing [[comment("Character Spacing included")]];
    InkMode inkMode;
    bool inkModeDefined;
};

struct DropCap {
    u32 codepoint [[comment("0 = no drop cap on this line")]];
    u32 prefixCodepoint;
    s16 inkLeft;
    s16 inkTop;
    u8 scale;
    u8 style;
    u8 opensWord [[comment("1: the letter and the first word are one word")]];
};

struct SourceRange {
    u32 start [[comment("Chapter-visible codepoint offset, inclusive")]];
    u32 end [[comment("Chapter-visible codepoint offset, exclusive")]];
};

struct TextBlock {
    u16 wordCount;
    u8 flags [[comment("bit 0: focus arrays present, bit 1: per-word font array present, bit 2: display text present, bit 3: no reading guideline")]];
    u16 textBytes [[comment("Total size of text[], including one NUL per word")]];
    u16 paragraphStartWord [[comment("Visual index of the paragraph's first word, 0xFFFF for a continuation line")]];
    if ((flags & 4) != 0) {
        u16 displayBytes [[comment("Total size of display[], including one NUL per stored entry")]];
    }

    if (wordCount > 0) {
        SourceRange sourceRange[wordCount];
        if ((flags & 2) != 0) {
            s32 wordFont[wordCount] [[comment("Font id, or a negative 256-based scale tag; 0 = block font")]];
        }
        u16 textOff[wordCount] [[comment("Byte offset of word i's text within text[]")]];
        s16 wordXPos[wordCount];
        if ((flags & 1) != 0) {
            u16 wordFocusSuffixX[wordCount] [[comment("Suffix x offset from word start")]];
        }
        if ((flags & 4) != 0) {
            u16 displayOff[wordCount] [[comment("Offset within display[], 0xFFFF = resolve text[] when drawn")]];
        }
        WordStyle wordStyle[wordCount] [[comment("High bit: discretionary hyphen")]];
        if ((flags & 1) != 0) {
            u8 wordFocusBoundary[wordCount] [[comment("UTF-8 byte boundary between bold prefix and suffix")]];
        }
        char text[textBytes] [[comment("All words back to back, each NUL-terminated")]];
        if ((flags & 4) != 0) {
            char display[displayBytes] [[comment("Measured form of complex-script words (shaped glyph tokens, or reordered text from a font without shaping data)")]];
        }
    }

    String ruby[wordCount];
    BlockStyle blockStyle;
    DropCap dropCap;
};

struct ImageBlock {
    String imagePath;
    String srcPath;
    s16 width;
    s16 height;
    bool rotated;
    s16 reserveMargin;
};

struct PageLine {
    s16 xPos;
    s16 yPos;
    TextBlock block;
};

struct PageImage {
    s16 xPos;
    s16 yPos;
    ImageBlock image;
};

struct PageHorizontalRule {
    s16 xPos;
    s16 yPos;
    u16 width;
    u8 thickness;
};

struct PageBox {
    s16 xPos;
    s16 yPos;
    s16 width;
    s16 height;
    u8 sides[4];
    u8 fill;
};

struct PageElement {
    PageElementTag pageElementType;
    if (pageElementType == TAG_PageLine) {
        PageLine pageLine [[inline]];
    } else if (pageElementType == TAG_PageImage) {
        PageImage pageImage [[inline]];
    } else if (pageElementType == TAG_PageHorizontalRule) {
        PageHorizontalRule horizontalRule [[inline]];
    } else if (pageElementType == TAG_PageBox) {
        PageBox pageBox [[inline]];
    } else {
        std::error(std::format("Unknown page element type: {}", pageElementType));
    }
};

struct FootnoteEntry {
    char number[FOOTNOTE_NUMBER_LEN];
    char href[FOOTNOTE_HREF_LEN];
};

struct PageLink {
    char href[FOOTNOTE_HREF_LEN];
    s16 x;
    s16 y;
    s16 width;
    s16 height;
    u8 note;
};

struct Page {
    u16 elementCount;
    PageElement elements[elementCount] [[inline]];

    u16 footnoteCount;
    FootnoteEntry footnotes[footnoteCount];

    u16 linkCount;
    PageLink links[linkCount];
};

struct SectionFootnote {
    u16 page;
    FootnoteEntry footnote;
};

struct AnchorEntry {
    String anchor;
    u16 page;
};

struct AnchorMap {
    u16 count;
    AnchorEntry entries[count];
};

struct ParagraphLut {
    u16 count;
    u16 paragraphIndex[count];
};

struct SectionBin {
    u8 state [[comment("STATE_PARTIAL: the build stopped early. 0: the build was cut off")]];
    u8 version;
    if (version != EXPECTED_VERSION || (state != STATE_WHOLE && state != STATE_PARTIAL)) {
        std::error(std::format("Unsupported version: {} (expected {})", version, EXPECTED_VERSION));
    }

    s32 fontId;
    float lineCompression;
    bool extraParagraphSpacing;
    u8 paragraphIndentSpaces;
    u8 paragraphAlignment;
    u16 viewportWidth;
    u16 viewportHeight;
    bool hyphenationEnabled;
    bool embeddedStyle;
    u8 imageRendering;
    bool focusReadingEnabled;
    bool honorBookInsets;
    u8 furigana [[comment("0 = off, else its size: 51, 64, 77 or 89 for 40, 50, 60 or 70 %; bit 7: generated furigana hidden")]];
    s8 characterSpacing;
    u8 wordSpacingPercent;
    bool hyphenationPatterns;
    u32 extraFontsKey [[comment("Publisher fonts, and the companion of a font without Latin letters")]];

    u16 pageCount;
    u32 pageLutOffset;
    u32 anchorMapOffset;
    u32 paragraphLutOffset;
    u32 listItemLutOffset;
    u32 visibleTextLutOffset;

    Page pages[pageCount];

    u32 pageLut[pageCount] @ pageLutOffset [[comment("Page data offsets")]];
    AnchorMap anchorMap @ anchorMapOffset;
    ParagraphLut paragraphLut @ paragraphLutOffset;
    u16 listItemIndex[pageCount] @ listItemLutOffset;

    u32 visibleChars @ visibleTextLutOffset - 8 [[comment("Chapter text length, 0 in a partial file")]];
    u32 readableChars @ visibleTextLutOffset - 4;
    u32 visibleTextOffset[pageCount] @ visibleTextLutOffset;
    if (state == STATE_PARTIAL) {
        u32 bytesConsumed @ visibleTextLutOffset + pageCount * 4;
        u32 totalBytes @ visibleTextLutOffset + pageCount * 4 + 4;
    }

    u32 footnoteTableOffset @ std::mem::size() - 4;
    u16 footnoteCount @ footnoteTableOffset;
    SectionFootnote footnotes[footnoteCount] @ footnoteTableOffset + 2;
};

SectionBin section @ 0x00;
```

## `html/<spine>.html` (unpacked chapter HTML)

The chapter's HTML as stored in the book, unpacked the first time the chapter is laid out. For a TXT or
Markdown book it is the HTML made by `TxtToHtml`, which starts with a version tag: another tag or file size
deletes it. No reader setting changes the file. `sections/` and `vsections/` builds both read it, so a new
font size, margin or text direction does not unpack the chapter again. It is removed with the book's cache.

The file is written as `html/.tmp_<spine>.html` and renamed when it is complete. A leftover `.tmp_` file is
overwritten when that chapter is unpacked again. A file that is empty or does not parse is deleted and
unpacked again by the next build.

If an SD error stops the rename halfway, the `.tmp_` file can stay, pointing to the same clusters as the final
file. The build leaves it alone, because deleting it would free the data of both. Clearing the cache later
deletes both names and can free the same clusters twice, so check the card on a computer after such an error
(`Could not move ... into the cache` in the serial log).

Space: the uncompressed size of each chapter that was laid out. The sum for a book is listed by
`unzip -l book.epub` for its XHTML files.

## `vsections/<spine>.bin` (vertical section cache)

One file per spine item laid out as vertical text. Unlike `section.bin` it is documented here by
its trailer only; the page records are written and read by `VerticalSection.cpp`.

### Version 185

No change to the records. An inline element with `display: block` has columns of its own, as in horizontal text. Cached
chapters are laid out again.

### Version 184

No change to the records. A number of one or two digits after a space (`２０１２／ 11`) stands upright, as it does
without the space. Before, the space turned it sideways. Longer numbers, and numbers next to a Latin word, are still
sideways. Cached chapters are laid out again.

### Version 183

A link record has a new byte after `continued`, `note`, with the same meaning as in horizontal text (`section.bin`
version 143). Cached chapters are laid out again.

### Version 182

No change to the records. A picture counts as a gaiji by the same rule as in horizontal text (`section.bin` version
139). Before, only the class name `gaiji` itself counted, and a picture with the class `gaiji-line` got a page of its
own in the middle of a sentence. Cached chapters are laid out again.

### Version 181

No change to the records. Vertical text now reads the book's CSS in the same way as horizontal text. Rules for nested
elements apply (`.note p`, `div > p`). Before, one table of at most 256 rules served the book. Now each chapter loads
the rules that it can use, up to 1500 with 256 different styles (see `chapter_css`). Several rules for one element are
combined before the block values are read from them, so a hanging indent can take its padding from another rule. Font
sizes are no longer rounded to 1/32. Cached chapters are laid out again.

The file `css_vstyles.cache` beside `css_rules.cache` is not used any more. A book opened with older firmware can still
have it. It is deleted when the book's cache is cleared.

### Version 180

No change to the records. Text that `display: none` hides is not counted in text offsets, as in horizontal text. Before,
it was counted in vertical text only. A bookmark, highlight or reading position saved before in a vertical chapter now
points too far on, by the length of the hidden text before it. As in horizontal text, the offsets of such a chapter now depend on
**Embedded Style**, and a position synced with KOReader is off by the length of the hidden text, since the sync does not
read the CSS. Cached chapters are laid out again.

The anchor table also has the ids of printed page numbers and of elements with the `hidden` attribute, except on a
`<span>` that the table of contents does not link to. Links to them lead to the place where the element stands.

### Version 179

A glyph record's `byteOffset` field (u32) holds the byte offset in bits 0 to 15 and the low 16 bits of the glyph's text
offset in bits 16 to 31 (20 and 12 bits before). A glyph now starts less than 65280 codepoints after the one before it.

`display: none` hides an element, also from `style=""`. It was shown before. Its text is not on the page but still counts
in text offsets (until version 180). Of the CSS rules for an element the most specific one wins (`p.x` over `.x` over `p`), then
one written for vertical text (`.vrtl`), then the later one, for every property. Only `font-weight` followed that before; the others took the later rule. `text-align: left`,
`start` or `justify` clears a centring rule, `border: none` a frame and `margin: 0` a margin. A `font-size` on `<body>` or `<html>` is ignored, as in horizontal
text: the reader's font size is the size of the body text. Cached chapters are laid out again.

### Version 178

No change to the records. On a page before an image page, a column that a mark or a bracket made shorter is spread to
the foot, as on other pages. Before, such a column could also loosen a short line in the same column of the page after the image. A character
that goes back to the page before keeps its bold and its emphasis dots, and a small kana its place at the right of
the column. The gap after a Latin word or an ellipsis is measured in the font of the text after it, also when the
same character came earlier in another publisher font. Text offsets are the same as before. Cached chapters are laid out again.

### Version 176

No change to the records. A Latin phrase that is split over two columns or pages gives each part the text offset of
its own first letter. Every part had the offset of the phrase, so a highlight of the second part moved to the first
words of the phrase when the font size changed. A page that starts with such a part starts at that offset. A space
before a sideways word is not counted as its first letter. A character in a larger CSS size that does not fit the
rest of its column starts the next one, and an opening bracket before it moves with it: it stuck out below the
column. The marker of a list in a table cell starts below the text of the cell before it when that text has another
size: it was drawn over larger text. A mark after a sideways word at the foot of a column hangs below the word or
takes it along to the next column: it was drawn over the word. A Latin phrase of more than 65 characters is cut at a
space. A word longer than its column is placed alone, and the rest of its phrase goes on in the next column. Two
marks of different sizes close up by the white half of the mark that has it. A `<br>` at the end of a page is kept
before a mark that may not start a column. On a page of one column, the space that marks give up no longer moves the
first characters of the next page over each other. Cached chapters are laid out again.

### Version 175

No change to the records. A sideways word or number takes the length it is drawn with when its size differs from the
text above it in the column: larger text was drawn over by the characters after it, smaller text ended its column
early. The gap before and after it is measured with each neighbour's own size. Text offsets are the same as before.
Cached chapters are laid out again.

### Version 174

No change to the records. `font-weight: normal` clears bold set by CSS: from a later or more specific rule, a
`style` attribute or an inner element, as in horizontal text. `<b>` and `<strong>` stay bold. A `lower-greek` list
shows Greek letters when the reader font's own face has them, else numbers. Text offsets are the same as before.
Cached chapters are laid out again.

### Version 173

No change to the records. A space after an inline element is kept: `<b>word</b> next` showed "wordnext". A class
attribute is split into class names at any white space, not only at spaces. Text is bold where a class or a
`style` attribute sets `font-weight: bold`. A list marker in letters or roman numerals (`lower-alpha`,
`upper-roman` and the others) takes one cell, as a number does. An SVG `<image>` with a plain `href` is shown, and
`src` is used before `xlink:href`. A Japanese or Chinese marker
longer than the column (such as 九千九百九十九 in a large font) goes on at the head of the next column, and the
item's text after it; it ran past the foot of the page. A bordered block that ends in a Latin word or a number
keeps its frame round it: with `margin-top` the word could go to the next page without one. Under
`white-space: pre-line` a line end in the source starts a new column, and runs of spaces collapse. Text offsets
are the same as before. Cached chapters are laid out again.

### Version 172

No change to the records. A bordered block whose text ends in the last column of a page has its closing line on
that page. `ID=` and `HREF=` in capitals are read like `id=` and `href=`. A line end in the source starts a new
column only inside `<pre>` or `white-space: pre`, `pre-wrap` or `break-spaces`. Elsewhere it is a space after a
Latin letter and nothing after other text, as in a table cell. A Japanese or Chinese list marker
(`list-style-type: cjk-decimal`, `japanese-informal`, `hiragana` and others) is one `ListMarker` glyph for each
character, one row each down the column, with an empty row before the text. Text offsets are the same as before.
Cached chapters are laid out again.

### Version 171

No change to the records. In a table cell, a space after a link is kept. Text offsets are the same as before.
Cached chapters are laid out again.

### Version 170

A glyph record's `byteOffset` field (u32) now holds two values: the byte offset in the run's text in bits 0 to
19, and the low 12 bits of the glyph's text offset in bits 20 to 31. A reader gets the whole offset back from the
place where the glyph before it ends (or the page's `visibleTextOffset`): the glyph starts at most 256 codepoints
before it and less than 3840 after it.

Text offsets are now counted as horizontal books count them. A `<br>` is not counted. An entity counts as the
characters it stands for, also inside `<rt>`. A gaiji's replacement text is not counted. An offset saved
before this version can be off in either direction: higher by one for each `<br>` or gaiji replacement
character before it in the same run, or lower by the characters of each entity before it in the chapter.
Entities inside hidden elements are no longer laid out, and every entity the horizontal layout knows is shown. Cached chapters are laid out again. See
[Saved text offsets in vertical books](#saved-text-offsets-in-vertical-books) for how older saved places are
corrected.

### Version 169

No change to the records. A table row starts a new column. Its cells follow each other down the column with a gap
of two characters, and a row too long for one column goes on in the next column, one character lower. Header cells
(`<th>`) are bold. `colspan` and `rowspan` change nothing. A numbered list follows its `start` attribute and an item
its `value` attribute. Text offsets are the same as before. Cached chapters are laid out again.

### Version 168

No change to the records. A CSS `text-indent` moves only the first line of a paragraph, not the lines after a
`<br>`. It also works in the first paragraph of a chapter or after an image page, and in a block with a margin
or a border. An empty line is a blank column: the second of two `<br/>` in a row, a `<br/>` alone between two
paragraphs, or a paragraph of `&nbsp;`. At the top of a page it is left out (a `&#160;` or U+3000 is a
character and stays). Text offsets are the same as before. Cached chapters are laid out again.

### Version 167

No change to the records. A glyph's render kind can be 5: the number or bullet of a list item. Its codepoint is
0 and its text (`1`, `•`) is in the page's text pool. It is not part of the book's text, so nothing that counts
characters counts it. The columns of a list item start lower than the text around the list. Text directly before
a nested block, and `<pre>`, start their own columns. Cached chapters are laid out again.

### Version 166

Links inside the book are stored. Each page record gains a link list right after its text offset: a
`u8` count (at most 32), then per link a `u8` id, a `u8` that is 1 when the link started on an earlier
page, the label (`u8` length and text, at most 31 bytes) and the target (`u32` length and text, at most 255
bytes). Each glyph record gains a `u8` after its publisher font: the id of the link the character is in,
0 for none.

The trailer gains a link table between the page index and the anchor table: a `u16` count (at most 128), then
one `u16` page number (from 0) per link in the chapter's list. A link is listed once, with the page it
starts on; links without a label are not listed. The anchor table starts right after it.

Text of more than 170 characters without a change of formatting keeps its CSS text size, publisher font
and indent. Cached chapters are laid out again.

### Version 165

The furigana byte is 0 when furigana is off and half the ruby scale when it is on (8.8 fixed
point, so 64 at the default 50 %); it was 1 for on. The ruby scale comes from the Furigana Size setting.
The size sets the length of a ruby group down the column, the
column gap (at least the ruby width) and the ruby room beside the first column, which above half
size may cost a column. The header length
is unchanged. Cached chapters are laid out again.

The top bit of the line spacing byte is set when the chapter was laid out with Embedded Style off. The
version stays 165: chapters cached with it on never had the bit and stay valid.

### Version 164

No format change. The room for furigana beside the first column no longer counts the part of the
right margin hidden under the bezel, and is taken from the width left over after whole columns, so
no column is lost. Cached chapters are laid out again.

### Version 163

No format change. A full stop, comma or closing bracket right after an opening bracket, as in
（．） or （）, keeps its own em and is no longer drawn over the bracket. Cached chapters are laid
out again.

### Version 162

The header gains two `u32` chapter text totals after the page index offset: the chapter's visible
codepoints, then the same count without furigana (`<rt>`) and whitespace. Both are zero until the
build finishes. Cached chapters are laid out again.

### Version 161

No format change. A column that starts with an opening bracket and is squeezed to pull one more
character in keeps the characters after the bracket clear of it. Cached chapters are laid out again.

### Version 160

The header gains a `u32` after the right margin: the publisher-font signature, as in `section.bin`
version 112. Each glyph record gains a `u8` after its size: the publisher font it is drawn in (0 = the
reader font, 1 or 2 = one of the book's families).

### Version 159

Each glyph record gains a `u8` after its line-head flag: the CSS `font-size` the character is set at,
in eighths of the body size (8 = as is), snapped as horizontal text snaps it. A character advances
down its column by its own size, and a column is as wide as the largest text in it. v158 caches are
rebuilt once.

### Versions 144 to 158

No format change; each rebuilds the cached pages once for a layout fix. In 148, a chapter applies
the stylesheets its linked ones `@import` (EBPAJ boxes, rules and indents), a block holding only an
image no longer hides the styled blocks after it, and styled elements nested in a block before its
first text merge into it. In 149, what follows a merged element continues with the outer element's
params alone, so it is not framed with the element before it. In 150, a GIF page stores the image's own size
instead of the full-page placeholder, since static GIFs are now decoded. In 151, group ruby stays
in one column with its reading set over the whole group. In 152, an opening bracket after 。 or 、
keeps half an em, more pairs stay together across columns and pages, and a paragraph's first column
honours the book's text-indent. In 153, a paragraph that starts a page starts in its first column,
not after a blank one. In 154, an opening bracket moves with the ruby group after it when the group
moves to the next column. In 155, a chapter cached without block styling on low heap is rebuilt styled
once an open has more room, and chapters cached unstyled before are rebuilt once. In 156, a column
shortened by oidashi spreads by at most an eighth of an em between characters and otherwise ends short
of the foot. In 157, a paragraph nested in another block whose text ends inside an inline element (a
`<span>`, `<em>`, `<ruby>`) starts its own column again instead of running on from the previous paragraph.
In 158, `text-align: right`/`end` sets a column at the foot, and auto margins at the head and foot of a block (EBPAJ `.block-align-center` / `-end`) centre the block along the column or push it
to the foot. CSS cache version 28 stores a margin's `auto` as its own unit (resolving to 0 everywhere
else), so CSS caches are rebuilt too.

### Version 143

The page index (`pageCount` × `u32` file offsets) is followed by the **anchor table**, which lets
TOC and footnote jumps land on their page:

```
u16 count
count × {
  u32 length
  u8  id[length]   // element id, UTF-8, no terminator
  u32 offset       // see below
}
```

`offset` is the element's visible text offset in its low 31 bits. The top bit
(`ANCHOR_BEFORE_IMAGE`, `0x80000000`) is set when nothing that is laid out lies between the
anchor and the next image; the offset is then the image's own (inter-tag whitespace counts
towards offsets but is not laid out). An image page adds no visible characters, so it starts at the same offset as the
text page after it. A flagged anchor resolves to the **first** page starting at its offset (the
image), an unflagged one to the last page starting at or before it.

The table holds every `id` that is not on a `<span>`, up to 1,024 per chapter, plus the chapter's
TOC targets regardless of tag and cap. A short read anywhere in the table fails the lookup.

v139 caches have no flag and may lack TOC targets, so they are rebuilt once on first open.

v141 adds a signed byte to the header, after the furigana flag: the Character Spacing setting in
px (−2…+2), added to the one-em step between characters down a column. It is part of cache
validation, so changing the setting rebuilds the chapter. v140 caches are rebuilt once.

v142 adds a `u16` after it: the margin right of the text area in px. With furigana on, the layout
holds back whatever part of half an em that margin cannot give the first column's ruby.

v143 changes no bytes. The layout changed: no slide after "……", brackets squeezed only on their
white side, and a slide that survives a layout batch boundary. v142 caches are rebuilt once.

## `ruby.bin`

Per-book furigana glossary: unique `(base text, ruby reading)` pairs harvested from
`<ruby>` markup during section parsing (both horizontal and vertical builds). Word
lookup consults it so "In this book: <reading>" can be shown for later, bare-kanji
occurrences of a word whose reading the book annotated only on first appearance.

Location: `.crosspoint/epub_<hash>_<size>_<mtime>/ruby.bin`. Unlike section caches the pairs depend
only on book content — never on font, margins, or viewport — so the file survives
relayouts and is only removed with the book's cache directory.

Current version: **1**

```text
u8   version        (1)
u16  count          (little-endian, capped at 1024 records)
repeated count times:
  u8   baseLen      (1..32)
  u8[] baseText     (UTF-8, baseLen bytes, no terminator)
  u8   rubyLen      (1..32)
  u8[] rubyText     (UTF-8, rubyLen bytes, no terminator)
```

Only kanji-bearing base texts are stored. The file is capped at 16KB; overflow pairs
are silently dropped (the glossary is best-effort). Distinct readings for the same
base text may appear as separate records; lookup joins them with '・'.

## MATCHA — single-file manga volume (`<title>.matcha`)

A manga folder packed into one file by `scripts/pack_matcha.py`, `convert_manga.py` or the browser tool.
Read from firmware 2.0.0-rc-4. It is a plain ZIP (no ZIP64) in which every entry is **stored**, never
compressed, so the storage layer reads an entry through a window onto the file. Renamed to `.zip`, any
unzip tool gives back the folder's files.

The **first** local entry is `matcha.idx`, with no extra field, so its data starts at byte
`30 + 10`. All values are little-endian:

| Field | Type | Meaning |
| --- | --- | --- |
| magic | `char[4]` | `"MTCH"` |
| version | `uint32_t` | currently 1 |
| count | `uint32_t` | number of records |
| records | 12 bytes × count | sorted by hash: `uint32_t` FNV-1a of the entry name (UTF-8, path relative to the volume), `uint32_t` offset of the entry's data, `uint32_t` size |

A directory such as `panels/` has its own record with size `0xFFFFFFFF` (offset 0). Writers refuse
two names with the same hash. A path like `/manga/Vol.matcha/page_0001.jpg` (extension in any case)
resolves through this index; `HalStorage::exists` and `openFileForRead` handle it, other calls do not.

## LIBX — cover grid index (`.crosspoint/covers.idx`)

Written and read by `src/activities/library/CoverLibraryActivity.cpp`, for the Matcha Covers
library view. One fixed-size record per book seen by a previous scan, so a visit can skip the
file open per EPUB and the directory listing per manga folder that checking for a cover costs.
Carries no titles or paths: those already live in the persisted recents list.

Distinct from the CLX1 index below, which serves the CrossPoint list view. The two views keep
separate indexes and separate filenames — sharing a path means each write destroys the other's
index, so both rebuild on every switch between the views.

`"LIBX"` magic, `uint8_t` version (currently 4), `uint32_t` entry count (rejected above 2048),
then that many 15-byte records: `pathHash` (`uint32_t`), `fileSize` (`uint32_t`, the size of
`panels.idx` for a manga folder, of the file itself for a `.matcha`), `modifiedStamp` (`uint32_t`, packed FAT date/time, 0 when the
driver has none), `thumbHeight` (`uint16_t`, the cover height the thumbnail was verified for),
and `flags` (`uint8_t`: bit 0 a verified thumbnail is present, bit 1 the book declares no cover).
A mismatched magic, version or count is treated as no index at all and the scan runs in full.

Cover thumbnails (`thumb_<height>.bmp`) are 1-bit BMPs with `THUMB_BMP_FORMAT` (currently 2) in the
header's `bfReserved1`. A thumbnail without it is made again. Version 4 of this index was introduced
so that every thumbnail is checked once for it.

## CLX1 — library index (`.crosspoint/library.idx`)

Written by `lib/LibraryIndex/LibraryBuilder.cpp`, read by `LibraryIndexFile`. One
file describing every book on the card, so the shelf can sort and search
thousands of titles without opening any of them.

Format version 2. An index written by another version fails validation on open
and is rebuilt; that is the entire migration mechanism.

### Layout

| Section | Offset | Contents |
|---|---|---|
| Header | 0 | 64 bytes, `ClixHeader` |
| Folders | `folderStart` | length-prefixed paths, one per folder |
| Records | `recordStart` | `bookCount` × 128-byte `ClixRecord` |
| Permutations | `permStart` | `bookCount` u16 author order, then `bookCount` u16 arrival order |
| Name blob | `nameStart` | per record: path hash, name, canonical author, title, source author (see below) |

The arrival permutation runs oldest first, keyed by the record's FAT
modification time (when the file landed on the card); `firstSeen` — the
build-assigned discovery counter — breaks ties and carries books whose
filesystem reports no time. Fold version 3 introduced the timestamp key; a
fold bump rebuilds ranks while preserving `firstSeen`.
Fold version 4 preserves leading articles in title sort and search keys.
Fold version 5 adds manga: a `.matcha` file, and a folder holding `panels.idx`, which is one
book keyed by that file's size and time and titled by the folder name.
Fold version 6 drops all Unicode 18.0 Hebrew combining marks, including U+05C8 and U+05C9.
Fold version 7 leaves out the device's own text files.
Fold version 8 leaves out only the dictionary folder at the root of the card.
Fold version 9 stores `authorKey` as a hash of all the name's words except initials.

Sections are 512-byte aligned so each starts on an SD block boundary.

### Records are exactly 128 bytes

A fixed stride is what lets the reader seek straight to record *n* without an
offset table, and read a screenful in one 4 KB block. `static_assert` enforces it.

Each record carries `fold[96]`, the title normalised for search and sorting —
accents stripped, case dropped, leading articles preserved — and `authorKey[12]`,
an 8-byte sum of the hashes of the author's folded words, skipping initials and
zero-padded, so that "Victor Hugo" and "Hugo Victor" group as one person. `authorKey`
is a GROUPING key, not an ordering one: the shelf orders by surname, derived separately from the display name.

The byte before the folded title records metadata extraction status: not
attempted, extracted, or failed. The final four bytes contain the packed FAT
modification date and time returned by SdFat. A zero timestamp is not trusted.
These fields occupy the alignment and reserved bytes from version 1, so the
record remains exactly 128 bytes.

The header records whether EPUB metadata extraction was enabled for the build.
This prevents a metadata-disabled rebuild from making filename fallbacks look
fresh to a later metadata-enabled build.

### The name blob

Per record, at `nameStart + nameOff`:

```text
[u64 pathHash]    FNV-1a fingerprint of the complete path
[nameLen bytes]  filename, without the directory
[u8][author]     display author, one spelling chosen per authorKey across the library
[u8][title]      the book's own title, or length 0 if it never gave one
[u8][source]     cleaned author spelling before the library-wide spelling vote
```

The filename must stay the first textual field and stay the filename: `readPath`
rebuilds a book's path from it, so writing the display title there makes the book
impossible to open. That was a real defect, and it is why title has its own field.

The source author is separate from the displayed canonical author so a later
rebuild can repeat the spelling vote after books are added or removed. Existing
display reads still stop at the author or title fields and retain their offsets.

### Freshness and unchanged rebuilds

Reconciliation treats the persisted 64-bit complete-path fingerprint as the
book identity. Metadata is reused only when the fingerprint, size, nonzero FAT
timestamp, fold version, metadata mode, and expected extraction status agree.
EPUBs with a zero timestamp or a previous extraction failure are parsed again.

If every current record reuses metadata, the old and new counts agree, and no
unreadable entry was seen, the staging files are discarded and the live index is
left byte-for-byte unchanged. A normal rebuild action is therefore a freshness
check, not a forced metadata reread.

### Header flags

`RANKS_DEGRADED` says one or more orders fell back to walk order because a
checked sort allocation failed. Title and author each use a phase-local
`SortKey[bookCount]` allocation (14 bytes per book, 57,344 bytes at the 4,096-book
format ceiling); the first array is released before the second is requested.
Sorting is therefore best effort through the full format limit rather than
being disabled at an arbitrary library size.

`DEDUP_DEGRADED` says a directory exceeded the fixed 1024-entry duplicate-key
buffer, or that its fallible 8 KiB allocation failed. The walk still indexes
every enumerated book; it only stops remembering additional identities for
duplicate-dirent detection, so a damaged FAT may expose duplicates but cannot
make a real book disappear.

`selfSize` is the expected file size. Comparing it against the real one is a free
truncation guard: a build cut short by a power failure cannot pass.

## `.cpfont` shaping section

A style that shapes an Indic script carries a shaping section after every
style's bitmap data. Its absolute file offset is the style TOC's last `u32`
(`shapingOffset`); 0 means the style has none. Readers that predate the
section never look past the bitmaps.

The section header is little-endian:

| Field | Type | Meaning |
|---|---|---|
| magic | `char[4]` | `CPSH` |
| version | `u16` | 2 (the layout font carries `CPpl`; firmware ignores version 1) |
| reserved | `u16` | 0 |
| ppem26_6 | `u32` | size the section was built for, in 26.6 pixels |
| blobLength | `u32` | bytes of layout font that follow |
| blobHash | `u32` | FNV-1a of the layout font; keys its flash slot and shared face |

The layout font that follows is an OpenType font holding only `head`, `hhea`,
`maxp`, `hmtx`, `cmap`, `GDEF`, `GSUB`, `GPOS`, `CPpl` and (when it fits the
128 KB flash slot) `CPac`. Its glyph order is the one the style's glyph tokens
(U+F0000 + glyph ID) index.

### `CPac`: lookup filters

`CPac` lets `lib/OtShaper` skip lookups and subtables that cannot match
without computing filters on the device. A font without it (or whose counts
do not match its lookups) has them computed on the heap instead.

Every field is big-endian except the digest records:

| Field | Type | Meaning |
|---|---|---|
| version | `u16` | 1 |
| reserved | `u16` | 0 |
| gsubLookups, gposLookups | `u16` each | lookups in GSUB and GPOS |
| gsubSubtables, gposSubtables | `u32` each | subtables across those lookups |

Then, for GSUB and then GPOS:

1. one digest record per lookup: the glyphs any of its subtables can start at;
2. one `u32` per lookup: the index of its first subtable record;
3. one digest record per subtable.

A digest record is HarfBuzz's set digest: three 64-bit masks (bit
`(glyph >> shift) & 63`, shifts 4, 0 and 6), stored as little-endian `u64`s
so the device can copy them into memory as they are.

### `CPpl`: shaping plans

`CPpl` holds the plans `lib/OtShaper` would otherwise build from `GSUB` and
`GPOS` on the device (`ot::Plan`): which lookups run, in which stages, with
which masks. The converter (`shaping_blob.py`) stores one per script and pair
of language systems a request of up to three language tags can select;
identical plans are stored once. Firmware without TTF support reads plans
only from here. Every field is big-endian:

| Field | Type | Meaning |
|---|---|---|
| version | `u16` | 1 |
| planCount | `u16` | plan records that follow |

Each plan record is 14 bytes:

| Field | Type | Meaning |
|---|---|---|
| script | `u8` | `ot::Script` (0 Devanagari … 9 Sinhala) |
| reserved | `u8` | 0 |
| gsubKey, gposKey | `u32` each | the language system chosen in GSUB and GPOS: its tag, `dflt`, or 0 for the script's default |
| offset | `u32` | from the start of `CPpl` to the plan |

A plan:

| Field | Type | Meaning |
|---|---|---|
| chosenScript | `u32` | the GSUB script tag the plan follows (`dev2`, `deva`, …) |
| shaper | `u8` | 0 default, 1 Indic, 2 USE |
| reserved | `u8[3]` | 0 |
| globalMask | `u32` | mask of the features on by default |
| masks | `u32[10]` | glyph mask bit of `rphf pref blwf abvf half pstf init isol medi fina` (0 = absent) |
| wouldStages | `u8[5]` | GSUB stage of `rphf pref blwf pstf vatu`; 0xFF = absent |
| reserved | `u8[3]` | 0 |

Then, for GSUB and then GPOS: `stageCount` and `lookupCount` (`u16` each),
`stageCount` stages (`u16` lookups before the stage ends, `u8` `ot::Pause`
run after it, `u8` reserved) and `lookupCount` lookups (`u16` lookup index,
`u8` lookup flags, `u8` reserved, `u32` mask).

## `.cphyph` hyphenation pack (`/.crosspoint/hyph/<tag>.cphyph`)

Liang hyphenation patterns for one language that is not built into the firmware, written by
`scripts/build_hyphenation_packs.py` from `lib/Epub/Epub/hyphenation/generated/hyph-<tag>.trie.h`
and read by `HyphenationPack.cpp`. Little-endian.

| Field | Type | Meaning |
|---|---|---|
| magic | `char[4]` | `CPHY` |
| version | `u8` | 1; the download URL names it (`hyphenation-1`) |
| reserved | `u8[3]` | 0 |
| tag | `char[4]` | primary language tag, NUL-padded (`de`) |
| rootOffset | `u32` | offset of the trie root within the data |
| dataLength | `u32` | bytes of trie data after the header |
| dataKey | `u32` | FNV-1a of the trie data, OR 1 |

The 24-byte header is followed by the serialized trie, the same bytes the built-in English
trie holds. The loader rejects a file whose header, tag or size does not match, and verifies the
data against `dataKey` before use. Boards without PSRAM copy the data into the `spiffs` flash
partition through `FlashBlobCache` (a pack larger than one 128 KB slot takes two adjacent slots)
and read it memory-mapped; other boards read it into PSRAM.

## Saved text offsets in vertical books

Vertical section version 170 changed how text offsets are counted in vertical books, and version 176 the offsets in a
split Latin phrase. Saved places mark offsets counted this way, so older ones are corrected once:

- Clippings file version 5: `offsetsChecked` (see the clipping store below). When a vertical chapter is laid out
  with all its text, each unchecked clipping of it is looked for by its text within 2048 codepoints of its
  offset. Spaces are not compared. It moves to the nearest place when only one place is nearest. When its start is
  right, or its text is as long as a clipping's text can be, it keeps its end unless the text ends later. It is then
  checked either way. A clipping whose start or end changed is uploaded again.
- Bookmarks JSON: `"oc": true` beside `"vo"` marks a checked offset. Bookmarks from older files and bookmarks
  received by sync have no `"oc"`, so they are unchecked. An unchecked one is looked for by its `summary` in
  the same way. One without a summary keeps its offset.
- `progress.bin`: the fork layout gains byte 13 = 1 (14 bytes). In a book read vertically, a 13-byte file's
  offset is ignored and the saved page number opens the book.
- `jump.bin` and `recent.bin` version 2. In a book read vertically, version 1 offsets are ignored in the same
  way.

`progress.bin`, `jump.bin` and `recent.bin` did not change with version 176: a place saved on a page that started in the
middle of a phrase opens the page the phrase starts on.

Records saved by older firmware in horizontal layout are found at their own offset and stay as they are. A
record without text in a book that is now read vertically is treated as made in vertical layout.

## Clipping store (`/.crosspoint/clippings/epub_<path-hash>.bin`)

Version 4 retains the version 3 header and page-local range fields. After each
record's layout signature it stores `startOffset` and `endOffset` (uint32 chapter
codepoint range, end exclusive; UINT32_MAX means unavailable), `syncRevision`
(uint64), `pendingUpload` (one byte), and a 65-byte NUL-terminated sync ID. The
chapter title, text length, and text follow.

Version 5 adds one byte, `offsetsChecked`, after the sync ID. 1 means the offsets are counted as this firmware
counts them. Records read from version 4 or older, and clippings received by sync, start unchecked (see
[Saved text offsets in vertical books](#saved-text-offsets-in-vertical-books)). Versions 1 to 4 remain
readable.

Stable IDs are saved before upload. A sibling `.deleted` file stores fixed
65-byte IDs awaiting server acknowledgement. Deletions are queued before the
local record is removed and retried on the next enabled manual sync. A `.bak`
file is recovered if power interrupted replacement of the main store.

Clipping header strings are limited to 4 KiB on both reads and writes. A failed
load leaves no usable index and disables writes until a successful load. The
index is allocated with checked, bounded growth and released on unload.

Book moves rename the store and its `.deleted` journal (plus recovery sidecars)
together. The stored source path is informational and is refreshed on the next
save; the current file path selects the store. Local book deletion cleans up all
of these sidecars but preserves the independent `My Clippings.txt` export.

## Reading session log (`/.crosspoint/reading_sessions.jsonl`)

One JSON object per line, only ever appended. Lines are at most 512 bytes; a reader of the file skips lines
it cannot parse. A session:

* `doc`: 32-hex document id, by **Document Matching**, as Insights are uploaded
* `start`: Unix time of the first counted page, `secs`: active reading seconds
* `tz`: UTC offset in minutes at the start
* `from`, `to`: whole-book progress in basis points (0 to 10000)
* `day`: **Day starts at** in minutes after midnight; absent for midnight
* `est`: the estimate period (see below) when the clock was an estimate at the start; absent otherwise
* `title` (at most 80 bytes) and `path`: never uploaded; a path that does not fit is left out

A line with only `est` and `shift` says how many seconds the clock of that period was off. It is added when a
sync has measured it.

`/.crosspoint/reading_session_open.json` is a copy of the session of the open book, in the same form as a log
line. It is written about every five minutes of reading and removed when the session is logged. If it is there at
boot, its session is added to the log.

`/.crosspoint/reading_sessions_sync.json` holds the upload position for one account: `account`, `offset` (bytes
of the log that are done with), `held` (offset of the first session left out because the server does not take
`day_start_minutes`) and `day_starts` (the server takes it).

## Held reading sessions (`stats_pending.bin`, in the system folder)

Reading sessions recorded while the clock is only an estimate: a board without an RTC after a power
loss, before the first SNTP sync. Each record:

* `'S'`, then `int64` estimate period (the epoch the estimate started at), `int64` epoch of the session
  on the estimated clock, `uint16` minutes
* `uint8` language length and bytes (at most 15), `uint16` book path length and bytes (at most 512)

At boot and before a stats upload the sessions are written to the stats journal and the book's day
list: shifted by the correction the sync measured (NVS `cptime/estd` for period `cptime/estp`), as
they are when their period can no longer be measured, or after 14 days. The file is removed when
nothing is left. The sessions that stay are written to `stats_pending.tmp`, which then replaces the file.
When a power loss leaves the temporary file but no `stats_pending.bin`, the temporary file is taken over.

## Uploaded page counts (`stats_pages_<account>.bin`, in the system folder)

Which page turns the sync server already has. One file per sync account; the name ends in the account key as
8 hex digits. A `uint8` version (1), then up to 400 records of four little-endian `uint32`:

* key: 0 for the overall count, otherwise the random id stored with the book's page count
* pages of this card that the server has
* pages of this card in the last upload
* the number that upload sent

## chars.bin

Per book, in the book's cache folder. Each spine file's readable character count for the status bar's Character Count: every codepoint except whitespace and furigana. It does not depend on layout settings.

| Offset | Size | Field |
|---|---|---|
| 0 | u8 | Version (2) |
| 1 | u16 LE | Spine file count |
| 3 | u32 LE | Size of the book file in bytes |
| 7 | u32 LE × count | Character count per spine file; `0xFFFFFFFF` = not counted yet |

The file is ignored, and the book counted again, when the version, the spine count or the book size differs. Counts come from the chapter's layout when it exists, otherwise from an idle pass over the raw XHTML, which does not apply CSS.


## Progress from other devices (`remote_progress.idx`, `remote_progress.chg`, `synced.bin`)

Written during an Insights sync by `src/util/RemoteProgress.cpp` and `src/util/SyncedPosition.cpp`.
All numbers are little-endian.

`remote_progress.idx`, in the system folder: each book's newest progress on any device, for the
Library and Home badges.

| Offset | Size | Field |
|---|---|---|
| 0 | u8 | Version (1) |
| 1 | u32 | Sync account key |
| 5 | u64 | Feed cursor: changes up to here are applied |
| 13 | u16 | Book count |
| 15 | u32 × count | Document keys (first 32 bits of the document hash), sorted |
| | u8 × count | Percent per key, in the same order |

`remote_progress.chg`, in the system folder: the books the feed named as changed, kept until a walk of
the card has seen them all, so a walk cut short does not leave a book with an old position. Removed
after a full walk, and after 3 walks in a row that were cut short.

| Offset | Size | Field |
|---|---|---|
| 0 | u8 | Version (1) |
| 1 | u32 | Sync account key; a file of another account is not used |
| 5 | u8 | 1 when more books changed than fit: every book counts as changed (the key count is then 0) |
| 6 | u8 | Walks in a row cut short since the last walk that saw the whole card |
| 7 | u16 | Key count (at most 256) |
| 9 | u32 × count | Document keys |

A damaged file, or one that cannot be read, counts every book as changed. When the file is missing,
`remote_progress.chg.bak` from an interrupted save is put back and read.

`synced.bin`, per book in the book's cache folder: the exact position fetched from the server.

| Offset | Size | Field |
|---|---|---|
| 0 | u8 | Version (2) |
| 1 | f32 | Percentage, 0 to 1 |
| 5 | u8 | 1 when matched through a twin file: only the share of the book carries over |
| 6 | u8 | Flags: bit 0 offered once (applied, declined or overtaken), bit 1 stale (the server's record changed; fetched again, not offered) |
| 7 | u32 | Sync account key |
| 11 | u16 | Position length |
| 13 | bytes | Position: an XPath, or a page number |

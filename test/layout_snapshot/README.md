# Layout snapshots

This test lays out the chapters in `chapters/` with the real chapter parser and line layout and
compares every page with the saved text in `expected/`. It fails with the first page and row that
changed. Use it when you change `lib/Epub` without meaning to change how a book looks.

## Run

```sh
cmake -S test -B build/test
cmake --build build/test --target LayoutSnapshotTest
ctest --test-dir build/test -R LayoutSnapshot
```

A failure prints the first changed row and a `git diff --no-index` command that shows all of them.

## Regenerate

When the layout changes on purpose, write the snapshots again and check the diff before you commit:

```sh
UPDATE_LAYOUT_SNAPSHOTS=1 build/test/layout_snapshot/LayoutSnapshotTest
git diff test/layout_snapshot/expected
```

## Add a case

`LayoutCases.h` lists the snapshots. Each one is a chapter and the reader settings to lay it out
with, so one chapter can be used several times. The styles are in the chapter's own `<style>` block.

Images have no files: the name gives the size. `640x480.png` is a PNG of that size,
`640x480-late.png` has no readable header and needs the decoder, and `missing.png` is not in the book.

## Read a snapshot

```text
page 2 paragraph=7 item=0 text=412
  style serif16 center margin=10,0,0,0
  line 0,39
    ¶14:The@412+3  61:whale@416+5/b  150:海@422+1{うみ}
  image 190,78 60x40 img_1.png from text/60x40.png
  link 61,39 83x38 #note
```

- `page`: number, paragraph and list item count, and the offset of its first character in the text.
- `style`: font (`reader` is the one from the settings), alignment and spacing of the lines below. It is repeated only when it changes.
  `?` after the alignment means that the book did not set it.
- `line x,y`, then the words as `x:text@offset+length`. `¶` marks the first word of a paragraph and
  `␣` a no-break or preserved space.
- After `/`: `b` bold, `i` italic, `u` underline, `s` strike, `^` raised, `_` lowered, `c` small caps,
  `r` furigana shared with the word before. `/hyphen` is a hyphen added at the line end.
- Also after `/`: a font of its own with its scale in 1/256 (`serif12`, `reader*320`), and
  `focus2>27` in focus reading: the first 2 bytes are bold, the rest starts 27 pixels into the word.
- `{reading}` is furigana, and `=text` is the form an Indic word is drawn in.
- `drop-cap`: the letter, the mark before it, its offset from the line, scale and style.
- `image x,y size file from source`. `rotated reserve=` is a page-filling image drawn sideways.
- `rule x,y size` is a horizontal line. `box x,y size` is a frame, with `side=width/line style`
  (0 solid, 1 dotted, 2 dashed, 3 double) and `fill` for a panel behind white or black text.
- `link x,y size target` is a touch area, and `note` a footnote of the page.
- `chapter`: anchors, footnotes, furigana readings and character counts of the whole chapter, and how often
  the parser asked for the indexing popup.

## Limits

The glyph widths are made up (`stubs/GfxRenderer.h`), so the positions are not those on a device.
Only English hyphenation is built in. Vertical chapters have their own layout code
(`VerticalSection.cpp`) and are not part of this test.

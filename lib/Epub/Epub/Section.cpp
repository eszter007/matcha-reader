#include "Section.h"

#include <ComplexShaper.h>
#include <FontCacheManager.h>
#include <GfxRenderer.h>
#include <HalStorage.h>
#include <Logging.h>
#include <Memory.h>
#include <Serialization.h>

#include <algorithm>
#include <optional>

#include "Epub/AnchorTable.h"
#include "Epub/BestEffortMark.h"
#include "Epub/ChapterSource.h"
#include "Epub/FootnoteHrefIo.h"
#include "Epub/FootnoteTableIo.h"
#include "Epub/RubyGlossary.h"
#include "Epub/css/CssParser.h"
#include "Page.h"
#include "PageReadHeap.h"
#include "SectionHeader.h"
#include "TocAnchors.h"
#include "hyphenation/Hyphenator.h"
#include "parsers/ChapterHtmlSlimParser.h"

namespace {
// v28: text decoration bits now include line-through in serialized wordStyles.
// v29: TextBlock word data stored as one flat arena (offset table + NUL-terminated
// text blob) instead of length-prefixed strings and per-field arrays.
// v30: Arabic shaping changed both drawing and measurement (getTextAdvanceX now
//      measures the shaped visual text); cached word positions from v29 no longer
//      match what drawText renders.
// v32: ImageBlock serializes the book-internal source href after the cache path
//      (lazy extraction: images are header-probed at build time and extracted on
//      first render).
// v33: Support <ruby> and <rt> tags. Skip <rp> tags
// -- fork versions continue above upstream's numbering --
// v46: "Book side margins" setting (honor vs ignore book CSS horizontal insets) is a layout
// input; it joins the header match params and widens the header by one bool.
// v47: text-emphasis (bouten as synthetic ruby), small-caps transform, and
// list-style-type markers change parsed section content.
// v48: gaiji inline images emit replacement text instead of image blocks.
// v49: CSS cache v12 parses per-side borders + font shorthand; sections built
// against v11 rules lack those edges/styles.
// v50: force re-parse so the furigana glossary (ruby.bin) harvests existing books.
// v51: merge of upstream 1.5.0 -- arena TextBlock, ruby group distribution, lazy image
// extraction and the incremental/partial build format all land at once.
// v52: images whose build-time extraction failed are laid out with a recoverable ImageBlock
// instead of being dropped to alt text. The byte layout is unchanged -- the bump exists to
// rebuild caches that recorded the drop, which no amount of re-rendering can undo.
// v53: aspect-mismatched images are fitted upright rather than marked rotated. A v52 cache has
// their natural dimensions baked into the block, which render() rejects as out of bounds, so
// those pages must be re-laid-out to become visible.
// v54: render() implements rotation, so those images go back to being stored rotated (natural
// dims, fitted in the rotated frame at draw time) and fill the screen again. v53 caches hold the
// upright fit and would keep showing the small version.
// v55: ImageBlock serializes `rotated` + reserveMargin_. They were never persisted, so a cached
// rotated image loaded as unrotated-with-natural-dims and drew nothing at all.
// v56: ruby lines no longer get the ruby shift baked into their cached y (render applies it),
// which was collapsing the leading after every furigana-carrying line.
// v57: bouten marks carry an ideographic space per mark so the SUP-scaled ruby run matches the
// width of the text it marks; without it the marks bunched into the middle at half width.
// v58: CSS font-size is honoured, so every TextBlock stores the font id it was laid out with
// (BlockStyle::fontId, 4 bytes after directionDefined). A v57 record has neither the field nor
// the heading-sized line positions.
// v59: CSS color/background-color become an ink mode. Every TextBlock stores it (2 bytes after
// fontId) and every PageBox stores a fill flag, so a v58 record is one byte short per box and
// mis-frames the block that follows; inverted blocks also gain a panel element a v58 page lacks.
// v60: CSS page-break-{before,after,inside} are honoured, so blocks land on different pages than
// a v59 build put them on. The byte layout is unchanged -- the bump exists because the PAGINATION
// changed, and a cached section would otherwise keep showing chapters running together.
// v61: descendant (`.callout p`) and child (`blockquote > p`) selectors match, so rules that
// were dropped for the whole life of this engine now apply -- different fonts, spacing,
// alignment and page breaks than a v60 build laid out. The byte layout is unchanged; the bump
// exists because a cached section would otherwise keep showing the unstyled result.
// v62: CSS line-height scales each block's leading, so every line after the first styled block
// sits at a different y. The byte layout is unchanged (the leading is consumed during the build
// and what is stored is the resulting positions); the bump exists because a v61 section would
// keep drawing the old spacing forever.
// v63: CSS text-transform and hyphens:none change laid-out words and line breaks; letter-spacing
// changes every tracked word position and adds one serialized byte to BlockStyle.
// v64: the PageBox border byte now packs dotted/dashed style and thickness, bottom-only borders
// are emitted at element close, and inline-block heading rules shrink to their content.
// v65: partial-border spacing now collapses adjacent vertical margins instead of adding the
// full-box clearance after headings, quotes and empty worksheet rules.
// v66: Word gaps are only suppressed for tokens glued in the source, so spaces between
//      Hangul words survive again; ruby element boundaries carry the continuation flag
//      instead.
// v67: <br> handling changed layout — a <br> after text is now a margin-stripped
//      line break (browser-like) and only a <br> whose block stays empty injects
//      the scene-break gap, so cached pages laid out by older versions no longer
//      match. Keeps <br>-per-paragraph books (common CJK formatting) from
//      re-adding container spacing at every paragraph.
// v68: aside/section/article/figure/figcaption became block tags, so their block CSS
//      (margins, padding, text-align, borders -- e.g. <aside class="box"> call-out frames)
//      now lays out. Byte layout unchanged; a v67 section was built without those boxes
//      and would keep rendering unframed forever.
// v69: TextBlock gained an optional per-word font array (inline font-size on spans) -- the
//      arena layout and its flags byte changed, so a v68 arena mis-parses under v69 framing.
//      ol/ul and td/th also route their block CSS through fromCssStyle now, and sup/sub
//      forward their tags' own font-style/weight, all of which move cached word positions.
// v70: upstream merge (their v35): the header gains a fifth uint32 offset and every page
//      records its visible-text start offset in a per-page LUT (content-based positions).
// v71: upstream merge (their v36): ruby start/end overhang reservation moved into
//      calculateRubyExtraStartOffset/EndOffset, which no longer let the adjacent word absorb
//      the overhang -- that word is on the neighbouring LINE and cannot. Line breaks move, so
//      cached pages laid out by v70 no longer match.
// v72: no format change -- CssPropertyFlags::anySet() omitted `border`, so every border-only
//      rule was discarded before it was stored and no bordered block ever picked up its edges.
//      Cached pages were laid out without those borders.
// v73: the header records whether furigana is on, and a ruby-carrying line only reserves the
//      leading its annotation needs when it is. With furigana off, pages now hold more lines,
//      so the toggle re-lays the chapter out instead of only suppressing the annotations.
// v74: a negative text-indent is bounded by the left inset in force. A hanging indent whose
//      paired margin-left was dropped (Book Margins off) drew the first line off the left edge
//      of the screen with its first character clipped; cached pages hold those positions.
// v75: a font-size on <html>/<body> is ignored -- it restates the base size, which IS the
//      reader's own font here, so honouring it sized whole books off the user's setting.
//      Cached pages hold the shrunken layout and its line positions.
// v76: upstream merge (their v37): FootnoteEntry::href grew from 96 to 256 bytes for long
//      calibre paths, so every cached footnote record shifts by 160 bytes and a v75 file
//      mis-parses under v76 framing.
// v77: upstream merge (their v38): Focus Reading line breaking changed — a visible hyphen/dash inside a word is now a
//      break opportunity, and hyphenation of a focus-split word considers the whole word
//      instead of only its regular-weight suffix. Pages cached by older versions were laid
//      out with the previous, more restrictive break set and no longer match.
// v78: upstream merge (their v39): image top margin is clamped so a full-viewport-height
//      image cannot overflow the page bottom; older caches can hold placements that panels
//      with no bottom inset refuse to draw.
// v79: upstream merge (their v40): a group ruby no longer allows a break inside it
//      (wordNoSpaceBefore cleared) and a text block no longer soft-flushes while the
//      parser is inside <ruby>. Both change where lines break, so pages cached by
//      older versions no longer match.
// v80: a ruby base wrapped in a styleless inline element (Calibre's
//      <ruby><span class="xhtml_rb">base</span><rt>...</rt></ruby> rendering of <rb>) is now
//      flushed at that element's close, so the annotation attaches to its own base instead of
//      to the preceding word. Annotated words reserve leading for their ruby, so lines move and
//      pages cached under v79 hold the wrong positions -- and the wrong furigana.
// v81: upstream merge (their v41): simple HTML table rows are laid out as positioned columns
//      instead of flattened paragraphs with synthetic row/cell labels, so any cached page
//      holding a table has the wrong geometry.
// v82: upstream merge (their v42): a text block restarted at a block element's close drops the
//      parent style's top and bottom margins, so paragraph positions shift on any page whose
//      blocks nest.
// v83: upstream merge (their v43 and v44): paragraph base direction no longer follows a
//      direction change on an inline element, and each page now stores the internal-link
//      rectangles touch navigation taps. The first moves RTL lines, the second extends the
//      serialized page body, so older caches neither match nor parse.
// v84: keeps the v83 serialized layout unchanged. In French books, a word ending in a hyphenated
//      subject pronoun ("songeai-je", "pense-t-il") is now split into extra word tokens so the
//      verb and pronoun are independently selectable for dictionary lookup, changing the token
//      count and positions on any cached page containing one.
// v85: each text block's record gains a drop cap trailer (codepoint, ink origin, glyph scale;
//      zeroed on every line that has none), and a paragraph whose CSS declares
//      `::first-letter { font-size: ... }` now reserves a column for the enlarged letter, so
//      its opening lines are broken to a narrower width and their words sit at new positions.
// v86: `::first-letter` is now also recognised in its CSS 2.1 one-colon spelling, so a book that
//      uses it gains drop caps -- and with them the reserved column and the reflowed opening
//      lines a v85 cache was built without.
// v87: a paragraph opened by an enlarged single-letter span (`<p><span class="let">L</span>...`)
//      is treated as an initial too, which is how many trade EPUBs mark one up instead of using
//      a pseudo-element at all. Its own version rather than an amendment to v86: v86 was already
//      built and run, so a v86 section on disk was laid out by a parser that did not know about
//      the span form, and reusing it would leave those books looking exactly as unfixed as
//      before -- with nothing to indicate why.
// v88: the initial no longer has to be the paragraph's FIRST token -- a French chapter opening
//      (`--<nbsp><span class="let">L</span>`) tokenizes the dash and the space ahead of it, and
//      those paragraphs now get the reserved column and reflowed opening lines too.
// v89: the drop cap record gains the opening mark's codepoint (u32, 0 when there is none), so
//      the record grew by 4 bytes and a v88 record cannot be read with the v89 framing. The mark
//      a paragraph opens with (`--` before a lettrine) now leaves the text flow WITH the initial
//      and is drawn at body size beside it, so those opening lines are broken differently too.
// v90: an inline font-size the font ladder cannot serve (a single-size SD-card reader font has
//      no 12/14/16/18pt siblings) is now honoured by scaling the glyph bitmap, snapped to an
//      eighth. `<small>` runs that used to render at body size are narrower, so every line
//      holding one breaks and positions differently. The per-word font slot carries the scale as
//      a negative tag, so the framing is unchanged.
// v91: a bordered block's closing edge is no longer pulled up past the bottom of the last line
//      inside it, so a block with little or no trailing spacing gets a slightly taller box.
//      PageBox height is computed at layout time and stored, so cached geometry must be rebuilt.
//      The framing is unchanged.
// v92: a drop cap is sized against the vertical advance its neighbouring lines are actually
//      emitted with (reader line spacing and the block's CSS line-height) instead of the raw
//      font leading. Tighter leading used to make the letter taller than the column it reserved,
//      so it ran through the first full-width line below it. The framing is unchanged.
// v93: a line's advance is floored at the ink its glyphs occupy plus a minimum gap, so a face
//      whose advanceY is under its own ascender + descender no longer lets a descender meet the
//      ascender below it. Line heights are computed at layout time and stored, so cached geometry
//      must be rebuilt. The framing is unchanged.
// v94: upstream merge (their v45 to v48). Internal EPUB links keep CSS super/subscript
//      positioning; ordered lists number their items and `list-style-type: none` suppresses
//      markers; the header gains signed characterSpacing (px) and unsigned wordSpacingPercent,
//      both part of cache validation, with each BlockStyle storing only characterSpacing; and
//      Hangul no longer breaks between syllables -- Korean wraps at spaces, justifies on word
//      spaces alone, and with hyphenation on may split where the CJK rules allow. The header
//      grew and line breaking moved, so a v93 cache neither parses nor matches.
// v95/v96: an image that does not fill the page flows inline with the text, upright; only one that
//      fills it in either dimension (at no more than its own size) gets its own page and the rotation.
// v97: upstream merge (their v49 and v50). The header gains paragraphIndentSpaces after
//      extraParagraphSpacing, part of cache validation, and a paragraph's first-line indent is
//      that many spaces wide rather than fixed. The header grew, so a v96 cache does not parse.
// v98: upstream merge (their v51). A long paragraph that is laid out in several chunks keeps
//      its first-line indent and its top spacing to the first chunk, instead of repeating them
//      mid-paragraph. Lines move on any page holding such a paragraph. The framing is unchanged.
// v99: upstream merge (their v52 to v55). Each TextBlock arena starts with one source range per
//      word (chapter-visible codepoint offsets, NFC-absorbed codepoints included) and the block
//      header gains paragraphStartWord after textBytes, both for clippings; the style byte's high
//      bit marks a discretionary hyphen. The page body grew, so a v98 cache does not parse.
// v100: upstream merge (their v56). In standard reading mode a word is split after an inner hyphen
//      or dash ("foo—bar" into "foo—" and "bar"), so lines may break there and the token count
//      changes. The framing is unchanged.
// v101: the built-in 16 and 18pt reader faces are the 14pt face enlarged, so headings and those
//      sizes lay out with new glyph metrics. The framing is unchanged.
// v102: upstream merge (their v57): widow/orphan control and headings kept with the next block,
//      forced CSS page breaks honoured again, <pre>/white-space: pre, nested em sizes, repeated
//      <br> lines, cell borders for bordered tables, and a light-gray PageBox fill for shaded
//      blocks (PageBox's fill byte is now a kind: 0 none, 1 black, 2 light gray). Pages move, so
//      older sections are rebuilt.
// v103: upstream merge (their v60): text that runs straight into a block or heading start
//      stays in its own paragraph instead of joining the new block's first word. The framing is
//      unchanged.
// v104: bordered blocks nest: a bordered block inside another draws its own frame, inset in the
//      outer one, and the content around it moves to make room. The framing is unchanged.
// v105: a PageBox stores one border spec per side (four bytes where it stored one), so each edge
//      keeps its own CSS style and width.
// v106: upstream merge (their v63/v64): static GIF images are laid out like JPEG and PNG instead
//       of being skipped, and `font-weight`/`font-style: inherit` keep the parent's emphasis
//       instead of resetting it, so lines holding either move. The framing is unchanged.
// v107: a block's font-size on an SD-card font scales its words (headings were body size).
// v108: upstream merge (their v65 to v67): justification counts a literal space after a hyphen
//       or ellipsis, and after visual reordering only a space that continues into a word; a
//       no-break space carried across a soft wrap no longer indents the next line.
// v109: emphasis dots (bouten) sit on each character of the marked run.
// v110: upstream merge (their v69 to v71): line spacing multiplies the font size instead of its
//       advanceY, SD-font layout rounds each glyph advance to pixels as drawing does, and focus
//       split offsets follow the visual run order in RTL words. Lines move. The framing is unchanged.
// v111: upstream merge (their v72 and v73): ruby layout reserves room for an overhanging
//       annotation and spaces the base under a wider one, as Chromium does; TrueType fonts
//       advance .notdef for missing glyphs. Lines move. The framing is unchanged.
// v113: upstream merge (their v74): TrueType glyph advances keep their fraction until pixel
//       placement instead of being rounded twice, so lines set in a vector font move. The framing
//       is unchanged.
// v114: upstream merge (their v75): headings are not hyphenated, so a heading that used to break
//       inside a word now wraps whole. The framing is unchanged.
// v115: IPA letters, the bullet operator and stars that no reader font has draw from the built-in
//       symbol face instead of a replacement glyph, so lines holding them move. The framing is
//       unchanged.
// v117: upstream merge (their v76): Indic text is measured as shaped glyphs (OpenType conjuncts,
//      reph, positioned marks, in the book's language; reordered vowel signs for fonts without
//      shaping data), and TextBlocks store each complex-script word's drawn form so page turns
//      never shape. The display-text flag is bit 2 here: bit 1 is the per-word font array.
// v119: the furigana byte is half the ruby scale when furigana is on (was 1); ruby size
//      sets the room above ruby lines and the ruby widths.
// v121: upstream merge (their v79): closing punctuation after an em dash or hyphen stays on the
//       dash's line. Lines move. The framing is unchanged.
// v122: text-transform changes the case of Latin, Greek and Cyrillic letters, not only ASCII.
//       Words change. The framing is unchanged.
// v127: upstream merge (their v81): Arabic ae (U+06D5) joins the letter before it. Words change. The
//       framing is unchanged.
// v128: text after hidden furigana stays, a list keeps its numbers after a hidden list inside it, tag
//       names ignore case, a block's own direction wins over the body's, character spacing stays inside
//       the right edge, and words joined by no-break spaces fill their lines. Lines move. The framing is
//       unchanged.
// v129: character spacing no longer grows down a long paragraph, joined parts without a no-break space
//       fill their lines too, and a reading after hidden furigana sits over its own base. Lines move. The
//       framing is unchanged.
// v130: a numbered list follows its start attribute and an item its value attribute. Binary layout unchanged.
// v131: attribute names in capitals (CLASS=, STYLE=, ID=, HREF=, SRC=) are read, and Japanese and Chinese
//       list-style-types show their own numbers. Binary layout unchanged.
// v132: class names in single quotes (class='x') take their CSS rules. Letter and roman list styles show their
//       own markers. white-space: pre-line breaks lines at source line ends. Binary layout unchanged.
// v133: under white-space: pre or pre-wrap a line end in a table is a space. Binary layout unchanged.
// v134: small caps in a font drawn at a fixed scale (built-in 16 and 18 pt) take the width of their capitals.
//       Lines move. Binary layout unchanged.
// v135: a character the font lacks takes the width it has in the font that draws it. Lines move. The font key
//       also covers the companion font of a reader font without Latin letters. Binary layout unchanged.
// v136: a drop cap stores whether its letter starts the first word of the text ("T" + "HE") or is a word of its
//       own ("A man"), one byte after the drop cap's style. Letter spacing counts once for every character:
//       lines move. The tap areas of links lie on their words with furigana off and beside enlarged words.
//       An inline-block box holds an enlarged last word.
// v137: a chapter with over 64 class names, or one longer than 48 characters, keeps the CSS rules of all its
//       classes. Lines move. Binary layout unchanged.
// v138: printed page numbers in table cells, and pictures marked as one, are left out. A hidden element with others
//       inside it no longer splits the word before it. Lines and text offsets move. Binary layout unchanged.
// v139: a picture is a gaiji when "gaiji" is a word of its own in its class (gaiji, gaiji-line, img_gaiji), as in
//       vertical text. Binary layout unchanged.
// v140: a line of a heading or a table is marked (TextBlock flags bit 3): it gets no reading guideline.
// v143: a page link ends with a byte that is 1 for a reference to a footnote. Small text with vertical-align: top or
//       text-top is superscript. The file starts with a state byte, and the version is the first header value.
// v144: an anchor is saved with the page its text is on, also inside a long paragraph and for lines moved to the next
//       page. Binary layout unchanged.
// v146: an inline element with display: block has lines of its own, and its left and right margin and padding are
//       space in the line. Headings are not justified. Lines move. Binary layout unchanged.
// v147: a fixed width, letter-spacing and the white space of ::before and ::after are space in the line too.
// v148: an en, em or full-width space is saved as the reader font's spaces, and a line can end in a wide one.
// v149: the lines of a heading are filled one after the other, not made even.
// v150: a footnote is stored on the page its reference is drawn on, also after hyphenated words.
// v151: headings follow the font weight of the book's CSS, and a block's weight is inherited by the blocks inside it.
//       Binary layout unchanged.
// v152: a word with a dash or a word joiner at its edge is hyphenated.
constexpr uint8_t SECTION_FILE_VERSION = 152;
// The first byte of the file. Up to v140 it held the version, or 282 minus the version for a stopped build, which took
// every value but these three: a file of that time is never read as one of these.
// Cut off: patched to one of the others as the last step of a build, so an unfinished file is never taken for a whole
// one.
constexpr uint8_t SECTION_STATE_INCOMPLETE = 0;
// A build stopped partway (reader closed, or device asleep): pages 0..pageCount-1, all tables, and after them how far
// the parser got (bytesConsumed, totalBytes). These pages show at once, and the build goes on in the background.
constexpr uint8_t SECTION_STATE_PARTIAL = 141;
constexpr uint8_t SECTION_STATE_WHOLE = 255;

// The layout values of the header, in file order (see SectionHeader.h).
template <typename Visit>
constexpr void visitHeaderFields(const ReaderRenderSpec& spec, const bool hyphenationPatterns, Visit& visit) {
  visit("version", SECTION_FILE_VERSION);
  visit("fontId", spec.fontId);
  visit("lineCompression", spec.lineCompression);
  visit("extraParagraphSpacing", spec.extraParagraphSpacing);
  visit("paragraphIndentSpaces", spec.paragraphIndentSpaces);
  visit("paragraphAlignment", spec.paragraphAlignment);
  visit("viewportWidth", spec.viewportWidth);
  visit("viewportHeight", spec.viewportHeight);
  visit("hyphenation", spec.hyphenationEnabled);
  visit("embeddedStyle", spec.embeddedStyle);
  visit("imageRendering", spec.imageRendering);
  visit("focusReading", spec.focusReadingEnabled);
  visit("honorBookInsets", spec.honorBookInsets);
  visit("furigana", furiganaCacheByte(spec));
  visit("characterSpacing", spec.characterSpacing);
  visit("wordSpacing", spec.wordSpacingPercent);
  // Patterns change the layout, and a pack can be installed (or fail to load) after a build.
  visit("hyphenationPatterns", hyphenationPatterns);
  visit("extraFonts", spec.extraFontsKey());
}

constexpr uint32_t headerFieldBytes() {
  section_header::Size size;
  visitHeaderFields(ReaderRenderSpec{}, false, size);
  return size.bytes;
}

// The state byte of a file from its start; SECTION_STATE_INCOMPLETE as well for a file of another version.
uint8_t readState(HalFile& f) {
  uint8_t state = SECTION_STATE_INCOMPLETE;
  uint8_t version = 0;
  if (!serialization::readPods(f, state, version) || version != SECTION_FILE_VERSION) return SECTION_STATE_INCOMPLETE;
  return state == SECTION_STATE_WHOLE || state == SECTION_STATE_PARTIAL ? state : SECTION_STATE_INCOMPLETE;
}

// After the state, the version and the layout values: the u16 page count, then a u32 file offset for each table behind
// the pages. All are 0 until the tables are written.
constexpr uint32_t PAGE_COUNT_SLOT = sizeof(SECTION_STATE_WHOLE) + headerFieldBytes();
constexpr uint32_t PAGE_LUT_SLOT = PAGE_COUNT_SLOT + sizeof(uint16_t);
constexpr uint32_t ANCHOR_MAP_SLOT = PAGE_LUT_SLOT + sizeof(uint32_t);
constexpr uint32_t PARAGRAPH_LUT_SLOT = ANCHOR_MAP_SLOT + sizeof(uint32_t);
constexpr uint32_t LIST_ITEM_LUT_SLOT = PARAGRAPH_LUT_SLOT + sizeof(uint32_t);
constexpr uint32_t VISIBLE_LUT_SLOT = LIST_ITEM_LUT_SLOT + sizeof(uint32_t);
constexpr uint32_t HEADER_SIZE = VISIBLE_LUT_SLOT + sizeof(uint32_t);
static_assert(HEADER_SIZE == 52, "The header changed: raise SECTION_FILE_VERSION");
}  // namespace

// Out-of-line so the unique_ptr<ChapterHtmlSlimParser> in BuildContext can be
// constructed/destroyed where the parser's full definition is visible.
Section::Section(const std::shared_ptr<Epub>& epub, const int spineIndex, GfxRenderer& renderer)
    : epub(epub),
      spineIndex(spineIndex),
      renderer(renderer),
      filePath(epub->getCachePath() + "/sections/" + std::to_string(spineIndex) + ".bin") {}

// Suspend any in-progress build so every section.reset() / navigation / sleep path
// persists the pages already laid out as a partial .bin instead of discarding them
// (no-op once a build has completed or never started).
Section::~Section() { suspendBuild(); }

uint32_t Section::onPageComplete(std::unique_ptr<Page> page) {
  if (!file) {
    LOG_ERR("SCT", "File not open for writing page %d", builtPageCount_);
    return 0;
  }

  const uint32_t position = file.position();
  if (!page->serialize(file)) {
    LOG_ERR("SCT", "Failed to serialize page %d", builtPageCount_);
    return 0;
  }
  LOG_DBG("SCT", "Page %d processed", builtPageCount_);

  builtPageCount_++;
  // pageCount is the pages available to read: a rebuild over a partial only raises it
  // once it has laid out more pages than the partial already covers.
  if (builtPageCount_ > pageCount) {
    pageCount = builtPageCount_;
  }
  return position;
}

void Section::writeSectionFileHeader(const ReaderRenderSpec& spec) {
  if (!file) {
    LOG_DBG("SCT", "File not open for writing header");
    return;
  }
  serialization::writePod(file, SECTION_STATE_INCOMPLETE);  // commitBuildFile() patches it
  section_header::Writer writer{file};
  visitHeaderFields(spec, Hyphenator::hasPatterns(), writer);
  serialization::writePod(file, pageCount);  // Placeholder for page count (will be initially 0, patched later)
  serialization::writePod(file, static_cast<uint32_t>(0));  // Placeholder for LUT offset (patched later)
  serialization::writePod(file, static_cast<uint32_t>(0));  // Placeholder for anchor map offset (patched later)
  serialization::writePod(file, static_cast<uint32_t>(0));  // Placeholder for paragraph LUT offset (patched later)
  serialization::writePod(file, static_cast<uint32_t>(0));  // Placeholder for li LUT offset (patched later)
  serialization::writePod(file, static_cast<uint32_t>(0));  // Placeholder for visible-offset LUT (patched later)
}

bool Section::loadSectionFile(const ReaderRenderSpec& spec, const bool retryDegraded) {
  return section_header::withRetry([&](bool& cardFailed) { return readSectionFile(spec, retryDegraded, cardFailed); });
}

bool Section::readSectionFile(const ReaderRenderSpec& spec, const bool retryDegraded, bool& cardFailed) {
  cardFailed = false;
  // A build in the background has released the fonts, so its own figure could be out of reach for an open. The
  // smallest block that loads all styles stands in for it.
  lastLoadMaxAlloc_ = retryDegraded ? ESP.getMaxAllocHeap() : chapter_css::MIN_LARGEST_BLOCK;
  if (retryDegraded) oldPages_.recover();
  // Missing cache file is the normal case for unbuilt chapters (the book-progress counter
  // probes every spine per page turn) -- check silently instead of logging per probe.
  if (!Storage.exists(filePath.c_str())) return false;
  // Saved with only some of its styles: laid out again once there is clearly more room than that build had. Also a
  // partial file, whose pages would not match those of a styled build that goes on from it.
  if (retryDegraded && best_effort_mark::worthRetry("SCT", filePath, lastLoadMaxAlloc_) &&
      oldPages_.setAside(lastLoadMaxAlloc_))
    return false;
  if (!Storage.openFileForRead("SCT", filePath, file)) {
    cardFailed = true;
    return false;
  }

  // The header check makes sure that the file is long enough for the reads below, so one that fails is a card error,
  // which can pass. The cache may be fine and stays.
  const auto cardError = [&](const char* what) {
    file.close();
    LOG_ERR("SCT", "Card error at the %s of the cache", what);
    pageCount = 0;
    cardFailed = true;
    return false;
  };

  uint8_t state;
  switch (section_header::read(
      file, "SCT", HEADER_SIZE, state,
      [](const uint8_t v) { return v == SECTION_STATE_WHOLE || v == SECTION_STATE_PARTIAL; },
      [&](section_header::Check& check) {
        // The header records whether the language's patterns loaded.
        Hyphenator::setPreferredLanguage(epub->getLanguage(), spec.hyphenationEnabled);
        visitHeaderFields(spec, Hyphenator::hasPatterns(), check);
      })) {
    case section_header::ReadResult::Ok:
      break;
    case section_header::ReadResult::CardError:
      return cardError("header");
    case section_header::ReadResult::Unusable:
      // Explicit close() required: member variable persists beyond function scope
      file.close();
      clearCache();
      return false;
  }
  const bool filePartial = state == SECTION_STATE_PARTIAL;

  if (!serialization::readPod(file, pageCount)) return cardError("page count");

  if (filePartial) {
    // A partial's pageCount is the watermark of a suspended build. Read the watermark
    // trailer (appended after the visible-offset LUT) so estimatedTotalPages can extrapolate.
    uint32_t liLutOffset = 0;
    uint32_t visibleLutOffset = 0;
    if (!file.seek(LIST_ITEM_LUT_SLOT) || !serialization::readPods(file, liLutOffset, visibleLutOffset)) {
      return cardError("table offsets");
    }
    const uint32_t trailerOffset = visibleLutOffset + static_cast<uint32_t>(pageCount) * sizeof(uint32_t);
    const bool trailerValid = pageCount > 0 && liLutOffset >= HEADER_SIZE && visibleLutOffset > liLutOffset &&
                              trailerOffset + 2 * sizeof(uint32_t) <= file.size();
    if (!trailerValid) {
      file.close();
      LOG_ERR("SCT", "Deserialization failed: malformed partial section");
      clearCache();
      pageCount = 0;
      return false;
    }
    if (!file.seek(trailerOffset) || !serialization::readPods(file, partialBytesConsumed_, partialTotalBytes_)) {
      return cardError("progress of the build");
    }
    partial_ = true;
    partialPageCount_ = pageCount;
  }

  visibleChars = 0;
  readableChars = 0;
  if (!filePartial) {
    uint32_t visibleLutOffset = 0;
    if (!file.seek(VISIBLE_LUT_SLOT) || !serialization::readPod(file, visibleLutOffset)) {
      return cardError("table offsets");
    }
    if (visibleLutOffset >= HEADER_SIZE + 2 * sizeof(uint32_t) && visibleLutOffset <= file.size() &&
        (!file.seek(visibleLutOffset - 2 * sizeof(uint32_t)) ||
         !serialization::readPods(file, visibleChars, readableChars))) {
      return cardError("text length");
    }
  }

  // Explicit close() required: member variable persists beyond function scope
  file.close();
  // A 0-page section is never legitimate for a real chapter -- it means a build went wrong.
  // Treating it as valid would show an empty chapter forever (cache poisoning); rebuild instead.
  if (pageCount == 0) {
    LOG_ERR("SCT", "Cached section has 0 pages; discarding for rebuild");
    clearCache();
    return false;
  }
  LOG_DBG("SCT", "Deserialization succeeded: %d pages%s", pageCount, filePartial ? " (partial)" : "");
  return true;
}

// Your updated class method (assuming you are using the 'SD' object, which is a wrapper for a specific filesystem)
bool Section::clearCache() const {
  oldPages_.cacheCleared();
  const std::string tmpBin = binTmpPath();
  if (Storage.exists(tmpBin.c_str())) {
    Storage.remove(tmpBin.c_str());
  }
  if (!Storage.exists(filePath.c_str())) {
    LOG_DBG("SCT", "Cache does not exist, no action needed");
    return true;
  }

  if (!Storage.remove(filePath.c_str())) {
    LOG_ERR("SCT", "Failed to clear cache");
    return false;
  }

  LOG_DBG("SCT", "Cache cleared successfully");
  return true;
}

bool Section::createSectionFile(const ReaderRenderSpec& spec, const std::function<void()>& popupFn) {
  // One-shot build: start, then lay out the whole section in a single pass.
  if (!startBuild(spec, popupFn)) {
    return false;
  }
  if (!buildSomeMore(0)) {  // 0 = build to completion
    return false;
  }
  return buildComplete_;
}

bool Section::startBuild(const ReaderRenderSpec& spec, const std::function<void()>& popupFn) {
  if (build_) {
    LOG_ERR("SCT", "startBuild called while a build is already active");
    return false;
  }
  if (beginBuild(spec, popupFn)) return true;
  oldPages_.buildFailed();
  return false;
}

bool Section::beginBuild(const ReaderRenderSpec& spec, const std::function<void()>& popupFn) {
  // Reclaim rebuildable font caches before CSS and layout allocations. Upstream calls
  // releaseSdFontCaches() here; this fork renamed and widened that to releaseAllFontMemory(),
  // which additionally surrenders the FontDecompressor glyph slab (~24KB) -- strictly more of
  // what this call site wants, and what the fork's other heap-critical paths already use.
  if (auto* fontCache = renderer.getFontCacheManager()) {
    fontCache->releaseAllFontMemory();
  }
  buildComplete_ = false;
  builtPageCount_ = 0;
  // Pages from a loaded partial stay readable (from filePath) while this build writes
  // to the tmp .bin, so availability never drops below the partial's watermark.
  pageCount = partial_ ? partialPageCount_ : 0;
  // A build that goes on from a partial file can start long after the load, with less memory.
  lastLoadMaxAlloc_ = std::min<uint32_t>(lastLoadMaxAlloc_, ESP.getMaxAllocHeap());

  // Remove a stale tmp .bin from a crash-interrupted build; this build recreates it.
  {
    const std::string staleTmp = binTmpPath();
    if (Storage.exists(staleTmp.c_str())) {
      Storage.remove(staleTmp.c_str());
    }
  }

  const auto localPath = epub->getSpineItem(spineIndex).href;

  // Create cache directory if it doesn't exist
  {
    const auto sectionsDir = epub->getCachePath() + "/sections";
    Storage.mkdir(sectionsDir.c_str());
  }

  // Shared with the vertical build and kept when the layout changes, so a relayout skips the inflate.
  ChapterHtml html;
  if (!chapter_source::openHtml(html, "SCT", *epub, spineIndex, renderer)) return false;

  if (!Storage.openFileForWrite("SCT", binTmpPath(), file)) return false;
  // Before the header, which records whether the language's patterns loaded.
  Hyphenator::setPreferredLanguage(epub->getLanguage(), spec.hyphenationEnabled);
  // Header is written with the incomplete-version sentinel; finalizeBuild() commits it.
  writeSectionFileHeader(spec);

  auto ctx = makeUniqueNoThrow<BuildContext>();
  if (!ctx) {
    LOG_ERR("SCT", "OOM: BuildContext");
    file.close();
    Storage.remove(binTmpPath().c_str());
    return false;
  }
  ctx->html = std::move(html);

  // Derive the content base directory and image cache path prefix for the parser
  ctx->contentBase = chapter_source::folderOf(localPath);
  ctx->imageBasePath = epub->getCachePath() + "/img_" + std::to_string(spineIndex) + "_";

  chapter_source::Styles styles =
      chapter_source::loadStyles(ctx->html, "SCT", *epub, spineIndex, spec, /*verticalText=*/false, renderer);
  if (styles.result != chapter_css::Result::Loaded && styles.result != chapter_css::Result::LoadedInPart) {
    // Saved now, the chapter would miss its styles for good. The next open tries again.
    file.close();
    Storage.remove(binTmpPath().c_str());
    return false;
  }
  ctx->cssRules = std::move(styles.rules);
  ctx->stylesIncomplete = styles.result == chapter_css::Result::LoadedInPart;
  if (ctx->stylesIncomplete) LOG_ERR("SCT", "Heap too tight for all CSS rules; building with some");

  // The parser stores the HTML path/contentBase/imageBasePath by reference, so they must
  // live in the BuildContext (which outlives the parser). The page-complete callback
  // captures the BuildContext pointer to append to its in-RAM LUT; build_ owns the
  // context for the parser's whole lifetime.
  BuildContext* ctxPtr = ctx.get();
  // Ruby widths and the room above ruby lines are measured at this scale (RubySize.h).
  renderer.setRubyScale(spec.rubyScale);
  ctx->parser = makeUniqueNoThrow<ChapterHtmlSlimParser>(
      epub, ctxPtr->html.path(), renderer, spec.fontId, spec.lineCompression, spec.extraParagraphSpacing,
      spec.paragraphAlignment, spec.viewportWidth, spec.viewportHeight, spec.hyphenationEnabled,
      spec.focusReadingEnabled, spec.furiganaEnabled,
      [this, ctxPtr](std::unique_ptr<Page> page, const uint16_t paragraphIndex, const uint16_t listItemIndex,
                     const uint32_t visibleTextOffset) {
        // An empty page in the LUT reads back as a blank screen the reader can't skip past.
        if (page && !page->elements.empty()) {
          ctxPtr->lut.push_back(
              {this->onPageComplete(std::move(page)), paragraphIndex, listItemIndex, visibleTextOffset});
        }
      },
      spec.embeddedStyle, ctxPtr->contentBase, ctxPtr->imageBasePath, spec.imageRendering,
      tocAnchorsOf(*epub, spineIndex), popupFn, ctxPtr->cssRules.get(), spec.honorBookInsets);
  if (!ctx->parser) {
    LOG_ERR("SCT", "OOM: ChapterHtmlSlimParser");
    file.close();
    Storage.remove(binTmpPath().c_str());
    return false;
  }

  ctx->parser->setTextSpacing(spec.characterSpacing, spec.wordSpacingPercent);
  ctx->parser->setParagraphIndentSpaces(spec.paragraphIndentSpaces);
  ctx->parser->setGeneratedRubyHidden(spec.generatedRubyHidden);
  ComplexShaper::setDocumentLanguage(epub->getLanguage().c_str());
  build_ = std::move(ctx);

  if (!build_->parser->beginParse()) {
    LOG_ERR("SCT", "Failed to begin parse");
    abandonBuild(/*keepPartial=*/true);
    return false;
  }
  build_->totalBytes = build_->parser->parseTotalBytes();
  return true;
}

bool Section::buildSomeMore(const int maxPages, const uint32_t maxMillis, bool (*yieldNow)()) {
  if (!build_ || !build_->parser) {
    LOG_ERR("SCT", "buildSomeMore with no active build");
    return false;
  }
  if (build_->writePosLost) {
    abandonBuild(/*keepPartial=*/true);
    return false;
  }
  // Pace on pages laid out by THIS build, not pageCount: during a rebuild over a partial,
  // pageCount stays pinned at the partial's watermark until the build passes it, which
  // would otherwise turn one "small" chunk into a blocking rebuild of the whole watermark.
  const int startCount = builtPageCount_;
  const uint32_t startMs = millis();
  for (;;) {
    const auto status = build_->parser->parseStep();
    if (status == ChapterHtmlSlimParser::ParseStatus::OutOfMemory ||
        status == ChapterHtmlSlimParser::ParseStatus::ReadError) {
      LOG_ERR("SCT", "Incremental build stopped by low memory or a card error");
      if (status == ChapterHtmlSlimParser::ParseStatus::ReadError) {
        build_->html.readFailed();
      }
      abandonBuild(/*keepPartial=*/true);
      return false;
    }
    if (status == ChapterHtmlSlimParser::ParseStatus::Error) {
      LOG_ERR("SCT", "Parse error during incremental build");
      // A cached extraction that does not parse is poison, not truth: a chapter HTML write
      // cut short leaves a file that "exists" and is then reused on every open, failing at
      // line 1 forever. Delete it so the next attempt re-extracts from the EPUB.
      LOG_ERR("SCT", "Deleting unparseable HTML %s", build_->html.path().c_str());
      build_->html.discard();
      abandonBuild(/*keepPartial=*/false);
      return false;
    }
    if (status == ChapterHtmlSlimParser::ParseStatus::Done) {
      return finalizeBuild();
    }
    // ParseStatus::More: yield once we've laid out the requested number of pages, once the
    // caller's time budget is spent, or as soon as the caller has something more urgent to do.
    // One parse step is the floor: a single slow page still runs to completion.
    if ((maxPages > 0 && (builtPageCount_ - startCount) >= maxPages) || (yieldNow && yieldNow())) {
      build_->bytesConsumed = build_->parser->parseBytesConsumed();
      return true;
    }
    if (maxMillis > 0 && millis() - startMs >= maxMillis) {
      build_->bytesConsumed = build_->parser->parseBytesConsumed();
      return true;
    }
  }
}

bool Section::hasHtmlCache() const {
  return Storage.exists(ChapterHtml::cachedPath(epub->getCachePath(), spineIndex).c_str());
}

std::optional<uint16_t> Section::findAnchorDuringBuild(const std::string& anchor) const {
  if (!build_ || !build_->parser) return std::nullopt;
  for (const auto& [key, page] : build_->parser->getAnchors()) {
    // A page that is still open can hand its last lines, and their anchors, to the next one.
    if (key == anchor && page < builtPageCount_) return page;
  }
  return std::nullopt;
}

std::optional<int> Section::findAnchor(const std::string& anchor) const {
  if (const auto page = findAnchorDuringBuild(anchor)) return page;
  // The saved table: of the whole chapter, or of the pages that an interrupted build got to.
  return getPageForAnchor(anchor);
}

void Section::findAnchorPages(const std::vector<std::string>& anchors, std::vector<int>& pages) const {
  pages.assign(anchors.size(), -1);
  size_t unresolved = anchors.size();
  if (build_ && build_->parser) {
    for (const auto& [id, page] : build_->parser->getAnchors()) {
      if (unresolved == 0) return;
      if (page >= builtPageCount_) continue;
      unresolved = anchor_table::resolve(id, page, anchors, pages, -1);
    }
  }
  if (unresolved == 0) return;

  HalFile f;
  uint32_t table = 0;
  if (!openAnchorTable(f, table)) return;
  anchor_table::forEach<uint16_t>(f, table, [&](const std::string& id, const uint16_t page) {
    return anchor_table::resolve(id, page, anchors, pages, -1) > 0;
  });
}

uint16_t Section::estimatedTotalPages() const {
  // Extrapolation from a suspended session's watermark trailer. A static snapshot, so no EMA
  // damping is needed. Also the best guess while a rebuild is running but hasn't laid out
  // enough pages yet to extrapolate from its own progress.
  const auto partialEstimate = [this]() -> uint16_t {
    if (!partial_ || partialBytesConsumed_ == 0 || partialTotalBytes_ <= partialBytesConsumed_) {
      return pageCount;
    }
    const uint64_t est = static_cast<uint64_t>(partialPageCount_) * partialTotalBytes_ / partialBytesConsumed_;
    if (est <= pageCount) return pageCount;
    return est > 60000 ? 60000 : static_cast<uint16_t>(est);
  };

  if (!build_) {
    return partial_ ? partialEstimate() : pageCount;  // partial -> extrapolate, finalized -> exact
  }
  const uint32_t consumed = build_->bytesConsumed;
  const uint32_t total = build_->totalBytes;
  if (builtPageCount_ == 0 || consumed == 0 || total <= consumed) return partialEstimate();
  return build_->estimate.update(builtPageCount_, consumed, total, pageCount);
}

// Write the LUTs and anchor map into the open tmp .bin, patch the header with the built
// page count and table offsets, stamp `state` as the commit point, then swap the tmp
// file over filePath. For SECTION_STATE_PARTIAL a watermark trailer
// (bytesConsumed, totalBytes) is appended after the li LUT so a later open can estimate
// the total page count. The parser must still be alive (anchors are read from it).
// On failure the tmp is removed and any pre-existing file at filePath is left intact.
bool Section::commitBuildFile(const uint8_t state, const uint32_t bytesConsumed, const uint32_t totalBytes) {
  const bool asPartial = state == SECTION_STATE_PARTIAL;

  const auto failCommit = [this]() {
    // Explicit close() required before remove (member variable, O_RDWR handle).
    file.close();
    Storage.remove(binTmpPath().c_str());
    return false;
  };
  if (build_->writePosLost) return failCommit();

  const uint32_t lutOffset = file.position();
  for (const auto& entry : build_->lut) {
    if (entry.fileOffset == 0) {
      LOG_ERR("SCT", "Failed to write LUT due to invalid page positions");
      return failCommit();
    }
    serialization::writePod(file, entry.fileOffset);
  }

  // Write anchor-to-page map for fragment navigation (e.g. footnote targets). For a
  // partial, skip anchors that landed on the incomplete trailing page the suspend drops.
  const uint32_t anchorMapOffset = file.position();
  anchor_table::write(file, build_->parser->getAnchors(),
                      [&](const uint16_t page) { return !asPartial || page < builtPageCount_; });

  const uint32_t paragraphLutOffset = file.position();
  serialization::writePod(file, static_cast<uint16_t>(build_->lut.size()));
  for (const auto& entry : build_->lut) {
    serialization::writePod(file, entry.paragraphIndex);
  }

  const uint32_t liLutFileOffset = static_cast<uint32_t>(file.position());
  for (const auto& entry : build_->lut) {
    serialization::writePod(file, entry.listItemIndex);
  }

  // Chapter text totals, read back from the 8 bytes ahead of the visible-offset LUT. A partial
  // has not seen the chapter's end, so it stores zeros.
  visibleChars = asPartial ? 0 : build_->parser->getVisibleTextChars();
  readableChars = asPartial ? 0 : build_->parser->getReadableTextChars();
  serialization::writePod(file, visibleChars);
  serialization::writePod(file, readableChars);

  const uint32_t visibleLutFileOffset = static_cast<uint32_t>(file.position());
  for (const auto& entry : build_->lut) {
    serialization::writePod(file, entry.visibleTextOffset);
  }

  if (asPartial) {
    // Watermark trailer, located on load immediately after the visible-offset LUT.
    serialization::writePod(file, bytesConsumed);
    serialization::writePod(file, totalBytes);
  }

  // Section-wide footnote table: every footnote reference in the chapter with the page it
  // appears on, so the footnote panel can show the whole chapter's notes (not just the
  // current page's). Located via its offset in the file's FINAL 4 bytes -- appending instead
  // of widening the header keeps every HEADER_SIZE-relative seek untouched, and keeps the
  // partial watermark trailer (located from liLutOffset) where loadSectionFile expects it.
  {
    serialization::BufferedFileWriter table(file, 512);
    const uint32_t footnoteTableOffset = static_cast<uint32_t>(table.position());
    const auto& sectionFootnotes = build_->parser->getSectionFootnotes();
    uint16_t footnoteCount = 0;
    for (const auto& [pageIdx, fn] : sectionFootnotes) {
      (void)fn;
      if (!asPartial || pageIdx < builtPageCount_) footnoteCount++;
    }
    serialization::writePod(table, footnoteCount);
    for (const auto& [pageIdx, fn] : sectionFootnotes) {
      if (asPartial && pageIdx >= builtPageCount_) continue;
      serialization::writePod(table, pageIdx);
      table.write(fn.number, sizeof(fn.number));
      writeFootnoteHref(table, fn.href);
    }
    serialization::writePod(table, footnoteTableOffset);
    if (!table.flush()) {
      LOG_ERR("SCT", "Failed to write footnote table");
      return failCommit();
    }
  }

  // Patch header with the built page count and section offsets...
  file.seek(PAGE_COUNT_SLOT);
  serialization::writePod(file, builtPageCount_);
  serialization::writePod(file, lutOffset);
  serialization::writePod(file, anchorMapOffset);
  serialization::writePod(file, paragraphLutOffset);
  serialization::writePod(file, liLutFileOffset);
  serialization::writePod(file, visibleLutFileOffset);
  // ...then commit by overwriting the incomplete state with the real one. Writing the
  // state last makes it the commit point: a crash before here leaves state 0.
  file.seek(0);
  serialization::writePod(file, state);
  // Explicit close() required: member variable persists beyond function scope
  file.close();

  // Before the swap, so that a power loss cannot leave such a chapter without its mark.
  if (build_->stylesIncomplete) best_effort_mark::write("SCT", filePath, lastLoadMaxAlloc_);

  // Swap into place. A crash between remove and rename loses the old file but keeps a
  // fully-committed tmp; the next build just removes it and rebuilds.
  //
  // remove()'s result must be checked: SdFat's rename() won't overwrite an existing
  // destination, so falling through to rename() after a failed remove() would just fail
  // rename() too -- and the failure branch below discards the freshly-built tmp as cleanup,
  // silently throwing away a successful rebuild while leaving the old (usually already-corrupt,
  // since that's typically why a rebuild was triggered) file in place. Every subsequent load
  // would then re-detect the same corruption, retrigger the same rebuild, and hit the same
  // stuck remove() again -- a loop that never makes progress. Bail out here instead so the
  // failure is reported once rather than repeated forever.
  if (Storage.exists(filePath.c_str()) && !Storage.remove(filePath.c_str())) {
    LOG_ERR("SCT", "Failed to remove stale section before swap");
    Storage.remove(binTmpPath().c_str());
    return false;
  }
  if (!Storage.rename(binTmpPath().c_str(), filePath.c_str())) {
    LOG_ERR("SCT", "Failed to move built section into place");
    Storage.remove(binTmpPath().c_str());
    return false;
  }
  // Pages set aside wait for the whole chapter.
  if (asPartial && oldPages_.held()) return true;
  // Before the mark goes: old pages that come back after a power loss still need it.
  oldPages_.discard();
  if (!build_->stylesIncomplete) best_effort_mark::remove(filePath);
  return true;
}

bool Section::finalizeBuild() {
  // Flush the trailing page (emits the last page via the completePageFn into the LUT).
  // A false return means layout dropped content (OOM); committing would persist a
  // section cache with holes in the text, so abandon the build instead.
  if (!build_->parser->finishParse()) {
    LOG_ERR("SCT", "Parse finalize failed; abandoning section build");
    abandonBuild(/*keepPartial=*/true);
    return false;
  }

  // Persist harvested furigana pairs for the per-book glossary (see RubyGlossary); runs
  // after the parse so the transient merge buffer doesn't compete with layout's peak memory.
  RubyGlossary::merge(epub->getCachePath(), build_->parser->rubyHarvest);

  build_->html.readToEnd();
  build_->html.promote();

  // VerticalSection logs the same number: both layouts count the text of a chapter the same.
  if (build_ && !build_->lut.empty()) {
    LOG_DBG("SCT", "Chapter spans %u chars over %u pages", build_->lut.back().visibleTextOffset, pageCount);
  }
  const bool committed = commitBuildFile(SECTION_STATE_WHOLE, 0, 0);
  build_.reset();
  if (!committed) {
    // commitBuildFile removed filePath before the failed swap, so only pages set aside remain.
    oldPages_.buildFailed();
    partial_ = false;
    partialPageCount_ = 0;
    pageCount = 0;
    builtPageCount_ = 0;
    return false;
  }
  buildComplete_ = true;
  partial_ = false;
  partialPageCount_ = 0;
  pageCount = builtPageCount_;
  // Drop caches grown beside parser allocations so prewarming can reuse the freed space.
  if (auto* fontCache = renderer.getFontCacheManager()) {
    fontCache->releaseAllFontMemory();  // upstream's releaseSdFontCaches()
  }
  return true;
}

bool Section::suspendBuild() {
  if (!build_) return pageCount > 0;

  // Only worth persisting if this build produced pages a pre-existing partial doesn't
  // already cover; otherwise keep the older (bigger) partial and just drop the tmp.
  const bool worthKeeping = builtPageCount_ > 0 && (!partial_ || builtPageCount_ > partialPageCount_);

  bool committed = false;
  if (worthKeeping) {
    // Capture the parse watermark and commit before tearing the parser down (the anchor
    // map is read from it). The incomplete trailing page is intentionally not flushed:
    // only fully laid-out pages are persisted, and the rebuild re-derives the rest.
    const uint32_t consumed = static_cast<uint32_t>(build_->parser->parseBytesConsumed());
    committed = commitBuildFile(SECTION_STATE_PARTIAL, consumed, build_->totalBytes);
    if (committed) {
      partial_ = true;
      partialPageCount_ = builtPageCount_;
      partialBytesConsumed_ = consumed;
      partialTotalBytes_ = build_->totalBytes;
      LOG_INF("SCT", "Suspended build: %u pages persisted", builtPageCount_);
    } else if (partial_ && !Storage.exists(filePath.c_str())) {
      // The swap removes the old partial before its rename, so a failed rename loses it too.
      partial_ = false;
      partialPageCount_ = 0;
    }
  }

  if (build_->parser) build_->parser->abortParse();
  if (!committed && file) {
    // Explicit close() required before remove (member variable, O_RDWR handle).
    file.close();
    Storage.remove(binTmpPath().c_str());
  }
  build_.reset();
  if (worthKeeping && !committed) oldPages_.buildFailed();
  buildComplete_ = false;
  pageCount = partial_ ? partialPageCount_ : 0;
  builtPageCount_ = 0;
  return pageCount > 0;
}

void Section::abandonBuild(const bool keepPartial) {
  if (!build_) return;
  if (build_->parser) build_->parser->abortParse();
  if (file) {
    // Explicit close() required before remove (member variable, O_RDWR handle).
    file.close();
    Storage.remove(binTmpPath().c_str());
  }
  // A parse error would recur against the same HTML, so drop any partial too -- resuming
  // from it would just re-enter the failing build every open.
  if (!keepPartial && Storage.exists(filePath.c_str())) {
    Storage.remove(filePath.c_str());
  }
  build_.reset();
  oldPages_.buildFailed();
  buildComplete_ = false;
  if (!keepPartial) {
    partial_ = false;
    partialPageCount_ = 0;
  }
  pageCount = partial_ ? partialPageCount_ : 0;
  builtPageCount_ = 0;
}

std::unique_ptr<Page> Section::loadPageDuringBuild(const int page, bool* const lowMemory) {
  if (!build_ || page < 0 || page >= static_cast<int>(build_->lut.size()) || !file) {
    return nullptr;
  }
  const uint32_t pos = build_->lut[page].fileOffset;
  if (pos == 0) {
    return nullptr;
  }
  // The .bin is open O_RDWR for the build. Read the already-written page, then restore
  // the write cursor so the next onPageComplete keeps appending where it left off.
  const uint32_t writePos = file.position();
  const uint32_t fileSize = static_cast<uint32_t>(file.size());
  auto p = file.seek(pos) ? Page::deserialize(file, lowMemory) : nullptr;
  if (!file.seek(writePos)) {
    LOG_ERR("SCT", "Failed to seek back to the build position after a page read");
    build_->writePosLost = true;
  }
  if (p) {
    p->visibleTextOffset = build_->lut[page].visibleTextOffset;
  }
  // A page read back out of the tmp .bin should never come up empty: the offset comes from the
  // build's own LUT and those bytes were written earlier in this same build. Empty means either
  // the handle cannot read (it must be opened O_RDWR) or the file is damaged, and the reader
  // would otherwise just draw a blank page with no clue why.
  if (!p || p->elements.empty()) {
    LOG_ERR("SCT", "Build-time page read empty: page %d at %u (file %u bytes)", page, pos, fileSize);
  }
  return p;
}

// Read a page from the committed file at filePath (finalized section or partial from a
// previous session). Uses a local handle so it is safe while a build holds the member
// `file` open on the tmp .bin.
// Open the committed section file for one of the read-only probes below.
//
// A missing file is the NORMAL case for these, not an error: the chapter may never have been
// built, or its build may still be running with nothing committed yet. SDCardManager's
// openFileForRead prints unconditionally on failure (raw Serial, so it is not even filtered by
// the log level), which turned every such probe into console noise. Check first and stay quiet,
// exactly as loadSectionFile() already does for the same reason.
//
// During a build only a loaded partial has the layout being built. Any other file here is one that could not be read
// and may be of other settings, so its page numbers mean nothing.
bool Section::openCommittedFile(HalFile& f) const {
  uint8_t state;
  return openCommittedFile(f, state);
}

bool Section::openCommittedFile(HalFile& f, uint8_t& state) const {
  if (build_ && !partial_) return false;
  if (!Storage.exists(filePath.c_str())) return false;
  if (!Storage.openFileForRead("SCT", filePath, f) || f.size() < HEADER_SIZE) return false;
  state = readState(f);
  return state != SECTION_STATE_INCOMPLETE;
}

std::unique_ptr<Page> Section::loadPageAt(const int page, bool* const lowMemory) const {
  constexpr size_t FILE_HANDLE_BYTES = 128;  // opening a file allocates its handle
  if (!pageReadFits(FILE_HANDLE_BYTES, lowMemory)) return nullptr;
  HalFile f;
  if (!openCommittedFile(f)) {
    return nullptr;
  }

  // Bound by the committed file's own page count, not the caller's: during a build the reader's
  // pageCount runs ahead of a partial on disk, and an index past the LUT reads a garbage position.
  uint16_t filePageCount;
  if (!f.seek(PAGE_COUNT_SLOT) || !serialization::readPod(f, filePageCount) || page < 0 || page >= filePageCount) {
    return nullptr;
  }
  uint32_t lutOffset;
  serialization::readPod(f, lutOffset);
  // A truncated or damaged file can point anywhere: keep both reads inside the file.
  const size_t fileSize = f.size();
  const size_t lutEntry = static_cast<size_t>(lutOffset) + sizeof(uint32_t) * page;
  if (lutOffset < HEADER_SIZE || lutEntry + sizeof(uint32_t) > fileSize || !f.seek(lutEntry)) {
    LOG_ERR("SCT", "Page %d: LUT entry outside section file", page);
    return nullptr;
  }
  uint32_t pagePos;
  serialization::readPod(f, pagePos);
  if (pagePos < HEADER_SIZE || pagePos >= fileSize) {
    LOG_ERR("SCT", "Page %d: page offset outside section file", page);
    return nullptr;
  }

  // Read this page's visible-codepoint start offset from the visible-offset LUT (last header slot)
  // in the same open handle, so the reader can persist progress without reopening the section file
  // on every page turn (see Page::visibleTextOffset). A malformed/old file leaves it at 0; a failed
  // read must not, or the book's start would be saved as the place.
  uint32_t visibleLutOffset;
  if (!f.seek(VISIBLE_LUT_SLOT) || !serialization::readPod(f, visibleLutOffset)) {
    LOG_ERR("SCT", "Page %d: failed to read the text offset table position", page);
    return nullptr;
  }
  uint32_t visibleTextOffset = 0;
  const uint32_t visibleEntry = visibleLutOffset + sizeof(uint32_t) * page;
  if (visibleLutOffset >= HEADER_SIZE && visibleEntry + sizeof(uint32_t) <= fileSize) {
    if (!f.seek(visibleEntry) || !serialization::readPod(f, visibleTextOffset)) {
      LOG_ERR("SCT", "Page %d: failed to read the text offset", page);
      return nullptr;
    }
  }

  if (!f.seek(pagePos)) {
    return nullptr;
  }
  auto p = Page::deserialize(f, lowMemory);
  if (p) {
    p->visibleTextOffset = visibleTextOffset;
  }
  return p;
  // No f.close() needed -- DESTRUCTOR_CLOSES_FILE=1 handles it at scope exit
}

std::unique_ptr<Page> Section::loadPage(const int page, bool* const lowMemory) {
  if (page < 0) {
    return nullptr;
  }
  if (build_ && page < static_cast<int>(build_->lut.size())) {
    return loadPageDuringBuild(page, lowMemory);
  }
  // Not (yet) in the active build: serve from the file on disk -- a finalized section,
  // or a partial from a previous session whose pages the rebuild hasn't reached again.
  const int onDisk = partial_ ? partialPageCount_ : (build_ ? 0 : pageCount);
  if (page >= onDisk) {
    return nullptr;
  }
  return loadPageAt(page, lowMemory);
}

std::string Section::getTextFromSectionFile() {
  std::string fullText;
  auto p = loadPage(currentPage);
  if (p) {
    for (const auto& el : p->elements) {
      if (el->getTag() == TAG_PageLine) {
        const auto& line = static_cast<const PageLine&>(*el);
        if (line.getBlock()) {
          const auto& block = *line.getBlock();
          for (uint16_t i = 0; i < block.wordCount(); i++) {
            if (!fullText.empty()) fullText += " ";
            fullText += block.wordText(i);
          }
        }
      }
    }
  }
  return fullText;
}

std::optional<uint16_t> Section::getCachedPageCount() const {
  HalFile f;
  uint8_t state;
  // Only a finalized section's count is the chapter total; a partial's count is just the
  // suspended build's watermark, which would skew progress mapping. Callers fall back to
  // their own estimates.
  if (!openCommittedFile(f, state) || state != SECTION_STATE_WHOLE) {
    return std::nullopt;
  }

  f.seek(PAGE_COUNT_SLOT);
  uint16_t count;
  serialization::readPod(f, count);
  return count;
}

bool Section::openAnchorTable(HalFile& f, uint32_t& offset) const {
  return openCommittedFile(f) && f.seek(ANCHOR_MAP_SLOT) && serialization::readPod(f, offset) && offset != 0 &&
         offset < f.size();
}

std::optional<int> Section::getPageForAnchor(const std::string& anchor) const {
  HalFile f;
  uint32_t table = 0;
  if (!openAnchorTable(f, table)) return std::nullopt;
  std::optional<int> found;
  anchor_table::forEach<uint16_t>(f, table, [&](const std::string& id, const uint16_t page) {
    if (id == anchor) found = page;
    return !found;
  });
  return found;
}

std::optional<uint16_t> Section::getPageForParagraphIndex(const uint16_t pIndex) const {
  HalFile f;
  if (!openCommittedFile(f)) {
    return std::nullopt;
  }

  const uint32_t fileSize = f.size();
  f.seek(PARAGRAPH_LUT_SLOT);
  uint32_t paragraphLutOffset;
  serialization::readPod(f, paragraphLutOffset);
  if (paragraphLutOffset == 0 || paragraphLutOffset >= fileSize) {
    return std::nullopt;
  }

  f.seek(paragraphLutOffset);
  uint16_t count;
  serialization::readPod(f, count);
  if (count == 0) {
    return std::nullopt;
  }

  const uint32_t lutEnd = paragraphLutOffset + sizeof(uint16_t) + count * sizeof(uint16_t);
  if (lutEnd > fileSize) {
    return std::nullopt;
  }

  uint16_t resultPage = count - 1;
  for (uint16_t i = 0; i < count; i++) {
    uint16_t pagePIdx;
    serialization::readPod(f, pagePIdx);
    if (pagePIdx >= pIndex) {
      resultPage = i;
      break;
    }
  }

  return resultPage;
}

std::optional<uint16_t> Section::getParagraphIndexForPage(const uint16_t page) const {
  HalFile f;
  if (!openCommittedFile(f)) {
    return std::nullopt;
  }

  const uint32_t fileSize = f.size();
  f.seek(PARAGRAPH_LUT_SLOT);
  uint32_t paragraphLutOffset;
  serialization::readPod(f, paragraphLutOffset);
  if (paragraphLutOffset == 0 || paragraphLutOffset >= fileSize) {
    return std::nullopt;
  }

  f.seek(paragraphLutOffset);
  uint16_t count;
  serialization::readPod(f, count);
  if (count == 0 || page >= count) {
    return std::nullopt;
  }

  const uint32_t entryEnd = paragraphLutOffset + sizeof(uint16_t) + (page + 1) * sizeof(uint16_t);
  if (entryEnd > fileSize) {
    return std::nullopt;
  }

  f.seek(paragraphLutOffset + sizeof(uint16_t) + page * sizeof(uint16_t));
  uint16_t pIdx;
  serialization::readPod(f, pIdx);
  return pIdx;
}

std::optional<uint16_t> Section::getPageForListItemIndex(const uint16_t liIndex) const {
  HalFile f;
  if (!openCommittedFile(f)) {
    return std::nullopt;
  }

  const uint32_t fileSize = f.size();
  f.seek(LIST_ITEM_LUT_SLOT);
  uint32_t liLutOffset;
  serialization::readPod(f, liLutOffset);
  if (liLutOffset == 0 || liLutOffset >= fileSize) {
    return std::nullopt;
  }

  // The li LUT shares count with the paragraph LUT; read count from paragraphLutOffset
  f.seek(PARAGRAPH_LUT_SLOT);
  uint32_t paragraphLutOffset;
  serialization::readPod(f, paragraphLutOffset);
  if (paragraphLutOffset == 0 || paragraphLutOffset >= fileSize) {
    return std::nullopt;
  }

  f.seek(paragraphLutOffset);
  uint16_t count;
  serialization::readPod(f, count);
  if (count == 0) {
    return std::nullopt;
  }

  const uint32_t lutEnd = liLutOffset + count * sizeof(uint16_t);
  if (lutEnd > fileSize) {
    return std::nullopt;
  }

  f.seek(liLutOffset);
  uint16_t resultPage = count - 1;
  for (uint16_t i = 0; i < count; i++) {
    uint16_t pageLiIdx;
    serialization::readPod(f, pageLiIdx);
    if (pageLiIdx >= liIndex) {
      resultPage = i;
      break;
    }
  }

  return resultPage;
}

bool Section::loadSectionFootnotes(std::vector<std::pair<uint16_t, FootnoteEntry>>& out) const {
  out.clear();
  HalFile f;
  return openCommittedFile(f) && readFootnoteTable(f, out);
}

std::optional<uint32_t> Section::getVisibleTextOffsetForPage(const int page) const {
  if (page < 0) return std::nullopt;
  if (build_ && static_cast<size_t>(page) < build_->lut.size()) {
    return build_->lut[page].visibleTextOffset;
  }

  HalFile f;
  if (!openCommittedFile(f)) {
    return std::nullopt;
  }

  f.seek(PAGE_COUNT_SLOT);
  uint16_t count;
  serialization::readPod(f, count);
  if (page >= count) {
    return std::nullopt;
  }

  f.seek(VISIBLE_LUT_SLOT);
  uint32_t visibleLutOffset;
  serialization::readPod(f, visibleLutOffset);
  const uint32_t entryOffset = visibleLutOffset + static_cast<uint32_t>(page) * sizeof(uint32_t);
  if (visibleLutOffset < HEADER_SIZE || entryOffset + sizeof(uint32_t) > f.size()) {
    return std::nullopt;
  }

  f.seek(entryOffset);
  uint32_t result;
  serialization::readPod(f, result);
  return result;
}

std::optional<int> Section::getPageForVisibleTextOffset(const uint32_t offset, const bool preferFirstAtOffset) const {
  const auto findInEntries = [offset, preferFirstAtOffset](const auto& entries) -> std::optional<int> {
    if (entries.empty()) return std::nullopt;
    uint16_t result = 0;
    for (size_t i = 0; i < entries.size(); i++) {
      const uint32_t pageStart = entries[i].visibleTextOffset;
      if (preferFirstAtOffset && pageStart == offset) {
        return static_cast<uint16_t>(i);
      }
      if (pageStart > offset) break;
      result = static_cast<uint16_t>(i);
    }
    return result;
  };

  if (build_ && !build_->lut.empty()) {
    // Resolve within the active build's known range. Later offsets may still be
    // covered by an on-disk partial that the resumed build has not reached yet.
    if (offset <= build_->lut.back().visibleTextOffset) {
      return findInEntries(build_->lut);
    }
  }

  HalFile f;
  uint8_t state;
  if (!openCommittedFile(f, state)) {
    return std::nullopt;
  }
  const bool partial = state == SECTION_STATE_PARTIAL;

  f.seek(PAGE_COUNT_SLOT);
  uint16_t count;
  serialization::readPod(f, count);
  if (count == 0) {
    return std::nullopt;
  }

  f.seek(VISIBLE_LUT_SLOT);
  uint32_t visibleLutOffset;
  serialization::readPod(f, visibleLutOffset);
  if (visibleLutOffset < HEADER_SIZE || visibleLutOffset + static_cast<uint32_t>(count) * sizeof(uint32_t) > f.size()) {
    return std::nullopt;
  }

  if (!f.seek(visibleLutOffset)) {
    LOG_ERR("SCT", "Failed to seek visible-text LUT");
    return std::nullopt;
  }
  uint16_t result = 0;
  uint32_t lastPageStart = 0;
  constexpr uint32_t BATCH_PAGE_COUNT = 32;
  uint32_t starts[BATCH_PAGE_COUNT];  // 128-byte stack buffer; offsets stay in file order for ties.
  for (uint32_t base = 0; base < count; base += BATCH_PAGE_COUNT) {
    const uint32_t batch = std::min<uint32_t>(BATCH_PAGE_COUNT, count - base);
    const size_t bytes = batch * sizeof(uint32_t);
    if (f.read(starts, bytes) != static_cast<int>(bytes)) {
      LOG_ERR("SCT", "Failed to read visible-text LUT batch");
      return std::nullopt;
    }
    for (uint32_t i = 0; i < batch; ++i) {
      lastPageStart = starts[i];
      if (lastPageStart > offset) return result;
      result = static_cast<uint16_t>(base + i);
      if (preferFirstAtOffset && lastPageStart == offset) return result;
    }
  }
  if (partial && offset > lastPageStart) {
    return std::nullopt;
  }
  return result;
}

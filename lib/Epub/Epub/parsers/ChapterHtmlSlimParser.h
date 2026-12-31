#pragma once

#include <array>
#include <climits>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "Epub/ElementStyles.h"
#include "Epub/EpubLink.h"
#include "Epub/FootnoteEntry.h"
#include "Epub/ListMarkers.h"
#include "Epub/ParsedText.h"
#include "Epub/RubyGlossary.h"
#include "Epub/TableStructure.h"
#include "Epub/blocks/ImageBlock.h"
#include "Epub/blocks/TextBlock.h"
#include "Epub/css/CssParser.h"
#include "Epub/css/CssStyle.h"
#include "Epub/parsers/ChapterHtmlReader.h"

class Page;
class PageBox;
class GfxRenderer;
class Epub;
struct ImageDimensions;

#define MAX_WORD_SIZE 200

// Lays a chapter out as pages of horizontal text.
class ChapterHtmlSlimParser final : private ChapterHtmlReader::Handler {
  ChapterHtmlReader reader_{*this, "EHP"};
  std::shared_ptr<Epub> epub;
  const std::string& filepath;
  GfxRenderer& renderer;
  std::function<void(std::unique_ptr<Page>, uint16_t, uint16_t, uint32_t)> completePageFn;
  std::function<void()> popupFn;  // Popup callback
  bool imagePopupFired = false;   // popupFn fired for the first image probe (single-shot)
  bool leaveOutContent = false;   // see skipElement()
  // Depth of the element that turned bold or italic on, INT_MAX when none did.
  int boldUntilDepth = INT_MAX;
  int italicUntilDepth = INT_MAX;
  // Depth of the open h1-h6, INT_MAX outside one. Blocks started inside it are not
  // hyphenated: a title split across lines mid-word reads badly.
  int headingDepth = INT_MAX;
  bool blockHyphenationEnabled() const { return hyphenationEnabled && headingDepth == INT_MAX; }
  // buffer for building up words from characters, will auto break if longer than this
  // leave one char at end for null pointer
  char partWordBuffer[MAX_WORD_SIZE + 1] = {};
  int partWordBufferIndex = 0;
  bool nextWordContinues = false;  // true when next flushed word attaches to previous (inline element boundary)
  // French verb-subject inversion splitting (flushPartWordBuffer): -1 = not yet computed,
  // 0 = no, 1 = yes. Cached lazily so epub->getLanguage() is looked up once per chapter
  // instead of once per flushed word.
  int8_t frenchBookCache = -1;
  std::unique_ptr<ParsedText> currentTextBlock = nullptr;
  // Ruby text state
  bool inRuby = false;
  // The open <ruby> is tool-generated and its annotation is dropped (see generatedRubyHidden).
  bool rubyDropped = false;
  int rubyStartWordIndex = -1;
  int rubyHiddenBaseEnd = -1;  // word after the base of the last hidden <rt> in this <ruby>
  bool collectingRubyText = false;
  std::string rubyTextBuffer;
  std::unique_ptr<Page> currentPage = nullptr;
  int16_t currentPageNextY = 0;

  // Bordered-block tracking. Full boxes and partial top/bottom separators are all emitted only
  // after their content has landed, so a page break cannot strand a rule on the preceding page.
  // Boxes nest: openBoxes[0] is the outermost, a fixed array so opening one never allocates.
  struct OpenBox {
    int depth = -1;
    uint8_t sides[4] = {};  // per-side CssStyle border specs (top, right, bottom, left), 0 = no line
    int16_t startY = 0;
    int16_t emptyAdvance = 0;
    int16_t left = 0;  // frame x extent; the outermost box spans the viewport
    int16_t right = 0;
    size_t firstElementIndex = 0;
    bool shrinkToContent = false;
    bool continued = false;          // continued from the previous page: omit the top edge
    bool awaitingFirstLine = false;  // capture startY from the first line the box lays out
    // Bottom of the last line (or nested frame) inside the box. emitBoxRect() pulls the closing
    // edge up toward the text, and this is the floor it must not cross -- see the comment there.
    int16_t lastLineBottomY = 0;
  };
  static constexpr uint8_t MAX_OPEN_BOXES = 4;
  OpenBox openBoxes[MAX_OPEN_BOXES];
  uint8_t openBoxCount = 0;
  // Space between a nested frame and the frame or text around it.
  int16_t nestedFrameGap() const;
  void openBox(int elementDepth, const CssStyle& cssStyle, int16_t emptyAdvance, const BlockStyle& ownStyle);
  void fitStyleInsideBox(BlockStyle& accumulated) const;
  // Inverted-block panel tracking (CSS color/background-color, see CssInkMode). Each line of an
  // inverted block gets a filled PageBox pushed just before it, so the panel survives a page break
  // and needs no knowledge of the block's total height. Only the block's own padding needs
  // stitching on: the top pad onto the first line, the bottom pad onto the last.
  int16_t pendingPanelTopPad = 0;  // consumed by the first panel line of the block
  // Non-owning back-reference: the Page owns its elements (unique_ptr since upstream #3518).
  // Only valid until the page is completed, which is also the last moment it is used.
  PageBox* lastPanelBox = nullptr;  // grown by the bottom pad once the block closes
  void emitInvertedPanel(const BlockStyle& blockStyle, int16_t lineHeight);

  // --- CSS page-break control (see BlockStyle::pageBreaks) -------------------------------------
  //
  // Every page boundary in this parser goes through breakPage(), which refuses to flush a page
  // with no elements on it. That single rule is what makes the break properties safe: no
  // combination of them can emit a blank page, and no block can bounce between pages, because a
  // break only ever happens when there is content to leave behind.
  //
  // `always` is raised as a ONE-SHOT pending break by the element that declares it (open for
  // -before, close for -after) rather than read from a block style: a container's accumulated
  // style is reused for every text block it opens, so reading it per block would break a page
  // before every paragraph in the container instead of once.
  bool pendingForcedBreak = false;
  bool forcedBreakTaken = false;  // openBox already broke for this element's page-break-before
  // `inside: avoid` / `after: avoid`: the block's lines are buffered instead of being placed, so
  // the block can move to the next page as a UNIT once its total height is known (streaming
  // layout means the height is not knowable before the last line). Buffering stops the moment
  // the block exceeds what a page can hold, so the buffer is bounded by one viewport height and
  // an over-long block is simply split, as it would have been without the property.
  static constexpr size_t KEEP_MAX_LINES = 64;
  bool keepingBlockTogether = false;
  int16_t keepBufferHeight = 0;     // sum of the buffered lines' heights
  int16_t keepWithNextReserve = 0;  // room to leave after the block for `after: avoid`
  // Buffered (line, first-word visible offset) pairs; the offset replays through
  // addLineToPage so content positions survive the keep-together delay.
  std::vector<std::pair<std::unique_ptr<TextBlock>, uint32_t>> keepBuffer;
  void breakPage();
  // white-space: pre / pre-wrap and <pre>. An inherited property, scoped by the element's depth on
  // the CSS ancestor chain (pushed and popped exactly once per element). Inside it a newline
  // breaks the line, a blank line keeps its height, and runs of spaces are kept: the first space
  // between two words stays an ordinary breakable gap, the rest become visible space tokens.
  // pre-line breaks the line at a newline too, but collapses the spaces.
  struct WhitespaceScope {
    uint16_t pathDepth;
    CssWhiteSpace mode;
  };
  static constexpr uint8_t MAX_WHITESPACE_SCOPES = 8;
  WhitespaceScope whitespaceScopes[MAX_WHITESPACE_SCOPES] = {};
  uint8_t whitespaceScopeCount = 0;
  uint8_t preSpaceRun = 0;
  bool preJustOpened = false;  // HTML drops the newline directly after <pre>
  [[nodiscard]] CssWhiteSpace whiteSpaceActive() const {
    return whitespaceScopeCount > 0 ? whitespaceScopes[whitespaceScopeCount - 1].mode : CssWhiteSpace::Normal;
  }
  [[nodiscard]] bool preserveWhitespaceActive() const { return whiteSpaceActive() == CssWhiteSpace::Pre; }
  // font-family is inherited too, and <body> sets it without being a block: each element that
  // names a family opens a scope holding its publisher font id (0 = the reader font).
  struct FontFamilyScope {
    uint16_t pathDepth;
    int fontId;
  };
  static constexpr uint8_t MAX_FONT_FAMILY_SCOPES = 8;
  FontFamilyScope fontFamilyScopes[MAX_FONT_FAMILY_SCOPES] = {};
  uint8_t fontFamilyScopeCount = 0;
  [[nodiscard]] int inheritedFamilyFontId() const {
    return fontFamilyScopeCount > 0 ? fontFamilyScopes[fontFamilyScopeCount - 1].fontId : 0;
  }
  void emitPreservedSpaces(uint32_t visibleOffset);
  void preservedLineBreak();
  // Widow/orphan control: a paragraph's lone first line, or its lone last line, moves to the next
  // page with company instead of being stranded, and a heading's lines move with the first line
  // of the block after it. Only plain trailing text lines move -- a line that brought a link, a
  // footnote or a panel with it, or one inside an open box, falls back to an ordinary break.
  static constexpr uint8_t MAX_CARRIED_LINES = 6;
  struct RecentLine {
    int16_t height;
    uint32_t visibleOffset;
    bool hasExtras;
  };
  RecentLine recentLines[MAX_CARRIED_LINES] = {};
  uint8_t recentLineCount = 0;      // trailing lines of the page recorded above, newest last
  size_t lastLineElementCount = 0;  // elements.size() after the newest recorded line
  uint8_t paragraphLinesOnPage = 0;
  uint8_t keepWithNextLines = 0;      // heading lines at the page tail, waiting for the next block
  uint8_t paragraphHeadingLines = 0;  // heading lines directly above this paragraph on the page
  bool currentBlockIsHeading = false;
  const ParsedText* layoutParagraph = nullptr;  // the block makePages() is laying out
  bool layoutParagraphHasDropCap = false;
  uint8_t linesToCarry() const;
  bool canCarry(uint8_t count) const;
  void breakPageCarryingLines(uint8_t count);
  void resetRecentLines();
  void beginKeepTogether(const BlockStyle& blockStyle);
  void finishKeepTogether();
  void flushKeepBuffer();

  void flushPendingBlockLayout();
  int16_t emitBoxRect(OpenBox& box, bool openBottom);
  void maybeEmitOpenBoxForPageBreak();
  void closeBoxBlock();
  int fontId;
  float lineCompression;
  bool extraParagraphSpacing;
  uint8_t paragraphIndentSpaces = 2;
  int8_t characterSpacing = 0;
  uint8_t wordSpacingPercent = 100;
  uint8_t paragraphAlignment;
  uint16_t viewportWidth;
  uint16_t viewportHeight;
  bool hyphenationEnabled;
  bool focusReadingEnabled;
  // Reserve the leading a ruby annotation needs above the ascender only when it will be drawn.
  // See ReaderRenderSpec::furiganaEnabled.
  bool furiganaEnabled;
  // See ReaderRenderSpec::generatedRubyHidden.
  bool generatedRubyHidden = false;
  // open() for each openElement() or outermost passElement(), close() for its closeElement().
  ElementStyles styles;
  bool embeddedStyle;
  // "Book side margins" setting: honor the book's horizontal CSS margins/padding
  // (clamped per element) instead of zeroing them. See BlockStyle::fromCssStyle.
  bool honorBookInsets;
  uint8_t imageRendering;
  std::string contentBase;
  std::string imageBasePath;
  int imageCounter = 0;

  // Style tracking (replaces depth-based approach)
  struct StyleStackEntry {
    int depth = 0;
    bool hasBold = false, bold = false;
    bool hasItalic = false, italic = false;
    bool hasTextDecoration = false;
    CssTextDecoration textDecoration = CssTextDecoration::None;
    bool hasDirection = false;
    CssTextDirection direction = CssTextDirection::Ltr;
    bool setsParagraphDirection = false;
    size_t directionBlockLevel = 0;  // blockStyleStack.size() when the direction was set
    bool hasTextAlign = false;
    CssTextAlign textAlign = CssTextAlign::Left;
    bool hasSup = false, sup = false;
    bool hasSub = false, sub = false;
    bool hasEmphasis = false;
    CssTextEmphasis emphasis = CssTextEmphasis::None;
    bool hasSmallCaps = false, smallCaps = false;
    bool hasTextTransform = false;
    CssTextTransform textTransform = CssTextTransform::None;
    // Inline font-size (span): absolute font id resolved at push time via cssBlockFontId.
    // 0 with hasFontId set means "explicitly the block's own font" (a nested reset).
    bool hasFontId = false;
    int32_t fontIdOverride = 0;
    float fontScale = 1.0f;  // this element's size relative to the reader's body size
  };
  std::vector<StyleStackEntry> inlineStyleStack;
  std::vector<BlockStyle> blockStyleStack;  // accumulated block styles from open ancestor elements
  CssStyle currentCssStyle;
  bool effectiveBold = false;
  bool effectiveItalic = false;
  CssTextDecoration effectiveTextDecoration = CssTextDecoration::None;
  bool effectiveDirectionDefined = false;
  CssTextDirection effectiveDirection = CssTextDirection::Ltr;
  bool effectiveTextAlignDefined = false;
  CssTextAlign effectiveTextAlign = CssTextAlign::Left;
  bool effectiveSup = false;
  bool effectiveSub = false;
  // Active text-emphasis mark (JP bouten) -- rendered as synthetic per-glyph ruby.
  CssTextEmphasis effectiveEmphasis = CssTextEmphasis::None;
  // font-variant: small-caps -- approximated by uppercasing (no per-word size support).
  bool effectiveSmallCaps = false;
  CssTextTransform effectiveTextTransform = CssTextTransform::None;
  // Per-word font from an inline font-size (see StyleStackEntry::fontIdOverride); 0 = block font.
  int32_t effectiveWordFontId = 0;

  ListMarkers listMarkers;

  static constexpr size_t MAX_GRID_TABLE_COLUMNS = 4;
  static constexpr size_t MAX_GRID_TABLE_CELL_WORDS = 32;
  static constexpr size_t MAX_GRID_TABLE_CELL_BYTES = 512;
  TableStructure table;
  bool tableRowStacked = false;
  bool tableRowRtl = false;
  size_t tableCellTextBytes = 0;
  // Border spec (CssStyle::makeBorderSpec) framing every grid cell: from <table border="N"> or a
  // CSS border on the table or a cell. 0 keeps the plain rule under each row.
  uint8_t tableBorderSpec = 0;
  void emitTableCellBoxes(size_t columnCount, uint16_t cellWidth, int16_t top, int16_t bottom);
  std::vector<std::unique_ptr<ParsedText>> tableRowCells;
  std::array<std::vector<std::unique_ptr<TextBlock>>, MAX_GRID_TABLE_COLUMNS> tableCellLines;
  std::vector<uint32_t> tableLineVisibleOffsets;
  bool listItemBulletOnly = false;  // true when currentTextBlock has only the <li> bullet

  // Anchor-to-page mapping: tracks which page each HTML id attribute lands on. A deque grows in
  // small chunks, so a long chapter never needs one large free block (a vector doubling past 512
  // anchors needs ~28 KB contiguous, and a failed allocation aborts).
  int completedPageCount = 0;
  std::vector<std::pair<uint16_t, FootnoteEntry>> sectionFootnoteData;
  std::deque<std::pair<std::string, uint16_t>> anchorData;
  // Anchors whose page is not known yet, with the offset of the next visible character (UINT32_MAX until
  // it is read). Two deques: both types are in the firmware already, a deque of pairs would add another.
  std::deque<std::string> pendingAnchorIds;
  std::deque<uint32_t> pendingAnchorOffsets;
  bool pendingTocPageBreak = false;     // a chapter starts at the block being opened
  std::vector<std::string> tocAnchors;  // the list of anchors that are TOC chapter boundaries
  uint16_t xpathParagraphIndex = 0;
  uint16_t xpathListItemIndex = 0;
  uint32_t partWordVisibleOffset = 0;
  uint32_t currentPageVisibleOffset = 0;
  bool currentPageVisibleOffsetSet = false;

  // Whole-<ruby>-element accumulation for the glossary: mono-ruby elements
  // (小<rt>こ</rt>林<rt>ばやし</rt>) also record 小林 -> こばやし so whole-word
  // lookups match, not just the per-character pairs.
  std::string rubyElemBase;
  std::string rubyElemRuby;
  int rubyElemRunCount = 0;
  void resetRubyCompound();
  void skipHiddenRubyBase();

 public:
  // Per-book furigana glossary harvest: unique (base, ruby) pairs seen during this parse,
  // merged into <cache>/ruby.bin by the section build after a successful parse (see
  // RubyGlossary). Bounded by RubyGlossary's per-section cap.
  std::vector<RubyGlossary::Pair> rubyHarvest;

 private:
  // Footnote link tracking
  bool insideFootnoteLink = false;
  int footnoteLinkDepth = -1;
  uint8_t currentFootnoteLinkId = 0;
  FootnoteEntry currentFootnote = {};
  epub_link::NoteLink noteLink;
  bool lineHasPrint = false;  // text other than list markers and links back since the line started
  int currentFootnoteLinkTextLen = 0;
  uint16_t currentReference = 0;        // counts the internal links, so that two to the same note stay apart
  bool currentReferencePlaced = false;  // its first line was laid out while the link was still open
  void addFootnoteToPage(const FootnoteEntry& footnote);
  void placeFootnotesUpTo(uint16_t reference);
  void completePlacedFootnote();
  std::vector<FootnoteEntry> pendingFootnotes;  // of the lines still to lay out, in text order
  int wordsExtractedInBlock = 0;
  // Latched when anything of a page could not be created (OOM). Together with
  // ParsedText::hadDroppedWords() this turns layout OOM into ParseStatus::OutOfMemory
  // so the section build fails readably instead of emitting pages with holes.
  bool layoutOom = false;
  bool hasLostContent() const;
  void contentLost(const char* what);  // logs what could not be created and sets layoutOom
  void discardTextBlock();

  uint32_t parseStartTime_ = 0;

  void updateEffectiveInlineStyle();
  void startNewTextBlock(const BlockStyle& blockStyle);
  // Tallest drop cap this engine will lay out. Beyond four lines the enlarged letter starts
  // to dominate a 480px-tall page, and every line beside it is one more line broken to a
  // narrowed width by the greedy fill rather than the optimal one.
  static constexpr int MAX_DROP_CAP_LINES = 4;
  // Tokens a paragraph may already hold and still have its next span treated as an initial.
  // Two covers the real openings (`--` + no-break space, guillemet + space); the bound is what
  // keeps a large span in mid-sentence from ever being considered.
  static constexpr size_t MAX_DROP_CAP_PREFIX_WORDS = 3;
  // Turn the block just opened into a drop cap paragraph if CSS asked for one. Decides only
  // the line COUNT; ParsedText resolves the glyph, its magnification and the column width,
  // where the font metrics and the line height are known.
  void applyDropCap(const char* tagName, const std::string& classAttr);
  // The other way books spell a drop cap: markup rather than a pseudo-element, an enlarged
  // `<span class="lettrine">L</span>` opening the paragraph. Claimed when the span opens (the
  // block must still be empty) and released at its close unless it turned out to hold exactly
  // one character -- see dropCapSpanDepth.
  void applyInlineDropCap(const CssStyle& style);
  void releaseInlineDropCapIfNotSingleLetter();
  // Depth of the inline element that claimed a drop cap, or -1. A span is only a drop cap if it
  // wraps ONE character: an enlarged span opening a paragraph is otherwise just big text, and
  // blowing its first letter up four lines tall would wreck the page. The count is not knowable
  // when the span opens, so the claim is provisional until the close tag confirms it.
  int dropCapSpanDepth = -1;
  uint32_t dropCapSpanStartOffset = 0;

  void takeTocPageBreak();
  void stampPendingAnchorOffsets(uint32_t offset);
  void recordFirstPendingAnchor(uint16_t pageNumber);
  void flushPendingAnchorsToPage(uint16_t pageNumber);
  void flushPartWordBuffer();
  // Lays out all but the last line of a block grown past its word limit (`reason` is logged).
  void softFlushIfLong(const char* reason);
  void fallbackTableRowToStacked();
  void closeTableCell();
  void finishTableRow();
  void addTableRowSeparator();
  void setCurrentPageVisibleOffset(uint32_t offset);
  void makePages(bool includeLastLine = true);
  static EpdFontFamily::Style fontStyleForTextDecoration(CssTextDecoration decoration);
  void applyDirectionToEntry(StyleStackEntry& entry, const CssStyle& css) const;
  static void applyTextDecorationToEntry(StyleStackEntry& entry, const CssStyle& css);
  static void applyTextTransformToEntry(StyleStackEntry& entry, const CssStyle& css);
  static void applyFontVariantToEntry(StyleStackEntry& entry, const CssStyle& css);
  static void applyVerticalAlignToEntry(StyleStackEntry& entry, const CssStyle& css);
  void pushTableTextStyleEntry(const CssStyle& cssStyle);
  void pushDecorationStyleEntry(CssTextDecoration defaultDecoration, const CssStyle& cssStyle);
  void pushBlockFontScaleEntry(const CssStyle& cssStyle, int baseFontId);
  // The weight of a block for all the text in it, also in nested blocks. A heading without its own is bold.
  void pushBlockWeightEntry(const CssStyle& cssStyle, bool isHeading);
  int blockBaseFontId(const CssStyle& cssStyle) const;
  void emitHorizontalRule(const BlockStyle& blockStyle);

  void countXPathElement(const char* name);
  void startTag(const char* name, const char** atts);
  // The steps of startTag(), in the order they run. When startTableTag(), startRubyTag() or
  // startInternalLink() returns true, the tag is finished.
  struct TagAttributes {
    std::string classAttr;
    std::string styleAttr;
    std::string dirAttr;
    bool hidden = false;
    // Of a list and its items, valid while the element starts.
    const char* listStart = nullptr;
    const char* listValue = nullptr;
  };
  // Leaves out everything inside the element that is being opened.
  void skipElement();
  // Also hands an id to deferAnchor(), which can end the current page.
  TagAttributes readTagAttributes(const char* name, const char** atts);
  void deferAnchor(const char* name, const char* idValue);
  CssStyle resolveTagStyle(const char* name, const TagAttributes& tag) const;
  void openInheritedScopes(const char* name, const CssStyle& cssStyle);
  void applyHtmlAttributes(const TagAttributes& tag, CssStyle& cssStyle) const;

  bool startTableTag(const char* name, const char** atts, const CssStyle& cssStyle);
  void startNestedTable();
  void startTable(const char** atts, const CssStyle& cssStyle);
  void startTableRow(const CssStyle& cssStyle);
  void startTableCell(const char* name, const char** atts, const CssStyle& cssStyle);

  void startImage(const char** atts, const TagAttributes& tag, const CssStyle& cssStyle);
  bool isImageHidden(const TagAttributes& tag) const;
  void showImageAltText(std::string alt);
  // False when the image cannot be shown: nothing was placed.
  bool placeImage(const std::string& src, const CssStyle& cssStyle);
  // The three size readers return true when `dims` is filled.
  static bool readStandaloneImageSize(const std::string& resolvedPath, ImageDimensions& dims);
  bool readBookImageSize(const std::string& resolvedPath, const std::string& cachedImagePath, ImageDimensions& dims);
  bool extractImageSize(const std::string& resolvedPath, const std::string& cachedImagePath, ImageDimensions& dims);
  void fitImage(const CssStyle& imgStyle, const ImageDimensions& dims, int& displayWidth, int& displayHeight) const;
  void placeInlineImage(const std::string& cachedImagePath, const std::string& resolvedPath, int displayWidth,
                        int displayHeight, int16_t imageMarginTop);
  void placePageImage(const std::string& cachedImagePath, const std::string& resolvedPath, const ImageDimensions& dims,
                      int displayHeight, int16_t imageMarginTop);

  // The text before an inline tag keeps its own style, and the text after it continues the word.
  void flushWordBeforeInline();
  // The space inline elements put in the line, as a number of spaces: margin, padding, a fixed width, letter-spacing
  // and the white space of ::before and ::after.
  static constexpr int MAX_INLINE_SPACES = 8;
  static constexpr int MAX_SPACE_RUN = 16;
  struct InlineSpace {
    int depth;
    uint8_t after;
    bool floated;
    int16_t boxWidth;         // a fixed width in pixels, or 0
    uint32_t textStart;       // reader_.textOffset() where the element opened
    const ParsedText* block;  // the text block it is in, to compare only. Null until its line starts
    size_t firstWord;
  };
  InlineSpace inlineSpaces[MAX_INLINE_SPACES] = {};
  int inlineSpaceCount = 0;
  uint8_t pendingInlineSpace = 0;   // waits for the next text of the line
  bool pendingSpaceIsText = false;  // a wide space of the text is in it: alone it is a blank line
  // The line or table cell ends: drops the space that still waits.
  void endInlineSpace();
  void openInlineSpace(const char* name, const TagAttributes& tag, const CssStyle& cssStyle);
  void closeInlineSpace();
  float contentWidth(const char* name, const TagAttributes& tag, std::string_view pseudo, float emSize) const;
  int spacesFor(float pixels) const;  // how many spaces fit in this width
  // The width of the en, em or full-width space this text starts with, in eighths of an em. 0 when it has none.
  int wideSpaceAt(std::string_view text) const;
  void addInlineSpace(int spaces);
  void emitInlineSpace(uint32_t visibleOffset);
  void addSpaceTokens(int count, uint32_t visibleOffset);
  // Inline elements with display: block. Past the limit they stay in the line.
  static constexpr int MAX_OWN_LINES = 8;
  int ownLinesDepths[MAX_OWN_LINES] = {};
  int ownLinesCount = 0;
  // One has ended: what follows it in the paragraph starts a new line.
  bool ownLinesEnded = false;
  bool hasOwnLines() const { return ownLinesCount > 0 && ownLinesDepths[ownLinesCount - 1] == reader_.depth(); }
  void startOwnLines(const CssStyle& cssStyle);
  // Whether the first <br> of the empty current line ended a line with text: it adds no blank line.
  bool breakEndedText = false;
  void ignoreBreakAfterText();
  float blockEmSize(const CssStyle& cssStyle) const;
  // Pushes the style of a block that opens, inside the blocks around it, and returns it.
  BlockStyle pushBlockStyle(const CssStyle& cssStyle, const BlockStyle& ownStyle);
  void closeOwnLines();
  void continueAfterOwnLines();
  bool startRubyTag(const char* name, const char** atts);
  bool startInternalLink(const char** atts, const CssStyle& cssStyle);

  // Rules, headings, blocks and inline tags.
  void startContentTag(const char* name, const TagAttributes& tag, const CssStyle& cssStyle);
  BlockStyle blockStyleFor(const CssStyle& cssStyle, float emSize, CssTextAlign alignment, int baseFontId) const;
  void openBorderBox(const char* name, const std::string& classAttr, const CssStyle& cssStyle,
                     const BlockStyle& ownStyle);
  void startHorizontalRule(const CssStyle& cssStyle, float emSize);
  void startHeading(const CssStyle& cssStyle, float emSize, int baseFontId);
  void startLineBreak();
  void startBlock(const char* name, const TagAttributes& tag, const CssStyle& cssStyle, const BlockStyle& ownStyle,
                  int baseFontId);
  void addListMarker(const CssStyle& cssStyle, const char* value);
  void startInlineTag(const char* name, const CssStyle& cssStyle);
  void startBold(const CssStyle& cssStyle);
  void startItalic(const CssStyle& cssStyle);
  void startSupSub(const char* name, const CssStyle& cssStyle);
  void startStyledInline(const char* name, const CssStyle& cssStyle);
  void applyFontSizeToEntry(StyleStackEntry& entry, const CssStyle& cssStyle) const;
  void applyFontFamilyToEntry(StyleStackEntry& entry, const CssStyle& cssStyle) const;

  bool openElement(const char* name, const char** atts) override;
  void passElement(const char* name, const char** atts, bool insideLeftOut) override;
  void closeElement(const char* name, bool leftOut) override;
  void text(std::string_view text, uint32_t offset, bool counted) override;

 public:
  explicit ChapterHtmlSlimParser(
      std::shared_ptr<Epub> epub, const std::string& filepath, GfxRenderer& renderer, const int fontId,
      const float lineCompression, const bool extraParagraphSpacing, const uint8_t paragraphAlignment,
      const uint16_t viewportWidth, const uint16_t viewportHeight, const bool hyphenationEnabled,
      const bool focusReadingEnabled, const bool furiganaEnabled,
      const std::function<void(std::unique_ptr<Page>, uint16_t, uint16_t, uint32_t)>& completePageFn,
      const bool embeddedStyle, const std::string& contentBase, const std::string& imageBasePath,
      const uint8_t imageRendering = 0, std::vector<std::string> tocAnchors = {},
      const std::function<void()>& popupFn = nullptr, const CssParser* cssParser = nullptr,
      const bool honorBookInsets = false)

      : epub(epub),
        filepath(filepath),
        renderer(renderer),
        fontId(fontId),
        lineCompression(lineCompression),
        extraParagraphSpacing(extraParagraphSpacing),
        paragraphAlignment(paragraphAlignment),
        viewportWidth(viewportWidth),
        viewportHeight(viewportHeight),
        hyphenationEnabled(hyphenationEnabled),
        focusReadingEnabled(focusReadingEnabled),
        furiganaEnabled(furiganaEnabled),
        completePageFn(completePageFn),
        popupFn(popupFn),
        styles(cssParser, embeddedStyle),
        embeddedStyle(embeddedStyle),
        honorBookInsets(honorBookInsets),
        imageRendering(imageRendering),
        contentBase(contentBase),
        imageBasePath(imageBasePath),
        tocAnchors(std::move(tocAnchors)) {}

  ~ChapterHtmlSlimParser();
  void setTextSpacing(const int8_t character, const uint8_t wordPercent) {
    characterSpacing = character;
    wordSpacingPercent = wordPercent;
  }
  void setParagraphIndentSpaces(const uint8_t spaces) {
    paragraphIndentSpaces =
        spaces == paragraph_indent::BOOK && !extraParagraphSpacing ? paragraph_indent::BOOK_OR_SPACES : spaces;
  }
  void setGeneratedRubyHidden(const bool hidden) { generatedRubyHidden = hidden; }

  // One-shot parse: builds every page before returning (begin + step* + finish).
  bool parseAndBuildPages();

  // Resumable parse, for the incremental section builder. Drive as:
  //   if (!beginParse()) fail;
  //   loop: switch (parseStep()) { More: keep going / yield; Done: finishParse(); otherwise: abortParse(); }
  // Pages are emitted via completePageFn as they complete during parseStep(), so
  // the caller can stop once enough pages are built and resume on a later tick.
  using ParseStatus = ChapterHtmlReader::Status;  // never Suspended here
  bool beginParse();
  ParseStatus parseStep();
  bool finishParse();  // flush the trailing page and tear down; returns true
  void abortParse();   // tear down without flushing (error / abandon)

  void addLineToPage(std::unique_ptr<TextBlock> line, uint32_t visibleOffset);
  const std::deque<std::pair<std::string, uint16_t>>& getAnchors() const { return anchorData; }
  // Totals of the text parsed so far: the chapter's totals once the parse has finished.
  uint32_t getVisibleTextChars() const { return reader_.textOffset(); }
  uint32_t getReadableTextChars() const { return reader_.readableChars(); }
  // Every footnote reference in the section with the page it appears on (same page counter as
  // getAnchors), for the section-wide footnote table -- see Section::loadSectionFootnotes().
  const std::vector<std::pair<uint16_t, FootnoteEntry>>& getSectionFootnotes() const { return sectionFootnoteData; }

  // Byte progress of the in-flight parse, used to estimate a still-building section's total page
  // count (a giant single-spine book never fully lays out, so its real count is unknown). Valid
  // between beginParse() and finishParse()/abortParse().
  size_t parseBytesConsumed() { return reader_.bytesRead(); }
  size_t parseTotalBytes() const { return reader_.isOpen() ? reader_.totalBytes() : 0; }
};

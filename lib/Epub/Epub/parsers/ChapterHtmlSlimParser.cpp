#include "ChapterHtmlSlimParser.h"

#include <ComplexShaper.h>
#include <FsHelpers.h>
#include <GaijiText.h>
#include <GfxRenderer.h>
#include <HalStorage.h>
#include <LanguageTag.h>
#include <Logging.h>
#include <Memory.h>
#include <MemoryManager.h>
#include <Utf8.h>
#include <fontIds.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstring>
#include <iterator>
#include <new>

#include "Epub.h"
#include "Epub/EpubLink.h"
#include "Epub/Page.h"
#include "Epub/ParserRules.h"
#include "Epub/ReaderFontScale.h"
#include "Epub/TextTransform.h"
#include "Epub/converters/ImageDecoderFactory.h"
#include "Epub/converters/ImageDimsProbe.h"
#include "Epub/converters/ImageToFramebufferDecoder.h"

// Minimum file size (in bytes) to show indexing popup - smaller chapters don't benefit from it
constexpr size_t MIN_SIZE_FOR_POPUP = 10 * 1024;  // 10KB

// This number comes from PR #73
// If we have > 750 words buffered up, perform the layout and consume out all but the last line
// There should be enough here to build out 1-2 full pages and doing this will free up a lot of
// memory.
// Spotted when reading Intermezzo, there are some really long text blocks in there.
constexpr size_t TEXT_BLOCK_SOFT_FLUSH_WORDS = 750;

// When CSS is enabled, flush earlier to save RAM. 320 is still more than enough to build a CJK
// page at font size 14
constexpr size_t TEXT_BLOCK_SOFT_FLUSH_WORDS_WITH_CSS = 320;

using parser_rules::BLOCK_TAGS;
using parser_rules::HEADER_TAGS;
using parser_rules::isHtmlSpace;

// Reuse serializable PageLine/PageHorizontalRule elements for a small grid.
constexpr int16_t TABLE_CELL_HORIZONTAL_PADDING = 4;
constexpr int16_t TABLE_ROW_SEPARATOR_GAP = 4;
constexpr uint8_t TABLE_ROW_SEPARATOR_THICKNESS = 1;
constexpr int16_t TABLE_MIN_CELL_WIDTH_LINE_HEIGHTS = 3;

// UTF-8 mark glyph for a text-emphasis style (JP bouten), nullptr for none.
const char* emphasisMarkUtf8(const CssTextEmphasis e) {
  switch (e) {
    case CssTextEmphasis::FilledDot:
      return "\xE2\x80\xA2";  // •
    case CssTextEmphasis::OpenDot:
      return "\xE2\x97\xA6";  // ◦
    case CssTextEmphasis::FilledCircle:
      return "\xE2\x97\x8F";  // ●
    case CssTextEmphasis::OpenCircle:
      return "\xE2\x97\x8B";  // ○
    case CssTextEmphasis::FilledSesame:
      return "\xEF\xB9\x85";  // ﹅
    case CssTextEmphasis::OpenSesame:
      return "\xEF\xB9\x86";  // ﹆
    case CssTextEmphasis::FilledTriangle:
      return "\xE2\x96\xB2";  // ▲
    case CssTextEmphasis::OpenTriangle:
      return "\xE2\x96\xB3";  // △
    case CssTextEmphasis::FilledDoubleCircle:
      return "\xE2\x97\x89";  // ◉
    case CssTextEmphasis::OpenDoubleCircle:
      return "\xE2\x97\x8E";  // ◎
    default:
      return nullptr;
  }
}

constexpr const char* UNDERLINE_TAGS[] = {"u", "ins"};
constexpr const char* LINETHROUGH_TAGS[] = {"del", "s", "strike"};

std::string trimAndNormalize(const std::string& str) {
  if (str.empty()) return "";
  size_t start = 0;
  while (start < str.size() && isHtmlSpace(str[start])) {
    start++;
  }
  if (start == str.size()) return "";
  size_t end = str.size() - 1;
  while (end > start && isHtmlSpace(str[end])) {
    end--;
  }
  std::string result;
  result.reserve(end - start + 1);
  bool inSpace = false;
  for (size_t i = start; i <= end; i++) {
    if (isHtmlSpace(str[i])) {
      if (!inSpace) {
        result.push_back(' ');
        inSpace = true;
      }
    } else {
      result.push_back(str[i]);
      inSpace = false;
    }
  }
  return result;
}

bool matches(const char* tag_name, const char* const* possible_tags, size_t count) {
  for (size_t i = 0; i < count; i++) {
    if (strcmp(tag_name, possible_tags[i]) == 0) {
      return true;
    }
  }
  return false;
}

bool isHeaderOrBlock(const char* name) {
  return matches(name, HEADER_TAGS, std::size(HEADER_TAGS)) || matches(name, BLOCK_TAGS, std::size(BLOCK_TAGS));
}

void ChapterHtmlSlimParser::applyDirectionToEntry(StyleStackEntry& entry, const CssStyle& css) const {
  if (css.hasDirection()) {
    entry.hasDirection = true;
    entry.direction = css.direction;
    entry.directionBlockLevel = blockStyleStack.size();
  }
}

EpdFontFamily::Style ChapterHtmlSlimParser::fontStyleForTextDecoration(const CssTextDecoration decoration) {
  EpdFontFamily::Style style = EpdFontFamily::REGULAR;
  if ((decoration & CssTextDecoration::Underline) != CssTextDecoration::None) {
    style = static_cast<EpdFontFamily::Style>(style | EpdFontFamily::UNDERLINE);
  }
  if ((decoration & CssTextDecoration::LineThrough) != CssTextDecoration::None) {
    style = static_cast<EpdFontFamily::Style>(style | EpdFontFamily::STRIKETHROUGH);
  }
  return style;
}

void ChapterHtmlSlimParser::applyTextDecorationToEntry(StyleStackEntry& entry, const CssStyle& css) {
  if (css.hasTextDecoration()) {
    entry.hasTextDecoration = true;
    entry.textDecoration = css.textDecoration;
  }
}

void ChapterHtmlSlimParser::applyTextTransformToEntry(StyleStackEntry& entry, const CssStyle& css) {
  if (css.hasTextTransform()) {
    entry.hasTextTransform = true;
    entry.textTransform = css.textTransform();
  }
}

void ChapterHtmlSlimParser::applyFontVariantToEntry(StyleStackEntry& entry, const CssStyle& css) {
  if (css.hasFontVariant()) {
    entry.hasSmallCaps = true;
    entry.smallCaps = css.fontVariant == CssFontVariant::SmallCaps;
  }
}

void ChapterHtmlSlimParser::applyVerticalAlignToEntry(StyleStackEntry& entry, const CssStyle& css) {
  if (!css.hasVerticalAlign()) return;
  if (cssIsSuperscript(css)) {
    entry.hasSup = true;
    entry.sup = true;
  } else if (css.verticalAlign == CssVerticalAlign::Sub) {
    entry.hasSub = true;
    entry.sub = true;
  }
}

void ChapterHtmlSlimParser::pushTableTextStyleEntry(const CssStyle& cssStyle) {
  if (!cssStyle.hasFontWeight() && !cssStyle.hasFontStyle() && !cssStyle.hasTextDecoration() &&
      !cssStyle.hasDirection() && !cssStyle.hasTextAlign()) {
    return;
  }

  StyleStackEntry entry;
  entry.depth = reader_.depth();
  if (cssStyle.hasFontWeight()) {
    entry.hasBold = true;
    entry.bold = cssStyle.fontWeight == CssFontWeight::Bold;
  }
  if (cssStyle.hasFontStyle()) {
    entry.hasItalic = true;
    entry.italic = cssStyle.fontStyle == CssFontStyle::Italic;
  }
  applyTextDecorationToEntry(entry, cssStyle);
  applyDirectionToEntry(entry, cssStyle);
  entry.setsParagraphDirection = true;
  if (cssStyle.hasTextAlign()) {
    entry.hasTextAlign = true;
    entry.textAlign = cssStyle.textAlign;
  }
  inlineStyleStack.push_back(entry);
  updateEffectiveInlineStyle();
}

void ChapterHtmlSlimParser::pushDecorationStyleEntry(const CssTextDecoration defaultDecoration,
                                                     const CssStyle& cssStyle) {
  StyleStackEntry entry;
  entry.depth = reader_.depth();
  entry.hasTextDecoration = true;
  entry.textDecoration = cssStyle.hasTextDecoration() ? cssStyle.textDecoration : defaultDecoration;
  if (cssStyle.hasFontWeight()) {
    entry.hasBold = true;
    entry.bold = cssStyle.fontWeight == CssFontWeight::Bold;
  }
  if (cssStyle.hasFontStyle()) {
    entry.hasItalic = true;
    entry.italic = cssStyle.fontStyle == CssFontStyle::Italic;
  }
  applyDirectionToEntry(entry, cssStyle);
  applyTextTransformToEntry(entry, cssStyle);
  applyFontVariantToEntry(entry, cssStyle);
  inlineStyleStack.push_back(entry);
  updateEffectiveInlineStyle();
}

// A block's font-size on an SD-card reader font: that font is resident at one size, so the block
// cannot switch font (cssBlockFontId). Scale its words' bitmaps instead, as an inline <span>
// font-size does, so a heading is not stuck at body size. Popped with the element.
void ChapterHtmlSlimParser::pushBlockFontScaleEntry(const CssStyle& cssStyle, const int baseFontId) {
  const int32_t tag = cssBlockFontScaleTag(cssStyle, baseFontId);
  if (tag == 0) return;
  StyleStackEntry entry;
  entry.depth = reader_.depth();
  entry.hasFontId = true;
  entry.fontIdOverride = tag;
  entry.fontScale = cssFontSizeScale(cssStyle);
  inlineStyleStack.push_back(entry);
}

void ChapterHtmlSlimParser::pushBlockWeightEntry(const CssStyle& cssStyle, const bool isHeading) {
  if (!cssStyle.hasFontWeight() && !isHeading) return;
  StyleStackEntry entry;
  entry.depth = reader_.depth();
  entry.hasBold = true;
  entry.bold = !cssStyle.hasFontWeight() || cssStyle.fontWeight == CssFontWeight::Bold;
  inlineStyleStack.push_back(entry);
}

// The font a block's font-size is measured against: the publisher font it names or inherits
// (resident at one size, so sizes scale its glyphs), else the reader font.
int ChapterHtmlSlimParser::blockBaseFontId(const CssStyle& cssStyle) const {
  (void)cssStyle;  // its own family, if any, is already the innermost scope
  const int family = inheritedFamilyFontId();
  return family != 0 ? family : fontId;
}

// Update effective bold/italic/decorations based on block style and inline style stack
void ChapterHtmlSlimParser::updateEffectiveInlineStyle() {
  // Start with block-level styles
  effectiveBold = currentCssStyle.hasFontWeight() && currentCssStyle.fontWeight == CssFontWeight::Bold;
  effectiveItalic = currentCssStyle.hasFontStyle() && currentCssStyle.fontStyle == CssFontStyle::Italic;
  effectiveTextDecoration =
      currentCssStyle.hasTextDecoration() ? currentCssStyle.textDecoration : CssTextDecoration::None;
  bool paragraphDirectionDefined = false;
  bool paragraphIsRtl = false;
  if (!blockStyleStack.empty()) {
    const auto& blockStyle = blockStyleStack.back();
    paragraphDirectionDefined = blockStyle.directionDefined;
    paragraphIsRtl = blockStyle.isRtl;
  }
  const bool blockDirectionDefined = paragraphDirectionDefined;
  effectiveDirectionDefined = paragraphDirectionDefined;
  effectiveDirection = paragraphIsRtl ? CssTextDirection::Rtl : CssTextDirection::Ltr;
  effectiveTextAlignDefined = currentCssStyle.hasTextAlign();
  effectiveTextAlign = currentCssStyle.textAlign;
  effectiveSup = false;
  effectiveSub = false;
  effectiveEmphasis = currentCssStyle.hasTextEmphasis() ? currentCssStyle.textEmphasis : CssTextEmphasis::None;
  effectiveSmallCaps = currentCssStyle.hasFontVariant() && currentCssStyle.fontVariant == CssFontVariant::SmallCaps;
  effectiveTextTransform = currentTextBlock ? currentTextBlock->getBlockStyle().textTransform : CssTextTransform::None;
  effectiveWordFontId = 0;

  // Apply inline style stack in order
  for (const auto& entry : inlineStyleStack) {
    if (entry.hasBold) {
      effectiveBold = entry.bold;
    }
    if (entry.hasItalic) {
      effectiveItalic = entry.italic;
    }
    // CSS line decorations propagate through descendants; child entries add
    // their own lines but cannot cancel an ancestor's already active line.
    if (entry.hasTextDecoration) {
      effectiveTextDecoration = effectiveTextDecoration | entry.textDecoration;
    }
    // A block opened inside this element (a paragraph in <body>) has inherited or replaced its direction.
    const bool blockReplacesDirection = blockDirectionDefined && entry.directionBlockLevel < blockStyleStack.size();
    if (entry.hasDirection && !blockReplacesDirection) {
      effectiveDirectionDefined = true;
      effectiveDirection = entry.direction;
      if (entry.setsParagraphDirection) {
        paragraphDirectionDefined = true;
        paragraphIsRtl = entry.direction == CssTextDirection::Rtl;
      }
    }
    if (entry.hasTextAlign) {
      effectiveTextAlignDefined = true;
      effectiveTextAlign = entry.textAlign;
    }
    if (entry.hasSup) {
      effectiveSup = entry.sup;
      if (entry.sup) effectiveSub = false;
    }
    if (entry.hasSub) {
      effectiveSub = entry.sub;
      if (entry.sub) effectiveSup = false;
    }
    if (entry.hasEmphasis) {
      effectiveEmphasis = entry.emphasis;
    }
    if (entry.hasSmallCaps) {
      effectiveSmallCaps = entry.smallCaps;
    }
    if (entry.hasTextTransform) {
      effectiveTextTransform = entry.textTransform;
    }
    if (entry.hasFontId) {
      effectiveWordFontId = entry.fontIdOverride;
    }
  }

  // Keep flow direction in the active empty text block. Inline direction remains
  // available for CSS inheritance without replacing the paragraph's base direction.
  if (currentTextBlock && currentTextBlock->isEmpty()) {
    auto& style = currentTextBlock->getBlockStyle();
    style.directionDefined = paragraphDirectionDefined;
    style.isRtl = paragraphIsRtl;
  }
}

void ChapterHtmlSlimParser::takeTocPageBreak() {
  if (!pendingTocPageBreak) return;
  pendingTocPageBreak = false;
  if (currentPage && !currentPage->elements.empty()) breakPage();
}

void ChapterHtmlSlimParser::stampPendingAnchorOffsets(const uint32_t offset) {
  for (size_t i = pendingAnchorOffsets.size(); i > 0 && pendingAnchorOffsets[i - 1] == UINT32_MAX; --i) {
    pendingAnchorOffsets[i - 1] = offset;
  }
}

void ChapterHtmlSlimParser::recordFirstPendingAnchor(const uint16_t pageNumber) {
  anchorData.push_back({std::move(pendingAnchorIds.front()), pageNumber});
  pendingAnchorIds.pop_front();
  pendingAnchorOffsets.pop_front();
}

void ChapterHtmlSlimParser::flushPendingAnchorsToPage(const uint16_t pageNumber) {
  while (!pendingAnchorIds.empty()) recordFirstPendingAnchor(pageNumber);
}

void ChapterHtmlSlimParser::setCurrentPageVisibleOffset(const uint32_t offset) {
  if (currentPageVisibleOffsetSet) return;
  // The first page always begins at the start of the body, even when the XHTML
  // contains leading formatting whitespace before its first rendered word.
  currentPageVisibleOffset = completedPageCount == 0 ? 0 : offset;
  currentPageVisibleOffsetSet = true;
  // The page before this one is final now, with any lines carried over: an anchor whose text
  // starts before this page is on it.
  if (completedPageCount == 0) return;
  while (!pendingAnchorIds.empty() && pendingAnchorOffsets.front() < offset) {
    recordFirstPendingAnchor(static_cast<uint16_t>(completedPageCount - 1));
  }
}

// French verb-subject inversion (literary narration register): "songeai-je", "pense-t-il",
// "dit-elle". The verb and the clitic subject pronoun are each meaningful dictionary headwords
// on their own, unlike a genuine hyphenated compound (kFrenchInversionExceptions below), so
// flushPartWordBuffer() below splits the buffered word into extra addWord() tokens glued
// together with attachToPrevious -- the same "extra token, no gap" technique the U+00A0 handling
// above uses to keep a non-breaking pair visually joined while giving each half its own token.
constexpr const char* kFrenchInversionPronouns[] = {"je", "tu", "il", "elle", "on", "nous", "vous", "ils", "elles"};

// Nouns that are historically verb-pronoun inversions but are lexicalized as a single headword
// today ("un rendez-vous", "le qu'en-dira-t-on"), so the whole word must stay one token.
constexpr const char* kFrenchInversionExceptions[] = {"rendez-vous", "qu'en-dira-t-on"};

static bool asciiEqualsCi(const char* a, const int aLen, const char* b) {
  if (static_cast<size_t>(aLen) != strlen(b)) return false;
  for (int i = 0; i < aLen; i++) {
    if ((a[i] | 0x20) != (b[i] | 0x20)) return false;
  }
  return true;
}

static bool asciiEndsWithCi(const char* word, const int wordLen, const char* suffix) {
  const int suffixLen = static_cast<int>(strlen(suffix));
  if (wordLen < suffixLen) return false;
  return asciiEqualsCi(word + (wordLen - suffixLen), suffixLen, suffix);
}

// Mirrors Dictionary::cleanWord()'s trailing trim (a byte is "word" if it's ASCII alnum or any
// non-ASCII byte, with the 3-byte E2 80/81 xx General Punctuation sequences -- curly quotes,
// dashes -- stripped as a unit) so "songeai-je," and "pense-t-il?" match the same as the bare
// forms. Only shrinks the length used for matching: the buffer itself is untouched, so the
// trimmed punctuation still renders as part of the pronoun's token in flushPartWordBuffer().
static int trimmedLengthForFrenchInversionMatch(const char* word, int wordLen) {
  const auto* bytes = reinterpret_cast<const unsigned char*>(word);
  while (wordLen > 0) {
    if (std::isalnum(bytes[wordLen - 1]) || bytes[wordLen - 1] >= 0x80) {
      if (wordLen >= 3 && bytes[wordLen - 3] == 0xE2 && (bytes[wordLen - 2] == 0x80 || bytes[wordLen - 2] == 0x81)) {
        wordLen -= 3;
        continue;
      }
      break;
    }
    wordLen--;
  }
  return wordLen;
}

// On a match, word[0, verbLen) is the verb and word[verbLen, verbLen + connectorLen) is the
// literal "-" or "-t-" connector; the pronoun runs from there to the end of `word` (including
// any trailing punctuation ignored for matching). Returns false when `word`, ignoring trailing
// punctuation, does not end in a hyphenated subject pronoun, or is one of
// kFrenchInversionExceptions.
static bool findFrenchInversionSplit(const char* word, const int wordLen, int& verbLen, int& connectorLen) {
  if (!memchr(word, '-', static_cast<size_t>(wordLen))) return false;
  const int matchLen = trimmedLengthForFrenchInversionMatch(word, wordLen);
  for (const char* exception : kFrenchInversionExceptions) {
    if (asciiEqualsCi(word, matchLen, exception)) return false;
  }
  for (const char* pronoun : kFrenchInversionPronouns) {
    if (!asciiEndsWithCi(word, matchLen, pronoun)) continue;
    const int pronounLen = static_cast<int>(strlen(pronoun));
    const int hyphenIndex = matchLen - pronounLen - 1;
    if (hyphenIndex <= 0 || word[hyphenIndex] != '-') continue;
    // Euphonic "-t-", inserted only before il/elle/on to avoid a vowel hiatus: "pense-t-il".
    const bool takesEuphonicT =
        strcmp(pronoun, "il") == 0 || strcmp(pronoun, "elle") == 0 || strcmp(pronoun, "on") == 0;
    if (takesEuphonicT && hyphenIndex >= 2 && (word[hyphenIndex - 1] | 0x20) == 't' && word[hyphenIndex - 2] == '-' &&
        hyphenIndex - 2 > 0) {
      verbLen = hyphenIndex - 2;
      connectorLen = 3;
      return true;
    }
    verbLen = hyphenIndex;
    connectorLen = 1;
    return true;
  }
  return false;
}

// flush the contents of partWordBuffer to currentTextBlock
void ChapterHtmlSlimParser::flushPartWordBuffer() {
  // Block creation failed (OOM): drop the buffered text; parseStep() is about
  // to fail the build via layoutOom.
  if (!currentTextBlock) {
    partWordBufferIndex = 0;
    nextWordContinues = false;
    return;
  }

  // Determine font style from depth-based tracking and CSS effective style
  const bool isBold = boldUntilDepth != INT_MAX || effectiveBold;
  const bool isItalic = italicUntilDepth != INT_MAX || effectiveItalic;

  // Combine style flags using bitwise OR
  EpdFontFamily::Style fontStyle = EpdFontFamily::REGULAR;
  if (isBold) {
    fontStyle = static_cast<EpdFontFamily::Style>(fontStyle | EpdFontFamily::BOLD);
  }
  if (isItalic) {
    fontStyle = static_cast<EpdFontFamily::Style>(fontStyle | EpdFontFamily::ITALIC);
  }
  fontStyle = static_cast<EpdFontFamily::Style>(fontStyle | fontStyleForTextDecoration(effectiveTextDecoration));
  if (effectiveSup) {
    fontStyle = static_cast<EpdFontFamily::Style>(fontStyle | EpdFontFamily::SUP);
  } else if (effectiveSub) {
    fontStyle = static_cast<EpdFontFamily::Style>(fontStyle | EpdFontFamily::SUB);
  } else if (effectiveSmallCaps) {
    fontStyle = static_cast<EpdFontFamily::Style>(fontStyle | EpdFontFamily::SMALL_CAPS);
  }

  // flush the buffer
  partWordBuffer[partWordBufferIndex] = '\0';
  partWordBufferIndex = applyTextTransform(partWordBuffer, effectiveTextTransform, !nextWordContinues);
  // Per-word font from an inline font-size. Sup/sub already draw at 50% scale, so a size on
  // the same run would shrink twice -- the vertical shift wins. An override equal to the
  // line's own font is stored as 0 to keep the block on the no-override fast path.
  int32_t wordFontId = (effectiveSup || effectiveSub) ? 0 : effectiveWordFontId;
  if (wordFontId != 0 && wordFontId == currentTextBlock->getBlockStyle().resolveFontId(fontId)) {
    wordFontId = 0;
  }
  // Grid-table cell budgets, checked around the same addWord this fork passes wordFontId to.
  const size_t wordBytes = static_cast<size_t>(partWordBufferIndex);
  if (table.inCell() && !tableRowStacked && tableCellTextBytes + wordBytes > MAX_GRID_TABLE_CELL_BYTES) {
    fallbackTableRowToStacked();
  }
  uint8_t linkId = 0;
  if (insideFootnoteLink) {
    if (!currentTextBlock->linkTargetMatches(currentFootnoteLinkId, currentReference)) {
      currentFootnoteLinkId = currentTextBlock->addLinkTarget(currentFootnote.href.c_str(), currentReference);
    }
    linkId = currentFootnoteLinkId;
  }
  if (frenchBookCache < 0) {
    frenchBookCache = epub && languageTagIs(epub->getLanguage(), "fr") ? 1 : 0;
  }
  const size_t firstNewWord = currentTextBlock->size();
  int frenchVerbLen = 0;
  int frenchConnectorLen = 0;
  if (frenchBookCache &&
      findFrenchInversionSplit(partWordBuffer, partWordBufferIndex, frenchVerbLen, frenchConnectorLen)) {
    const int pronounStart = frenchVerbLen + frenchConnectorLen;

    // The connector and pronoun are always plain ASCII, so only the verb needs counting.
    uint32_t verbVisibleLen = 0;
    const auto* verbPtr = reinterpret_cast<const unsigned char*>(partWordBuffer);
    const unsigned char* const verbEnd = verbPtr + frenchVerbLen;
    while (verbPtr < verbEnd) {
      utf8NextCodepoint(&verbPtr);
      verbVisibleLen++;
    }

    const char savedAtVerbEnd = partWordBuffer[frenchVerbLen];
    partWordBuffer[frenchVerbLen] = '\0';
    currentTextBlock->addWord(partWordBuffer, fontStyle, false, nextWordContinues, wordFontId, partWordVisibleOffset,
                              linkId);
    partWordBuffer[frenchVerbLen] = savedAtVerbEnd;

    const char savedAtPronounStart = partWordBuffer[pronounStart];
    partWordBuffer[pronounStart] = '\0';
    currentTextBlock->addWord(partWordBuffer + frenchVerbLen, fontStyle, false, true, wordFontId,
                              partWordVisibleOffset + verbVisibleLen, linkId);
    partWordBuffer[pronounStart] = savedAtPronounStart;

    currentTextBlock->addWord(partWordBuffer + pronounStart, fontStyle, false, true, wordFontId,
                              partWordVisibleOffset + verbVisibleLen + static_cast<uint32_t>(frenchConnectorLen),
                              linkId);
  } else {
    currentTextBlock->addWord(partWordBuffer, fontStyle, false, nextWordContinues, wordFontId, partWordVisibleOffset,
                              linkId);
  }
  if (table.inCell() && !tableRowStacked) {
    tableCellTextBytes += wordBytes;
    if (currentTextBlock->size() > MAX_GRID_TABLE_CELL_WORDS) {
      fallbackTableRowToStacked();
    }
  }
  if (effectiveEmphasis != CssTextEmphasis::None) {
    if (const char* mark = emphasisMarkUtf8(effectiveEmphasis)) {
      // Synthetic ruby, one mark per codepoint. addWord() splits CJK runs into one token per
      // character, so each token gets its own marks; ruby centred over the whole run would
      // land on the last token only.
      //
      // Ruby draws in SUP style at 50% scale, so a mark is half a character wide. Joining the
      // marks of a multi-codepoint token with U+3000 (also half a character at SUP) makes the
      // string n - 0.5 characters wide, which centres mark i exactly over character i.
      // U+3000 shares its block with the kutouten, so it is present wherever the marks are.
      //
      // A real <rt> annotation following this word overwrites the marks - furigana wins over
      // bouten. Marks render through the ruby path, so they follow the furigana toggle.
      static constexpr char IDEOGRAPHIC_SPACE[] = "\xE3\x80\x80";  // U+3000
      const size_t markLen = strlen(mark);
      for (size_t w = firstNewWord; w < currentTextBlock->size(); w++) {
        const std::string_view token = currentTextBlock->wordAt(w);
        size_t cps = 0;
        for (const char c : token) {
          if ((static_cast<unsigned char>(c) & 0xC0) != 0x80) cps++;
        }
        if (cps == 0 || cps > 24) continue;
        std::string marks;
        marks.reserve(markLen * cps + (sizeof(IDEOGRAPHIC_SPACE) - 1) * (cps - 1));
        for (size_t i = 0; i < cps; i++) {
          if (i > 0) marks.append(IDEOGRAPHIC_SPACE, sizeof(IDEOGRAPHIC_SPACE) - 1);
          marks.append(mark, markLen);
        }
        currentTextBlock->setRubyForWordAt(w, marks);
      }
    }
  }
  partWordBufferIndex = 0;
  nextWordContinues = false;
  listItemBulletOnly = false;

  // A long run without spaces (CJK: a word per character) arrives in one callback; without a
  // check here its whole block would be laid out at once, which allocates per word.
  softFlushIfLong("run");
}

void ChapterHtmlSlimParser::softFlushIfLong(const char* reason) {
  // Keep token growth bounded: CSS-heavy spans can fragment text into many tiny
  // words, so flush earlier when embedded CSS is active. We still keep the
  // "exclude last line" behavior to preserve paragraph flow across chunks.
  if (!currentTextBlock || inRuby) return;
  const size_t words = currentTextBlock->size();
  if (words <= (embeddedStyle ? TEXT_BLOCK_SOFT_FLUSH_WORDS_WITH_CSS : TEXT_BLOCK_SOFT_FLUSH_WORDS)) return;
  LOG_DBG("EHP", "Text %s soft flush (%u words)", reason, static_cast<unsigned>(words));
  makePages(/*includeLastLine=*/false);
}

// start a new text block if needed
// Lay out the pending text block NOW (block layout is normally deferred until the next block
// starts) so currentPageNextY reflects everything before/inside a box boundary.
void ChapterHtmlSlimParser::flushPendingBlockLayout() {
  endInlineSpace();
  if (!currentTextBlock || currentTextBlock->isEmpty()) return;
  makePages();
  const auto style = currentTextBlock->getBlockStyle();
  currentTextBlock =
      makeUniqueNoThrow<ParsedText>(hyphenationEnabled, focusReadingEnabled, style, paragraphIndentSpaces);
  if (!currentTextBlock) contentLost("text block");
  wordsExtractedInBlock = 0;
}

// Black panel behind ONE line of a CssInkMode::Inverted block, pushed before the line itself so
// the white glyphs land on top of it.
//
// The rect is the block's PADDING box, not the glyph run: a heading that asks for
// `background-color` + `padding` wants a bar spanning the column, and the padding is already
// reserved in the layout whether or not it is painted. Horizontally that is
// [marginLeft, viewportWidth - marginRight) -- margins stay outside the panel, padding inside it.
// Vertically each line covers exactly its own line height, so consecutive lines abut seamlessly
// and a block split across a page break simply stops and resumes.
void ChapterHtmlSlimParser::emitInvertedPanel(const BlockStyle& blockStyle, const int16_t lineHeight) {
  if (!currentPage) return;

  const int left = std::max(0, static_cast<int>(blockStyle.marginLeft));
  const int right = std::max(left + 1, viewportWidth - std::max(0, static_cast<int>(blockStyle.marginRight)));

  // Stitch the block's top padding onto its first panel line. Clamped at the page top: after a
  // page break the padding was consumed on the previous page and there is nothing to cover.
  const int top = std::max(0, currentPageNextY - pendingPanelTopPad);
  pendingPanelTopPad = 0;
  const int height = currentPageNextY - top + lineHeight;
  if (height <= 0) return;

  auto panel = makeUniqueNoThrow<PageBox>(static_cast<int16_t>(right - left), static_cast<int16_t>(height),
                                          /*edges=*/0, static_cast<int16_t>(left), static_cast<int16_t>(top),
                                          blockStyle.isInverted() ? PageBox::FILL_BLACK : PageBox::FILL_LIGHT_GRAY);
  if (!panel) {
    contentLost("panel");
    return;
  }
  lastPanelBox = panel.get();  // the Page owns it from here
  currentPage->elements.push_back(std::move(panel));
}

// The ONE place a page boundary is made. Everything about CSS page breaks that could go wrong --
// a blank page, a block that never lands anywhere -- is prevented here: a page with no elements
// on it is never flushed, it is simply reused. A break therefore always leaves content behind and
// always starts the next block at y = 0, so pagination cannot fail to move forward.
void ChapterHtmlSlimParser::breakPage() {
  if (currentPage && !currentPage->elements.empty()) {
    maybeEmitOpenBoxForPageBreak();
    completePageFn(std::move(currentPage), xpathParagraphIndex, xpathListItemIndex, currentPageVisibleOffset);
    completedPageCount++;
    currentPage.reset(new (std::nothrow) Page());
    if (!currentPage) contentLost("page after break");
    currentPageVisibleOffsetSet = false;
    for (uint8_t i = 0; i < openBoxCount; ++i) openBoxes[i].firstElementIndex = 0;
  }
  // Pending top spacing dies with the boundary: a block that starts a page starts it at the top.
  currentPageNextY = 0;
  resetRecentLines();
}

void ChapterHtmlSlimParser::emitPreservedSpaces(const uint32_t visibleOffset) {
  const bool lineStart = !currentTextBlock || currentTextBlock->isEmpty();
  // Mid-line, one space of the run is the ordinary (breakable) gap before the next word.
  const int tokens = lineStart ? preSpaceRun : preSpaceRun - 1;
  preSpaceRun = 0;
  addSpaceTokens(tokens, visibleOffset);
  nextWordContinues = lineStart && tokens > 0;
}

void ChapterHtmlSlimParser::addSpaceTokens(const int count, const uint32_t visibleOffset) {
  for (int k = 0; k < count; ++k) {
    partWordBuffer[0] = ' ';
    partWordBuffer[1] = '\0';
    partWordBufferIndex = 1;
    partWordVisibleOffset = visibleOffset;
    nextWordContinues = true;
    flushPartWordBuffer();
  }
}

float ChapterHtmlSlimParser::contentWidth(const char* name, const TagAttributes& tag, const std::string_view pseudo,
                                          const float emSize) const {
  const CssStyle style = styles.contentStyle(name, tag.classAttr, pseudo);
  if (!style.isContentSpace() || style.isDisplayBlock() || (style.hasDisplay() && style.display == CssDisplay::None)) {
    return 0.0f;
  }
  const auto pixels = [&](const CssLength& length) { return length.toPixels(emSize, viewportWidth); };
  float width = style.contentSpaceEm() * emSize;
  if (width > 0.0f) {
    // The narrowest white space still separates two words.
    const int blockFontId = currentTextBlock ? currentTextBlock->getBlockStyle().resolveFontId(fontId) : fontId;
    width = std::max(width, static_cast<float>(renderer.getSpaceWidth(blockFontId, EpdFontFamily::REGULAR)));
  }
  if (style.hasFixedWidth()) width = std::max(width, pixels(style.imageWidth));
  return width + pixels(style.marginLeft) + pixels(style.marginRight) + pixels(style.paddingLeft) +
         pixels(style.paddingRight);
}

void ChapterHtmlSlimParser::openInlineSpace(const char* name, const TagAttributes& tag, const CssStyle& cssStyle) {
  if (!cssStyle.hasMarginLeft() && !cssStyle.hasMarginRight() && !cssStyle.hasPaddingLeft() &&
      !cssStyle.hasPaddingRight() && !cssStyle.hasLetterSpacing() && !cssStyle.hasFixedWidth() &&
      !styles.hasContentSpace()) {
    return;
  }
  // A drop cap has a distance of its own.
  if (dropCapSpanDepth == reader_.depth() || inlineSpaceCount == MAX_INLINE_SPACES) return;
  const int blockFontId = currentTextBlock ? currentTextBlock->getBlockStyle().resolveFontId(fontId) : fontId;
  const auto emSize = static_cast<float>(renderer.getFontAscenderSize(blockFontId));
  const auto pixels = [&](const CssLength& length) { return length.toPixels(emSize, viewportWidth); };

  const float left = pixels(cssStyle.marginLeft) + pixels(cssStyle.paddingLeft);
  const float right = pixels(cssStyle.marginRight) + pixels(cssStyle.paddingRight);
  const bool rtl = effectiveDirection == CssTextDirection::Rtl;
  const int before =
      cssStyle.floated()
          ? 0
          : spacesFor((rtl ? right : left) + contentWidth(name, tag, CssSelector::BEFORE_PSEUDO, emSize));
  const int after = spacesFor((rtl ? left : right) + contentWidth(name, tag, CssSelector::AFTER_PSEUDO, emSize) +
                              cssLetterSpacingPx(cssStyle, emSize));
  const int boxWidth =
      cssStyle.hasFixedWidth() ? static_cast<int>(std::clamp(pixels(cssStyle.imageWidth), 0.0f, 4096.0f)) : 0;
  if (before == 0 && after == 0 && boxWidth == 0) return;

  flushWordBeforeInline();
  addInlineSpace(before);
  if (after == 0 && boxWidth == 0) return;
  inlineSpaces[inlineSpaceCount++] = {.depth = reader_.depth(),
                                      .after = static_cast<uint8_t>(after),
                                      .floated = cssStyle.floated(),
                                      .boxWidth = static_cast<int16_t>(boxWidth),
                                      .textStart = reader_.textOffset(),
                                      .block = ownLinesEnded ? nullptr : currentTextBlock.get(),
                                      .firstWord = currentTextBlock && !ownLinesEnded ? currentTextBlock->size() : 0};
}

void ChapterHtmlSlimParser::closeInlineSpace() {
  if (inlineSpaceCount == 0 || inlineSpaces[inlineSpaceCount - 1].depth != reader_.depth()) return;
  const InlineSpace space = inlineSpaces[--inlineSpaceCount];
  flushWordBeforeInline();
  // Text runs around a floated initial: a space would split the word.
  constexpr uint32_t MAX_INITIAL_CHARS = 3;
  const uint32_t chars = reader_.textOffset() - space.textStart;
  if (space.floated && chars > 0 && chars <= MAX_INITIAL_CHARS) return;

  int spaces = space.after;
  if (space.boxWidth > 0 && currentTextBlock && currentTextBlock.get() == space.block &&
      currentTextBlock->size() >= space.firstWord) {
    // What the text leaves free of a fixed width follows it.
    const int blockFontId = currentTextBlock->getBlockStyle().resolveFontId(fontId);
    const size_t words = currentTextBlock->size();
    const int gap = renderer.getSpaceWidth(blockFontId, EpdFontFamily::REGULAR);
    int width = 0;
    for (size_t i = space.firstWord; i < words && width < space.boxWidth; ++i) {
      width += renderer.getTextAdvanceX(blockFontId, std::string(currentTextBlock->wordAt(i)).c_str(),
                                        currentTextBlock->getWordStyleAt(i));
      if (i > space.firstWord) width += gap;
    }
    spaces += spacesFor(static_cast<float>(space.boxWidth - width));
  }
  if (spaces > 0) addInlineSpace(spaces);
}

int ChapterHtmlSlimParser::wideSpaceAt(const std::string_view text) const {
  if (text.size() < 3 || (text[0] != '\xE2' && text[0] != '\xE3') || inRuby) return 0;
  const auto* bytes = reinterpret_cast<const unsigned char*>(text.data());
  const uint32_t cp = utf8NextCodepoint(&bytes);
  // The full-width space is a character of its own in Chinese, Japanese and Korean text.
  if (cp == 0x3000) {
    const std::string_view language = epub ? std::string_view(epub->getLanguage()) : std::string_view();
    if (language.empty() || languageTagIs(language, "ja") || languageTagIs(language, "zh") ||
        languageTagIs(language, "ko")) {
      return 0;
    }
  } else if (cp < 0x2000 || cp > 0x2005) {
    return 0;
  }
  return VisibleTextUtils::spaceEighths(cp);
}

int ChapterHtmlSlimParser::spacesFor(const float pixels) const {
  const int blockFontId = currentTextBlock ? currentTextBlock->getBlockStyle().resolveFontId(fontId) : fontId;
  const auto spaceWidth = static_cast<float>(std::max(1, renderer.getSpaceWidth(blockFontId, EpdFontFamily::REGULAR)));
  return static_cast<int>(std::clamp(pixels / spaceWidth, 0.0f, static_cast<float>(MAX_SPACE_RUN)));
}

void ChapterHtmlSlimParser::addInlineSpace(const int spaces) {
  pendingInlineSpace = static_cast<uint8_t>(std::min(MAX_SPACE_RUN, pendingInlineSpace + spaces));
}

void ChapterHtmlSlimParser::emitInlineSpace(const uint32_t visibleOffset) {
  const bool lineStart = !currentTextBlock || currentTextBlock->isEmpty();
  const bool afterSpace = !lineStart && !nextWordContinues;
  int count = pendingInlineSpace;
  pendingInlineSpace = 0;
  pendingSpaceIsText = false;
  // A line can end in a wide space, not in the small one between a word and its punctuation.
  const bool canBreak = afterSpace || (!lineStart && count > 1);
  if (canBreak && !afterSpace) count--;
  addSpaceTokens(count, visibleOffset);
  nextWordContinues = !canBreak;
}

void ChapterHtmlSlimParser::endInlineSpace() {
  if (pendingSpaceIsText && partWordBufferIndex == 0 && currentTextBlock && currentTextBlock->isEmpty()) {
    emitInlineSpace(reader_.textOffset());
  }
  pendingInlineSpace = 0;
  pendingSpaceIsText = false;
}

void ChapterHtmlSlimParser::preservedLineBreak() {
  if (currentTextBlock && currentTextBlock->isEmpty()) {
    // A blank line keeps its height: it becomes top spacing on the line that follows it.
    BlockStyle style = currentTextBlock->getBlockStyle();
    style.marginTop = static_cast<int16_t>(style.marginTop + renderer.getLineHeight(fontId, lineCompression));
    currentTextBlock->setBlockStyle(style);
    return;
  }
  BlockStyle lineStyle = blockStyleStack.empty() ? BlockStyle() : blockStyleStack.back();
  lineStyle = lineStyle.withoutTop().withoutBottom();
  // pre-line text keeps its alignment (a centred poem stays centred); preformatted text is set as written.
  if (preserveWhitespaceActive()) lineStyle.alignment = CssTextAlign::Left;
  lineStyle.textIndent = 0;
  lineStyle.textIndentDefined = true;
  startNewTextBlock(lineStyle);
}

void ChapterHtmlSlimParser::resetRecentLines() {
  recentLineCount = 0;
  lastLineElementCount = 0;
  paragraphLinesOnPage = 0;
  keepWithNextLines = 0;
  paragraphHeadingLines = 0;
}

// How many of the page's trailing lines must move with the line that just overflowed it.
uint8_t ChapterHtmlSlimParser::linesToCarry() const {
  if (layoutParagraphHasDropCap) return 0;
  const int after = layoutParagraph ? layoutParagraph->linesAfterCurrentLine() : -1;
  uint8_t carry = 0;
  if (paragraphLinesOnPage == 1) {
    carry = 1;  // orphan: the paragraph's first line alone at the foot of the page
  } else if (after == 0 && paragraphLinesOnPage >= 2) {
    // widow: the last line would start the next page alone. Taking one line along leaves the
    // paragraph's opening alone instead when only two are on this page, so both move.
    carry = paragraphLinesOnPage == 2 ? 2 : 1;
  }
  // A heading moves with the block after it only when none of that block stays behind.
  if (carry == paragraphLinesOnPage) carry = static_cast<uint8_t>(carry + paragraphHeadingLines);
  return carry;
}

bool ChapterHtmlSlimParser::canCarry(const uint8_t count) const {
  if (count == 0 || count > recentLineCount || !currentPage || table.depth() > 0) return false;
  if (openBoxCount > 0) return false;
  const size_t elements = currentPage->elements.size();
  // Never the whole page, and only when the page's tail is exactly the recorded lines.
  if (count >= elements || elements != lastLineElementCount) return false;
  for (uint8_t i = recentLineCount - count; i < recentLineCount; ++i) {
    if (recentLines[i].hasExtras) return false;
  }
  return true;
}

void ChapterHtmlSlimParser::breakPageCarryingLines(const uint8_t count) {
  std::unique_ptr<PageElement> carried[MAX_CARRIED_LINES];
  RecentLine carriedInfo[MAX_CARRIED_LINES];
  const uint8_t firstRecent = static_cast<uint8_t>(recentLineCount - count);
  for (uint8_t i = 0; i < count; ++i) {
    carriedInfo[i] = recentLines[firstRecent + i];
    carried[i] = std::move(currentPage->elements[currentPage->elements.size() - count + i]);
  }
  currentPage->elements.resize(currentPage->elements.size() - count);
  const uint8_t paragraphLines = paragraphLinesOnPage;
  const uint8_t headingLines = count > paragraphLines ? static_cast<uint8_t>(count - paragraphLines) : 0;
  breakPage();
  if (!currentPage) return;
  setCurrentPageVisibleOffset(carriedInfo[0].visibleOffset);
  for (uint8_t i = 0; i < count; ++i) {
    carried[i]->yPos = currentPageNextY;
    currentPage->elements.push_back(std::move(carried[i]));
    currentPageNextY = static_cast<int16_t>(currentPageNextY + carriedInfo[i].height);
    recentLines[recentLineCount++] = carriedInfo[i];
  }
  lastLineElementCount = currentPage->elements.size();
  paragraphLinesOnPage = static_cast<uint8_t>(count - headingLines);
  paragraphHeadingLines = headingLines;
}

// Start buffering this block's lines if it asks to be kept together (page-break-inside: avoid) or
// to keep the following block with it (page-break-after: avoid).
//
// Nothing is gained by buffering a block that already starts a page: moving it would move it to
// another empty page and it would be split at exactly the same line, so the (bounded) buffering
// work is skipped and the block is laid out normally.
void ChapterHtmlSlimParser::beginKeepTogether(const BlockStyle& blockStyle) {
  keepingBlockTogether = false;
  keepBufferHeight = 0;
  keepWithNextReserve = 0;
  keepBuffer.clear();

  if (!blockStyle.keepTogether() && !blockStyle.keepWithNext()) return;
  if (!currentPage || currentPage->elements.empty()) return;

  // One allocation for the parser's lifetime (64 pointers, ~512 bytes) instead of a realloc per
  // heading; the cap is enforced in addLineToPage, so it never grows past this.
  if (keepBuffer.capacity() < KEEP_MAX_LINES) keepBuffer.reserve(KEEP_MAX_LINES);
  keepingBlockTogether = true;
  if (blockStyle.keepWithNext()) {
    // Room for ONE line of the reader's own font, not the block's: the block asking to be kept
    // with the next one is a heading, and what has to fit after it is body text.
    keepWithNextReserve = static_cast<int16_t>(renderer.getLineHeight(fontId, lineCompression));
  }
}

// Place the buffered block, breaking the page first if it does not fit where it stands.
void ChapterHtmlSlimParser::finishKeepTogether() {
  if (!keepingBlockTogether) return;

  // The buffer is bounded by one viewport height, so the block always fits on a page BY ITSELF;
  // the only question is whether it fits on this one. `need` includes the keep-with-next reserve
  // when that still leaves the block placeable -- an ambition, dropped rather than obeyed if
  // honouring it would push the block off every page.
  int16_t need = static_cast<int16_t>(keepBufferHeight + keepWithNextReserve);
  if (need > viewportHeight) need = keepBufferHeight;
  if (currentPage && !currentPage->elements.empty() && currentPageNextY + need > viewportHeight) {
    breakPage();
  }
  flushKeepBuffer();
}

// Hand the buffered lines to the normal placement path. Called both when the decision has been
// made (finishKeepTogether) and when the block turns out to be too tall to keep together at all
// (addLineToPage) -- in the second case the lines placed so far must still reach the page.
void ChapterHtmlSlimParser::flushKeepBuffer() {
  keepingBlockTogether = false;  // cleared FIRST: addLineToPage must not re-buffer the replay
  keepWithNextReserve = 0;
  keepBufferHeight = 0;
  for (auto& buffered : keepBuffer) {
    addLineToPage(std::move(buffered.first), buffered.second);
  }
  keepBuffer.clear();
}

int16_t ChapterHtmlSlimParser::nestedFrameGap() const {
  return static_cast<int16_t>(std::max(4, renderer.getLineHeight(fontId, lineCompression) / 4));
}

void ChapterHtmlSlimParser::openBox(const int elementDepth, const CssStyle& cssStyle, const int16_t emptyAdvance,
                                    const BlockStyle& ownStyle) {
  OpenBox box;
  box.depth = elementDepth;
  for (size_t i = 0; i < 4; ++i) box.sides[i] = cssStyle.borderSides[i];
  box.emptyAdvance = emptyAdvance;
  box.shrinkToContent = cssStyle.display == CssDisplay::InlineBlock;
  box.awaitingFirstLine = true;
  if (openBoxCount == 0) {
    box.left = 2;
    box.right = static_cast<int16_t>(viewportWidth - 3);
    box.firstElementIndex = currentPage ? currentPage->elements.size() : 0;
    openBoxes[openBoxCount++] = box;
    return;
  }
  // A nested frame sits at its element's margin edge, and always a gap inside the frame around it.
  OpenBox& parent = openBoxes[openBoxCount - 1];
  const int16_t gap = nestedFrameGap();
  const int outerLeft = blockStyleStack.empty() ? 0 : blockStyleStack.back().leftInset();
  const int outerRight = blockStyleStack.empty() ? 0 : blockStyleStack.back().rightInset();
  box.left = static_cast<int16_t>(std::max<int>(parent.left + gap, outerLeft + ownStyle.marginLeft));
  box.right =
      static_cast<int16_t>(std::min<int>(parent.right - gap, viewportWidth - outerRight - ownStyle.marginRight));
  if (box.right - box.left < 4 * gap) return;  // too narrow to frame; its text stays in the parent

  // The parent has no line yet, so its top edge would land on this one: place it now, a gap above.
  // Its own pending top spacing sits above its frame, as for a box whose first child is text, and
  // is taken off the empty block so it is not added a second time.
  if (parent.awaitingFirstLine) {
    if (!currentPage) {
      currentPage.reset(new (std::nothrow) Page());
      if (!currentPage) contentLost("page for nested box");
    }
    int above = 0;
    if (currentTextBlock && currentTextBlock->isEmpty()) {
      BlockStyle& pending = currentTextBlock->getBlockStyle();
      above = pending.marginTop + pending.paddingTop;
      pending.marginTop = pending.paddingTop = 0;
    }
    // Room for the nested box's first line, or the parent would frame nothing at this page's foot.
    // A forced break -- the parent's, still pending, or this box's own -- is taken here for the same
    // reason, and not raised again for this box.
    const int lineHeight = renderer.getLineHeight(fontId, lineCompression);
    const bool ownBreak = cssStyle.pageBreakBefore() == CssPageBreak::Always;
    if (pendingForcedBreak || ownBreak ||
        currentPageNextY + above + gap + ownStyle.topInset() + lineHeight > viewportHeight) {
      breakPage();
      above = 0;  // top spacing dies with the page boundary
      pendingForcedBreak = false;
      forcedBreakTaken = ownBreak;
    }
    if (currentPage) {
      // emitBoxRect draws the top edge a third of a line above startY and clamps it at 0; at a page
      // top the two edges would both clamp there, so keep the parent's edge on the page.
      const int edgePad = std::max(2, lineHeight / 3);
      parent.startY = static_cast<int16_t>(std::max(currentPageNextY + above, edgePad));
      parent.awaitingFirstLine = false;
      currentPageNextY = static_cast<int16_t>(parent.startY + gap);
    }
  }
  // After any break above, so a shrink-to-content box scans this page's elements, not the last's.
  box.firstElementIndex = currentPage ? currentPage->elements.size() : 0;
  openBoxes[openBoxCount++] = box;
}

// Keeps a nested box's text clear of its own frame, which the book's padding may not do.
void ChapterHtmlSlimParser::fitStyleInsideBox(BlockStyle& accumulated) const {
  if (openBoxCount < 2 || openBoxes[openBoxCount - 1].depth != reader_.depth()) return;
  const OpenBox& box = openBoxes[openBoxCount - 1];
  const int16_t gap = nestedFrameGap();
  const int textLeft = accumulated.leftInset();
  if (box.sides[3] != 0 && textLeft < box.left + gap)
    accumulated.paddingLeft = static_cast<int16_t>(accumulated.paddingLeft + box.left + gap - textLeft);
  const int textRight = viewportWidth - accumulated.rightInset();
  if (box.sides[1] != 0 && textRight > box.right - gap) {
    accumulated.paddingRight = static_cast<int16_t>(accumulated.paddingRight + textRight - (box.right - gap));
  }
}

// Returns the y of the drawn bottom edge, or -1 when nothing was drawn.
int16_t ChapterHtmlSlimParser::emitBoxRect(OpenBox& box, const bool openBottom) {
  if (!currentPage || box.awaitingFirstLine) return -1;  // no box content on this page yet
  const int lineHeight = renderer.getLineHeight(fontId, lineCompression);
  const auto pad = static_cast<int16_t>(std::max(2, lineHeight / 3));
  const auto yTop = box.continued ? static_cast<int16_t>(0) : static_cast<int16_t>(std::max(0, box.startY - pad));
  // Closing edge: currentPageNextY at close already includes the last block's bottom spacing
  // (margin/padding + extra paragraph spacing), so the line must be pulled back UP toward the
  // text ink rather than padded further down (device feedback, three rounds).
  //
  // ...but never above the bottom of the last line inside the box. That pull-up assumes there IS
  // trailing spacing to eat into; a block with little or none has currentPageNextY sitting right
  // at the last line's bottom, and a third of a line above that lands inside its glyphs -- the
  // closing border drew THROUGH the final line of text, striking it out (reported on a German
  // EPUB whose bordered blocks carry no bottom margin).
  const int lineHeight2 = renderer.getLineHeight(fontId, lineCompression);
  const int pulledUp = std::max<int>(box.lastLineBottomY, currentPageNextY - lineHeight2 / 3);
  const auto yBottom = openBottom
                           ? static_cast<int16_t>(viewportHeight - 1)
                           : static_cast<int16_t>(std::min<int>(viewportHeight - 1, std::max<int>(yTop + 1, pulledUp)));
  if (yBottom <= yTop) return -1;
  // A page break slices the box: the edges at the slice are left open.
  uint8_t sides[4] = {box.continued ? uint8_t{0} : box.sides[0], box.sides[1], openBottom ? uint8_t{0} : box.sides[2],
                      box.sides[3]};

  int16_t x = box.left;
  int16_t width = static_cast<int16_t>(box.right - box.left);
  if (box.shrinkToContent) {
    int contentLeft = viewportWidth;
    int contentRight = 0;
    for (size_t i = box.firstElementIndex; i < currentPage->elements.size(); ++i) {
      const auto& element = currentPage->elements[i];
      if (element->getTag() != TAG_PageLine) continue;
      const auto* line = static_cast<const PageLine*>(element.get());
      const auto& text = line->getBlock();
      int rightmostX = 0;
      uint16_t rightmostWord = 0;
      for (uint16_t word = 0; word < text->wordCount(); ++word) {
        const int wordX = line->xPos + text->wordXpos(word);
        contentLeft = std::min(contentLeft, wordX);
        if (wordX >= rightmostX) {
          rightmostX = wordX;
          rightmostWord = word;
        }
      }
      if (text->wordCount() > 0) {
        // x positions already encode every earlier word's advance. Measure only the final
        // visual word instead of walking the whole heading through the small SD-font cache.
        const auto placed = text->linePlacement(renderer, fontId, line->xPos, line->yPos, !furiganaEnabled);
        const auto last = text->wordPlacement(renderer, placed, rightmostWord);
        contentRight = std::max(contentRight, rightmostX + text->wordWidth(renderer, last, rightmostWord));
      }
    }
    if (contentRight > contentLeft) {
      x = static_cast<int16_t>(std::max<int>(box.left, contentLeft));
      width = static_cast<int16_t>(std::min<int>(box.right, contentRight + 2) - x);
    }
  }

  auto rect = makeUniqueNoThrow<PageBox>(width, static_cast<int16_t>(yBottom - yTop), sides, x, yTop);
  if (!rect) {
    contentLost("frame");
    return -1;
  }
  currentPage->elements.push_back(std::move(rect));
  return yBottom;
}

void ChapterHtmlSlimParser::maybeEmitOpenBoxForPageBreak() {
  for (uint8_t i = 0; i < openBoxCount; ++i) {
    OpenBox& box = openBoxes[i];
    // Nothing of the box is on this page yet, so no open-bottomed rect is emitted -- and it must
    // not be marked continued either, or the first page that does hold it would omit its top edge.
    if (box.awaitingFirstLine) continue;
    emitBoxRect(box, /*openBottom=*/true);
    box.continued = true;
    // The continuation starts at y = 0 on the next page, so the floor from this page's last line
    // would sit far below anything drawn there and push the closing edge to the wrong place.
    box.lastLineBottomY = 0;
  }
}

void ChapterHtmlSlimParser::closeBoxBlock() {
  flushPendingBlockLayout();
  OpenBox& box = openBoxes[openBoxCount - 1];
  if (box.awaitingFirstLine) {
    if (!currentPage) currentPage.reset(new (std::nothrow) Page());
    if (!currentPage) {
      contentLost("page for box");
    } else {
      box.startY = currentPageNextY;
      currentPageNextY = static_cast<int16_t>(
          std::min<int>(viewportHeight, currentPageNextY + std::max<int16_t>(1, box.emptyAdvance)));
      box.awaitingFirstLine = false;
    }
  }
  const int16_t bottomY = emitBoxRect(box, /*openBottom=*/false);
  // Full boxes need a little clearance after their closing edge. Partial publisher rules already
  // carry their own margin/padding; adding the old box clearance here doubled the space after
  // headings, quotes and worksheet lines.
  if (box.sides[0] != 0 && box.sides[1] != 0 && box.sides[2] != 0 && box.sides[3] != 0) {
    const int lineHeight = renderer.getLineHeight(fontId, lineCompression);
    currentPageNextY =
        static_cast<int16_t>(currentPageNextY + std::max(2, lineHeight / 12) + std::max(4, lineHeight / 2));
  }
  openBoxCount--;
  // The box around it must close below this frame, not just below the text inside it.
  if (openBoxCount > 0 && bottomY >= 0) {
    OpenBox& parent = openBoxes[openBoxCount - 1];
    parent.lastLineBottomY =
        std::max<int16_t>(parent.lastLineBottomY, static_cast<int16_t>(bottomY + nestedFrameGap()));
  }
}

void ChapterHtmlSlimParser::startNewTextBlock(const BlockStyle& blockStyle) {
  ownLinesEnded = false;
  endInlineSpace();
  lineHasPrint = false;
  nextWordContinues = false;  // New block = new paragraph, no continuation
  if (currentTextBlock) {
    // already have a text block running and it is empty - just reuse it
    if (currentTextBlock->isEmpty()) {
      // The reused block may have been created on the other side of a heading boundary.
      currentTextBlock->setHyphenationEnabled(blockHyphenationEnabled());
      // The stack accumulates horizontal margins and text properties from ancestors.
      // Vertical margins are per-element and not inherited through the stack, but
      // container elements deposit their vertical margins on the empty block when they
      // open. Merge those into the new style so the first child in a container inherits
      // the container's vertical spacing.
      const auto style = currentTextBlock->getBlockStyle();
      const BlockStyle& incoming = blockStyle;
      BlockStyle combined = style.getCombinedBlockStyle(incoming, BlockStyle::CombineAxis::Vertical);
      if (style.fromBrElement) {
        // The empty block was created by a <br> section separator. Inject a full line of
        // blank space before the following paragraph so the scene/section break is visible.
        // This only fires when the <br> block stayed empty (i.e. no inline text was added).
        // Added AFTER the vertical merge, which collapses margins: added before it, a second
        // blank line would be swallowed by the first.
        const int16_t lineHeight = static_cast<int16_t>(renderer.getLineHeight(fontId, lineCompression));
        combined.marginTop = static_cast<int16_t>(combined.marginTop + lineHeight);
      }
      // Another <br> on a still-empty <br> block: keep the mark, so each further <br> adds a line.
      if (incoming.fromBrElement) combined.fromBrElement = true;
      currentTextBlock->setBlockStyle(combined);
      currentBlockIsHeading = headingDepth != INT_MAX;

      takeTocPageBreak();
      updateEffectiveInlineStyle();
      return;
    }

    // <li> added a bullet as the first word, making the block non-empty. When a nested
    // block-level child (<p>, <div>, etc.) opens, reuse the block instead of flushing
    // the bullet to its own line. The bullet stays inline with the child's text.
    if (listItemBulletOnly) {
      const auto style = currentTextBlock->getBlockStyle();
      currentTextBlock->setBlockStyle(style.getCombinedBlockStyle(blockStyle, BlockStyle::CombineAxis::Vertical));
      listItemBulletOnly = false;
      currentBlockIsHeading = headingDepth != INT_MAX;
      takeTocPageBreak();
      updateEffectiveInlineStyle();
      return;
    }

    makePages();
  }
  currentBlockIsHeading = headingDepth != INT_MAX;
  // The previous block is on its pages: a chapter that starts here starts a fresh page.
  takeTocPageBreak();
  currentTextBlock =
      makeUniqueNoThrow<ParsedText>(blockHyphenationEnabled(), focusReadingEnabled, blockStyle, paragraphIndentSpaces);
  if (!currentTextBlock) {
    // Evict rebuildable caches and retry once before failing the build.
    freeink::MemoryManager::instance().ensureFree(4 * 1024);
    currentTextBlock = makeUniqueNoThrow<ParsedText>(blockHyphenationEnabled(), focusReadingEnabled, blockStyle,
                                                     paragraphIndentSpaces);
  }
  if (!currentTextBlock) {
    contentLost("text block");
  }
  wordsExtractedInBlock = 0;
  listItemBulletOnly = false;
  updateEffectiveInlineStyle();
}

void ChapterHtmlSlimParser::applyDropCap(const char* tagName, const std::string& classAttr) {
  if (!currentTextBlock || !currentTextBlock->isEmpty()) {
    return;
  }

  CssLength firstLetterSize;
  if (!styles.firstLetterFontSize(tagName, classAttr, firstLetterSize)) {
    return;
  }

  // Reuse the block ladder's own unit handling (%, em, rem, pt) instead of re-deriving it:
  // `font-size: 300%` means the same multiple of the reader's size on a pseudo-element as it
  // does anywhere else, and cssFontSizeScale already clamps the result to 0.5x..4x.
  CssStyle sized;
  sized.fontSize = firstLetterSize;
  sized.defined.fontSize = 1;
  const auto lines = static_cast<int>(std::lround(cssFontSizeScale(sized)));

  // Under 2x the letter fits within its own line, so there is nothing to wrap around: leave it
  // in the text, where it renders inline at the block's size.
  if (lines < 2) {
    return;
  }

  BlockStyle style = currentTextBlock->getBlockStyle();
  style.dropCapLines = static_cast<uint8_t>(std::min(lines, MAX_DROP_CAP_LINES));
  currentTextBlock->setBlockStyle(style);
}

void ChapterHtmlSlimParser::applyInlineDropCap(const CssStyle& style) {
  // Only the first inline element of an otherwise-empty paragraph: an enlarged span mid-sentence
  // is emphasis, not an initial. Nor is one with lines of its own.
  if (!currentTextBlock || hasOwnLines() || ownLinesEnded) return;
  if (currentTextBlock->getBlockStyle().hasDropCap()) return;  // a ::first-letter rule got there first
  if (dropCapSpanDepth >= 0) return;                           // one claim per paragraph
  if (!style.hasFontSize()) return;
  // Not necessarily the paragraph's FIRST token: a French chapter opens dialogue with an em dash
  // and a no-break space, both already tokenized by the time the lettrine span arrives. A short
  // prefix is allowed and prepareDropCap has the last word -- it rejects the claim if anything
  // ahead of the initial turns out to contain a letter.
  const size_t wordsSoFar = currentTextBlock->size() + (partWordBufferIndex > 0 ? 1 : 0);
  if (wordsSoFar > MAX_DROP_CAP_PREFIX_WORDS) return;

  // Same ladder the block path uses, so `font-size: 270%` means the same multiple of the
  // reader's size here as it does on a pseudo-element.
  const auto lines = static_cast<int>(std::lround(cssFontSizeScale(style)));
  if (lines < 2) return;

  BlockStyle blockStyle = currentTextBlock->getBlockStyle();
  blockStyle.dropCapLines = static_cast<uint8_t>(std::min(lines, MAX_DROP_CAP_LINES));
  currentTextBlock->setBlockStyle(blockStyle);
  // The span's text lands in the next token: the caller flushes any pending part-word right
  // after this, and the flush makes the span's own content a token of its own.
  currentTextBlock->setDropCapWordIndex(static_cast<uint8_t>(wordsSoFar));
  dropCapSpanDepth = reader_.depth();
  dropCapSpanStartOffset = reader_.textOffset();
}

// The provisional claim above, resolved once the span's content is known.
void ChapterHtmlSlimParser::releaseInlineDropCapIfNotSingleLetter() {
  if (dropCapSpanDepth < 0 || reader_.depth() != dropCapSpanDepth) return;
  dropCapSpanDepth = -1;

  const uint32_t chars = reader_.textOffset() - dropCapSpanStartOffset;
  if (chars == 1) return;  // exactly one character: a real initial

  if (!currentTextBlock) return;
  BlockStyle blockStyle = currentTextBlock->getBlockStyle();
  blockStyle.dropCapLines = 0;
  currentTextBlock->setBlockStyle(blockStyle);
}

void ChapterHtmlSlimParser::emitHorizontalRule(const BlockStyle& blockStyle) {
  if (partWordBufferIndex > 0) {
    flushPartWordBuffer();
  }

  if (currentTextBlock) {
    const BlockStyle parentBlockStyle = currentTextBlock->getBlockStyle();
    startNewTextBlock(parentBlockStyle);
  }

  if (!currentPage) {
    currentPage.reset(new (std::nothrow) Page());
    if (!currentPage) {
      contentLost("page for horizontal rule");
      return;
    }
    currentPageNextY = 0;
  }

  const int16_t lineHeight = static_cast<int16_t>(renderer.getLineHeight(fontId, lineCompression));
  const int16_t defaultVerticalSpacing = static_cast<int16_t>(lineHeight / 2);
  const int16_t topSpacing =
      static_cast<int16_t>((blockStyle.marginTop > 0 ? blockStyle.marginTop : defaultVerticalSpacing) +
                           (blockStyle.paddingTop > 0 ? blockStyle.paddingTop : 0));
  const int16_t bottomSpacing =
      static_cast<int16_t>((blockStyle.marginBottom > 0 ? blockStyle.marginBottom : defaultVerticalSpacing) +
                           (blockStyle.paddingBottom > 0 ? blockStyle.paddingBottom : 0));
  constexpr uint8_t ruleThickness = 2;
  const int16_t availableWidth =
      std::max<int16_t>(1, static_cast<int16_t>(viewportWidth - blockStyle.totalHorizontalInset()));
  const int16_t width = std::max<int16_t>(1, static_cast<int16_t>(availableWidth / 4));
  const int16_t xPos = static_cast<int16_t>(blockStyle.leftInset() + ((availableWidth - width) / 2));
  const int16_t totalHeight = static_cast<int16_t>(topSpacing + ruleThickness + bottomSpacing);

  if (!currentPage->elements.empty() && currentPageNextY + totalHeight > viewportHeight) {
    maybeEmitOpenBoxForPageBreak();
    setCurrentPageVisibleOffset(reader_.textOffset());
    completePageFn(std::move(currentPage), xpathParagraphIndex, xpathListItemIndex, currentPageVisibleOffset);
    completedPageCount++;
    currentPage.reset(new (std::nothrow) Page());
    if (!currentPage) {
      contentLost("page after horizontal rule");
      return;
    }
    currentPageNextY = 0;
    currentPageVisibleOffsetSet = false;
  }

  currentPageNextY += topSpacing;

  auto pageRule = makeUniqueNoThrow<PageHorizontalRule>(width, ruleThickness, xPos, currentPageNextY);
  if (!pageRule) {
    contentLost("horizontal rule");
    return;
  }
  currentPage->elements.push_back(std::move(pageRule));
  setCurrentPageVisibleOffset(reader_.textOffset());
  currentPageNextY = static_cast<int16_t>(currentPageNextY + ruleThickness + bottomSpacing);

  flushPendingAnchorsToPage(static_cast<uint16_t>(completedPageCount));
}

void ChapterHtmlSlimParser::fallbackTableRowToStacked() {
  if (tableRowStacked) {
    return;
  }

  auto activeCell = std::move(currentTextBlock);
  tableRowStacked = true;

  for (auto& cell : tableRowCells) {
    currentTextBlock = std::move(cell);
    wordsExtractedInBlock = 0;
    if (currentTextBlock && !currentTextBlock->isEmpty()) {
      makePages();
    }
  }
  tableRowCells.clear();
  currentTextBlock = std::move(activeCell);
  wordsExtractedInBlock = 0;
}

void ChapterHtmlSlimParser::closeTableCell() {
  if (!table.inCell()) {
    return;
  }
  endInlineSpace();
  table.closeCell();

  if (!currentTextBlock) {
    return;
  }

  // Latch before the cell leaves currentTextBlock: parseStep()'s dropped-word
  // check only inspects currentTextBlock, so a cell parsed and moved (or reset
  // while empty) within one XML buffer would otherwise lose its OOM flag.
  if (currentTextBlock->hadDroppedWords()) {
    layoutOom = true;
  }

  if (!tableRowStacked &&
      (tableRowCells.size() >= MAX_GRID_TABLE_COLUMNS || currentTextBlock->size() > MAX_GRID_TABLE_CELL_WORDS)) {
    fallbackTableRowToStacked();
  }

  if (tableRowStacked) {
    wordsExtractedInBlock = 0;
    if (!currentTextBlock->isEmpty()) {
      makePages();
    }
    currentTextBlock.reset();
    return;
  }

  tableRowCells.push_back(std::move(currentTextBlock));
}

void ChapterHtmlSlimParser::addTableRowSeparator() {
  if (!currentPage || currentPage->elements.empty() || viewportWidth == 0 ||
      currentPageNextY + TABLE_ROW_SEPARATOR_GAP > viewportHeight) {
    return;
  }

  auto separator =
      makeUniqueNoThrow<PageHorizontalRule>(viewportWidth, TABLE_ROW_SEPARATOR_THICKNESS, 0, currentPageNextY + 1);
  if (!separator) {
    contentLost("table row separator");
    return;
  }
  if (currentPage->elements.capacity() == currentPage->elements.size()) {
    currentPage->elements.reserve(currentPage->elements.size() + 1);
  }
  currentPage->elements.push_back(std::move(separator));
  currentPageNextY += TABLE_ROW_SEPARATOR_GAP;
}

void ChapterHtmlSlimParser::emitTableCellBoxes(const size_t columnCount, const uint16_t cellWidth, const int16_t top,
                                               const int16_t bottom) {
  if (!currentPage || bottom <= top) return;
  for (size_t column = 0; column < columnCount; ++column) {
    const auto x = static_cast<int16_t>(column * cellWidth);
    // The last cell's right edge stays inside the viewport.
    const auto width = static_cast<int16_t>(column + 1 == columnCount ? viewportWidth - x - 1 : cellWidth);
    auto box = makeUniqueNoThrow<PageBox>(width, static_cast<int16_t>(bottom - top), tableBorderSpec, x, top);
    if (!box) {
      contentLost("table cell box");
      return;
    }
    currentPage->elements.push_back(std::move(box));
  }
}

void ChapterHtmlSlimParser::finishTableRow() {
  closeTableCell();

  if (tableRowCells.empty()) {
    if (tableRowStacked) {
      addTableRowSeparator();
    }
    tableRowStacked = false;
    return;
  }

  const int16_t lineHeight =
      std::max<int16_t>(1, static_cast<int16_t>(renderer.getLineHeight(fontId, lineCompression)));
  const size_t columnCount = tableRowCells.size();
  const uint16_t cellWidth = static_cast<uint16_t>(viewportWidth / columnCount);

  // Keep enough width for a few glyphs while allowing ordinary three-column
  // tables to remain tabular at the default font size in portrait.
  if (columnCount < 2 || cellWidth <= TABLE_CELL_HORIZONTAL_PADDING * 2 ||
      cellWidth < lineHeight * TABLE_MIN_CELL_WIDTH_LINE_HEIGHTS) {
    fallbackTableRowToStacked();
    addTableRowSeparator();
    tableRowStacked = false;
    return;
  }

  const uint16_t textWidth = static_cast<uint16_t>(cellWidth - TABLE_CELL_HORIZONTAL_PADDING * 2);
  for (auto& lines : tableCellLines) {
    lines.clear();
  }
  tableLineVisibleOffsets.clear();
  if (tableLineVisibleOffsets.capacity() < MAX_GRID_TABLE_CELL_WORDS * 2) {
    tableLineVisibleOffsets.reserve(MAX_GRID_TABLE_CELL_WORDS * 2);
  }
  size_t maxLineCount = 0;
  const bool rowRtl = tableRowRtl;

  for (size_t column = 0; column < columnCount; ++column) {
    auto& lines = tableCellLines[column];
    // Two wrapped lines per buffered word avoids normal vector growth (max 64).
    if (lines.capacity() < MAX_GRID_TABLE_CELL_WORDS * 2) {
      lines.reserve(MAX_GRID_TABLE_CELL_WORDS * 2);
    }
    tableRowCells[column]->layoutAndExtractLines(
        renderer, fontId, textWidth,
        [this, &lines](std::unique_ptr<TextBlock> line, const uint32_t offset) {
          const size_t lineIndex = lines.size();
          lines.push_back(std::move(line));
          if (tableLineVisibleOffsets.size() <= lineIndex) {
            tableLineVisibleOffsets.resize(lineIndex + 1, UINT32_MAX);
          }
          tableLineVisibleOffsets[lineIndex] = std::min(tableLineVisibleOffsets[lineIndex], offset);
        },
        true, lineCompression, characterSpacing, wordSpacingPercent);
    maxLineCount = std::max(maxLineCount, lines.size());
  }
  // Cell layout itself can drop lines (TextBlock arena OOM in extractLine);
  // latch that before the cells are destroyed.
  for (const auto& cell : tableRowCells) {
    if (cell && cell->hadDroppedWords()) layoutOom = true;
  }
  tableRowCells.clear();
  const auto clearLayoutLines = [this]() {
    for (auto& lines : tableCellLines) {
      lines.clear();
    }
    tableLineVisibleOffsets.clear();
  };

  // Cell frames: one set of boxes per page the row lands on, around the row's slice there. Text
  // keeps a small gap from the frame above and below it.
  const bool bordered = tableBorderSpec != 0;
  constexpr int16_t CELL_FRAME_GAP = 3;
  int16_t segmentTop = -1;
  for (size_t lineIndex = 0; lineIndex < maxLineCount; ++lineIndex) {
    const uint32_t lineVisibleOffset =
        lineIndex < tableLineVisibleOffsets.size() ? tableLineVisibleOffsets[lineIndex] : reader_.textOffset();
    int16_t rowLineHeight = lineHeight;
    for (size_t column = 0; column < columnCount; ++column) {
      if (lineIndex < tableCellLines[column].size()) {
        rowLineHeight = std::max<int16_t>(
            rowLineHeight, static_cast<int16_t>(lineHeight + tableCellLines[column][lineIndex]->getRubyShift(
                                                                 renderer.getFontAscenderSize(fontId),
                                                                 ruby::horizontalScale(renderer, fontId))));
      }
    }

    const bool pageFull = currentPage && !currentPage->elements.empty() &&
                          currentPageNextY + rowLineHeight + (bordered ? CELL_FRAME_GAP : 0) > viewportHeight;
    if (!currentPage || pageFull) {
      if (pageFull) {
        if (bordered && segmentTop >= 0) {
          emitTableCellBoxes(columnCount, cellWidth, segmentTop,
                             static_cast<int16_t>(currentPageNextY + CELL_FRAME_GAP));
        }
        segmentTop = -1;
        setCurrentPageVisibleOffset(lineVisibleOffset);
        completePageFn(std::move(currentPage), xpathParagraphIndex, xpathListItemIndex, currentPageVisibleOffset);
        completedPageCount++;
      }
      currentPage = makeUniqueNoThrow<Page>();
      if (!currentPage) {
        contentLost("page for table row");
        clearLayoutLines();
        return;
      }
      currentPageNextY = 0;
      currentPageVisibleOffsetSet = false;
      resetRecentLines();
    }

    if (bordered && segmentTop < 0) {
      segmentTop = currentPageNextY;
      currentPageNextY = static_cast<int16_t>(currentPageNextY + CELL_FRAME_GAP);
    }
    const int16_t rowY = currentPageNextY;
    const size_t requiredCapacity = currentPage->elements.size() + columnCount;
    if (currentPage->elements.capacity() < requiredCapacity) {
      const size_t linesThatFit =
          std::max<size_t>(1, static_cast<size_t>((viewportHeight - currentPageNextY) / rowLineHeight));
      const size_t linesToReserve = std::min(maxLineCount - lineIndex, linesThatFit);
      currentPage->elements.reserve(currentPage->elements.size() + linesToReserve * columnCount + 1);
    }
    for (size_t column = 0; column < columnCount; ++column) {
      if (lineIndex >= tableCellLines[column].size()) {
        continue;
      }

      auto& line = tableCellLines[column][lineIndex];
      auto style = line->getBlockStyle();
      const size_t physicalColumn = rowRtl ? columnCount - column - 1 : column;
      style.marginLeft = static_cast<int16_t>(physicalColumn * cellWidth + TABLE_CELL_HORIZONTAL_PADDING);
      style.paddingLeft = 0;
      line->setBlockStyle(style);

      // Reset Y so every cell in this slice shares one baseline.
      currentPageNextY = rowY;
      addLineToPage(std::move(line), lineVisibleOffset);
    }
    // The cells stand side by side, so the text order cannot tell the pages of a row's anchors apart.
    if (lineIndex == 0) flushPendingAnchorsToPage(static_cast<uint16_t>(completedPageCount));
    currentPageNextY = static_cast<int16_t>(rowY + rowLineHeight);
  }

  if (bordered) {
    if (segmentTop >= 0) {
      currentPageNextY = static_cast<int16_t>(currentPageNextY + CELL_FRAME_GAP);
      emitTableCellBoxes(columnCount, cellWidth, segmentTop, currentPageNextY);
    }
  } else {
    addTableRowSeparator();
  }
  tableRowStacked = false;
  clearLayoutLines();
}

void ChapterHtmlSlimParser::skipElement() { leaveOutContent = true; }

void ChapterHtmlSlimParser::deferAnchor(const char* name, const char* idValue) {
  if (!parser_rules::keepsAnchor(name, idValue, anchorData.size() + pendingAnchorIds.size(), tocAnchors)) return;
  // The page is not known yet: the text behind the anchor may still move to the next one.
  pendingAnchorIds.emplace_back(idValue);
  pendingAnchorOffsets.push_back(UINT32_MAX);
  if (std::find(tocAnchors.begin(), tocAnchors.end(), idValue) == tocAnchors.end()) return;

  // A chapter starts on a fresh page. A block's break waits until the block before it is laid out. An
  // inline anchor breaks only in front of a paragraph, never inside one.
  if (isHeaderOrBlock(name) || TableStructure::isPart(name) || strcmp(name, "hr") == 0 ||
      parser_rules::isTagIn(name, parser_rules::IMAGE_TAGS)) {
    pendingTocPageBreak = true;
  } else if ((!currentTextBlock || currentTextBlock->isEmpty()) && partWordBufferIndex == 0) {
    pendingForcedBreak = true;
  }
}

ChapterHtmlSlimParser::TagAttributes ChapterHtmlSlimParser::readTagAttributes(const char* name, const char** atts) {
  TagAttributes tag;
  if (atts == nullptr) return tag;
  for (int i = 0; atts[i]; i += 2) {
    if (strcasecmp(atts[i], "class") == 0) {
      tag.classAttr = atts[i + 1];
    } else if (strcasecmp(atts[i], "style") == 0) {
      tag.styleAttr = atts[i + 1];
    } else if (strcasecmp(atts[i], "id") == 0) {
      deferAnchor(name, atts[i + 1]);
    } else if (strcasecmp(atts[i], "dir") == 0) {
      tag.dirAttr = atts[i + 1];
    } else if (strcasecmp(atts[i], "start") == 0) {
      tag.listStart = atts[i + 1];
    } else if (strcasecmp(atts[i], "value") == 0) {
      tag.listValue = atts[i + 1];
    } else if (strcasecmp(atts[i], "hidden") == 0) {  // attribute names are case-insensitive
      tag.hidden = true;
    }
  }
  return tag;
}

CssStyle ChapterHtmlSlimParser::resolveTagStyle(const char* name, const TagAttributes& tag) const {
  CssStyle cssStyle = styles.resolve(name, tag.classAttr, tag.styleAttr);

  // Resolve explicit inheritance after the cascade, before this element changes the active style.
  switch (cssStyle.fontWeight) {
    case CssFontWeight::Normal:
    case CssFontWeight::Bold:
      break;
    case CssFontWeight::Inherit:
      cssStyle.fontWeight = (effectiveBold || boldUntilDepth != INT_MAX) ? CssFontWeight::Bold : CssFontWeight::Normal;
      break;
  }
  switch (cssStyle.fontStyle) {
    case CssFontStyle::Normal:
    case CssFontStyle::Italic:
      break;
    case CssFontStyle::Inherit:
      cssStyle.fontStyle =
          (effectiveItalic || italicUntilDepth != INT_MAX) ? CssFontStyle::Italic : CssFontStyle::Normal;
      break;
  }

  return cssStyle;
}

void ChapterHtmlSlimParser::openInheritedScopes(const char* name, const CssStyle& cssStyle) {
  if (cssStyle.hasFontFamily() && fontFamilyScopeCount < MAX_FONT_FAMILY_SCOPES) {
    fontFamilyScopes[fontFamilyScopeCount++] = {static_cast<uint16_t>(styles.depth()),
                                                bookfonts::fontIdForFamily(cssStyle.fontFamilyKey)};
  }

  // white-space is inherited: open a scope when this element sets it (or is a <pre>).
  const bool isPre = strcmp(name, "pre") == 0;
  if ((cssStyle.hasWhiteSpace() || isPre) && whitespaceScopeCount < MAX_WHITESPACE_SCOPES) {
    const CssWhiteSpace mode = cssStyle.hasWhiteSpace() ? cssStyle.whiteSpace() : CssWhiteSpace::Pre;
    whitespaceScopes[whitespaceScopeCount++] = {static_cast<uint16_t>(styles.depth()), mode};
    preSpaceRun = 0;
    preJustOpened = isPre;
  }
}

void ChapterHtmlSlimParser::applyHtmlAttributes(const TagAttributes& tag, CssStyle& cssStyle) const {
  // HTML hidden attribute overrides CSS display.
  if (tag.hidden) {
    cssStyle.display = CssDisplay::None;
    cssStyle.defined.display = 1;
  }

  // HTML dir attribute overrides CSS direction (case-insensitive per HTML spec)
  if (!tag.dirAttr.empty()) {
    if (strcasecmp(tag.dirAttr.c_str(), "rtl") == 0) {
      cssStyle.direction = CssTextDirection::Rtl;
      cssStyle.defined.direction = 1;
    } else if (strcasecmp(tag.dirAttr.c_str(), "ltr") == 0) {
      cssStyle.direction = CssTextDirection::Ltr;
      cssStyle.defined.direction = 1;
    }
  }

  // Direction is inherited in HTML/CSS. If this element does not define one, carry
  // the currently active inherited direction into its computed style.
  if (!cssStyle.hasDirection() && effectiveDirectionDefined) {
    cssStyle.direction = effectiveDirection;
    cssStyle.defined.direction = 1;
  }
}

void ChapterHtmlSlimParser::startNestedTable() {
  if (table.depth() == 1 && table.inCell() && partWordBufferIndex > 0) {
    flushPartWordBuffer();
  }
  nextWordContinues = false;
  table.openTable();
}

void ChapterHtmlSlimParser::startTable(const char** atts, const CssStyle& cssStyle) {
  ownLinesEnded = false;
  if (partWordBufferIndex > 0) {
    flushPartWordBuffer();
  }
  if (currentTextBlock && !currentTextBlock->isEmpty()) {
    makePages();
    currentTextBlock.reset();
  }
  takeTocPageBreak();
  pushTableTextStyleEntry(cssStyle);
  table.openTable();
  tableRowStacked = false;
  tableRowRtl = cssStyle.hasDirection() && cssStyle.direction == CssTextDirection::Rtl;
  tableCellTextBytes = 0;
  tableBorderSpec = 0;
  if (const char* borderAttr = parser_rules::attribute(atts, "border")) {
    const int width = atoi(borderAttr);
    if (width > 0) {
      tableBorderSpec = CssStyle::makeBorderSpec(CssStyle::BORDER_ALL, CssBorderLineStyle::Solid,
                                                 static_cast<uint8_t>(std::min(width, 4)));
    }
  }
  if (cssStyle.hasBorder() && cssStyle.borderEdgeMask() != 0) {
    tableBorderSpec =
        CssStyle::makeBorderSpec(CssStyle::BORDER_ALL, cssStyle.borderLineStyle(), cssStyle.borderLineWidth());
  }
  tableRowCells.clear();
  tableRowCells.reserve(MAX_GRID_TABLE_COLUMNS);
}

void ChapterHtmlSlimParser::startTableRow(const CssStyle& cssStyle) {
  finishTableRow();
  if (currentTextBlock && !currentTextBlock->isEmpty()) {
    // Text before the first row is typically a <caption>.
    makePages();
  }
  discardTextBlock();
  tableRowStacked = table.openRow();
  tableRowRtl = cssStyle.hasDirection() && cssStyle.direction == CssTextDirection::Rtl;
  pushTableTextStyleEntry(cssStyle);
}

void ChapterHtmlSlimParser::startTableCell(const char* name, const char** atts, const CssStyle& cssStyle) {
  if (partWordBufferIndex > 0) {
    flushPartWordBuffer();
  }
  closeTableCell();
  endInlineSpace();
  if (currentTextBlock && !currentTextBlock->isEmpty()) {
    makePages();
  }
  discardTextBlock();

  // A cell's own CSS border frames the grid when the table itself declared none.
  if (tableBorderSpec == 0 && cssStyle.hasBorder() && cssStyle.borderEdgeMask() != 0) {
    tableBorderSpec =
        CssStyle::makeBorderSpec(CssStyle::BORDER_ALL, cssStyle.borderLineStyle(), cssStyle.borderLineWidth());
  }
  const TableStructure::Span span = table.openCell(atts);
  if (span.columns > 1 || span.rows > 1) {
    fallbackTableRowToStacked();
  }

  auto tableCellBlockStyle = BlockStyle();
  tableCellBlockStyle.noGuideline = true;
  tableCellBlockStyle.textAlignDefined = true;
  tableCellBlockStyle.alignment =
      cssStyle.hasTextAlign()
          ? cssStyle.textAlign
          : (effectiveTextAlignDefined
                 ? effectiveTextAlign
                 : (cssStyle.hasDirection() && cssStyle.direction == CssTextDirection::Rtl ? CssTextAlign::Right
                                                                                           : CssTextAlign::Left));
  if (cssStyle.hasDirection()) {
    tableCellBlockStyle.directionDefined = true;
    tableCellBlockStyle.isRtl = cssStyle.direction == CssTextDirection::Rtl;
  }

  lineHasPrint = false;
  currentTextBlock = makeUniqueNoThrow<ParsedText>(hyphenationEnabled, focusReadingEnabled, tableCellBlockStyle,
                                                   paragraphIndentSpaces);
  if (!currentTextBlock) {
    table.closeCell();
    contentLost("table cell");
    skipElement();
    return;
  }
  tableCellTextBytes = 0;
  wordsExtractedInBlock = 0;
  takeTocPageBreak();
  pushTableTextStyleEntry(cssStyle);

  if (TableStructure::isHeaderCell(name) && (!cssStyle.hasFontWeight() || cssStyle.fontWeight == CssFontWeight::Bold)) {
    boldUntilDepth = std::min(boldUntilDepth, reader_.depth());
  }
}

bool ChapterHtmlSlimParser::startTableTag(const char* name, const char** atts, const CssStyle& cssStyle) {
  // Buffer one simple row; oversized rows fall back to full-width flow.
  if (TableStructure::isTable(name)) {
    // Flatten nested content without allocating a recursive row buffer.
    if (table.depth() > 0) {
      startNestedTable();
    } else {
      startTable(atts, cssStyle);
    }
    return true;
  }

  if (table.depth() == 1 && TableStructure::isRow(name)) {
    startTableRow(cssStyle);
    return true;
  }

  if (table.depth() == 1 && TableStructure::isCell(name)) {
    startTableCell(name, atts, cssStyle);
    return true;
  }

  if (table.isOpen() && strcmp(name, "hr") == 0) {
    return true;
  }

  if (table.isOpen() && table.inCell() && isHeaderOrBlock(name)) {
    // Collapse block markup inside a cell to a word boundary.
    lineHasPrint = false;
    if (partWordBufferIndex > 0) {
      flushPartWordBuffer();
    }
    nextWordContinues = false;
    return true;
  }

  if (table.isOpen() && table.inCell() && parser_rules::isTagIn(name, parser_rules::IMAGE_TAGS)) {
    // Preserve alt text without allocating an image framebuffer in the row.
    const char* alt = parser_rules::attribute(atts, "alt");
    if (alt && alt[0] != '\0') {
      text(alt, reader_.textOffset(), false);  // not the book's text
    }
    skipElement();
    return true;
  }

  return false;
}

bool ChapterHtmlSlimParser::isImageHidden(const TagAttributes& tag) const {
  const CssStyle imgDisplayStyle = styles.resolve("img", tag.classAttr, tag.styleAttr);
  return imgDisplayStyle.hasDisplay() && imgDisplayStyle.display == CssDisplay::None;
}

void ChapterHtmlSlimParser::showImageAltText(std::string alt) {
  auto centeredBlockStyle = BlockStyle();
  centeredBlockStyle.textAlignDefined = true;
  centeredBlockStyle.alignment = CssTextAlign::Center;

  alt = "[Image: " + alt + "]";
  startNewTextBlock(blockStyleStack.back()
                        .getCombinedBlockStyle(centeredBlockStyle, BlockStyle::CombineAxis::Horizontal)
                        .withoutBottom());
  italicUntilDepth = std::min(italicUntilDepth, reader_.depth());
  text(alt, reader_.textOffset(), false);  // not the book's text
  skipElement();
}

bool ChapterHtmlSlimParser::readStandaloneImageSize(const std::string& resolvedPath, ImageDimensions& dims) {
  bool gotDimensions = false;
  // From the header: a PNG decoder needs a 43 KB block just to read the size.
  bool opened = false;
  // normalisePath() drops the leading slash of an absolute card path.
  const std::string filePath = resolvedPath[0] == '/' ? resolvedPath : "/" + resolvedPath;
  {
    HalFile file;
    opened = Storage.openFileForRead("EHP", filePath, file);
    if (opened) {
      ImageDimsProbe probe;
      uint8_t chunk[128];
      size_t total = 0;
      int n;
      while (total < 64 * 1024 && !probe.getDimensions(dims) && (n = file.read(chunk, sizeof(chunk))) > 0) {
        probe.write(chunk, static_cast<size_t>(n));
        total += static_cast<size_t>(n);
      }
      gotDimensions = probe.getDimensions(dims);
    }
  }
  if (opened && !gotDimensions) {  // a format the header probe does not read (BMP)
    ImageToFramebufferDecoder* decoder = ImageDecoderFactory::getDecoder(filePath);
    gotDimensions = decoder && decoder->getDimensions(filePath, dims);
  }
  return gotDimensions;
}

bool ChapterHtmlSlimParser::extractImageSize(const std::string& resolvedPath, const std::string& cachedImagePath,
                                             ImageDimensions& dims) {
  bool gotDimensions = false;
  // No header within the stream (rare) — fall back to extracting the
  // whole image and probing the file. That can take seconds, so
  // surface the indexing popup first (single-shot per parser).
  if (popupFn && !imagePopupFired) {
    imagePopupFired = true;
    popupFn();
  }
  HalFile cachedImageFile;
  bool extractSuccess = false;
  if (Storage.openFileForWrite("EHP", cachedImagePath, cachedImageFile)) {
    {
      // The zip inflate window is one contiguous 32KB block and the heap here is
      // fragmented, not full: measured 89992 free with a largest block of 30708, so
      // the malloc fallback fails and the image is lost. Freeing more cannot fix a
      // fragmentation problem -- font reclaim and suspending the build each moved
      // maxAlloc by exactly 0.
      //
      // InflateStream::init() prefers the lent framebuffer (buildscratch) over the
      // heap, and 48KB comfortably holds its ~11KB state + 32KB window. The blocking
      // full build holds a loan throughout and its extractions succeed; the
      // incremental chunk loop deliberately runs without one (so the popup can draw)
      // and its extractions fail. Take a loan for the extraction itself, which draws
      // nothing. Nesting-safe: under an outer loan this is inert and behaviour is
      // unchanged. The chapter HTML is parsed from a temp file, so no outer inflate
      // is holding the scratch at this point.
      GfxRenderer::FrameBufferLoan loan(renderer);
      extractSuccess = epub->readItemContentsToStream(resolvedPath, cachedImageFile, 4096);
    }
    cachedImageFile.flush();
    cachedImageFile.close();
  }
  if (extractSuccess) {
    // Retry to absorb SD-card sync latency on slow cards, and to close
    // the silent-drop bug where a single getDimensions failure was fatal.
    ImageToFramebufferDecoder* decoder = ImageDecoderFactory::getDecoder(cachedImagePath);
    for (int attempt = 0; attempt < 3 && !gotDimensions; attempt++) {
      if (attempt > 0) {
        delay(50);  // Give a slow SD card time to finish syncing before retrying
      }
      gotDimensions = decoder && decoder->getDimensions(cachedImagePath, dims);
    }
  } else {
    LOG_ERR("EHP", "Failed to extract image");
  }
  return gotDimensions;
}

bool ChapterHtmlSlimParser::readBookImageSize(const std::string& resolvedPath, const std::string& cachedImagePath,
                                              ImageDimensions& dims) {
  bool gotDimensions = false;
  {
    ImageDimsProbe headerProbe;
    epub->readItemContentsToStream(resolvedPath, headerProbe, 1024, /*allowEarlyStop=*/true);
    gotDimensions = headerProbe.getDimensions(dims);
  }

  if (!gotDimensions) {
    // Retry with framebuffer scratch when the heap cannot fit the inflate window.
    GfxRenderer::FrameBufferLoan probeLoan(renderer);
    ImageDimsProbe retryProbe;
    epub->readItemContentsToStream(resolvedPath, retryProbe, 1024, /*allowEarlyStop=*/true);
    gotDimensions = retryProbe.getDimensions(dims);
  }

  if (!gotDimensions) {
    gotDimensions = extractImageSize(resolvedPath, cachedImagePath, dims);
  }

  // Neither the header probe nor the full extraction produced dimensions -- on this
  // device that is almost always a transient OOM, since both need a zip inflate stream
  // and images arrive mid-parse when the build's heap is at its worst (measured: 11
  // images in a row failing at "Failed to init inflate stream").
  //
  // The image used to be dropped from the layout here and replaced by alt text. Because
  // no ImageBlock was created, nothing retained resolvedPath, so ImageBlock's lazy
  // extractor had nothing to attach to and the image stayed gone for the life of the
  // section cache -- a transient failure made permanent, the same shape as the vertical
  // bug that VerticalPage::imageSrcPath fixed.
  //
  // Reserve a viewport-sized box and let the block carry its source href instead:
  // render() re-extracts once the heap has recovered, and fits the real image inside
  // the reserved box. Costs a too-generous reservation on the failure path, which is
  // strictly better than losing the image. Falls through to the old behaviour when
  // there is no href to recover from, which is the only genuinely unrecoverable case.
  if (!gotDimensions && !resolvedPath.empty()) {
    // Never leave a partial behind: render() skips lazy extraction when the file
    // already exists, and would then decode a truncated image.
    Storage.remove(cachedImagePath.c_str());
    dims.width = static_cast<int>(viewportWidth);
    dims.height = static_cast<int>(viewportHeight);
    gotDimensions = true;
    LOG_INF("EHP", "Image %s unavailable during build; reserving box for lazy extraction", resolvedPath.c_str());
  }
  return gotDimensions;
}

void ChapterHtmlSlimParser::fitImage(const CssStyle& imgStyle, const ImageDimensions& dims, int& displayWidth,
                                     int& displayHeight) const {
  const float emSize = static_cast<float>(renderer.getFontAscenderSize(fontId));
  const bool hasCssHeight = imgStyle.hasImageHeight();
  const bool hasCssWidth = imgStyle.hasImageWidth();

  // Compute effective container width for percentage-based image sizes.
  // If the image is inside a block with horizontal margins/padding (e.g.
  // <div style="margin: 1em 40%">), percentage widths like width:100%
  // should resolve against the container width, not the full viewport.
  int containerWidth = viewportWidth;
  if (currentTextBlock) {
    const int inset = currentTextBlock->getBlockStyle().totalHorizontalInset();
    if (inset > 0 && inset < viewportWidth) {
      containerWidth = viewportWidth - inset;
    }
  }

  if (hasCssHeight && hasCssWidth && dims.width > 0 && dims.height > 0) {
    // Both CSS height and width set: treat them as a bounding box and fit the
    // image within it preserving its own aspect ratio, the same as the
    // width-only/height-only branches below, rather than stretching to the
    // requested box. A stylesheet rule reused across images with different
    // intrinsic ratios (e.g. a template sized for a wide banner applied to a
    // roughly-square chapter-heading sketch) would otherwise visibly distort
    // the artwork.
    int boxHeight = static_cast<int>(imgStyle.imageHeight.toPixels(emSize, static_cast<float>(viewportHeight)) + 0.5f);
    int boxWidth = static_cast<int>(imgStyle.imageWidth.toPixels(emSize, static_cast<float>(containerWidth)) + 0.5f);
    if (boxHeight < 1) boxHeight = 1;
    if (boxWidth < 1) boxWidth = 1;
    if (boxWidth > containerWidth) boxWidth = containerWidth;
    if (boxHeight > viewportHeight) boxHeight = viewportHeight;

    const float scaleX = static_cast<float>(boxWidth) / dims.width;
    const float scaleY = static_cast<float>(boxHeight) / dims.height;
    const float scale = (scaleX < scaleY) ? scaleX : scaleY;
    displayWidth = static_cast<int>(dims.width * scale + 0.5f);
    displayHeight = static_cast<int>(dims.height * scale + 0.5f);
    if (displayWidth < 1) displayWidth = 1;
    if (displayHeight < 1) displayHeight = 1;
    // Rounding can push the result a pixel past the box; clamp to honor
    // the "fit within the box" contract exactly.
    if (displayWidth > boxWidth) displayWidth = boxWidth;
    if (displayHeight > boxHeight) displayHeight = boxHeight;
    LOG_DBG("EHP", "Display size from CSS height+width (aspect preserved): %dx%d", displayWidth, displayHeight);
  } else if (hasCssHeight && !hasCssWidth && dims.width > 0 && dims.height > 0) {
    // Use CSS height (resolve % against viewport height) and derive width from aspect ratio
    displayHeight = static_cast<int>(imgStyle.imageHeight.toPixels(emSize, static_cast<float>(viewportHeight)) + 0.5f);
    if (displayHeight < 1) displayHeight = 1;
    displayWidth = static_cast<int>(displayHeight * (static_cast<float>(dims.width) / dims.height) + 0.5f);
    if (displayHeight > viewportHeight) {
      displayHeight = viewportHeight;
      // Rescale width to preserve aspect ratio when height is clamped
      displayWidth = static_cast<int>(displayHeight * (static_cast<float>(dims.width) / dims.height) + 0.5f);
      if (displayWidth < 1) displayWidth = 1;
    }
    if (displayWidth > containerWidth) {
      displayWidth = containerWidth;
      // Rescale height to preserve aspect ratio when width is clamped
      displayHeight = static_cast<int>(displayWidth * (static_cast<float>(dims.height) / dims.width) + 0.5f);
      if (displayHeight < 1) displayHeight = 1;
    }
    if (displayWidth < 1) displayWidth = 1;
    LOG_DBG("EHP", "Display size from CSS height: %dx%d", displayWidth, displayHeight);
  } else if (hasCssWidth && !hasCssHeight && dims.width > 0 && dims.height > 0) {
    // Use CSS width (resolve % against container width) and derive height from aspect ratio
    displayWidth = static_cast<int>(imgStyle.imageWidth.toPixels(emSize, static_cast<float>(containerWidth)) + 0.5f);
    if (displayWidth > containerWidth) displayWidth = containerWidth;
    if (displayWidth < 1) displayWidth = 1;
    displayHeight = static_cast<int>(displayWidth * (static_cast<float>(dims.height) / dims.width) + 0.5f);
    if (displayHeight > viewportHeight) {
      displayHeight = viewportHeight;
      // Rescale width to preserve aspect ratio when height is clamped
      displayWidth = static_cast<int>(displayHeight * (static_cast<float>(dims.width) / dims.height) + 0.5f);
      if (displayWidth < 1) displayWidth = 1;
    }
    if (displayHeight < 1) displayHeight = 1;
    LOG_DBG("EHP", "Display size from CSS width: %dx%d", displayWidth, displayHeight);
  } else {
    // Scale to fit container while maintaining aspect ratio
    int maxWidth = containerWidth;
    int maxHeight = viewportHeight;
    float scaleX = (dims.width > maxWidth) ? (float)maxWidth / dims.width : 1.0f;
    float scaleY = (dims.height > maxHeight) ? (float)maxHeight / dims.height : 1.0f;
    float scale = (scaleX < scaleY) ? scaleX : scaleY;
    if (scale > 1.0f) scale = 1.0f;

    displayWidth = (int)(dims.width * scale);
    displayHeight = (int)(dims.height * scale);
    LOG_DBG("EHP", "Display size: %dx%d (scale %.2f)", displayWidth, displayHeight, scale);
  }
}

void ChapterHtmlSlimParser::placeInlineImage(const std::string& cachedImagePath, const std::string& resolvedPath,
                                             const int displayWidth, const int displayHeight, int16_t imageMarginTop) {
  if (pendingForcedBreak) {
    pendingForcedBreak = false;
    breakPage();
  }
  if (!currentPage) {
    currentPage.reset(new (std::nothrow) Page());
    if (!currentPage) {
      contentLost("page for inline image");
      return;
    }
    currentPageNextY = 0;
  }
  // Does not fit under what is already on the page: carry it to the next one.
  if (currentPageNextY + imageMarginTop + displayHeight > viewportHeight && !currentPage->elements.empty()) {
    maybeEmitOpenBoxForPageBreak();
    completePageFn(std::move(currentPage), xpathParagraphIndex, xpathListItemIndex, currentPageVisibleOffset);
    completedPageCount++;
    currentPage.reset(new (std::nothrow) Page());
    if (!currentPage) {
      contentLost("page for inline image");
      return;
    }
    currentPageNextY = 0;
    currentPageVisibleOffsetSet = false;
    imageMarginTop = 0;
  }
  currentPageNextY += imageMarginTop;
  auto inlineBlock = makeUniqueNoThrow<ImageBlock>(cachedImagePath, resolvedPath, static_cast<int16_t>(displayWidth),
                                                   static_cast<int16_t>(displayHeight));
  if (!inlineBlock) {
    contentLost("inline image block");
    return;
  }
  const int inlineX = std::max(0, (viewportWidth - displayWidth) / 2);
  auto inlineImage = makeUniqueNoThrow<PageImage>(std::move(inlineBlock), static_cast<int16_t>(inlineX),
                                                  static_cast<int16_t>(currentPageNextY));
  if (!inlineImage) {
    contentLost("inline page image");
    return;
  }
  currentPage->elements.push_back(std::move(inlineImage));
  setCurrentPageVisibleOffset(reader_.textOffset());
  flushPendingAnchorsToPage(static_cast<uint16_t>(completedPageCount));
  // The container's bottom margin is applied when it closes -- after a caption, which
  // must sit right under the image.
  currentPageNextY += displayHeight;
  if (currentTextBlock && currentTextBlock->isEmpty()) {
    BlockStyle resetStyle;
    resetStyle.alignment = (paragraphAlignment == static_cast<uint8_t>(CssTextAlign::None))
                               ? CssTextAlign::Justify
                               : static_cast<CssTextAlign>(paragraphAlignment);
    resetStyle.noGuideline = currentTextBlock->getBlockStyle().noGuideline;
    currentTextBlock->setBlockStyle(resetStyle);
  }
}

void ChapterHtmlSlimParser::placePageImage(const std::string& cachedImagePath, const std::string& resolvedPath,
                                           const ImageDimensions& dims, const int displayHeight,
                                           int16_t imageMarginTop) {
  // Images get their own dedicated page. Complete the current page
  // if it already has content, then start a fresh page for the image.
  if (currentPage && !currentPage->elements.empty()) {
    maybeEmitOpenBoxForPageBreak();
    completePageFn(std::move(currentPage), xpathParagraphIndex, xpathListItemIndex, currentPageVisibleOffset);
    completedPageCount++;
  }
  currentPage.reset(new (std::nothrow) Page());
  if (!currentPage) {
    contentLost("image page");
    return;
  }
  currentPageNextY = 0;
  currentPageVisibleOffsetSet = false;

  // Rotate when the image aspect doesn't match the viewport, so it fills the screen (the
  // user tilts the device to view it). Natural dims are stored deliberately: only
  // ImageBlock::render() knows the rotated frame, and it fits + centres there.
  //
  // This was disabled for one commit (0d4d1aa0) because render() did NOT implement
  // rotation -- it bounds-checked the natural dims against the upright screen and drew
  // nothing at all. Re-enabled now that it does. If a wide image ever goes blank
  // again, check render()'s rotated branch before touching this one.
  const bool viewportIsPortrait = viewportHeight > viewportWidth;
  const bool imageIsLandscape = dims.width > dims.height;
  // A standalone page (no book) keeps its pictures upright: its viewport is a box on
  // the screen, so the rotated frame's margin would shrink them to a stamp.
  const bool rotateImage =
      epub != nullptr && dims.width > 0 && dims.height > 0 && (viewportIsPortrait == imageIsLandscape);

  // Apply top margin from container block. Clamp it so the image never
  // overflows the page bottom: a full-viewport-height image leaves no room
  // for the margin, and the break above only fires on non-empty pages, so a
  // fresh page would otherwise place the image at y=marginTop and run
  // marginTop pixels past viewportHeight. A large bottom reserve (status
  // bar / big screen margin) absorbs that overflow silently, but with a
  // thin reserve it crosses the physical screen edge and fails
  // ImageBlock::render's bounds check, dropping the image entirely.
  if (currentPageNextY + imageMarginTop + displayHeight > viewportHeight) {
    const int room = viewportHeight - displayHeight - currentPageNextY;
    imageMarginTop = static_cast<int16_t>(room > 0 ? room : 0);
  }
  currentPageNextY += imageMarginTop;

  // nothrow: a bare new aborts on OOM under -fno-exceptions, and images arrive
  // mid-parse when the heap is at its most loaded, so this must fail soft into
  // the null-check below. Unique ownership since upstream #3518 -- PageImage
  // takes the block outright.
  std::unique_ptr<ImageBlock> imageBlock;
  int xPos = 0;
  int yPos = 0;
  if (rotateImage) {
    // Store natural dims; render() fits and centres them in the rotated frame.
    imageBlock = makeUniqueNoThrow<ImageBlock>(cachedImagePath, resolvedPath, static_cast<int16_t>(dims.width),
                                               static_cast<int16_t>(dims.height));
    if (imageBlock) {
      const int reserve =
          std::max(renderer.getScreenWidth() - viewportWidth, renderer.getScreenHeight() - viewportHeight);
      imageBlock->setRotated(true, static_cast<int16_t>(reserve));
    }
  } else {
    // Scale to fit the full viewport, preserving aspect ratio.
    // Don't upscale small images beyond their natural size.
    const float sx = static_cast<float>(viewportWidth) / dims.width;
    const float sy = static_cast<float>(viewportHeight) / dims.height;
    float s = std::min(sx, sy);
    if (s > 1.0f) s = 1.0f;
    int fitW = static_cast<int>(dims.width * s + 0.5f);
    int fitH = static_cast<int>(dims.height * s + 0.5f);
    if (fitW < 1) fitW = 1;
    if (fitH < 1) fitH = 1;
    imageBlock = makeUniqueNoThrow<ImageBlock>(cachedImagePath, resolvedPath, static_cast<int16_t>(fitW),
                                               static_cast<int16_t>(fitH));
    xPos = (viewportWidth - fitW) / 2;
    yPos = (viewportHeight - fitH) / 2;
    if (yPos < 0) yPos = 0;
  }
  if (!imageBlock) {
    contentLost("image block");
    return;
  }
  auto pageImage =
      makeUniqueNoThrow<PageImage>(std::move(imageBlock), static_cast<int16_t>(xPos), static_cast<int16_t>(yPos));
  if (!pageImage) {
    contentLost("page image");
    return;
  }
  currentPage->elements.push_back(std::move(pageImage));
  setCurrentPageVisibleOffset(reader_.textOffset());
  flushPendingAnchorsToPage(static_cast<uint16_t>(completedPageCount));

  // Complete the image's dedicated page; start fresh for following text.
  maybeEmitOpenBoxForPageBreak();
  completePageFn(std::move(currentPage), xpathParagraphIndex, xpathListItemIndex, currentPageVisibleOffset);
  completedPageCount++;
  currentPage.reset(new (std::nothrow) Page());
  if (!currentPage) {
    contentLost("page after image");
    return;
  }
  currentPageNextY = 0;
  currentPageVisibleOffsetSet = false;

  // Reset any empty text block's accumulated vertical spacing.
  if (currentTextBlock && currentTextBlock->isEmpty()) {
    BlockStyle resetStyle;
    resetStyle.alignment = (paragraphAlignment == static_cast<uint8_t>(CssTextAlign::None))
                               ? CssTextAlign::Justify
                               : static_cast<CssTextAlign>(paragraphAlignment);
    resetStyle.noGuideline = currentTextBlock->getBlockStyle().noGuideline;
    currentTextBlock->setBlockStyle(resetStyle);
  }
}

bool ChapterHtmlSlimParser::placeImage(const std::string& src, const CssStyle& cssStyle) {
  // Resolve the image path relative to the HTML file
  std::string resolvedPath = FsHelpers::normalisePath(FsHelpers::decodeUriEscapes(contentBase + src));

  if (!ImageDecoderFactory::isFormatSupported(resolvedPath)) return false;
  // Create a unique filename for the cached image
  std::string ext;
  size_t extPos = resolvedPath.rfind('.');
  if (extPos != std::string::npos) {
    ext = resolvedPath.substr(extPos);
  }
  std::string cachedImagePath = imageBasePath + std::to_string(imageCounter++) + ext;

  // Probe the dimensions from the entry's first bytes (early-aborted
  // inflate, a few KB) instead of extracting the whole image now —
  // extraction is deferred to the first render of the page (see
  // ImageBlock's lazy extractor). This is what keeps first-open of an
  // image-heavy chapter from stalling for seconds per image.
  ImageDimensions dims = {0, 0};
  bool gotDimensions = false;
  // A standalone page (e.g. a dictionary entry) has no book: its images are plain files next
  // to it, used in place, never extracted or removed.
  const bool standalone = epub == nullptr;
  if (standalone) {
    cachedImagePath = resolvedPath;
    gotDimensions = readStandaloneImageSize(resolvedPath, dims);
  } else {
    gotDimensions = readBookImageSize(resolvedPath, cachedImagePath, dims);
  }

  if (!gotDimensions) {
    LOG_ERR("EHP", "Failed to get image dimensions");
    // A card's image is used in place: it is the deck's own file, not an extracted copy.
    if (!standalone) Storage.remove(cachedImagePath.c_str());
    return false;
  }
  LOG_DBG("EHP", "Image dimensions: %dx%d", dims.width, dims.height);

  int displayWidth = 0;
  int displayHeight = 0;
  fitImage(cssStyle, dims, displayWidth, displayHeight);

  // Flush any pending text block so it appears before the image
  if (partWordBufferIndex > 0) {
    flushPartWordBuffer();
  }
  if (currentTextBlock && !currentTextBlock->isEmpty()) {
    const BlockStyle parentBlockStyle = currentTextBlock->getBlockStyle();
    startNewTextBlock(parentBlockStyle);
  }
  takeTocPageBreak();

  // Apply vertical margins from the container to the image.
  // Top margin lives on the empty text block (deposited via vertical merge
  // in startNewTextBlock). Bottom margin was stripped by withoutBottom() for
  // deferred application at element close, so read it from the stack.
  int16_t imageMarginTop = 0;
  int16_t imageMarginBottom = 0;
  if (currentTextBlock && currentTextBlock->isEmpty()) {
    const auto& bs = currentTextBlock->getBlockStyle();
    imageMarginTop = bs.topInset();
    if (blockStyleStack.size() > 1) {
      imageMarginBottom = blockStyleStack.back().bottomInset();
    }
  }

  (void)imageMarginBottom;

  // An image that does not fill the page flows with the text: placed at the current
  // position at its layout size, upright, and followed by more text on the same page.
  // Only one that fills the page in either dimension gets a page of its own below.
  // Never enlarged past its own pixels, as on its own page: a stylesheet's width:100%
  // would otherwise make every small figure "fill" the page.
  if (dims.width > 0 && dims.height > 0 && displayWidth > dims.width) {
    displayHeight = static_cast<int>(static_cast<int64_t>(displayHeight) * dims.width / displayWidth);
    displayWidth = dims.width;
  }
  if (dims.width > 0 && dims.height > 0 && displayWidth > 0 && displayHeight > 0 &&
      !ImageBlock::fillsPage(displayWidth, displayHeight, viewportWidth, viewportHeight)) {
    placeInlineImage(cachedImagePath, resolvedPath, displayWidth, displayHeight, imageMarginTop);
  } else {
    placePageImage(cachedImagePath, resolvedPath, dims, displayHeight, imageMarginTop);
  }
  return true;
}

void ChapterHtmlSlimParser::startImage(const char** atts, const TagAttributes& tag, const CssStyle& cssStyle) {
  const char* source = parser_rules::imageSource(atts);
  std::string src = source ? source : "";
  const char* altAttr = parser_rules::attribute(atts, "alt");
  std::string alt = altAttr ? altAttr : "";

  const size_t fragmentPos = src.find('#');
  if (fragmentPos != std::string::npos) {
    src.resize(fragmentPos);
  }

  // imageRendering: 0=display, 1=placeholder (alt text only), 2=suppress entirely
  if (imageRendering == 2) {
    skipElement();
    return;
  }

  // Skip image if CSS display:none
  if (isImageHidden(tag)) {
    skipElement();
    return;
  }

  // Gaiji: a tiny inline image standing in for a rare glyph mid-sentence.
  // Emitting it through the image path would end the paragraph around it;
  // append replacement text to the current word instead (see
  // gaijiReplacementText for the alt/filename/geta-mark order).
  if (parser_rules::isGaiji(atts)) {
    lineHasPrint = true;
    const std::string repl = gaijiReplacementText(src, alt);
    for (const char c : repl) {
      if (partWordBufferIndex < MAX_WORD_SIZE) {
        partWordBuffer[partWordBufferIndex++] = c;
      }
    }
    return;
  }

  if (!src.empty() && imageRendering != 1) {
    LOG_DBG("EHP", "Found image: src=%s", src.c_str());

    if (placeImage(src, cssStyle)) return;
  }

  // Fallback to alt text if image processing fails
  if (!alt.empty()) {
    showImageAltText(std::move(alt));
    return;
  }

  // No alt text, skip
  skipElement();
}

void ChapterHtmlSlimParser::flushWordBeforeInline() {
  if (partWordBufferIndex > 0) {
    flushPartWordBuffer();
    nextWordContinues = true;
  }
}

void ChapterHtmlSlimParser::resetRubyCompound() {
  rubyElemBase.clear();
  rubyElemRuby.clear();
  rubyElemRunCount = 0;
}

// Text after a hidden <rt> is a base of its own. Without any, both <rt> annotate the same base.
void ChapterHtmlSlimParser::skipHiddenRubyBase() {
  if (rubyHiddenBaseEnd <= rubyStartWordIndex || rubyHiddenBaseEnd >= static_cast<int>(currentTextBlock->size()))
    return;
  rubyStartWordIndex = rubyHiddenBaseEnd;
  resetRubyCompound();  // the skipped base has no reading here
}

bool ChapterHtmlSlimParser::startRubyTag(const char* name, const char** atts) {
  if (strcmp(name, "ruby") == 0) {
    // <ruby> is an inline element: a base that follows text with no whitespace between them
    // continues the same visual word, exactly like <b>/<i> handling in closeElement().
    flushWordBeforeInline();
    if (pendingInlineSpace > 0) emitInlineSpace(reader_.textOffset());  // not part of the base text
    inRuby = true;
    rubyDropped = generatedRubyHidden && parser_rules::hasClass(atts, ruby::GENERATED_CLASS);
    rubyStartWordIndex = currentTextBlock ? static_cast<int>(currentTextBlock->size()) : 0;
    rubyHiddenBaseEnd = -1;
    resetRubyCompound();
    rubyTextBuffer.clear();
    return true;
  }
  if (strcmp(name, "rt") == 0) {
    if (partWordBufferIndex > 0) {
      flushPartWordBuffer();
    }
    collectingRubyText = true;
    return true;
  }
  return false;
}

bool ChapterHtmlSlimParser::startInternalLink(const char** atts, const CssStyle& cssStyle) {
  const char* href = parser_rules::attribute(atts, "href");

  bool isInternalLink = epub_link::isInternal(href);

  // Special case: javascript:void(0) links with data attributes
  // Example: <a href="javascript:void(0)"
  // data-xyz="{&quot;name&quot;:&quot;OPS/ch2.xhtml&quot;,&quot;frag&quot;:&quot;id46&quot;}">
  if (href && strncmp(href, "javascript:", 11) == 0) {
    isInternalLink = false;
    // TODO: Parse data-* attributes to extract actual href
  }

  if (!isInternalLink) return false;

  // Footnote indices are block-relative, so linked rows use ordinary flow.
  if (table.isOpen() && table.inCell() && !tableRowStacked) {
    fallbackTableRowToStacked();
  }

  flushWordBeforeInline();
  noteLink.open(atts, !lineHasPrint);
  insideFootnoteLink = true;
  footnoteLinkDepth = reader_.depth();
  currentFootnote.reference = ++currentReference;
  currentReferencePlaced = false;
  currentFootnoteLinkId = currentTextBlock ? currentTextBlock->addLinkTarget(href, currentReference) : 0;
  currentFootnote.href.assign(href, strnlen(href, FOOTNOTE_HREF_LEN - 1));
  currentFootnote.number[0] = '\0';
  currentFootnoteLinkTextLen = 0;

  // Apply underline style to visually indicate the link.
  StyleStackEntry entry;
  entry.depth = reader_.depth();
  entry.hasTextDecoration = true;
  entry.textDecoration = CssTextDecoration::Underline;
  // Carry the link's own resolved CSS bits too: footnote references are typically made
  // superscript via a class on the <a> itself (.apnb { vertical-align: 70% }) -- the early
  // return below otherwise skips the generic inline-CSS path entirely and the reference
  // rendered as a full-size digit on the baseline.
  applyVerticalAlignToEntry(entry, cssStyle);
  if (cssStyle.hasFontWeight()) {
    entry.hasBold = true;
    entry.bold = cssStyle.fontWeight == CssFontWeight::Bold;
  }
  if (cssStyle.hasFontStyle()) {
    entry.hasItalic = true;
    entry.italic = cssStyle.fontStyle == CssFontStyle::Italic;
  }
  applyDirectionToEntry(entry, cssStyle);
  applyTextTransformToEntry(entry, cssStyle);
  applyFontVariantToEntry(entry, cssStyle);
  inlineStyleStack.push_back(entry);
  updateEffectiveInlineStyle();

  // Skip CSS resolution — we already handled styling for this <a> tag
  return true;
}

BlockStyle ChapterHtmlSlimParser::blockStyleFor(const CssStyle& cssStyle, const float emSize,
                                                const CssTextAlign alignment, const int baseFontId) const {
  BlockStyle style = BlockStyle::fromCssStyle(cssStyle, emSize, alignment, viewportWidth, honorBookInsets, baseFontId);
  // A block in an inherited publisher font that sets no font of its own is drawn in that font.
  if (style.fontId == 0 && baseFontId != fontId) style.fontId = baseFontId;
  return style;
}

void ChapterHtmlSlimParser::openBorderBox(const char* name, const std::string& classAttr, const CssStyle& cssStyle,
                                          const BlockStyle& ownStyle) {
  // Defer every block border until its content is placed. This keeps top/bottom pairs together
  // across page breaks and lets bottom-only heading/worksheet rules render at all.
  if (openBoxCount < MAX_OPEN_BOXES && cssStyle.hasBorder() && cssStyle.borderEdgeMask() != 0 &&
      isHeaderOrBlock(name) && table.depth() == 0) {
    // Text running straight into the box ("Intro<div class=box>") belongs before it, not in it.
    if (partWordBufferIndex > 0) flushPartWordBuffer();
    flushPendingBlockLayout();
    // Adjacent CSS vertical margins collapse. For an empty worksheet paragraph, advancing by the
    // sum makes each ruled row roughly twice as tall as the publisher intended.
    const int emptySpacing = std::max(ownStyle.topInset(), ownStyle.bottomInset());
    const auto emptyAdvance = static_cast<int16_t>(
        std::clamp(emptySpacing, std::max(1, renderer.getLineHeight(fontId) / 2), static_cast<int>(viewportHeight)));
    openBox(reader_.depth(), cssStyle, emptyAdvance, ownStyle);
    LOG_DBG("EHP", "border open: <%s class=%s> edges=0x%02x style=%u width=%u level=%u", name, classAttr.c_str(),
            cssStyle.borderEdgeMask(), static_cast<unsigned>(cssStyle.borderLineStyle()), cssStyle.borderLineWidth(),
            openBoxCount);
  }
}

void ChapterHtmlSlimParser::startHorizontalRule(const CssStyle& cssStyle, const float emSize) {
  auto hrBlockStyle =
      BlockStyle::fromCssStyle(cssStyle, emSize, CssTextAlign::Left, viewportWidth, honorBookInsets, fontId);
  if (!embeddedStyle) {
    hrBlockStyle.marginLeft = 0;
    hrBlockStyle.marginRight = 0;
    hrBlockStyle.marginTop = 0;
    hrBlockStyle.marginBottom = 0;
    hrBlockStyle.paddingLeft = 0;
    hrBlockStyle.paddingRight = 0;
    hrBlockStyle.paddingTop = 0;
    hrBlockStyle.paddingBottom = 0;
    hrBlockStyle.textIndentDefined = false;
    hrBlockStyle.textIndent = 0;
  }
  emitHorizontalRule(hrBlockStyle);
}

// A heading is not justified: a few large words would stand far apart. Without an alignment of its own, right-to-left
// text goes to the right.
static void unjustify(BlockStyle& style) {
  if (style.alignment != CssTextAlign::Justify) return;
  style.alignment = CssTextAlign::Left;
  style.textAlignDefined = false;
}

float ChapterHtmlSlimParser::blockEmSize(const CssStyle& cssStyle) const {
  const int blockFontId = cssBlockFontId(cssStyle, fontId);
  return static_cast<float>(renderer.getFontAscenderSize(blockFontId != 0 ? blockFontId : fontId));
}

BlockStyle ChapterHtmlSlimParser::pushBlockStyle(const CssStyle& cssStyle, const BlockStyle& ownStyle) {
  auto accumulated = blockStyleStack.back().getCombinedBlockStyle(ownStyle, BlockStyle::CombineAxis::Horizontal);
  if (preserveWhitespaceActive()) {
    // Preformatted text is laid out as written: no justification, no first-line indent.
    accumulated.alignment = CssTextAlign::Left;
    accumulated.textIndent = 0;
    accumulated.textIndentDefined = true;
  }
  if (headingDepth != INT_MAX) {
    // The book aligns its headings, whatever the reader's alignment is.
    if (cssStyle.hasTextAlign()) {
      accumulated.alignment = cssStyle.textAlign;
      accumulated.textAlignDefined = true;
    }
    unjustify(accumulated);
  }
  fitStyleInsideBox(accumulated);
  blockStyleStack.push_back(accumulated);
  return accumulated;
}

void ChapterHtmlSlimParser::startOwnLines(const CssStyle& cssStyle) {
  if (partWordBufferIndex > 0) flushPartWordBuffer();
  ignoreBreakAfterText();
  BlockStyle ownStyle = blockStyleFor(cssStyle, blockEmSize(cssStyle), static_cast<CssTextAlign>(paragraphAlignment),
                                      blockBaseFontId(cssStyle));
  ownStyle.fontId = 0;                                      // its font is set on its words, as for every inline element
  ownStyle.pageBreaks = blockStyleStack.back().pageBreaks;  // it is a part of the block around it
  startNewTextBlock(pushBlockStyle(cssStyle, ownStyle).withoutBottom());
  ownLinesDepths[ownLinesCount++] = reader_.depth();
}

void ChapterHtmlSlimParser::ignoreBreakAfterText() {
  if (!breakEndedText || !currentTextBlock || !currentTextBlock->isEmpty()) return;
  BlockStyle style = currentTextBlock->getBlockStyle();
  style.fromBrElement = false;
  currentTextBlock->setBlockStyle(style);
}

void ChapterHtmlSlimParser::closeOwnLines() {
  if (currentTextBlock) {
    currentTextBlock->setBlockStyle(currentTextBlock->getBlockStyle().addBottom(blockStyleStack.back()));
  }
  blockStyleStack.pop_back();
  ownLinesCount--;
  // The new line waits for its text: at the end of the paragraph there is none, and the paragraph's own bottom margin
  // belongs below this line.
  ownLinesEnded = true;
  pendingInlineSpace = 0;  // it was at the end of the line
  updateEffectiveInlineStyle();
}

void ChapterHtmlSlimParser::continueAfterOwnLines() {
  if (!ownLinesEnded) return;
  ignoreBreakAfterText();
  BlockStyle style = blockStyleStack.back().withoutTop().withoutBottom();
  // Not the paragraph's first line, which alone has the book's indent.
  if (currentTextBlock && !currentTextBlock->isEmpty() && style.textIndentDefined) style.textIndent = 0;
  // The space of the elements that opened since belongs to the new line.
  const uint8_t spaces = pendingInlineSpace;
  pendingInlineSpace = 0;
  startNewTextBlock(style);
  pendingInlineSpace = spaces;
  for (int i = 0; i < inlineSpaceCount; ++i) {
    if (!inlineSpaces[i].block) inlineSpaces[i].block = currentTextBlock.get();
  }
}

void ChapterHtmlSlimParser::startHeading(const CssStyle& cssStyle, const float emSize, const int baseFontId) {
  // Text running straight into a block ("text<h3>…") is still in the part-word
  // buffer; flush it into the block it belongs to before that block is replaced.
  if (partWordBufferIndex > 0) {
    flushPartWordBuffer();
  }
  currentCssStyle = cssStyle;
  // HTML headings default to left alignment. The former hard-coded Center made every h2/h3
  // ignore the publisher unless it repeated `text-align:left`, which is why the comparison
  // book's inline-block headings floated in the middle of the page.
  const auto headingAlignment = paragraphAlignment == static_cast<uint8_t>(CssTextAlign::None)
                                    ? CssTextAlign::Left
                                    : static_cast<CssTextAlign>(paragraphAlignment);
  auto headerBlockStyle = blockStyleFor(cssStyle, emSize, headingAlignment, baseFontId);
  headerBlockStyle.textAlignDefined = true;
  if (embeddedStyle && cssStyle.hasTextAlign()) {
    headerBlockStyle.alignment = cssStyle.textAlign;
  }
  headerBlockStyle.noGuideline = true;
  headingDepth = std::min(headingDepth, reader_.depth());
  auto accumulated =
      blockStyleStack.back().getCombinedBlockStyle(headerBlockStyle, BlockStyle::CombineAxis::Horizontal);
  unjustify(accumulated);
  fitStyleInsideBox(accumulated);
  blockStyleStack.push_back(accumulated);
  startNewTextBlock(accumulated.withoutBottom());
  currentBlockIsHeading = true;
  pushBlockFontScaleEntry(cssStyle, baseFontId);
  // AFTER startNewTextBlock: that call flushes the PREVIOUS block, which must stay on the page
  // it was already on. The break is spent by the first block laid out from here on.
  if (cssStyle.pageBreakBefore() == CssPageBreak::Always && !forcedBreakTaken) pendingForcedBreak = true;
  forcedBreakTaken = false;
  pushBlockWeightEntry(cssStyle, true);
  updateEffectiveInlineStyle();
}

static std::optional<CssListStyleType> ownListType(const CssStyle& cssStyle) {
  return cssStyle.hasListStyleType() ? std::optional(cssStyle.listStyleType) : std::nullopt;
}

void ChapterHtmlSlimParser::addListMarker(const CssStyle& cssStyle, const char* value) {
  if (!currentTextBlock) return;
  const ListMarker marker = listMarkers.nextItem(ownListType(cssStyle), value)
                                .forFont(renderer, currentTextBlock->getBlockStyle().resolveFontId(fontId));
  if (marker.visible()) {
    char text[ListMarker::TEXT_SIZE];
    marker.format(text);
    if (marker.isLetterOrNumber()) strcat(text, ".");
    if (marker.isCjk()) strcat(text, "\xe3\x80\x81");  // 、
    // Markers are not part of the book's text: anchor them at the current visible offset.
    currentTextBlock->addWord(text, EpdFontFamily::REGULAR, false, false, 0, reader_.textOffset());
  }
  listItemBulletOnly = true;
}

void ChapterHtmlSlimParser::startLineBreak() {
  if (partWordBufferIndex > 0) {
    // flush word preceding <br/> to currentTextBlock before calling startNewTextBlock
    flushPartWordBuffer();
  }
  // A <br> after text is a line break: start the next block with the container's
  // vertical margins stripped, matching browsers, which never apply paragraph
  // margins at a <br>. This is what keeps <br>-per-paragraph books (common CJK
  // web-novel formatting) from re-adding container spacing at every paragraph
  // and collapsing page capacity.
  // A <br> on an empty block (consecutive <br>s, or a standalone <br> between
  // blocks) is a scene-break separator: keep the container margins so deposited
  // vertical spacing survives. Either way the block is tagged so that if it
  // stays empty, startNewTextBlock injects a full line-height gap when the next
  // block opens; once text follows the tag is inert.
  // Style comes from the block style stack, not the current block, so a closed
  // element's style can't leak through (#2679).
  const bool afterText = currentTextBlock && !currentTextBlock->isEmpty();
  if (afterText || !currentTextBlock || !currentTextBlock->getBlockStyle().fromBrElement) breakEndedText = afterText;
  BlockStyle brStyle = blockStyleStack.back();
  if (afterText) {
    brStyle = brStyle.withoutTop().withoutBottom();
  }
  brStyle.fromBrElement = true;
  startNewTextBlock(brStyle);
}

void ChapterHtmlSlimParser::startBlock(const char* name, const TagAttributes& tag, const CssStyle& cssStyle,
                                       const BlockStyle& ownStyle, const int baseFontId) {
  // Flush pending text before the new block, as startHeading() and startLineBreak() do.
  if (partWordBufferIndex > 0) {
    flushPartWordBuffer();
  }
  currentCssStyle = cssStyle;
  startNewTextBlock(pushBlockStyle(cssStyle, ownStyle).withoutBottom());
  // On the block itself, never on the style stack: a drop cap belongs to this one
  // paragraph, and the stack is what every nested and sibling block inherits from.
  applyDropCap(name, tag.classAttr);
  pushBlockFontScaleEntry(cssStyle, baseFontId);
  pushBlockWeightEntry(cssStyle, false);
  // Raised only once the previous block has been flushed, as in startHeading().
  if (cssStyle.pageBreakBefore() == CssPageBreak::Always && !forcedBreakTaken) {
    pendingForcedBreak = true;
  }
  forcedBreakTaken = false;
  updateEffectiveInlineStyle();

  // The block CSS of a list (margins, page breaks) went through the same stack as any other container's.
  const bool ordered = strcmp(name, "ol") == 0;
  if (ordered || strcmp(name, "ul") == 0) {
    listMarkers.open(reader_.depth(), ordered, ownListType(cssStyle), tag.listStart);
  }

  if (strcmp(name, "li") == 0) {
    addListMarker(cssStyle, tag.listValue);
  }
}

void ChapterHtmlSlimParser::startBold(const CssStyle& cssStyle) {
  flushWordBeforeInline();
  boldUntilDepth = std::min(boldUntilDepth, reader_.depth());
  // Push inline style entry for bold tag
  StyleStackEntry entry;
  entry.depth = reader_.depth();
  entry.hasBold = true;
  entry.bold = true;
  if (cssStyle.hasFontStyle()) {
    entry.hasItalic = true;
    entry.italic = cssStyle.fontStyle == CssFontStyle::Italic;
  }
  applyTextDecorationToEntry(entry, cssStyle);
  applyDirectionToEntry(entry, cssStyle);
  applyTextTransformToEntry(entry, cssStyle);
  applyFontVariantToEntry(entry, cssStyle);
  inlineStyleStack.push_back(entry);
  updateEffectiveInlineStyle();
}

void ChapterHtmlSlimParser::startItalic(const CssStyle& cssStyle) {
  flushWordBeforeInline();
  italicUntilDepth = std::min(italicUntilDepth, reader_.depth());
  // Push inline style entry for italic tag
  StyleStackEntry entry;
  entry.depth = reader_.depth();
  entry.hasItalic = true;
  entry.italic = true;
  if (cssStyle.hasFontWeight()) {
    entry.hasBold = true;
    entry.bold = cssStyle.fontWeight == CssFontWeight::Bold;
  }
  applyTextDecorationToEntry(entry, cssStyle);
  applyDirectionToEntry(entry, cssStyle);
  applyTextTransformToEntry(entry, cssStyle);
  applyFontVariantToEntry(entry, cssStyle);
  inlineStyleStack.push_back(entry);
  updateEffectiveInlineStyle();
}

void ChapterHtmlSlimParser::startSupSub(const char* name, const CssStyle& cssStyle) {
  flushWordBeforeInline();
  StyleStackEntry entry;
  entry.depth = reader_.depth();
  if (strcmp(name, "sup") == 0) {
    entry.hasSup = true;
    entry.sup = true;
  } else {
    entry.hasSub = true;
    entry.sub = true;
  }
  // The tag's own CSS: `sup { font-style: italic }` etc. must survive like on any inline
  // element. font-size is deliberately NOT forwarded -- sup/sub already render at 50% scale.
  if (cssStyle.hasFontWeight()) {
    entry.hasBold = true;
    entry.bold = cssStyle.fontWeight == CssFontWeight::Bold;
  }
  if (cssStyle.hasFontStyle()) {
    entry.hasItalic = true;
    entry.italic = cssStyle.fontStyle == CssFontStyle::Italic;
  }
  applyTextDecorationToEntry(entry, cssStyle);
  applyDirectionToEntry(entry, cssStyle);
  applyTextTransformToEntry(entry, cssStyle);
  applyFontVariantToEntry(entry, cssStyle);
  inlineStyleStack.push_back(entry);
  updateEffectiveInlineStyle();
}

void ChapterHtmlSlimParser::applyFontSizeToEntry(StyleStackEntry& entry, const CssStyle& cssStyle) const {
  if (!cssStyle.hasFontSize() || !(cssFontSizeScale(cssStyle) > 0.0f)) return;
  entry.hasFontId = true;
  // em and % compound through the nearest sized inline ancestor (0.8em inside 0.8em is
  // 0.64 of the body); rem, pt and px are relative to the reader's body size. The ladder
  // snaps the result to a resident 12/14/16/18pt size; 0 = no distinct size resident (or
  // an SD-card base font) -> the block font is kept.
  float parentScale = 1.0f;
  if (cssFontSizeIsParentRelative(cssStyle)) {
    for (auto it = inlineStyleStack.rbegin(); it != inlineStyleStack.rend(); ++it) {
      if (it->hasFontId) {
        parentScale = it->fontScale;
        break;
      }
    }
  }
  entry.fontScale = parentScale * cssFontSizeScale(cssStyle);
  // A publisher font is resident at one size: its spans scale it, as the block's size does.
  const uint8_t familySlot = bookfonts::slotForFontId(inheritedFamilyFontId());
  const int32_t scaleTag = fontScaleTagForScale(entry.fontScale);
  entry.fontIdOverride = familySlot != 0
                             ? (scaleTag != 0 ? TextBlock::familyScaleTag(familySlot, static_cast<uint16_t>(-scaleTag))
                                              : inheritedFamilyFontId())
                             : fontIdForScale(entry.fontScale, fontId);
  if (entry.fontIdOverride == 0) {
    // No resident size can serve the ask: the reader font is a single-size SD-card font
    // with no ladder, or the nearest step IS the base. Scale the block font's bitmap
    // instead, so `<small>` really is small rather than silently rendering at body size.
    entry.fontIdOverride = fontScaleTagForScale(entry.fontScale);
  }
}

void ChapterHtmlSlimParser::applyFontFamilyToEntry(StyleStackEntry& entry, const CssStyle& cssStyle) const {
  // <html>/<body> name the book's font through the family scopes, which blocks inherit; as a
  // word font it would also override the font a heading inside sets for itself.
  if (!cssStyle.hasFontFamily() || entry.setsParagraphDirection) return;
  // A publisher font keeps the span's size (its own or an inherited one) as a scale of it.
  const int familyFontId = inheritedFamilyFontId();
  float sizeScale = entry.hasFontId ? entry.fontScale : 1.0f;
  if (!entry.hasFontId) {
    for (auto it = inlineStyleStack.rbegin(); it != inlineStyleStack.rend(); ++it) {
      if (it->hasFontId) {
        sizeScale = it->fontScale;
        break;
      }
    }
  }
  const uint8_t familySlot = bookfonts::slotForFontId(familyFontId);
  const int32_t scaleTag = familySlot != 0 ? fontScaleTagForScale(sizeScale) : 0;
  entry.hasFontId = true;
  entry.fontIdOverride = scaleTag != 0       ? TextBlock::familyScaleTag(familySlot, static_cast<uint16_t>(-scaleTag))
                         : familyFontId != 0 ? familyFontId
                                             : fontId;
  entry.fontScale = scaleTag != 0 ? sizeScale : 1.0f;
}

void ChapterHtmlSlimParser::startStyledInline(const char* name, const CssStyle& cssStyle) {
  // Handle span and other inline elements for CSS styling.
  const bool inheritedTableTextAlign = table.isOpen() && cssStyle.hasTextAlign();
  const bool styled = cssStyle.hasFontWeight() || cssStyle.hasFontStyle() || cssStyle.hasTextDecoration() ||
                      cssStyle.hasDirection() || cssStyle.hasVerticalAlign() || cssStyle.hasTextEmphasis() ||
                      cssStyle.hasFontVariant() || cssStyle.hasTextTransform() || cssStyle.hasFontSize() ||
                      (cssStyle.hasFontFamily() && bookfonts::isBookFont(inheritedFamilyFontId())) ||
                      (cssStyle.hasFontFamily() && currentTextBlock &&
                       bookfonts::isBookFont(currentTextBlock->getBlockStyle().fontId)) ||
                      inheritedTableTextAlign;
  if (!styled) return;

  // Before the flush below, which would make an empty block look non-empty.
  applyInlineDropCap(cssStyle);
  flushWordBeforeInline();
  StyleStackEntry entry;
  entry.depth = reader_.depth();
  if (cssStyle.hasFontWeight()) {
    entry.hasBold = true;
    entry.bold = cssStyle.fontWeight == CssFontWeight::Bold;
  }
  if (cssStyle.hasFontStyle()) {
    entry.hasItalic = true;
    entry.italic = cssStyle.fontStyle == CssFontStyle::Italic;
  }
  applyTextDecorationToEntry(entry, cssStyle);
  applyDirectionToEntry(entry, cssStyle);
  applyTextTransformToEntry(entry, cssStyle);
  entry.setsParagraphDirection = strcmp(name, "html") == 0 || strcmp(name, "body") == 0;
  if (inheritedTableTextAlign) {
    entry.hasTextAlign = true;
    entry.textAlign = cssStyle.textAlign;
  }
  applyVerticalAlignToEntry(entry, cssStyle);
  if (cssStyle.hasTextEmphasis()) {
    entry.hasEmphasis = true;
    entry.emphasis = cssStyle.textEmphasis;
  }
  applyFontVariantToEntry(entry, cssStyle);
  applyFontSizeToEntry(entry, cssStyle);
  applyFontFamilyToEntry(entry, cssStyle);
  inlineStyleStack.push_back(entry);
  updateEffectiveInlineStyle();
}

void ChapterHtmlSlimParser::startInlineTag(const char* name, const CssStyle& cssStyle) {
  if (matches(name, UNDERLINE_TAGS, std::size(UNDERLINE_TAGS))) {
    flushWordBeforeInline();
    pushDecorationStyleEntry(CssTextDecoration::Underline, cssStyle);
  } else if (matches(name, LINETHROUGH_TAGS, std::size(LINETHROUGH_TAGS))) {
    flushWordBeforeInline();
    pushDecorationStyleEntry(CssTextDecoration::LineThrough, cssStyle);
  } else if (parser_rules::isTagIn(name, parser_rules::BOLD_TAGS)) {
    startBold(cssStyle);
  } else if (parser_rules::isTagIn(name, parser_rules::ITALIC_TAGS)) {
    startItalic(cssStyle);
  } else if (strcmp(name, "sup") == 0 || strcmp(name, "sub") == 0) {
    startSupSub(name, cssStyle);
  } else {
    startStyledInline(name, cssStyle);
  }
}

void ChapterHtmlSlimParser::startContentTag(const char* name, const TagAttributes& tag, const CssStyle& cssStyle) {
  // CSS em inside a block resolves against that block's OWN font size, so an element with a
  // font-size gets its margins/padding/indent measured in the larger em too.
  const int baseFontId = blockBaseFontId(cssStyle);
  const float emSize = blockEmSize(cssStyle);
  const BlockStyle userAlignmentBlockStyle =
      blockStyleFor(cssStyle, emSize, static_cast<CssTextAlign>(paragraphAlignment), baseFontId);

  openBorderBox(name, tag.classAttr, cssStyle, userAlignmentBlockStyle);

  if (strcmp(name, "hr") == 0) {
    startHorizontalRule(cssStyle, emSize);
  } else if (matches(name, HEADER_TAGS, std::size(HEADER_TAGS))) {
    startHeading(cssStyle, emSize, baseFontId);
  } else if (strcmp(name, "br") == 0) {
    startLineBreak();
  } else if (matches(name, BLOCK_TAGS, std::size(BLOCK_TAGS))) {
    startBlock(name, tag, cssStyle, userAlignmentBlockStyle, baseFontId);
  } else {
    startInlineTag(name, cssStyle);
  }
}

void ChapterHtmlSlimParser::countXPathElement(const char* name) {
  if (strcmp(name, "p") == 0) xpathParagraphIndex++;
  if (strcmp(name, "li") == 0) xpathListItemIndex++;
}

void ChapterHtmlSlimParser::passElement(const char* name, const char** atts, const bool insideLeftOut) {
  if (insideLeftOut) return;
  styles.open(name);  // closeElement() pops it
  countXPathElement(name);
  readTagAttributes(name, atts);  // for its id
}

bool ChapterHtmlSlimParser::openElement(const char* name, const char** atts) {
  leaveOutContent = false;
  startTag(name, atts);
  return !leaveOutContent;
}

void ChapterHtmlSlimParser::startTag(const char* name, const char** atts) {
  // Open this element on the CSS ancestor chain first: closeElement() pops it whatever happens here.
  styles.open(name);
  countXPathElement(name);

  const TagAttributes tag = readTagAttributes(name, atts);

  // The chain entry for this element was pushed with its tag only; its classes are known
  // now, and a descendant selector needs them for the elements nested inside it.
  styles.setClasses(tag.classAttr);

  // Compute CSS style for this element early so display:none can short-circuit
  // before tag-specific branches emit any content or metadata.
  CssStyle cssStyle = resolveTagStyle(name, tag);

  openInheritedScopes(name, cssStyle);
  applyHtmlAttributes(tag, cssStyle);

  // Skip elements with display:none before all fast paths (tables, links, etc.).
  if (cssStyle.hasDisplay() && cssStyle.display == CssDisplay::None) {
    if (inRuby && currentTextBlock && strcmp(name, "rt") == 0) {
      flushWordBeforeInline();
      skipHiddenRubyBase();
      rubyHiddenBaseEnd = static_cast<int>(currentTextBlock->size());
    }
    skipElement();
    return;
  }

  if (startTableTag(name, atts, cssStyle)) return;

  if (cssStyle.isDisplayBlock() && parser_rules::canHaveOwnLines(name) && !table.isOpen() && !inRuby &&
      ownLinesCount < MAX_OWN_LINES) {
    startOwnLines(cssStyle);
  } else if (ownLinesEnded && (strcmp(name, "br") == 0 || strcmp(name, "hr") == 0 || strcmp(name, "ruby") == 0 ||
                               parser_rules::isTagIn(name, parser_rules::IMAGE_TAGS) ||
                               epub_link::isInternal(parser_rules::attribute(atts, "href")))) {
    // These need the line now. Other elements can be empty: text() starts it.
    continueAfterOwnLines();
  }

  if (atts != nullptr && parser_rules::isTagIn(name, parser_rules::IMAGE_TAGS)) {
    startImage(atts, tag, cssStyle);
    return;
  }

  if (startRubyTag(name, atts)) return;

  // Detect internal <a href="..."> links (footnotes, cross-references)
  // Note: <aside epub:type="footnote"> elements are rendered as normal content
  // without special handling. Links pointing to them are collected as footnotes.
  if (strcmp(name, "a") != 0 || !startInternalLink(atts, cssStyle)) startContentTag(name, tag, cssStyle);

  if (parser_rules::canHaveInlineSpace(name) && !hasOwnLines() && !table.isOpen() && !inRuby) {
    openInlineSpace(name, tag, cssStyle);
  }
}

void ChapterHtmlSlimParser::text(const std::string_view text, const uint32_t offset, const bool counted) {
  const char* const s = text.data();
  const int len = static_cast<int>(text.size());
  // Nested content needs an enclosing bounded cell collector.
  if (table.depth() > 1 && !table.inCell()) {
    return;
  }

  // Collect ruby text instead of normal word processing.
  if (collectingRubyText) {
    rubyTextBuffer.append(s, len);
    return;
  }

  if (table.depth() == 1 && !table.inCell()) {
    bool onlyWhitespace = true;
    for (int i = 0; i < len; ++i) {
      if (!isHtmlSpace(s[i])) {
        onlyWhitespace = false;
        break;
      }
    }
    if (onlyWhitespace) {
      return;
    }
  }

  // Recreate flow storage for valid text (for example a caption) after a row.
  if (!currentTextBlock) {
    const BlockStyle flowStyle = blockStyleStack.empty() ? BlockStyle() : blockStyleStack.back().withoutBottom();
    currentTextBlock =
        makeUniqueNoThrow<ParsedText>(hyphenationEnabled, focusReadingEnabled, flowStyle, paragraphIndentSpaces);
    if (!currentTextBlock) {
      contentLost("text block for character data");
      return;
    }
    wordsExtractedInBlock = 0;
  }

  if (ownLinesEnded && !std::all_of(text.begin(), text.end(), isHtmlSpace)) continueAfterOwnLines();

  lineHasPrint = lineHasPrint || epub_link::printsText(text);

  // Collect footnote link display text (for the number label).
  if (insideFootnoteLink) {
    noteLink.addText(s, len, effectiveSup);
    currentFootnoteLinkTextLen = epub_link::appendLabel(currentFootnote.number, currentFootnoteLinkTextLen, s, len);
  }

  uint32_t nextCodepointOffset = offset;
  for (int i = 0; i < len; i++) {
    const uint32_t codepointOffset = nextCodepointOffset;
    if (counted && (static_cast<uint8_t>(s[i]) & 0xC0) != 0x80) {
      nextCodepointOffset++;
    }

    if (isHtmlSpace(s[i]) && preserveWhitespaceActive()) {
      if (partWordBufferIndex > 0) {
        flushPartWordBuffer();
      }
      if (s[i] == '\n' && preJustOpened) {
        preSpaceRun = 0;
        preJustOpened = false;
      } else if (s[i] == '\n' && table.isOpen()) {
        // In a table a line end is a space, as under pre-line: a line break would end the cell.
        preSpaceRun = static_cast<uint8_t>(std::min(255, preSpaceRun + 1));
      } else if (s[i] == '\n') {
        preSpaceRun = 0;
        preservedLineBreak();
      } else if (s[i] == '\t') {
        preSpaceRun = static_cast<uint8_t>(std::min(255, preSpaceRun + 4));
      } else if (s[i] == ' ') {
        preSpaceRun = static_cast<uint8_t>(std::min(255, preSpaceRun + 1));
      }
      continue;
    }
    if (preSpaceRun > 0) emitPreservedSpaces(codepointOffset);
    if (const int width = wideSpaceAt(text.substr(i)); width > 0) {
      // Not every font has these characters, and a line can end in a wide gap.
      if (counted) stampPendingAnchorOffsets(codepointOffset);
      flushWordBeforeInline();
      const int blockFontId = currentTextBlock ? currentTextBlock->getBlockStyle().resolveFontId(fontId) : fontId;
      addInlineSpace(std::max(1, spacesFor(width * renderer.getFontAscenderSize(blockFontId) / 8.0f)));
      pendingSpaceIsText = true;
      preJustOpened = false;
      i += 2;
      continue;
    }
    if (pendingInlineSpace > 0 && !isHtmlSpace(s[i])) {
      if (partWordBufferIndex > 0) flushWordBeforeInline();
      emitInlineSpace(codepointOffset);
    }
    preJustOpened = false;

    // In a table a pre-line line end is a space, as in the vertical reader: a line break would end the cell.
    if (s[i] == '\n' && whiteSpaceActive() == CssWhiteSpace::PreLine && !table.isOpen()) {
      if (partWordBufferIndex > 0) flushPartWordBuffer();
      nextWordContinues = false;
      preservedLineBreak();
      continue;
    }

    if (isHtmlSpace(s[i])) {
      // Currently looking at whitespace, if there's anything in the partWordBuffer, flush it
      if (partWordBufferIndex > 0) {
        flushPartWordBuffer();
      }
      // Whitespace is a real word boundary — reset continuation state
      nextWordContinues = false;
      // Skip the whitespace char
      continue;
    }

    // Detect U+00A0 (non-breaking space, UTF-8: 0xC2 0xA0) or
    //        U+202F (narrow no-break space, UTF-8: 0xE2 0x80 0xAF).
    //
    // Both are rendered as a visible space but must never allow a line break around them.
    // We split the no-break space into its own word token and link the surrounding words
    // with continuation flags so the layout engine treats them as an indivisible group.
    //
    // Example: "200&#xA0;Quadratkilometer" or "200&#x202F;Quadratkilometer"
    //   Input bytes:  "200\xC2\xA0Quadratkilometer"  (or 0xE2 0x80 0xAF for U+202F)
    //   Tokens produced:
    //     [0] "200"               continues=false
    //     [1] " "                 continues=true   (attaches to "200", no gap)
    //     [2] "Quadratkilometer"  continues=true   (attaches to " ", no gap)
    //
    //   The continuation flags prevent the line-breaker from inserting a line break
    //   between "200" and "Quadratkilometer". However, "Quadratkilometer" is now a
    //   standalone word for hyphenation purposes, so Liang patterns can produce
    //   "200 Quadrat-" / "kilometer" instead of the unusable "200" / "Quadratkilometer".
    if (static_cast<uint8_t>(s[i]) == 0xC2 && i + 1 < len && static_cast<uint8_t>(s[i + 1]) == 0xA0) {
      if (partWordBufferIndex > 0) {
        flushPartWordBuffer();
      }

      partWordBuffer[0] = ' ';
      partWordBuffer[1] = '\0';
      partWordBufferIndex = 1;
      partWordVisibleOffset = codepointOffset;
      if (counted) stampPendingAnchorOffsets(codepointOffset);
      nextWordContinues = true;  // Attach space to previous word (no break).
      flushPartWordBuffer();

      nextWordContinues = true;  // Next real word attaches to this space (no break).

      i++;  // Skip the second byte (0xA0)
      continue;
    }

    // U+202F (narrow no-break space) — identical logic to U+00A0 above.
    if (static_cast<uint8_t>(s[i]) == 0xE2 && i + 2 < len && static_cast<uint8_t>(s[i + 1]) == 0x80 &&
        static_cast<uint8_t>(s[i + 2]) == 0xAF) {
      if (partWordBufferIndex > 0) {
        flushPartWordBuffer();
      }

      partWordBuffer[0] = ' ';
      partWordBuffer[1] = '\0';
      partWordBufferIndex = 1;
      partWordVisibleOffset = codepointOffset;
      if (counted) stampPendingAnchorOffsets(codepointOffset);
      nextWordContinues = true;
      flushPartWordBuffer();

      nextWordContinues = true;

      i += 2;  // Skip the remaining two bytes (0x80 0xAF)
      continue;
    }

    // Skip Zero Width No-Break Space / BOM (U+FEFF) = 0xEF 0xBB 0xBF
    const char FEFF_BYTE_1 = static_cast<char>(0xEF);
    const char FEFF_BYTE_2 = static_cast<char>(0xBB);
    const char FEFF_BYTE_3 = static_cast<char>(0xBF);

    if (s[i] == FEFF_BYTE_1) {
      // Check if the next two bytes complete the 3-byte sequence
      if ((i + 2 < len) && (s[i + 1] == FEFF_BYTE_2) && (s[i + 2] == FEFF_BYTE_3)) {
        // Sequence 0xEF 0xBB 0xBF found!
        i += 2;    // Skip the next two bytes
        continue;  // Move to the next iteration
      }
    }

    // If we're about to run out of space, then cut the word off and start a new one.
    // For CJK text (no spaces), this is the primary word-breaking mechanism.
    // We must avoid splitting multi-byte UTF-8 sequences across word boundaries,
    // otherwise the trailing bytes become orphaned continuation bytes that the
    // decoder can't interpret.
    if (partWordBufferIndex >= MAX_WORD_SIZE) {
      int safeLen = utf8SafeTruncateBuffer(partWordBuffer, partWordBufferIndex);

      if (safeLen < partWordBufferIndex && safeLen > 0) {
        // Incomplete UTF-8 sequence at the end — save it before flushing
        int overflow = partWordBufferIndex - safeLen;
        uint32_t overflowVisibleOffset = partWordVisibleOffset;
        const unsigned char* offsetPtr = reinterpret_cast<const unsigned char*>(partWordBuffer);
        const unsigned char* const safeEnd = offsetPtr + safeLen;
        while (offsetPtr < safeEnd) {
          utf8NextCodepoint(&offsetPtr);
          overflowVisibleOffset++;
        }
        char saved[4];
        for (int j = 0; j < overflow; j++) {
          saved[j] = partWordBuffer[safeLen + j];
        }
        partWordBufferIndex = safeLen;
        flushPartWordBuffer();
        nextWordContinues = true;
        for (int j = 0; j < overflow; j++) {
          partWordBuffer[j] = saved[j];
        }
        partWordBufferIndex = overflow;
        partWordVisibleOffset = overflowVisibleOffset;
      } else {
        flushPartWordBuffer();
        nextWordContinues = true;
      }
    }

    if (counted) stampPendingAnchorOffsets(codepointOffset);
    if (partWordBufferIndex == 0) {
      partWordVisibleOffset = codepointOffset;
    }
    partWordBuffer[partWordBufferIndex++] = s[i];
  }

  // Block creation failed (OOM): nothing to soft-flush.
  if (!currentTextBlock) {
    return;
  }

  softFlushIfLong("block");
}

void ChapterHtmlSlimParser::closeElement(const char* name, const bool leftOut) {
  if (fontFamilyScopeCount > 0 && fontFamilyScopes[fontFamilyScopeCount - 1].pathDepth == styles.depth()) {
    fontFamilyScopeCount--;
  }

  if (whitespaceScopeCount > 0 && whitespaceScopes[whitespaceScopeCount - 1].pathDepth == styles.depth()) {
    whitespaceScopeCount--;
    preSpaceRun = 0;
    preJustOpened = false;
  }

  // Before the early returns below, so that every element leaves the chain.
  styles.close();

  // Ruby text: </rt> distributes ruby to base words, </ruby> resets ruby state. Hidden ones take the
  // common path below, which closes their styles.
  if (!leftOut && strcmp(name, "rt") == 0) {
    collectingRubyText = false;
    if (inRuby && currentTextBlock) {
      const int currentWordCount = static_cast<int>(currentTextBlock->size());
      skipHiddenRubyBase();
      const int baseWordCount = currentWordCount - rubyStartWordIndex;
      std::string cleanRuby = trimAndNormalize(rubyTextBuffer);
      if (!cleanRuby.empty()) {
        if (baseWordCount > 0) {
          if (!rubyDropped) {
            currentTextBlock->setRubyGroupAt(rubyStartWordIndex, baseWordCount, cleanRuby);
          }
          // Harvest for the per-book furigana glossary: the base is every word this <rt>
          // was just attached to (a group ruby can span several).
          std::string base;
          for (int w = rubyStartWordIndex; w < currentWordCount; w++) {
            base += currentTextBlock->wordAt(static_cast<size_t>(w));
          }
          if (!base.empty()) {
            RubyGlossary::collect(rubyHarvest, base, cleanRuby);
            rubyElemBase += base;
            rubyElemRuby += cleanRuby;
            rubyElemRunCount++;
          }
          rubyStartWordIndex = currentWordCount;
        } else if (rubyStartWordIndex > 0 && !rubyDropped) {
          int leaderIdx = rubyStartWordIndex - 1;
          while (leaderIdx >= 0 && (currentTextBlock->getWordStyleAt(leaderIdx) & EpdFontFamily::RUBY_CONTINUE) != 0) {
            leaderIdx--;
          }
          if (leaderIdx >= 0) {
            std::string prevRuby = currentTextBlock->getRubyTextAt(leaderIdx);
            currentTextBlock->setRubyForWordAt(leaderIdx, prevRuby + cleanRuby);
          }
        }
      }
    }
    rubyTextBuffer.clear();
    // Inline close: the next base (e.g. 字 in <ruby>漢<rt>かん</rt>字<rt>じ</rt></ruby>) joins the
    // preceding one with no space. Whitespace in the source resets this in text().
    if (currentTextBlock && !currentTextBlock->isEmpty()) {
      nextWordContinues = true;
    }
    return;
  }
  if (!leftOut && strcmp(name, "ruby") == 0 && inRuby) {
    // Mono-ruby element (per-kanji <rt>s): also record the compound as one pair, so
    // 林檎/りんご is found even though the book annotated 林/りん and 檎/ご.
    if (rubyElemRunCount >= 2) {
      RubyGlossary::collect(rubyHarvest, rubyElemBase, rubyElemRuby);
    }
    resetRubyCompound();
    inRuby = false;
    rubyDropped = false;
    rubyStartWordIndex = -1;
    rubyTextBuffer.clear();
    // Inline close: text following </ruby> joins the annotated base with no space.
    if (currentTextBlock && !currentTextBlock->isEmpty()) {
      nextWordContinues = true;
    }
    return;
  }
  // When a style ends here, the text before the tag is flushed with it first.
  const bool willPopStyleStack = !inlineStyleStack.empty() && inlineStyleStack.back().depth == reader_.depth();
  const bool willClearBold = boldUntilDepth == reader_.depth();
  const bool willClearItalic = italicUntilDepth == reader_.depth();

  const bool styleWillChange = willPopStyleStack || willClearBold || willClearItalic;
  const bool headerOrBlockTag = isHeaderOrBlock(name);
  const bool tableStructuralTag = TableStructure::isPart(name);

  if (!leftOut && table.depth() > 1 && TableStructure::isTable(name)) {
    if (partWordBufferIndex > 0) {
      flushPartWordBuffer();
    }
    nextWordContinues = false;
    table.closeTable();
    LOG_DBG("EHP", "nested table flattened into enclosing cell");
    return;
  }

  if (!leftOut && table.isOpen() && table.inCell() && headerOrBlockTag) {
    if (partWordBufferIndex > 0) {
      flushPartWordBuffer();
    }
    nextWordContinues = false;
    return;
  }

  // Flush buffer with current style BEFORE any style changes
  if (partWordBufferIndex > 0) {
    // Flush if style will change OR if we're closing a block/structural element
    const bool isInlineTag = !headerOrBlockTag && !tableStructuralTag &&
                             !parser_rules::isTagIn(name, parser_rules::IMAGE_TAGS) && reader_.depth() != 0;
    // A ruby base wrapped in a styleless inline element (Calibre writes
    // <ruby><span class="xhtml_rb">心臓</span><rt>ハート</rt></ruby> for <rb>) would otherwise
    // never be flushed: `span` is in none of the tag lists below, and with no CSS rule behind
    // its class it pushes no style, so styleWillChange is false. The base then never becomes a
    // word, and the </rt> handler sees baseWordCount == 0 and hangs the annotation on the
    // PRECEDING word instead -- or drops it when the ruby opens a paragraph. Flushing here ends
    // the base at its own closing tag, which is where it ends visually too.
    const bool closingRubyBase = inRuby && !collectingRubyText;
    const bool shouldFlush = closingRubyBase || styleWillChange || headerOrBlockTag || hasOwnLines() ||
                             parser_rules::isTagIn(name, parser_rules::BOLD_TAGS) ||
                             parser_rules::isTagIn(name, parser_rules::ITALIC_TAGS) ||
                             matches(name, UNDERLINE_TAGS, std::size(UNDERLINE_TAGS)) ||
                             matches(name, LINETHROUGH_TAGS, std::size(LINETHROUGH_TAGS)) || tableStructuralTag ||
                             parser_rules::isTagIn(name, parser_rules::IMAGE_TAGS) || reader_.depth() == 0;

    if (shouldFlush) {
      flushPartWordBuffer();
      // If closing an inline element, the next word fragment continues the same visual word
      if (isInlineTag) {
        nextWordContinues = true;
      }
    }
  }

  // Closing the boxed block: lay out its trailing text and draw the rect.
  if (openBoxCount > 0 && reader_.depth() == openBoxes[openBoxCount - 1].depth) {
    closeBoxBlock();
  }

  if (strcmp(name, "ol") == 0 || strcmp(name, "ul") == 0) {
    listMarkers.close(reader_.depth());
  }

  // Closing a footnote link — create entry from collected text and href
  if (insideFootnoteLink && reader_.depth() == footnoteLinkDepth) {
    epub_link::trimLabel(currentFootnote.number);
    if (currentTextBlock && noteLink.isNote(currentFootnote.href, currentFootnote.number)) {
      currentTextBlock->markNoteLink(currentFootnoteLinkId);
    }
    if (noteLink.isWayBack(currentFootnote.href, currentFootnote.number)) lineHasPrint = false;
    if (currentReferencePlaced) {
      completePlacedFootnote();
    } else if (currentFootnote.number[0] != '\0' && !currentFootnote.href.empty()) {
      pendingFootnotes.push_back(currentFootnote);
    }
    insideFootnoteLink = false;
    currentFootnoteLinkId = 0;
  }

  if (!leftOut && table.depth() == 1 && TableStructure::isCell(name)) {
    closeTableCell();
    nextWordContinues = false;
    // The cell's CSS was made current at <td>/<th>; td/th are not block tags, so the generic
    // block close below never resets it -- do it here or it leaks into the next cell's prefix.
    currentCssStyle.reset();
    updateEffectiveInlineStyle();
  }

  if (!leftOut && table.depth() == 1 && TableStructure::isRow(name)) {
    finishTableRow();
    nextWordContinues = false;
  }

  if (!leftOut && table.depth() == 1 && TableStructure::isTable(name)) {
    finishTableRow();
    if (currentTextBlock && !currentTextBlock->isEmpty()) {
      makePages();
    }
    discardTextBlock();
    table.closeTable();
    tableRowStacked = false;
    tableCellTextBytes = 0;
    tableBorderSpec = 0;
    tableRowCells.clear();
    nextWordContinues = false;
    currentCssStyle.reset();
    updateEffectiveInlineStyle();

    const BlockStyle flowStyle = blockStyleStack.empty() ? BlockStyle() : blockStyleStack.back().withoutBottom();
    currentTextBlock =
        makeUniqueNoThrow<ParsedText>(hyphenationEnabled, focusReadingEnabled, flowStyle, paragraphIndentSpaces);
    if (!currentTextBlock) {
      contentLost("text block after table");
    }
    wordsExtractedInBlock = 0;
  }

  // Leaving bold tag
  if (boldUntilDepth == reader_.depth()) {
    boldUntilDepth = INT_MAX;
  }

  // Leaving heading: the block opened after it hyphenates again
  if (headingDepth == reader_.depth()) {
    headingDepth = INT_MAX;
  }

  // Leaving italic tag
  if (italicUntilDepth == reader_.depth()) {
    italicUntilDepth = INT_MAX;
  }

  releaseInlineDropCapIfNotSingleLetter();

  // Pop every inline style entry this element pushed: inline elements (b, i, u, span, ...) and a
  // block's font-size scale and weight, which can share their depth with a table cell's text style.
  bool popped = false;
  while (!inlineStyleStack.empty() && inlineStyleStack.back().depth == reader_.depth()) {
    inlineStyleStack.pop_back();
    popped = true;
  }
  if (popped) updateEffectiveInlineStyle();

  closeInlineSpace();
  if (!leftOut && hasOwnLines()) closeOwnLines();

  // Clear block style when leaving header or block elements
  if (headerOrBlockTag && !leftOut) {
    currentCssStyle.reset();
    updateEffectiveInlineStyle();

    // br is self-closing and not a container — it doesn't push/pop the stack.
    if (strcmp(name, "br") != 0 && blockStyleStack.size() > 1) {
      // Apply closing element's bottom margin to the current text block so
      // container spacing appears after the element's content (on the last child),
      // not on the first child via the empty-block merge in startNewTextBlock.
      if (currentTextBlock) {
        const auto style = currentTextBlock->getBlockStyle();
        currentTextBlock->setBlockStyle(style.addBottom(blockStyleStack.back()));
      }
      // page-break-after: always on the element that is closing. Read from its OWN stack entry
      // (the accumulated style of this element, about to be popped) and raised as a one-shot,
      // so a container gets one break after its content rather than one per child block.
      const bool breakAfterElement =
          cssPageBreakGet(blockStyleStack.back().pageBreaks, CssPageBreakSlot::After) == CssPageBreak::Always;
      blockStyleStack.pop_back();
      // Start a new text block with the parent style to prevent subsequent bare text
      // from inheriting the closed block style (e.g. alignment or margins).
      // Vertical margins and paddings are stripped
      startNewTextBlock(blockStyleStack.back().withoutTop().withoutBottom());
      updateEffectiveInlineStyle();
      // After startNewTextBlock: it flushes this element's own last block, which belongs on the
      // page it is already on. The break applies to whatever comes next.
      if (breakAfterElement) pendingForcedBreak = true;
    }

    // </li> closes: if the bullet never got inline text (empty <li> or <li> with only
    // block children that were flushed), clear the flag so the next sibling doesn't
    // merge into this block.
    if (strcmp(name, "li") == 0) {
      listItemBulletOnly = false;
    }
  }
}

ChapterHtmlSlimParser::~ChapterHtmlSlimParser() { abortParse(); }

bool ChapterHtmlSlimParser::beginParse() {
  // Initialize block style stack with a root entry representing "no ancestor block elements".
  // The user's paragraph alignment is set as the default so child elements without explicit
  // text-align inherit it correctly through getCombinedBlockStyle.
  BlockStyle rootBlockStyle;
  rootBlockStyle.alignment = (this->paragraphAlignment == static_cast<uint8_t>(CssTextAlign::None))
                                 ? CssTextAlign::Justify
                                 : static_cast<CssTextAlign>(this->paragraphAlignment);
  blockStyleStack.clear();
  blockStyleStack.reserve(8);
  blockStyleStack.push_back(rootBlockStyle);

  listMarkers.clear();
  table.clear();
  tableRowStacked = false;
  tableCellTextBytes = 0;
  tableRowCells.clear();
  for (auto& lines : tableCellLines) {
    lines.clear();
  }
  tableLineVisibleOffsets.clear();

  auto paragraphAlignmentBlockStyle = BlockStyle();
  paragraphAlignmentBlockStyle.textAlignDefined = true;
  const auto align = rootBlockStyle.alignment;
  paragraphAlignmentBlockStyle.alignment = align;
  startNewTextBlock(paragraphAlignmentBlockStyle);

  if (!reader_.open(filepath)) return false;

  // Get file size to decide whether to show indexing popup.
  if (popupFn && reader_.totalBytes() >= MIN_SIZE_FOR_POPUP) {
    popupFn();
  }

  parseStartTime_ = millis();
  return true;
}

ChapterHtmlSlimParser::ParseStatus ChapterHtmlSlimParser::parseStep() {
  const ParseStatus status = reader_.step();
  // Checked before returning More: the caller may save the pages of this step.
  if ((status == ParseStatus::More || status == ParseStatus::Done) && hasLostContent()) {
    LOG_ERR("EHP", "Text layout dropped content (OOM); failing section build");
    return ParseStatus::OutOfMemory;
  }
  return status;
}

bool ChapterHtmlSlimParser::hasLostContent() const {
  return layoutOom || (currentTextBlock && currentTextBlock->hadDroppedWords());
}

void ChapterHtmlSlimParser::contentLost(const char* what) {
  LOG_ERR("EHP", "OOM: %s", what);
  layoutOom = true;
}

void ChapterHtmlSlimParser::discardTextBlock() {
  // A block whose only words were dropped is empty too.
  if (currentTextBlock && currentTextBlock->hadDroppedWords()) layoutOom = true;
  currentTextBlock.reset();
}

void ChapterHtmlSlimParser::abortParse() { reader_.close(); }

bool ChapterHtmlSlimParser::finishParse() {
  if (hasLostContent()) {
    LOG_ERR("EHP", "Text layout dropped content (OOM); failing section build");
    return false;
  }

  LOG_DBG("EHP", "Time to parse and build pages: %lu ms", millis() - parseStartTime_);
  reader_.close();

  // Process last page if there is still text
  if (currentTextBlock) {
    makePages();
    // Re-check: makePages() latches layoutOom for lines dropped DURING this
    // final layout, which the entry check above cannot have seen.
    if (layoutOom) {
      LOG_ERR("EHP", "Text layout dropped content (OOM); failing section build");
      return false;
    }
    if (currentPage && !currentPage->elements.empty()) {
      setCurrentPageVisibleOffset(reader_.textOffset());
      flushPendingAnchorsToPage(static_cast<uint16_t>(completedPageCount));
      completePageFn(std::move(currentPage), xpathParagraphIndex, xpathListItemIndex, currentPageVisibleOffset);
      completedPageCount++;
    }
    currentPage.reset();
    currentTextBlock.reset();
  }
  // Anchors behind the last text are on the last page.
  flushPendingAnchorsToPage(static_cast<uint16_t>(std::max(0, completedPageCount - 1)));

  return true;
}

bool ChapterHtmlSlimParser::parseAndBuildPages() {
  if (!beginParse()) {
    return false;
  }
  for (;;) {
    const ParseStatus status = parseStep();
    if (status == ParseStatus::Done) break;
    if (status != ParseStatus::More) {
      abortParse();
      return false;
    }
  }
  return finishParse();
}

void ChapterHtmlSlimParser::addFootnoteToPage(const FootnoteEntry& footnote) {
  currentPage->addFootnote(footnote.number, footnote.href.c_str(), footnote.reference);
  if (sectionFootnoteData.size() < MAX_LINKS_PER_CHAPTER) {
    sectionFootnoteData.push_back({static_cast<uint16_t>(completedPageCount), footnote});
  }
}

// A footnote goes to the page where its reference starts, with any earlier one still waiting.
void ChapterHtmlSlimParser::placeFootnotesUpTo(const uint16_t reference) {
  // A <br/>, a block or a flush inside the link lays out its first line before </a> queues the entry.
  if (insideFootnoteLink && !currentReferencePlaced && reference == currentReference) {
    FootnoteEntry open = currentFootnote;
    epub_link::trimLabel(open.number);
    if (open.number[0] != '\0') {
      pendingFootnotes.push_back(std::move(open));
      currentReferencePlaced = true;
    }
  }
  const auto footnote =
      std::find_if(pendingFootnotes.begin(), pendingFootnotes.end(),
                   [reference](const FootnoteEntry& pending) { return pending.reference == reference; });
  if (footnote == pendingFootnotes.end()) return;
  for (auto it = pendingFootnotes.begin(); it <= footnote; ++it) addFootnoteToPage(*it);
  pendingFootnotes.erase(pendingFootnotes.begin(), footnote + 1);
}

// Completes the label of an entry added before </a>. A page already written keeps the short one.
void ChapterHtmlSlimParser::completePlacedFootnote() {
  const auto complete = [this](FootnoteEntry& entry) {
    if (entry.reference == currentReference) memcpy(entry.number, currentFootnote.number, sizeof(entry.number));
  };
  if (currentPage && !currentPage->footnotes.empty()) complete(currentPage->footnotes.back());
  if (!sectionFootnoteData.empty()) complete(sectionFootnoteData.back().second);
}

void ChapterHtmlSlimParser::addLineToPage(std::unique_ptr<TextBlock> line, const uint32_t visibleOffset) {
  // Furigana renders ABOVE the line's ascender, so a ruby-carrying line needs extra leading or
  // the annotation overlaps the line above (and clips at the page top). That headroom goes into
  // the line's HEIGHT only -- deliberately not into its y.
  //
  // TextBlock::render() already shifts every word down by the same getRubyShift(ascender) before
  // drawing, which is what creates the room the ruby is then raised into. Adding it to y here as
  // well applied it twice: the line's text landed at nextY + 2*rubyExtra while the following line
  // sat at nextY + base + rubyExtra, so the gap collapsed to base - rubyExtra. Measured on device
  // as ~0.62 of normal leading, with descenders of the ruby line visibly colliding with the
  // ascenders of the next -- the long-standing "horizontal line spacing is too tight" report,
  // which only ever affected lines carrying furigana.
  // A block with a CSS font-size was measured and will be drawn with its own font, so its
  // leading has to come from that font too -- otherwise an 18pt heading gets 14pt of vertical
  // room and collides with the line below it.
  // A CSS line-height scales the leading that the block's font and the user's Line Spacing
  // setting produced (see cssLineHeightPercent: it is a clamped percentage OF that value, so
  // the user's setting stays inside the result). It is applied BEFORE the ruby headroom, which
  // is not part of the book's line box -- it is room the annotation needs above the ascender.
  // ...and none of it is needed when the annotation will not be drawn: with furigana off the
  // headroom is empty and the page reads looser than it should. Vertical tightens for the same
  // reason (VerticalSection keeps a second, narrower column-gap table).
  // TextBlock::render() drops its matching shift on the same condition.
  const int lineFontId = line->getBlockStyle().resolveFontId(fontId);
  const int rubyExtra = furiganaEnabled ? line->getRubyShift(renderer.getFontAscenderSize(lineFontId),
                                                             ruby::horizontalScale(renderer, lineFontId))
                                        : 0;
  // A word enlarged by an inline font-size (span) needs the line's advance to cover its taller
  // glyphs, or it collides with the next line. Only lines that actually carry per-word fonts
  // pay the scan; the base font for the leading stays the block's own.
  // Tracked as a HEIGHT, not as a font id: a word can be the block's own font drawn at a scale
  // (a lettrine, or any run a stylesheet sizes past the resident 12/14/16/18pt ladder), and a
  // scale tag is a negative marker rather than a font id. Resolving one as a font found nothing,
  // so the scan skipped exactly the words it exists for and the line kept the base font's advance.
  int tallest = renderer.getLineHeight(lineFontId, lineCompression);
  // Ink the line's glyphs actually occupy. Several of the built-in faces set advanceY SMALLER than
  // their own ascender + descender, so even a 100% line lets one line's descender meet the next
  // line's ascender, and a stylesheet asking for less (a display heading at 83%) drives them
  // through each other. No line is laid out shorter than this, whatever CSS and the reader's
  // line-spacing setting work out to: below it the glyphs overlap, which on a 1-bit panel reads as
  // broken rather than as tight typography.
  int inkFloor = renderer.getFontInkHeight(lineFontId);
  if (line->hasWordFonts()) {
    // A line made only of sized words (a block's own font-size drawn as a scale) takes their
    // leading alone, so a small note is set tight as well as a heading set loose.
    bool everyWordSized = line->wordCount() > 0;
    int wordsTallest = 0;
    int wordsInk = 0;
    for (uint16_t w = 0; w < line->wordCount(); ++w) {
      const int32_t wf = line->wordFontSlot(w);
      if (wf == 0 || wf == lineFontId) {
        everyWordSized = false;
        continue;
      }
      const int slotFont = TextBlock::fontOfSlot(wf);
      const int font = slotFont != 0 ? slotFont : lineFontId;
      const uint16_t scale = TextBlock::scaleOfSlot(wf);
      const int h = std::max(1, (renderer.getLineHeight(font, lineCompression) * scale + 128) / 256);
      const int ink = (renderer.getFontInkHeight(font) * scale + 128) / 256;
      wordsTallest = std::max(wordsTallest, h);
      wordsInk = std::max(wordsInk, ink);
    }
    tallest = everyWordSized ? wordsTallest : std::max(tallest, wordsTallest);
    inkFloor = everyWordSized ? wordsInk : std::max(inkFloor, wordsInk);
  }
  // Ink alone sets the line solid: the deepest descender meets the tallest ascender below it with
  // nothing between them, which on a bold heading reads as cramped even though nothing overlaps.
  // The built-in faces contribute no gap of their own (advanceY is at or under the ink), so the
  // floor carries one, as a fraction of the ink so it tracks the font and any word scale. Text
  // whose stylesheet already leaves room is above the floor and keeps its own leading.
  inkFloor += std::max(1, inkFloor / 12);
  const int leading = std::max(applyCssLineHeight(tallest, line->getBlockStyle().lineHeightPct), inkFloor);
  const int lineHeight = leading + rubyExtra;

  // Keep-together buffering (page-break-inside/after: avoid): hold the line instead of placing
  // it, so the block can still be moved to the next page as a unit. Buffering is abandoned the
  // moment the block cannot fit on a page by itself -- from there it is laid out and split
  // exactly as an unstyled block would be, which is what guarantees the layout still terminates.
  if (keepingBlockTogether) {
    if (keepBufferHeight + lineHeight <= viewportHeight && keepBuffer.size() < KEEP_MAX_LINES) {
      keepBufferHeight = static_cast<int16_t>(keepBufferHeight + lineHeight);
      keepBuffer.push_back({std::move(line), visibleOffset});
      return;
    }
    flushKeepBuffer();
  }

  if (!currentPage) {
    currentPage.reset(new (std::nothrow) Page());
    if (!currentPage) {
      contentLost("page for text");
      return;
    }
    currentPageNextY = 0;
    currentPageVisibleOffsetSet = false;
  }

  if (currentPageNextY + lineHeight > viewportHeight) {
    if (currentPage->elements.empty()) {
      // Nothing on this page to leave behind, so a boundary here would emit a BLANK page and put
      // the line at y = 0 on the next one regardless. Do that directly: drop the pending top
      // spacing (which is all that can push a line off an otherwise empty page, unless the line
      // is simply taller than the viewport) and keep the line here.
      currentPageNextY = 0;
    } else {
      const uint8_t carry = linesToCarry();
      if (canCarry(carry)) {
        breakPageCarryingLines(carry);
      } else {
        breakPage();
      }
      if (!currentPage) return;
    }
  }
  setCurrentPageVisibleOffset(visibleOffset);

  // First laid-out line inside an open box: its y anchors the box rect's top edge.
  for (uint8_t i = 0; i < openBoxCount; ++i) {
    if (!openBoxes[i].awaitingFirstLine) continue;
    openBoxes[i].startY = currentPageNextY;
    openBoxes[i].awaitingFirstLine = false;
  }

  wordsExtractedInBlock += line->wordCount();
  const size_t footnotesBefore = currentPage->footnotes.size();
  const size_t linksBefore = currentPage->links.size();
  const size_t elementsBefore = currentPage->elements.size();

  // Panel BEFORE the line: page elements render in insertion order, so the fill has to be pushed
  // first or it would paint over the text it is meant to sit behind.
  if (line->getBlockStyle().hasPanel()) {
    emitInvertedPanel(line->getBlockStyle(), static_cast<int16_t>(lineHeight));
  }

  // Apply horizontal left inset (margin + padding) as x position offset
  const int16_t xOffset = line->getBlockStyle().leftInset();
  const TextBlock::LinePlacement placed =
      line->linePlacement(renderer, fontId, xOffset, currentPageNextY, /*suppressRuby=*/!furiganaEnabled);
  const int linkBottom = placed.y + renderer.getLineHeight(lineFontId, lineCompression);
  for (const auto& link : line->takeLinkSpans()) {
    placeFootnotesUpTo(link.reference);
    int top = placed.y - link.topLift;
    // An enlarged link starts above the line's own text.
    for (uint16_t w = 0; w < line->wordCount(); ++w) {
      if (line->wordXpos(w) < link.x || line->wordXpos(w) >= link.x + link.width) continue;
      top = std::min<int>(top, line->wordPlacement(renderer, placed, w).top);
    }
    if (!currentPage->addLink(link.href, static_cast<int16_t>(xOffset + link.x), static_cast<int16_t>(top), link.width,
                              static_cast<int16_t>(linkBottom - top), link.note)) {
      LOG_DBG("EHP", "Dropped page link: %.48s", link.href);
    }
  }
  auto pageLine = makeUniqueNoThrow<PageLine>(std::move(line), xOffset, currentPageNextY);
  if (!pageLine) {
    contentLost("line");
    return;
  }
  currentPage->elements.push_back(std::move(pageLine));
  currentPageNextY += lineHeight;
  // Floor for the box's closing edge: it may be pulled up into trailing spacing, never into text.
  for (uint8_t i = 0; i < openBoxCount; ++i) {
    openBoxes[i].lastLineBottomY = std::max(openBoxes[i].lastLineBottomY, currentPageNextY);
  }

  const bool hasExtras = currentPage->footnotes.size() != footnotesBefore || currentPage->links.size() != linksBefore ||
                         currentPage->elements.size() != elementsBefore + 1;
  if (recentLineCount == MAX_CARRIED_LINES) {
    std::move(recentLines + 1, recentLines + MAX_CARRIED_LINES, recentLines);
    --recentLineCount;
  }
  recentLines[recentLineCount++] = {static_cast<int16_t>(lineHeight), visibleOffset, hasExtras};
  lastLineElementCount = currentPage->elements.size();
  if (paragraphLinesOnPage < UINT8_MAX) ++paragraphLinesOnPage;
}

void ChapterHtmlSlimParser::makePages(const bool includeLastLine) {
  if (!currentTextBlock) {
    LOG_ERR("EHP", "!! No text block to make pages for !!");
    return;
  }

  // A pending `page-break-before/after: always` lands here, ahead of the block's own top spacing
  // (a block that starts a page has no margin above it). It waits for a block with actual content
  // so the break cannot be spent on an empty wrapper and leave the real content mid-page.
  if (pendingForcedBreak && !currentTextBlock->isEmpty()) {
    pendingForcedBreak = false;
    breakPage();
  }

  if (!currentPage) {
    currentPage.reset(new (std::nothrow) Page());
    if (!currentPage) {
      contentLost("page for text");
      return;
    }
    currentPageNextY = 0;
    currentPageVisibleOffsetSet = false;
  }

  const BlockStyle& blockStyle = currentTextBlock->getBlockStyle();
  // Paragraph spacing follows the block's own font AND its own line-height, like its line
  // height does: a heading led at 0.83 gets a proportionally tighter half-line after it.
  const int lineHeight = applyCssLineHeight(renderer.getLineHeight(blockStyle.resolveFontId(fontId), lineCompression),
                                            blockStyle.lineHeightPct);
  // A long paragraph reaches here several times: once per soft flush (includeLastLine false) and
  // once when it closes. Only the first call opens the block, and only the last one closes it.
  const bool opensBlock = wordsExtractedInBlock == 0;
  // Apply top spacing before the paragraph (stored in pixels). Ahead of the layout rather than on
  // its first line, because the panel padding below reads the advanced position.
  if (opensBlock) {
    if (blockStyle.marginTop > 0) {
      currentPageNextY += blockStyle.marginTop;
    }
    if (blockStyle.paddingTop > 0) {
      currentPageNextY += blockStyle.paddingTop;
    }
  }

  // Calculate effective width accounting for horizontal margins/padding
  const int horizontalInset = blockStyle.totalHorizontalInset();
  const uint16_t effectiveWidth =
      (horizontalInset < viewportWidth) ? static_cast<uint16_t>(viewportWidth - horizontalInset) : viewportWidth;

  // Hand the block's top padding to its first panel line: currentPageNextY has already advanced
  // past it, so without this the panel would start below the padding it is meant to fill.
  if (blockStyle.hasPanel()) {
    if (opensBlock) pendingPanelTopPad = std::max<int16_t>(0, blockStyle.paddingTop);
    // Every call: a box placed by an earlier chunk may sit on a page that has since been written.
    lastPanelBox = nullptr;
  }

  // page-break-inside/after: avoid -- buffer the lines, then decide (see beginKeepTogether).
  // Only for a block laid out in one go: one long enough to be soft-flushed cannot be kept on a
  // page anyway, and its chunks must not each be treated as a block of their own.
  const bool keepTogether = opensBlock && includeLastLine;
  if (keepTogether) beginKeepTogether(blockStyle);

  if (opensBlock) {
    paragraphLinesOnPage = 0;
    paragraphHeadingLines = keepWithNextLines;
    keepWithNextLines = 0;
  }
  layoutParagraph = currentTextBlock.get();
  layoutParagraphHasDropCap = currentTextBlock->hasDropCapLines();
  currentTextBlock->setFillsLines(currentBlockIsHeading);
  currentTextBlock->layoutAndExtractLines(
      renderer, fontId, effectiveWidth,
      [this](std::unique_ptr<TextBlock> textBlock, const uint32_t offset) {
        addLineToPage(std::move(textBlock), offset);
      },
      includeLastLine, lineCompression, characterSpacing, wordSpacingPercent);
  layoutParagraph = nullptr;
  layoutParagraphHasDropCap = false;
  // Words missing before the layout, or lines missing from it. Kept here because the caller may
  // replace the block before parseStep() or finishParse() look at it.
  if (currentTextBlock->hadDroppedWords()) layoutOom = true;

  // Before the panel stitching below: the buffered lines are only placed now, and it is their
  // placement that sets lastPanelBox.
  if (keepTogether) finishKeepTogether();

  // ... and its bottom padding to the last one, which is only identifiable now the block is laid
  // out. The last line always sits on the still-open page (a page is completed on the NEXT line
  // that does not fit), so the box is still both alive and unwritten.
  if (blockStyle.hasPanel() && includeLastLine) {
    if (lastPanelBox && blockStyle.paddingBottom > 0) {
      lastPanelBox->extendHeight(std::min<int16_t>(
          blockStyle.paddingBottom, static_cast<int16_t>(std::max(0, viewportHeight - currentPageNextY))));
    }
    pendingPanelTopPad = 0;
    lastPanelBox = nullptr;
  }

  // A heading's lines wait at the page tail for the first line of the block after it.
  // So do the lines of a heading before it, or of its own parts.
  if (includeLastLine && currentBlockIsHeading) {
    const int lines = paragraphLinesOnPage + paragraphHeadingLines;
    keepWithNextLines = lines < MAX_CARRIED_LINES ? static_cast<uint8_t>(lines) : paragraphLinesOnPage;
  }

  // Trailing spacing and footnotes only apply when the block is finalized
  if (includeLastLine) {
    // Fallback: transfer any remaining pending footnotes to current page.
    // Normally addLineToPage handles this via the link spans, but this catches
    // a reference whose text got no span.
    if (!pendingFootnotes.empty() && currentPage) {
      for (const auto& pending : pendingFootnotes) addFootnoteToPage(pending);
      pendingFootnotes.clear();
    }

    // Apply bottom spacing after the paragraph (stored in pixels)
    if (blockStyle.marginBottom > 0) {
      currentPageNextY += blockStyle.marginBottom;
    }
    if (blockStyle.paddingBottom > 0) {
      currentPageNextY += blockStyle.paddingBottom;
    }

    // Extra paragraph spacing if enabled (default behavior)
    if (extraParagraphSpacing) {
      currentPageNextY += lineHeight / 2;
    }
  }
}

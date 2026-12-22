#include "ParsedText.h"

#include <BidiUtils.h>
#include <ComplexShaper.h>
#include <GfxRenderer.h>
#include <Logging.h>
#include <Memory.h>
#include <TextScan.h>
#include <Utf8.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <functional>
#include <limits>
#include <string_view>
#include <vector>

#include "CjkBreaks.h"
#include "RubyText.h"
#include "TokenBoundary.h"
#include "hyphenation/HyphenationCommon.h"
#include "hyphenation/Hyphenator.h"

constexpr int MAX_COST = std::numeric_limits<int>::max();

namespace {

// Soft hyphen byte pattern used throughout EPUBs (UTF-8 for U+00AD).
constexpr char SOFT_HYPHEN_UTF8[] = "\xC2\xAD";
constexpr size_t SOFT_HYPHEN_BYTES = 2;
// Paragraph-level direction: scan the first N words to find base direction.
constexpr size_t RTL_PARAGRAPH_PROBE_WORDS = 3;
// Per-word: scan enough chars to see through leading neutrals (quotes, numbers)
// before giving up. 64 is a hedge for pathological cases like long numeric tokens.
constexpr int RTL_PER_WORD_PROBE_DEPTH = 64;
constexpr size_t MIN_JUSTIFY_GAPS = 1;

// Returns the first rendered codepoint of a word (skipping leading soft hyphens).
uint32_t firstCodepoint(const std::string_view word) {
  const auto* ptr = reinterpret_cast<const unsigned char*>(word.data());
  const auto* const end = ptr + word.size();
  while (ptr < end) {
    const uint32_t cp = utf8NextCodepoint(&ptr);
    if (cp == 0) return 0;
    if (cp != 0x00AD) return cp;  // skip soft hyphens
  }
  return 0;
}

// Returns the last codepoint of a word by scanning backward for the start of the last UTF-8 sequence.
uint32_t lastCodepoint(const std::string_view word) {
  if (word.empty()) return 0;
  // UTF-8 continuation bytes start with 10xxxxxx; scan backward to find the leading byte.
  size_t i = word.size() - 1;
  while (i > 0 && (static_cast<uint8_t>(word[i]) & 0xC0) == 0x80) {
    --i;
  }
  const auto* ptr = reinterpret_cast<const unsigned char*>(word.data() + i);
  return utf8NextCodepoint(&ptr);
}

bool containsSoftHyphen(const std::string_view word) { return word.find(SOFT_HYPHEN_UTF8) != std::string_view::npos; }

bool containsCjkBreakableCodepoint(const std::string& text) {
  const auto* ptr = reinterpret_cast<const unsigned char*>(text.c_str());
  while (*ptr) {
    const uint32_t cp = utf8NextCodepoint(&ptr);
    if (utf8IsCjkBreakable(cp)) {
      return true;
    }
  }
  return false;
}

uint32_t countCodepoints(const std::string_view text) {
  const auto* ptr = reinterpret_cast<const unsigned char*>(text.data());
  const auto* const end = ptr + text.size();
  uint32_t count = 0;
  while (ptr < end) {
    utf8NextCodepoint(&ptr);
    count++;
  }
  return count;
}

// Line-end split points inside a Hangul word, using the CJK boundary rules (no hyphen is drawn).
std::vector<Hyphenator::BreakInfo> hangulLineEndBreaks(const std::string& word) {
  std::vector<Hyphenator::BreakInfo> breaks;
  if (word.empty()) return breaks;
  const auto* const start = reinterpret_cast<const unsigned char*>(word.c_str());
  const auto* ptr = start;
  uint32_t prev = utf8NextCodepoint(&ptr);
  while (*ptr) {
    const size_t offset = static_cast<size_t>(ptr - start);
    const uint32_t cur = utf8NextCodepoint(&ptr);
    if ((utf8IsHangul(prev) || utf8IsHangul(cur)) && CjkBreaks::boundaryAllowsBreak(prev, cur)) {
      breaks.push_back({offset, false});
    }
    prev = cur;
  }
  return breaks;
}

// Scans text for explicit hyphens or dashes and returns byte offsets where a line break is permitted right after
// the hyphen/dash. Multi-character hyphen/dash runs are kept together as an indivisible unit.
std::vector<size_t> explicitHyphenBreakByteOffsets(const std::string& text, const bool attachToPrevious) {
  std::vector<size_t> breakOffsets;
  const auto* ptr = reinterpret_cast<const unsigned char*>(text.c_str());
  const auto* const start = ptr;
  const auto* const end = ptr + text.size();

  bool hasLeadingContent = attachToPrevious;

  while (ptr < end) {
    const uint32_t cp = utf8NextCodepoint(&ptr);
    if (cp == 0) break;

    if (TokenBoundary::allowsBreakAfterExplicitHyphen(cp)) {
      uint32_t nextCp = 0;
      while (ptr < end) {
        const auto* const nextStart = ptr;
        nextCp = utf8NextCodepoint(&ptr);
        if (!TokenBoundary::allowsBreakAfterExplicitHyphen(nextCp)) {
          ptr = nextStart;
          break;
        }
      }

      if (hasLeadingContent && ptr < end && !CjkBreaks::isNoBreakBeforeCjkPunctuation(nextCp)) {
        breakOffsets.push_back(static_cast<size_t>(ptr - start));
      }
      hasLeadingContent = true;
    } else {
      hasLeadingContent = true;
    }
  }

  return breakOffsets;
}

int computeJustifyExtra(const int spareSpace, const size_t gapCount) {
  if (gapCount < MIN_JUSTIFY_GAPS || spareSpace <= 0) return 0;
  // Distribute the spare space evenly across gaps. Do NOT bail out to 0 when the
  // per-gap stretch is large: a sparse line (few words on a wide page) legitimately
  // needs big gaps to reach the margin. Returning 0 there disables justification for
  // that line, leaving it right-aligned (RTL) / left-aligned (LTR) — the mismatched
  // alignment bug. Match the un-capped behavior of the old code.
  return spareSpace / static_cast<int>(gapCount);
}

// Removes every soft hyphen in-place so rendered glyphs match measured widths.
void stripSoftHyphensInPlace(std::string& word) {
  size_t pos = 0;
  while ((pos = word.find(SOFT_HYPHEN_UTF8, pos)) != std::string::npos) {
    word.erase(pos, SOFT_HYPHEN_BYTES);
  }
}

constexpr int scaleSpace(const int advance, const uint8_t wordSpacingPercent) {
  return wordSpacingPercent == 100 ? advance : (advance * wordSpacingPercent + 50) / 100;
}

// Returns the advance width for a word while ignoring soft hyphen glyphs and optionally appending a visible hyphen.
// Uses advance width (sum of glyph advances + kerning) rather than bounding box width so that italic glyph overhangs
// don't inflate inter-word spacing.
// A measured width of zero means the advance data isn't resident (advance-table cap, cold
// font after a change). Never lay a word out at zero width -- that bakes overlapping words
// into the cached layout (device photo: TCY dates overprinting their neighbours). Estimate
// em-uniform CJK at 7/8 em per codepoint instead; keep the estimate OUT of getTextAdvanceX
// itself, whose zero is a meaningful "not resident" answer to probing callers (the vertical
// cell measurement handles it with its own deliberate fallback).
uint16_t fallbackWordWidth(const GfxRenderer& renderer, const int fontId, const std::string_view word) {
  const int emPx = renderer.getLineHeight(fontId);
  size_t cpCount = 0;
  for (const char c : word) {
    if ((static_cast<unsigned char>(c) & 0xC0) != 0x80) cpCount++;
  }
  return static_cast<uint16_t>(std::max<size_t>(1, cpCount) * ((emPx * 7) / 8));
}

uint16_t measureWordWidth(const GfxRenderer& renderer, const int fontId, const std::string_view word,
                          const EpdFontFamily::Style style, const int8_t letterSpacing, const bool appendHyphen = false,
                          const uint8_t wordSpacingPercent = 100) {
  if (word.size() == 1 && word[0] == ' ' && !appendHyphen) {
    // The reader's Word Spacing setting lands here and nowhere else: a space is a word in the
    // array, so this is the single advance that line breaking, justification and the cached
    // x-positions all read. Without the scale the setting was stored and restored but never
    // changed a layout.
    return scaleSpace(renderer.getSpaceWidth(fontId, style, letterSpacing), wordSpacingPercent);
  }
  const bool hasSoftHyphen = containsSoftHyphen(word);
  if (!hasSoftHyphen && !appendHyphen) {
    // WordStore entries (and their suffixes) are NUL-terminated, so data() is a valid C string.
    const int w = renderer.getTextAdvanceX(fontId, word.data(), style, letterSpacing);
    return w > 0 ? static_cast<uint16_t>(w) : fallbackWordWidth(renderer, fontId, word);
  }

  std::string sanitized(word);
  if (hasSoftHyphen) {
    stripSoftHyphensInPlace(sanitized);
  }
  if (appendHyphen) {
    sanitized.push_back('-');
  }
  const int w = renderer.getTextAdvanceX(fontId, sanitized.c_str(), style, letterSpacing);
  return w > 0 ? static_cast<uint16_t>(w) : fallbackWordWidth(renderer, fontId, sanitized);
}

bool endsWithBreakableHyphen(const std::string_view token) {
  return !token.empty() && TokenBoundary::allowsBreakAfterExplicitHyphen(lastCodepoint(token));
}

// True when a glued boundary after a hyphen/dash allows a line break before `nextToken`.
// Closing punctuation (e.g., '.' after a closing em dash) must stay attached to the dash.
bool allowsBreakAfterPreviousHyphen(const std::string_view prevToken, const std::string_view nextToken) {
  return endsWithBreakableHyphen(prevToken) && !nextToken.empty() &&
         !CjkBreaks::isNoBreakBeforeCjkPunctuation(firstCodepoint(nextToken));
}

// wordFocusBoundary is uint8_t, so 256 bytes cover every representable prefix plus the NUL.
constexpr size_t FOCUS_PREFIX_BUF_SIZE = 256;

// Bold prefix width plus kerning across the weight change. In LTR this is also
// the offset to the regular suffix; in RTL it contributes to the total word width.
uint16_t measureFocusPrefixAdvance(const GfxRenderer& renderer, const int fontId, const std::string_view word,
                                   const EpdFontFamily::Style style, const uint8_t focusBoundary,
                                   const int8_t letterSpacing) {
  char prefixBuf[FOCUS_PREFIX_BUF_SIZE];
  const size_t prefixLen = std::min<size_t>(focusBoundary, FOCUS_PREFIX_BUF_SIZE - 1);
  memcpy(prefixBuf, word.data(), prefixLen);
  prefixBuf[prefixLen] = '\0';

  const auto boldStyle = static_cast<EpdFontFamily::Style>(style | EpdFontFamily::BOLD);
  const auto* suffixPtr = reinterpret_cast<const unsigned char*>(word.data() + focusBoundary);
  const uint32_t suffixFirst = utf8NextCodepoint(&suffixPtr);
  const bool rtl = BidiUtils::startsWithRtl(prefixBuf);
  const int kerning = rtl ? renderer.getKerning(fontId, suffixFirst, lastCodepoint(prefixBuf), style)
                          : renderer.getKerning(fontId, lastCodepoint(prefixBuf), suffixFirst, boldStyle);
  return static_cast<uint16_t>(renderer.getTextAdvanceX(fontId, prefixBuf, boldStyle, letterSpacing) + kerning);
}

// Same rounding as GfxRenderer's own scalePositive, so a scaled word measures exactly as wide as
// drawTextScaled draws it.
uint16_t scaleWordWidth(const uint16_t width, const uint16_t scale) {
  if (scale == TextBlock::WORD_SCALE_ONE) return width;
  return static_cast<uint16_t>(std::max(0, (static_cast<int>(width) * scale + 128) / 256));
}

uint16_t measureFocusWordWidth(const GfxRenderer& renderer, const int fontId, const std::string_view word,
                               const EpdFontFamily::Style style, const uint8_t focusBoundary,
                               const int8_t letterSpacing, const bool appendHyphen = false,
                               const uint8_t wordSpacingPercent = 100) {
  if (focusBoundary == 0) {
    return measureWordWidth(renderer, fontId, word, style, letterSpacing, appendHyphen, wordSpacingPercent);
  }
  if (focusBoundary >= word.size()) {
    return measureWordWidth(renderer, fontId, word, static_cast<EpdFontFamily::Style>(style | EpdFontFamily::BOLD),
                            letterSpacing, appendHyphen, wordSpacingPercent);
  }
  const uint16_t suffixWidth =
      appendHyphen
          ? measureWordWidth(renderer, fontId, word.substr(focusBoundary), style, letterSpacing, true,
                             wordSpacingPercent)
          : static_cast<uint16_t>(renderer.getTextAdvanceX(fontId, word.data() + focusBoundary, style, letterSpacing));
  return measureFocusPrefixAdvance(renderer, fontId, word, style, focusBoundary, letterSpacing) + suffixWidth;
}

// RTL draws the regular suffix on the left and the bold prefix on the right.
uint16_t measureFocusRtlSplitAdvance(const GfxRenderer& renderer, const int fontId, const std::string_view word,
                                     const EpdFontFamily::Style style, const uint8_t boundary,
                                     const int8_t letterSpacing) {
  const auto suffix = word.substr(boundary);
  const int kerning =
      renderer.getKerning(fontId, firstCodepoint(suffix), lastCodepoint(word.substr(0, boundary)), style);
  return measureWordWidth(renderer, fontId, suffix, style, letterSpacing) + kerning;
}

uint8_t focusBoundaryBefore(const uint8_t focusBoundary, const size_t splitOffset) {
  return static_cast<uint8_t>(std::min<size_t>(focusBoundary, splitOffset));
}

uint8_t focusBoundaryAfter(const uint8_t focusBoundary, const size_t splitOffset) {
  return focusBoundary > splitOffset ? static_cast<uint8_t>(focusBoundary - splitOffset) : 0;
}

// Checks if a UTF-8 codepoint should be counted as part of a word for Focus Reading
bool isWordCharacter(uint32_t cp) {
  // ASCII range (Catches 95%+ of characters immediately)
  if (cp < 128) {
    // Bitwise trick: (cp | 0x20) converts uppercase ASCII to lowercase.
    // This checks for A-Z and a-z mathematically, avoiding memory lookups and <cctype>
    return ((cp | 0x20) >= 'a' && (cp | 0x20) <= 'z') || cp == '\'';
  }

  // General Punctuation Block, Currency, Math, Arrows, & Symbols (0x2000 - 0x2BFF)
  if (cp >= 0x2000 && cp <= 0x2BFF) {
    // Explicitly allow smart quotes, reject all other general punctuation (em-dashes, etc.)
    return cp == 0x2018 || cp == 0x2019;
  }

  // Latin-1 Punctuation Block (0x00A1 - 0x00BF)
  if (cp >= 0x00A1 && cp <= 0x00BF) {
    // Allow ordinal indicators and micro sign, reject the rest (¡, ¿, «, », etc.)
    return cp == 0x00AA || cp == 0x00B5 || cp == 0x00BA;
  }

  // Rejects Two-em dash, Three-em dash, Double oblique hyphen, etc.
  if (cp >= 0x2E00 && cp <= 0x2E7F) return false;

  // Rejects Modifier Minus (0x02D7), Small Hyphen (0xFE63), and Fullwidth Hyphen (0xFF0D)
  if (cp == 0x02D7 || cp == 0xFE63 || cp == 0xFF0D) return false;
  // Assume all other Unicode ranges (accented letters, Cyrillic, Greek, etc.) are valid

  return true;
}

}  // namespace

uint32_t ParsedText::visibleOffsetBaseAt(const size_t wordIndex) const {
  uint32_t base = visibleOffsetBase;
  for (const auto& rebase : visibleOffsetRebases) {
    if (rebase.wordIndex > wordIndex) break;
    base = rebase.base;
  }
  return base;
}

uint32_t ParsedText::visibleOffsetAt(const size_t wordIndex) const {
  if (wordIndex >= wordVisibleOffsetDeltas.size()) return 0;
  return visibleOffsetBaseAt(wordIndex) + wordVisibleOffsetDeltas[wordIndex];
}

uint32_t ParsedText::sourceOffsetAfter(const uint32_t start, const uint32_t renderedLength) const {
  uint32_t end = start + renderedLength;
  const auto* chunk =
      absorbedSourceCursor && start >= absorbedSourceCursorStart ? absorbedSourceCursor : absorbedSourceHead.get();
  while (chunk && chunk->base + chunk->deltas[chunk->count - 1] <= start) chunk = chunk->next.get();
  absorbedSourceCursor = chunk;
  absorbedSourceCursorStart = start;
  for (; chunk; chunk = chunk->next.get()) {
    const auto* first = chunk->deltas + chunk->begin;
    const auto* last = chunk->deltas + chunk->count;
    if (start >= chunk->base) first = std::upper_bound(first, last, start - chunk->base);
    for (; first != last; ++first) {
      if (chunk->base + *first > end) return end;
      ++end;
    }
  }
  return end;
}

bool ParsedText::recordAbsorbedSourceOffset(const uint32_t offset) {
  if (!absorbedSourceTail || absorbedSourceTail->count == 64 || offset < absorbedSourceTail->base ||
      offset - absorbedSourceTail->base > std::numeric_limits<uint16_t>::max()) {
    // About 140 bytes per chunk on C3; sparse and paragraph-lived, with no large growth copy.
    auto chunk = makeUniqueNoThrow<AbsorbedSourceChunk>();
    if (!chunk) {
      LOG_ERR("PTX", "OOM: NFC source offsets (%u bytes)", static_cast<unsigned>(sizeof(AbsorbedSourceChunk)));
      droppedWords = true;
      return false;
    }
    chunk->base = offset;
    auto* tail = chunk.get();
    if (absorbedSourceTail) {
      absorbedSourceTail->next = std::move(chunk);
    } else {
      absorbedSourceHead = std::move(chunk);
    }
    absorbedSourceTail = tail;
  }
  absorbedSourceTail->deltas[absorbedSourceTail->count++] = static_cast<uint16_t>(offset - absorbedSourceTail->base);
  return true;
}

void ParsedText::retireAbsorbedSourceOffsets(const uint32_t remainingStart) {
  absorbedSourceCursor = nullptr;
  while (absorbedSourceHead &&
         absorbedSourceHead->base + absorbedSourceHead->deltas[absorbedSourceHead->count - 1] <= remainingStart) {
    auto retired = std::move(absorbedSourceHead);
    absorbedSourceHead = std::move(retired->next);
  }
  if (!absorbedSourceHead) {
    absorbedSourceTail = nullptr;
  } else if (remainingStart >= absorbedSourceHead->base) {
    absorbedSourceHead->begin =
        std::upper_bound(absorbedSourceHead->deltas, absorbedSourceHead->deltas + absorbedSourceHead->count,
                         remainingStart - absorbedSourceHead->base) -
        absorbedSourceHead->deltas;
  }
}

void ParsedText::pushVisibleOffset(const uint32_t offset) {
  uint32_t base = visibleOffsetBase;
  if (wordVisibleOffsetDeltas.empty()) {
    visibleOffsetBase = offset;
    base = offset;
  } else if (!visibleOffsetRebases.empty()) {
    base = visibleOffsetRebases.back().base;
  }

  if (offset < base || offset - base > std::numeric_limits<uint16_t>::max()) {
    visibleOffsetRebases.push_back({wordVisibleOffsetDeltas.size(), offset});
    base = offset;
  }
  wordVisibleOffsetDeltas.push_back(static_cast<uint16_t>(offset - base));
}

void ParsedText::insertVisibleOffset(const size_t wordIndex, const uint32_t offset) {
  const uint32_t base = wordIndex > 0 ? visibleOffsetBaseAt(wordIndex - 1) : visibleOffsetBase;
  for (auto& rebase : visibleOffsetRebases) {
    if (rebase.wordIndex >= wordIndex) rebase.wordIndex++;
  }

  uint32_t insertionBase = base;
  if (offset < base || offset - base > std::numeric_limits<uint16_t>::max()) {
    const auto rebaseIt = std::find_if(visibleOffsetRebases.begin(), visibleOffsetRebases.end(),
                                       [wordIndex](const auto& rebase) { return rebase.wordIndex > wordIndex; });
    visibleOffsetRebases.insert(rebaseIt, {wordIndex, offset});
    insertionBase = offset;
  }
  wordVisibleOffsetDeltas.insert(wordVisibleOffsetDeltas.begin() + wordIndex,
                                 static_cast<uint16_t>(offset - insertionBase));
}

void ParsedText::eraseVisibleOffsetAt(const size_t wordIndex) {
  if (wordIndex >= wordVisibleOffsetDeltas.size()) return;
  if (wordIndex == 0) {
    eraseVisibleOffsetPrefix(1);
    return;
  }
  // Each entry carries its own base plus delta, so removing one leaves every other word's
  // absolute offset intact; only the rebase indices after it shift down. A rebase sitting ON the
  // erased index still applies to what slides into its place, so it stays where it is -- and
  // baseAt() takes the LAST rebase at or before the target, so a duplicated index is harmless.
  wordVisibleOffsetDeltas.erase(wordVisibleOffsetDeltas.begin() + static_cast<long>(wordIndex));
  for (auto& rebase : visibleOffsetRebases) {
    if (rebase.wordIndex > wordIndex) rebase.wordIndex--;
  }
}

void ParsedText::eraseVisibleOffsetPrefix(const size_t count) {
  if (count >= wordVisibleOffsetDeltas.size()) {
    wordVisibleOffsetDeltas.clear();
    visibleOffsetRebases.clear();
    visibleOffsetBase = 0;
    retireAbsorbedSourceOffsets(UINT32_MAX);
    return;
  }

  const uint32_t remainingStart = visibleOffsetAt(count);
  retireAbsorbedSourceOffsets(remainingStart);
  const uint32_t newBase = visibleOffsetBaseAt(count);
  wordVisibleOffsetDeltas.erase(wordVisibleOffsetDeltas.begin(), wordVisibleOffsetDeltas.begin() + count);
  size_t writeIndex = 0;
  for (auto rebase : visibleOffsetRebases) {
    if (rebase.wordIndex <= count) continue;
    rebase.wordIndex -= count;
    visibleOffsetRebases[writeIndex++] = rebase;
  }
  visibleOffsetRebases.resize(writeIndex);
  visibleOffsetBase = newBase;
}

bool ParsedText::storeWord(const std::string_view text, WordStore::StoredWord& out) {
  if (wordStore.append(text.data(), text.size(), out)) return true;
  if (!droppedWords) {
    LOG_ERR("PTX", "OOM: dropping paragraph text (arena chunk alloc failed)");
  }
  droppedWords = true;
  return false;
}

void ParsedText::addWord(std::string word, const EpdFontFamily::Style fontStyle, const bool underline,
                         const bool attachToPrevious, const int32_t wordFontId, const uint32_t visibleTextOffset,
                         const uint8_t linkId) {
  if (word.empty()) return;

  // Keeps wordFonts index-aligned with words[]. Called AFTER a token is pushed to words[]:
  // the first sized token materializes the vector, backfilling every earlier word with 0
  // ("block font"). Stays empty for the common no-sized-span block -- zero cost there.
  const auto pushTokenFont = [&] {
    if (wordFontId == 0 && wordFonts.empty()) return;
    if (wordFonts.size() < words.size() - 1) {
      wordFonts.resize(words.size() - 1, 0);
    }
    wordFonts.push_back(wordFontId);
  };

  // The device fonts carry no combining-mark positioning, so EPUB text stored in NFD
  // (a base letter followed by separate combining accents -- common for Vietnamese,
  // and used for many EPUB <h1> chapter headings) renders with the marks detached or
  // misplaced. Compose to NFC here, the single funnel every word passes through, so a
  // precomposed glyph is used instead. This runs once per word at layout time (the
  // result is cached in the section file) and is a cheap no-op for mark-free text.
  struct SourceContext {
    ParsedText* text;
    uint32_t start;
  } sourceContext{this, visibleTextOffset};
  word = utf8ComposeNfc(
      word,
      [](const uint32_t offset, void* context) {
        const auto& source = *static_cast<SourceContext*>(context);
        return source.text->recordAbsorbedSourceOffset(source.start + offset);
      },
      &sourceContext);
  if (word.empty()) return;

  EpdFontFamily::Style baseStyle = fontStyle;
  if (underline) {
    baseStyle = static_cast<EpdFontFamily::Style>(baseStyle | EpdFontFamily::UNDERLINE);
  }
  const Utf8TextScan scan = utf8ScanText(word.c_str());
  hasComplexWord = hasComplexWord || scan.complexScript;
  const bool wordStartsRtl =
      !hasRtlWord && scan.rtl && BidiUtils::startsWithRtl(word.c_str(), RTL_PER_WORD_PROBE_DEPTH);

  // All token pushes funnel through here: the arena append is the only
  // fallible step, and a failed append drops the token without touching the
  // parallel arrays (they must stay in lockstep with words).
  const auto pushStyledToken = [&](std::string_view token, const EpdFontFamily::Style style, const bool continues,
                                   const bool noSpaceBefore, const uint8_t focusBoundary, const uint32_t tokenOffset,
                                   const bool padRuby) {
    WordStore::StoredWord stored;
    if (!storeWord(token, stored)) return;
    words.push_back(stored);
    wordStyles.push_back(style);
    wordContinues.push_back(continues);
    wordNoSpaceBefore.push_back(noSpaceBefore);
    wordFocusBoundary.push_back(focusBoundary);
    wordLinkIds.push_back(linkId);
    pushVisibleOffset(tokenOffset);
    if (padRuby && !rubyTexts.empty()) {
      rubyTexts.push_back("");
    }
    pushTokenFont();
  };

  const auto pushToken = [&](std::string_view token, const bool continues, const bool noSpaceBefore,
                             const uint8_t focusBoundary, const uint32_t tokenOffset) {
    pushStyledToken(token, baseStyle, continues, noSpaceBefore, focusBoundary, tokenOffset, true);
  };

  bool effectiveAttachToPrevious = attachToPrevious;
  bool effectiveNoSpaceBefore = false;
  // Only a glued token (attachToPrevious == true, i.e. no whitespace separated it from the
  // previous one in the source) may be turned into a gap-less break opportunity. When real
  // whitespace separated the two words, that space is content and must be rendered: Korean
  // is a space-delimited script written in Hangul, which utf8IsCjkBreakable() covers.
  if (attachToPrevious && !words.empty() && allowsBreakAfterPreviousHyphen(wordStore.view(words.back()), word)) {
    effectiveAttachToPrevious = true;
    effectiveNoSpaceBefore = true;
  } else if (attachToPrevious && !words.empty() &&
             CjkBreaks::hasBreakOpportunityBetween(lastCodepoint(wordStore.view(words.back())), firstCodepoint(word))) {
    effectiveAttachToPrevious = false;
    effectiveNoSpaceBefore = true;
  }

  // Bulk-reserve the per-token parallel arrays before a burst of pushes so they
  // don't repeatedly double. Only the std::vector arrays are reserved: words and
  // rubyTexts are std::deque (chunked growth, no reserve()/capacity() and no large
  // contiguous reallocation to avoid). wordStyles' capacity gauges them all since
  // pushToken() keeps every array in lockstep.
  const auto ensureTokenCapacity = [&](const size_t additionalTokens) {
    if (additionalTokens == 0) return;
    const size_t requiredSize = words.size() + additionalTokens;
    if (wordStyles.capacity() >= requiredSize) return;

    size_t newCapacity = wordStyles.capacity() < 16 ? 16 : wordStyles.capacity();
    while (newCapacity < requiredSize) {
      newCapacity *= 2;
    }

    wordStyles.reserve(newCapacity);
    wordContinues.reserve(newCapacity);
    wordNoSpaceBefore.reserve(newCapacity);
    wordFocusBoundary.reserve(newCapacity);
    if (!wordFonts.empty()) {
      wordFonts.reserve(newCapacity);
    }
    wordLinkIds.reserve(newCapacity);
    wordVisibleOffsetDeltas.reserve(newCapacity);
  };

  if (auto breakOffsets = CjkBreaks::characterBreakByteOffsets(word); !breakOffsets.empty()) {
    // CJK-heavy paragraphs can push hundreds of tiny tokens quickly when CSS toggles
    // inline styles. Reserve once up front to avoid repeated vector growth reallocations.
    ensureTokenCapacity(breakOffsets.size() + 1);
    bool firstToken = true;
    size_t tokenStart = 0;
    uint32_t tokenVisibleOffset = visibleTextOffset;
    for (const size_t breakOffset : breakOffsets) {
      if (breakOffset <= tokenStart || breakOffset > word.size()) continue;
      const std::string_view token(word.data() + tokenStart, breakOffset - tokenStart);
      const bool attach = firstToken ? effectiveAttachToPrevious
                                     : (!words.empty() && endsWithBreakableHyphen(wordStore.view(words.back())));
      pushToken(token, attach, firstToken ? effectiveNoSpaceBefore : true,
                /*focusBoundary=*/0, tokenVisibleOffset);
      tokenVisibleOffset = sourceOffsetAfter(tokenVisibleOffset, countCodepoints(token));
      firstToken = false;
      tokenStart = breakOffset;
    }
    if (tokenStart < word.size()) {
      const bool attach = firstToken ? effectiveAttachToPrevious
                                     : (!words.empty() && endsWithBreakableHyphen(wordStore.view(words.back())));
      pushToken(std::string_view(word).substr(tokenStart), attach, firstToken ? effectiveNoSpaceBefore : true,
                /*focusBoundary=*/0, tokenVisibleOffset);
    }
    if (wordStartsRtl) {
      hasRtlWord = true;
    }
    return;
  }

  if (containsCjkBreakableCodepoint(word)) {
    pushToken(std::move(word), effectiveAttachToPrevious, effectiveNoSpaceBefore, 0, visibleTextOffset);
    if (wordStartsRtl) {
      hasRtlWord = true;
    }
    return;
  }

  // Already-bold text should stay fully bold; focus splitting would make its suffix regular later.
  // Complex-script words never take a focus split: each half would shape on its own.
  if (!this->focusReadingEnabled || (baseStyle & EpdFontFamily::BOLD) != 0 || scan.complexScript) {
    if (auto breakOffsets = explicitHyphenBreakByteOffsets(word, effectiveAttachToPrevious); !breakOffsets.empty()) {
      ensureTokenCapacity(breakOffsets.size() + 1);
      bool firstToken = true;
      size_t tokenStart = 0;
      uint32_t tokenVisibleOffset = visibleTextOffset;
      for (const size_t breakOffset : breakOffsets) {
        if (breakOffset <= tokenStart || breakOffset > word.size()) continue;
        const std::string_view token(word.data() + tokenStart, breakOffset - tokenStart);
        pushToken(token, firstToken ? effectiveAttachToPrevious : true, firstToken ? effectiveNoSpaceBefore : true,
                  /*focusBoundary=*/0, tokenVisibleOffset);
        tokenVisibleOffset = sourceOffsetAfter(tokenVisibleOffset, countCodepoints(token));
        firstToken = false;
        tokenStart = breakOffset;
      }
      if (tokenStart < word.size()) {
        pushToken(std::string_view(word).substr(tokenStart), firstToken ? effectiveAttachToPrevious : true,
                  firstToken ? effectiveNoSpaceBefore : true, /*focusBoundary=*/0, tokenVisibleOffset);
      }
      if (wordStartsRtl) {
        hasRtlWord = true;
      }
      return;
    }

    pushToken(word, effectiveAttachToPrevious, effectiveNoSpaceBefore, /*focusBoundary=*/0, visibleTextOffset);
    if (wordStartsRtl) {
      hasRtlWord = true;
    }
    return;
  }

  // --- FOCUS READING LOGIC BELOW ---

  // Worst case: a segment boundary on each byte (highly punctuated UTF-8 text).
  // words/rubyTexts are deques (no reserve); ensureTokenCapacity covers the vector arrays.
  ensureTokenCapacity(word.length());

  // Lambda helper to process and push individual sub-segments of the string
  // Use std::string_view to avoid heap allocations when slicing
  // segmentRenderedOffset: visible-codepoint offset of the segment's first character, tracked
  // incrementally by the tokenization loop below (a per-segment prefix rescan would be
  // O(n^2) on highly punctuated words -- Copilot review, PR #24).
  auto processSegment = [&](std::string_view segment, bool isWord, bool attach, bool noSpaceBefore,
                            const uint32_t segmentRenderedOffset) {
    // The incremental offset counts rendered codepoints; NFC may have absorbed source ones.
    const uint32_t segmentOffset = sourceOffsetAfter(visibleTextOffset, segmentRenderedOffset - visibleTextOffset);
    const auto pushSegmentFont = pushTokenFont;
    if (!isWord) {
      // Punctuation and Numbers stay regular
      pushStyledToken(segment, baseStyle, attach, noSpaceBefore, /*focusBoundary=*/0, segmentOffset, false);
    } else {
      size_t charCount = 0;
      const unsigned char* countPtr = reinterpret_cast<const unsigned char*>(segment.data());
      const unsigned char* countEnd = countPtr + segment.length();

      while (countPtr < countEnd) {
        utf8NextCodepoint(&countPtr);
        charCount++;
      }

      // Target 45% for 1-bold at 4 chars and 3-bold at 7 chars with floor truncation
      constexpr size_t FOCUS_READING_PERCENT = 45;
      size_t targetBoldChars = (charCount * FOCUS_READING_PERCENT) / 100;
      targetBoldChars = std::clamp<size_t>(targetBoldChars, 1, 9);

      if (targetBoldChars >= charCount) {
        // Whole segment is bold - no suffix split needed
        pushStyledToken(segment, static_cast<EpdFontFamily::Style>(baseStyle | EpdFontFamily::BOLD), attach,
                        noSpaceBefore, /*focusBoundary=*/0, segmentOffset, false);
      } else {
        countPtr = reinterpret_cast<const unsigned char*>(segment.data());
        for (size_t i = 0; i < targetBoldChars; ++i) {
          utf8NextCodepoint(&countPtr);
        }
        size_t splitByteOffset = countPtr - reinterpret_cast<const unsigned char*>(segment.data());

        // One token carrying the emphasis as a byte boundary, so the word stays whole for the
        // hyphenator and the line breaker. The renderer applies BOLD to bytes [0, splitByteOffset).
        pushStyledToken(segment, baseStyle, attach, noSpaceBefore,
                        static_cast<uint8_t>(std::min<size_t>(splitByteOffset, 255)), segmentOffset, false);
      }
    }
  };

  // Tokenize the string by alternating states (Word vs. Non-Word)
  const unsigned char* ptr = reinterpret_cast<const unsigned char*>(word.c_str());
  const unsigned char* end = ptr + word.length();

  const unsigned char* segmentStart = ptr;
  uint32_t firstCp = utf8NextCodepoint(&ptr);  // Consume the first char to determine initial state
  bool inWordSegment = isWordCharacter(firstCp);

  bool isFirstSegment = true;
  uint32_t cpIndex = 1;              // codepoints consumed from the word so far
  uint32_t segmentStartCpIndex = 0;  // codepoint index where the current segment starts

  while (ptr < end) {
    const unsigned char* currentCpStart = ptr;
    uint32_t cp = utf8NextCodepoint(&ptr);
    bool isWordChar = isWordCharacter(cp);

    // Whenever the character type flips, slice off the segment we just completed and process it
    if (isWordChar != inWordSegment) {
      size_t segmentLen = currentCpStart - segmentStart;
      std::string_view segment(reinterpret_cast<const char*>(segmentStart), segmentLen);

      // Only the very first segment inherits the original attachToPrevious flag.
      // Every subsequent segment glues seamlessly to the prefix. After a visible explicit-hyphen
      // character, continues=true + noSpaceBefore=true records a breakable attachment: it may wrap,
      // but when it stays on the line it receives kerning only, never a space or justification.
      const bool breakAfterPrev =
          !isFirstSegment && !words.empty() && allowsBreakAfterPreviousHyphen(wordStore.view(words.back()), segment);
      processSegment(segment, inWordSegment, isFirstSegment ? effectiveAttachToPrevious : true,
                     isFirstSegment ? effectiveNoSpaceBefore : breakAfterPrev, visibleTextOffset + segmentStartCpIndex);

      // Setup for the next segment
      segmentStart = currentCpStart;
      segmentStartCpIndex = cpIndex;
      inWordSegment = isWordChar;
      isFirstSegment = false;
    }
    cpIndex++;
  }

  // Process the final remaining segment
  size_t segmentLen = end - segmentStart;
  std::string_view segment(reinterpret_cast<const char*>(segmentStart), segmentLen);
  const bool breakAfterPrev =
      !isFirstSegment && !words.empty() && allowsBreakAfterPreviousHyphen(wordStore.view(words.back()), segment);
  processSegment(segment, inWordSegment, isFirstSegment ? effectiveAttachToPrevious : true,
                 isFirstSegment ? effectiveNoSpaceBefore : breakAfterPrev, visibleTextOffset + segmentStartCpIndex);
  if (wordStartsRtl) {
    hasRtlWord = true;
  }
}

uint8_t ParsedText::addLinkTarget(const char* href) {
  if (!href || href[0] == '\0' || strnlen(href, FOOTNOTE_HREF_LEN) >= FOOTNOTE_HREF_LEN ||
      linkTargets.size() >= UINT8_MAX) {
    return 0;
  }
  linkTargets.emplace_back(href);
  return static_cast<uint8_t>(linkTargets.size());
}

bool ParsedText::linkTargetMatches(const uint8_t linkId, const char* href) const {
  return linkId > 0 && linkId <= linkTargets.size() && href && linkTargets[linkId - 1] == href;
}

void ParsedText::setRubyForWordAt(size_t index, const std::string& ruby) {
  if (index >= words.size()) return;
  if (rubyTexts.size() <= index) {
    rubyTexts.resize(words.size());
  }
  rubyTexts[index] = ruby;
}

void ParsedText::setRubyGroupAt(size_t startIndex, size_t count, const std::string& ruby) {
  if (startIndex >= words.size()) return;
  if (rubyTexts.size() <= startIndex) {
    rubyTexts.resize(words.size());
  }
  rubyTexts[startIndex] = ruby;
  for (size_t i = 1; i < count; i++) {
    size_t idx = startIndex + i;
    if (idx >= words.size()) break;
    if (rubyTexts.size() <= idx) {
      rubyTexts.resize(words.size());
    }
    rubyTexts[idx] = "";
    wordStyles[idx] =
        static_cast<EpdFontFamily::Style>(static_cast<uint8_t>(wordStyles[idx]) | EpdFontFamily::RUBY_CONTINUE);
    wordContinues[idx] = true;       // Prevent page breaker from splitting the Group Ruby!
    wordNoSpaceBefore[idx] = false;  // Ensure allowsBreak returns false!
  }
}

void ParsedText::ensureRubyCapacity() {
  // No-op: rubyTexts is a std::deque (chunked growth, no capacity to pre-reserve
  // and no large contiguous reallocation to avoid). Kept for call-site stability.
}

int ParsedText::resolveFirstLineIndent(const bool isFirstLine, const GfxRenderer& renderer, const int fontId) const {
  if (firstLineConsumed || !isFirstLine || !isNaturalAlign) {
    return 0;
  }
  if (blockStyle.textIndentDefined && blockStyle.textIndent < 0) return blockStyle.textIndent;
  uint8_t spaces = paragraphIndentSpaces;
  if (spaces == paragraph_indent::BOOK || spaces == paragraph_indent::BOOK_OR_SPACES) {
    if (blockStyle.textIndentDefined) return blockStyle.textIndent;
    spaces = spaces == paragraph_indent::BOOK_OR_SPACES ? paragraph_indent::BOOK_FALLBACK_SPACES : 0;
  }
  if (spaces == 0) return 0;
  return scaleSpace(renderer.getSpaceWidth(fontId, EpdFontFamily::REGULAR), wordSpacingPercent) * spaces;
}

int ParsedText::resolveLineIndent(const size_t lineIndex, const GfxRenderer& renderer, const int fontId) const {
  if (blockStyle.hasDropCap()) {
    // The enlarged letter takes the place of the first-line indent -- applying both would push
    // the opening words a further paragraph indent off a column that is already inset.
    return lineIndex < blockStyle.dropCapLines ? blockStyle.dropCapIndent : 0;
  }
  return resolveFirstLineIndent(lineIndex == 0 && !dropCapLinesEmitted, renderer, fontId);
}

namespace {

// A drop cap is only meaningful on a letter. Digits and punctuation are excluded because a
// stylesheet applies `::first-letter` to whole classes of paragraph, and one that happens to
// open with a quote mark or a numeral would otherwise blow that character up to four lines
// tall. The punctuation that actually opens a paragraph is mostly NON-ASCII -- the curly
// quotes and guillemets EPUBs set dialogue with -- so the ranges holding it are named here and
// anything outside them is taken to be a letter (accented capitals, Cyrillic, Greek, kana).
// Same ranges isWordCharacter() rejects, minus its allowance for the apostrophes U+2018/U+2019,
// which open a quotation as often as they sit inside a word.
bool isDropCapLetter(const uint32_t cp) {
  if (cp < 0x80) return (cp >= 'A' && cp <= 'Z') || (cp >= 'a' && cp <= 'z');
  // Latin-1 punctuation and symbols (« » ¡ ¿ §), keeping the three that are letters.
  if (cp >= 0x00A0 && cp <= 0x00BF) return cp == 0x00AA || cp == 0x00B5 || cp == 0x00BA;
  if (cp == 0x00D7 || cp == 0x00F7) return false;  // × ÷
  // General punctuation through the symbol blocks: “ ” ‘ ’ — dashes, the zero-width format
  // characters, arrows and maths.
  if (cp >= 0x2000 && cp <= 0x2BFF) return false;
  if (cp >= 0x2E00 && cp <= 0x2E7F) return false;  // supplemental punctuation
  if (cp >= 0x3000 && cp <= 0x303F) return false;  // CJK punctuation 、。「」『』
  if (cp >= 0xFF01 && cp <= 0xFF20) return false;  // fullwidth punctuation and digits
  if (cp >= 0xFF3B && cp <= 0xFF40) return false;
  if (cp >= 0xFF5B && cp <= 0xFF65) return false;
  return true;
}

}  // namespace

bool ParsedText::prepareDropCap(const GfxRenderer& renderer, const int fontId, const int pageWidth,
                                const float lineCompression) {
  const size_t idx = dropCapWordIndex;
  if (idx >= words.size() || words[idx].len == 0) {
    return false;
  }

  // Whatever precedes the initial must be punctuation -- the em dash and no-break space a French
  // chapter opens dialogue with, a guillemet, a quote. A LETTER before it means this is an
  // enlarged span in mid-sentence, which is emphasis and must not be blown up four lines tall.
  // Exactly one visible mark is carried, and it JOINS the drop cap rather than staying in the
  // text: the flow begins where the reserved column ends, so a dash left in it would be drawn to
  // the RIGHT of the letter it is supposed to introduce.
  uint32_t prefixCp = 0;
  if (idx > 0) {
    if (blockStyle.isRtl) {
      return false;
    }
    for (size_t i = 0; i < idx; ++i) {
      const auto* w = reinterpret_cast<const unsigned char*>(wordStore.cstr(words[i]));
      uint32_t cp = utf8NextCodepoint(&w);
      if (cp == 0 || cp == ' ') continue;  // the no-break space token a French opening carries
      if (isDropCapLetter(cp) || *w != 0 || prefixCp != 0) {
        return false;
      }
      prefixCp = cp;
    }
  }

  const auto* ptr = reinterpret_cast<const unsigned char*>(wordStore.cstr(words[idx]));
  const auto* const start = ptr;
  // Text that must be shaped keeps its first letter: a drop cap draws one codepoint, which would
  // split the cluster it belongs to.
  if (ComplexShaper::startsComplexScript(start)) {
    return false;
  }
  const uint32_t cp = utf8NextCodepoint(&ptr);
  if (cp == 0 || !isDropCapLetter(cp)) {
    return false;
  }
  const size_t letterBytes = static_cast<size_t>(ptr - start);

  // The face of the word the letter comes from -- an italic chapter opening keeps an italic
  // initial. Read before the peel below, which can drop the token entirely.
  const auto style = static_cast<EpdFontFamily::Style>(
      idx >= wordStyles.size() ? 0 : static_cast<uint8_t>(wordStyles[idx]) & TextBlock::DROP_CAP_STYLE_MASK);

  int glyphLeft = 0;
  int glyphWidth = 0;
  int glyphTop = 0;
  int glyphHeight = 0;
  if (!renderer.getGlyphMetrics(fontId, cp, style, &glyphLeft, &glyphWidth, &glyphTop, &glyphHeight)) {
    return false;
  }
  if (glyphWidth <= 0 || glyphHeight <= 0) {
    return false;
  }

  // The height to fill is N of the SAME vertical advance the lines beside the letter are emitted
  // with -- the reader's line spacing and the block's CSS line-height -- not the font's raw
  // leading, which under tighter leading makes the letter taller than the column it reserved.
  // Magnify by whole pixels only (see GfxRenderer::drawCharUpscaled). Floor rather than round,
  // so the letter never grows past the lines it is meant to sit beside; the small shortfall
  // reads as the optical gap a drop cap normally keeps above the baseline it lands on.
  const int lineHeight = applyCssLineHeight(renderer.getLineHeight(fontId, lineCompression), blockStyle.lineHeightPct);
  const int targetHeight = lineHeight * blockStyle.dropCapLines;
  int scale = targetHeight / glyphHeight;
  if (scale > TextBlock::MAX_DROP_CAP_SCALE) scale = TextBlock::MAX_DROP_CAP_SCALE;
  // Below 2x this is not a wrap-around drop cap, just a slightly bigger letter, and the
  // narrowed lines would cost more than the effect is worth. Leave the letter in the text.
  if (scale < 2) {
    return false;
  }

  const int gap = renderer.getSpaceWidth(fontId, EpdFontFamily::REGULAR);
  // The opening mark sits at the block's left edge and the enlarged letter starts after it, so
  // the column has to hold both.
  int prefixAdvance = 0;
  if (prefixCp != 0) {
    char prefixBuf[5] = {};
    utf8EncodeCodepoint(prefixCp, prefixBuf);
    prefixAdvance = renderer.getTextAdvanceX(fontId, prefixBuf, style) + gap;
  }
  const int indent = prefixAdvance + glyphWidth * scale + gap;
  // A column this wide leaves too little for the text beside it to break sensibly; the greedy
  // fill would put one word per line and any long word would overhang the margin.
  if (indent > pageWidth / 3) {
    return false;
  }

  dropCap.cp = cp;
  dropCap.prefixCp = prefixCp;
  dropCap.scale = static_cast<uint8_t>(scale);
  dropCap.style = static_cast<uint8_t>(style);
  // Ink box origin relative to the block's, on the side the reserved column sits -- past the
  // opening mark, which is drawn at the edge itself.
  dropCap.inkLeft =
      blockStyle.isRtl ? static_cast<int16_t>(pageWidth - glyphWidth * scale) : static_cast<int16_t>(prefixAdvance);
  // Align the enlarged letter's ink top with where the first line's own capitals start, so the
  // two share a top edge instead of the drop cap floating above or sinking into the line.
  dropCap.inkTop = static_cast<int16_t>(renderer.getFontAscenderSize(fontId) - glyphTop);
  blockStyle.dropCapIndent = static_cast<int16_t>(indent);

  // The letter now belongs to the drop cap, not to the text flow -- CSS ::first-letter styles
  // it in place, and drawing it here as well would double it. Its visible-codepoint offset
  // stays with the word so selection and progress positions do not shift.
  if (idx > 0) {
    // The opening mark now belongs to the drop cap, so it leaves the flow with the letter. Done
    // only here, past every gate: prepareDropCap must leave the paragraph untouched when it
    // returns false. Erasing the prefix puts the letter at index 0.
    const auto at = static_cast<long>(idx);
    words.erase(words.begin(), words.begin() + at);
    wordStyles.erase(wordStyles.begin(), wordStyles.begin() + at);
    wordContinues.erase(wordContinues.begin(), wordContinues.begin() + at);
    wordNoSpaceBefore.erase(wordNoSpaceBefore.begin(), wordNoSpaceBefore.begin() + at);
    wordFocusBoundary.erase(wordFocusBoundary.begin(), wordFocusBoundary.begin() + at);
    if (!wordFonts.empty()) wordFonts.erase(wordFonts.begin(), wordFonts.begin() + at);
    wordLinkIds.erase(wordLinkIds.begin(), wordLinkIds.begin() + at);
    eraseVisibleOffsetPrefix(idx);
    if (!rubyTexts.empty()) rubyTexts.erase(rubyTexts.begin(), rubyTexts.begin() + at);
  }

  // The drop cap letter is consumed off the front of the token. The arena shares bytes, so take
  // a suffix rather than mutating in place; the suffix inherits the original's release
  // obligation (see WordStore::suffix), so exactly one of the two is ever released.
  words[0] = WordStore::suffix(words[0], letterBytes);
  if (words[0].len == 0) {
    dropCap.opensWord = words.size() > 1 && (wordContinues[1] || wordNoSpaceBefore[1]);
    // The whole token was the letter (a one-character word, which is what a drop cap span holds).
    // Drop the now-empty token, keeping every parallel array in lockstep exactly as
    // layoutAndExtractLines does.
    words.erase(words.begin());
    wordStyles.erase(wordStyles.begin());
    wordContinues.erase(wordContinues.begin());
    wordNoSpaceBefore.erase(wordNoSpaceBefore.begin());
    wordFocusBoundary.erase(wordFocusBoundary.begin());
    if (!wordFonts.empty()) wordFonts.erase(wordFonts.begin());
    wordLinkIds.erase(wordLinkIds.begin());
    eraseVisibleOffsetPrefix(1);
    if (!rubyTexts.empty()) rubyTexts.erase(rubyTexts.begin());
  } else {
    dropCap.opensWord = true;
    firstWordOffsetAtDropCap = true;
    if (!wordFocusBoundary.empty() && wordFocusBoundary[0] != 0) {
      // The focus-reading bold prefix is a BYTE count into the word that just got shorter.
      wordFocusBoundary[0] =
          static_cast<uint8_t>(wordFocusBoundary[0] > letterBytes ? wordFocusBoundary[0] - letterBytes : 0);
    }
  }
  return true;
}

std::vector<size_t> ParsedText::computeDropCapLineBreaks(const GfxRenderer& renderer, const int fontId,
                                                         const int pageWidth, const std::vector<uint16_t>& wordWidths,
                                                         const std::vector<bool>& continuesVec,
                                                         const std::vector<bool>& noSpaceBeforeVec) const {
  // Greedy, not the optimal DP in computeLineBreaks: dp[i] is keyed by the word that STARTS a
  // line, and of the lines beside a drop cap only line 0's start is known before the solution
  // exists -- lines 1..N-1 begin wherever line 0 happened to break. Threading a line count
  // through that DP would change the cost function every paragraph in every book goes through,
  // to gain optimality on at most four lines of one paragraph per chapter whose width is FIXED
  // (unlike the paragraph tail the DP exists to balance). The hyphenated path is greedy for the
  // whole paragraph already, so this is the behaviour books ship with either way.
  std::vector<size_t> breaks;
  breaks.reserve(blockStyle.dropCapLines);

  const size_t total = words.size();
  size_t start = 0;
  for (uint8_t line = 0; line < blockStyle.dropCapLines && start < total; ++line) {
    if (line > 0) start = skipCarriedSpaces(start, total);
    const int avail = pageWidth - resolveLineIndent(line, renderer, fontId);
    int used = 0;
    size_t best = start;  // words committed at the last break the boundary flags allow
    size_t wideGroupBreak = start;
    size_t attachedBreak = start;

    for (size_t j = start; j < total; ++j) {
      int gap = 0;
      if (j > start) {
        if (continuesVec[j]) {
          gap = renderer.getKerning(fontId, lastCodepoint(wordAt(j - 1)), firstCodepoint(wordAt(j)), wordStyles[j - 1],
                                    blockStyle.characterSpacing);
        } else if (noSpaceBeforeVec[j]) {
          gap = blockStyle.characterSpacing;
        } else {
          gap = scaleSpace(renderer.getSpaceAdvance(fontId, lastCodepoint(wordAt(j - 1)), firstCodepoint(wordAt(j)),
                                                    wordStyles[j - 1], blockStyle.letterSpacing),
                           wordSpacingPercent);
        }
      }
      const int candidate = used + gap + wordWidths[j];
      const bool overflows = candidate > avail;
      if (overflows && best > start) break;  // this word does not fit; keep the last legal break
      if (overflows && attachedBreak > start) {
        best = wideGroupBreak > start ? wideGroupBreak : attachedBreak;
        break;
      }
      used = candidate;
      if (j + 1 >= total || TokenBoundary::allowsBreak(continuesVec[j + 1], noSpaceBeforeVec[j + 1])) {
        best = j + 1;
        if (overflows) break;  // an unbreakable run had to overflow to reach a legal break
      } else {
        attachedBreak = j + 1;
        if (canBreakWideGroupBefore(j + 1)) wideGroupBreak = j + 1;
      }
    }

    // No legal break anywhere ahead: give the line one word, the same concession the DP makes
    // for a word wider than the column (dp[i] == MAX_COST).
    if (best <= start) best = start + 1;
    breaks.push_back(best);
    start = best;
  }
  return breaks;
}
// Consumes data to minimize memory usage
void ParsedText::layoutAndExtractLines(const GfxRenderer& renderer, const int baseFontId, const uint16_t viewportWidth,
                                       const std::function<void(std::unique_ptr<TextBlock>, uint32_t)>& processLine,
                                       const bool includeLastLine, const float lineCompression,
                                       const int8_t characterSpacing, const uint8_t wordSpacingPercent) {
  if (words.empty()) {
    return;
  }
  // Measuring words and flattening lines both shape complex-script runs; the
  // memo makes the second pass reuse the first.
  const GfxRenderer::ShapingMemoScope shapingMemo(hasComplexWord);
  // Stamped here rather than at construction: the parser replaces blockStyle as CSS resolves.
  // Folded into letterSpacing, which is the byte measurement and drawing both hand the renderer
  // (see BlockStyle::letterSpacing). characterSpacing is what it already holds: a long paragraph
  // is laid out in parts, and a block can start with the style of one that was laid out.
  const int bookSpacing = blockStyle.letterSpacing - blockStyle.characterSpacing;
  blockStyle.letterSpacing = static_cast<int8_t>(std::clamp(bookSpacing + characterSpacing, -128, 127));
  blockStyle.characterSpacing = characterSpacing;
  this->wordSpacingPercent = wordSpacingPercent;

  // Every measurement below is made with the BLOCK's font (CSS font-size), and the emitted
  // TextBlocks carry the same blockStyle, so TextBlock::render() resolves the identical id.
  // Measuring here with the reader's font while drawing with a larger one is exactly the
  // layout/draw disagreement that mis-positions a whole line.
  const int fontId = blockStyle.resolveFontId(baseFontId);

  // Per-paragraph RTL auto-detection: only when CSS/HTML didn't explicitly set direction.
  // Explicit dir="ltr" must be respected and not overridden by content heuristic.
  if (!blockStyle.directionDefined && hasRtlWord) {
    // Check the first few words for RTL letter codepoints (no heap allocation).
    const size_t wordsToScan = std::min(words.size(), RTL_PARAGRAPH_PROBE_WORDS);
    for (size_t i = 0; i < wordsToScan; ++i) {
      if (BidiUtils::startsWithRtl(wordStore.cstr(words[i]), BidiUtils::RTL_PARAGRAPH_PROBE_DEPTH)) {
        blockStyle.isRtl = true;
        break;
      }
    }
  }

  isNaturalAlign =
      blockStyle.alignment == CssTextAlign::Justify ||
      (blockStyle.isRtl ? blockStyle.alignment == CssTextAlign::Right : blockStyle.alignment == CssTextAlign::Left);

  // Ensure SD card font glyph metrics are loaded before measuring word widths.
  // For flash-based fonts measuresFromSdTable() returns false and this block is skipped
  // entirely — no heap allocation. For SD card fonts this reads glyph metadata
  // (advanceX only, no bitmaps) for all unique codepoints in this paragraph so
  // that calculateWordWidths() can measure text without on-demand SD I/O.
  const bool hyphenationActive = hyphenationEnabled && !blockStyle.suppressHyphens;
  if (renderer.measuresFromSdTable(fontId)) {
    // Style mask: only ask the SD font to load advances for styles actually
    // used in this paragraph. Style index is the low two bits (regular/bold/
    // italic/bold-italic); the underline bit is irrelevant to advance metrics.
    uint8_t styleMask = 0;
    for (size_t i = 0; i < wordStyles.size(); ++i) {
      const auto s = wordStyles[i];
      styleMask |= static_cast<uint8_t>(1u << (static_cast<uint8_t>(s) & 0x03));
      if (i < wordFocusBoundary.size() && wordFocusBoundary[i] != 0) {
        const auto bold = static_cast<uint8_t>(s | EpdFontFamily::BOLD);
        styleMask |= static_cast<uint8_t>(1u << (bold & 0x03));
      }
    }
    if (styleMask == 0) styleMask = 0x01;  // defensive: regular only
    // Hand the arena chunks over as packed NUL-separated word runs. Two small
    // pointer tables (~8 B per live chunk) instead of per-word iteration.
    std::vector<const char*> segments;
    std::vector<size_t> segmentLens;
    segments.reserve(wordStore.chunkCount());
    segmentLens.reserve(wordStore.chunkCount());
    for (size_t i = 0; i < wordStore.chunkCount(); ++i) {
      const char* data = wordStore.chunkData(i);
      if (!data) continue;  // retired chunk
      segments.push_back(data);
      segmentLens.push_back(wordStore.chunkUsed(i));
    }
    renderer.ensureSdCardFontReady(fontId, segments.data(), segmentLens.data(), segments.size(), words.size() > 1,
                                   hyphenationEnabled, styleMask);
  }

  const int pageWidth = viewportWidth;

  // Drop cap: claim the first letter before the widths are measured, so the shortened opening
  // word is measured as it will be drawn.
  if (blockStyle.dropCapLines > 0 && !dropCapResolved) {
    dropCapResolved = true;
    if (!prepareDropCap(renderer, fontId, pageWidth, lineCompression)) {
      blockStyle.dropCapLines = 0;  // letter stays in the text and renders inline
    } else if (words.empty()) {
      return;  // the paragraph was the single letter
    }
  }

  auto wordWidths = calculateWordWidths(renderer, fontId);

  // The lines beside the enlarged letter, laid out against the reserved column, then removed
  // from the pass so the rest of the paragraph flows at full width through the usual DP.
  if (blockStyle.hasDropCap()) {
    const std::vector<size_t> dropCapBreaks =
        computeDropCapLineBreaks(renderer, fontId, pageWidth, wordWidths, wordContinues, wordNoSpaceBefore);
    for (size_t i = 0; i < dropCapBreaks.size(); ++i) {
      extractLine(i, pageWidth, wordWidths, wordContinues, wordNoSpaceBefore, dropCapBreaks, processLine, renderer,
                  fontId);
    }
    if (!dropCapBreaks.empty()) {
      const size_t consumed = skipCarriedSpaces(dropCapBreaks.back(), words.size());
      consumeWords(consumed);
      wordWidths.erase(wordWidths.begin(), wordWidths.begin() + std::min(consumed, wordWidths.size()));
    }
    // Cleared together: the column is behind us, so the remaining lines take the full width,
    // and the paragraph tail's own first line -- which reaches extractLine with breakIndex 0
    // like any other -- cannot pick the enlarged letter up and draw it a second time.
    blockStyle.dropCapLines = 0;
    blockStyle.dropCapIndent = 0;
    dropCap = TextBlock::DropCap{};
    firstWordOffsetAtDropCap = false;
    dropCapLinesEmitted = true;
    if (words.empty()) return;
  }

  std::vector<size_t> lineBreakIndices;
  if (hyphenationActive) {
    // Use greedy layout that can split words mid-loop when a hyphenated prefix fits.
    lineBreakIndices =
        computeHyphenatedLineBreaks(renderer, fontId, pageWidth, wordWidths, wordContinues, wordNoSpaceBefore);
  } else {
    lineBreakIndices = computeLineBreaks(renderer, fontId, pageWidth, wordWidths, wordContinues, wordNoSpaceBefore);
  }
  const size_t lineCount = includeLastLine ? lineBreakIndices.size() : lineBreakIndices.size() - 1;

  for (size_t i = 0; i < lineCount; ++i) {
    linesAfterCurrent = includeLastLine ? static_cast<int>(lineCount - 1 - i) : -1;
    extractLine(i, pageWidth, wordWidths, wordContinues, wordNoSpaceBefore, lineBreakIndices, processLine, renderer,
                fontId);
  }
  linesAfterCurrent = -1;

  // Remove consumed words so size() reflects only remaining words
  if (lineCount > 0) {
    firstLineConsumed = true;
    consumeWords(lineBreakIndices[lineCount - 1]);
  }
}

void ParsedText::consumeWords(const size_t consumed) {
  if (consumed == 0) return;
  words.erase(words.begin(), words.begin() + consumed);
  wordStyles.erase(wordStyles.begin(), wordStyles.begin() + consumed);
  wordContinues.erase(wordContinues.begin(), wordContinues.begin() + consumed);
  wordNoSpaceBefore.erase(wordNoSpaceBefore.begin(), wordNoSpaceBefore.begin() + consumed);
  wordFocusBoundary.erase(wordFocusBoundary.begin(), wordFocusBoundary.begin() + consumed);
  if (!wordFonts.empty()) {
    const size_t wfConsumed = std::min(consumed, wordFonts.size());
    wordFonts.erase(wordFonts.begin(), wordFonts.begin() + wfConsumed);
  }
  wordLinkIds.erase(wordLinkIds.begin(), wordLinkIds.begin() + consumed);
  eraseVisibleOffsetPrefix(consumed);
  if (!rubyTexts.empty()) {
    const size_t rtConsumed = std::min(consumed, rubyTexts.size());
    rubyTexts.erase(rubyTexts.begin(), rubyTexts.begin() + rtConsumed);
  }
}

// The first word of a line may have its ruby characters wider than the word (the base text). In that case, we need to
// move the base text to the right a bit so that ruby text doesn't overflow the left border, and it is still centered
// over the base text. This function calculates how much we need to move the base text to the right.
int ParsedText::calculateRubyExtraStartOffset(const size_t wordIdx, const size_t maxWordIdx,
                                              const GfxRenderer& renderer, const int fontId) const {
  if (rubyTexts.empty() || wordIdx >= rubyTexts.size() || rubyTexts[wordIdx].empty() ||
      (wordStyles[wordIdx] & EpdFontFamily::RUBY_CONTINUE) != 0) {
    return 0;
  }

  size_t groupWordCount = 1;
  while (wordIdx + groupWordCount < maxWordIdx &&
         (wordStyles[wordIdx + groupWordCount] & EpdFontFamily::RUBY_CONTINUE) != 0) {
    groupWordCount++;
  }
  int groupActualWidth = 0;
  for (size_t k = 0; k < groupWordCount; ++k) {
    groupActualWidth += measureWordWidth(renderer, fontId, wordAt(wordIdx + k), getWordStyleAt(wordIdx + k),
                                         blockStyle.letterSpacing, false, wordSpacingPercent);
  }
  const int rubyWidth = ruby::advance(renderer, fontId, rubyTexts[wordIdx].c_str(), blockStyle.letterSpacing,
                                      ruby::horizontalScale(renderer, fontId));
  if (rubyWidth <= groupActualWidth) {
    return 0;
  }

  // The ruby extends past the first base character by 1 unit (1 / 2M of the difference).
  // At the start of a line there is no preceding character to absorb overhang, so this
  // 1 unit must be reserved as a visual indent so ruby does not overflow the left margin.
  return (rubyWidth - groupActualWidth) / (2 * static_cast<int>(groupWordCount));
}

// The last ruby group on a line may have its ruby characters wider than the group's base text.
// The right unit of overhang protrudes past the last base character. This function returns
// the amount of right-margin space that must be reserved so the ruby does not overflow the right
// border. It mirrors calculateRubyExtraStartOffset.
int ParsedText::calculateRubyExtraEndOffset(const size_t lineStartIdx, const size_t lineBreakIdx,
                                            const GfxRenderer& renderer, const int fontId) const {
  if (rubyTexts.empty() || lineBreakIdx == 0 || lineStartIdx >= lineBreakIdx) {
    return 0;
  }

  // Walk backwards from the last word to find the leader of the last ruby group on the line.
  size_t leaderIdx = lineBreakIdx - 1;
  while (leaderIdx > lineStartIdx && (wordStyles[leaderIdx] & EpdFontFamily::RUBY_CONTINUE) != 0) {
    leaderIdx--;
  }

  // leaderIdx must be a ruby group leader (non-empty ruby, no RUBY_CONTINUE flag).
  if (leaderIdx >= rubyTexts.size() || rubyTexts[leaderIdx].empty() ||
      (wordStyles[leaderIdx] & EpdFontFamily::RUBY_CONTINUE) != 0) {
    return 0;
  }

  // Measure the group.
  int groupActualWidth = 0;
  for (size_t k = leaderIdx; k < lineBreakIdx; ++k) {
    groupActualWidth += measureWordWidth(renderer, fontId, wordAt(k), getWordStyleAt(k), blockStyle.letterSpacing,
                                         false, wordSpacingPercent);
  }
  const int rubyWidth = ruby::advance(renderer, fontId, rubyTexts[leaderIdx].c_str(), blockStyle.letterSpacing,
                                      ruby::horizontalScale(renderer, fontId));
  if (rubyWidth <= groupActualWidth) {
    return 0;
  }

  const int m = static_cast<int>(lineBreakIdx - leaderIdx);
  const int delta = rubyWidth - groupActualWidth;
  return delta - (delta * (2 * m - 1)) / (2 * m);
}

std::vector<uint16_t> ParsedText::calculateWordWidths(const GfxRenderer& renderer, const int fontId) {
  std::vector<uint16_t> wordWidths;
  wordWidths.reserve(words.size());

  for (size_t i = 0; i < words.size(); ++i) {
    // A word with an inline font-size measures with its own font -- the widths feed the line
    // breaker and the x positions, so measuring here with the block font while drawing with
    // the override is exactly the layout/draw disagreement resolveFontId() exists to prevent.
    wordWidths.push_back(
        scaleWordWidth(measureFocusWordWidth(renderer, effectiveWordFont(i, fontId), wordAt(i), getWordStyleAt(i),
                                             wordFocusBoundary[i], blockStyle.letterSpacing, false, wordSpacingPercent),
                       effectiveWordScale(i)));
  }

  // Adjust widths for ruby groups to comply with JLReq standards
  if (!rubyTexts.empty()) {
    const uint16_t rubyScale = ruby::horizontalScale(renderer, fontId);
    struct RubyGroupInfo {
      size_t start;
      size_t count;
      int baseWidth;
      int rubyWidth;
      int leftStickOut;
      int rightStickOut;
      int firstCharWidth;
      int lastCharWidth;
    };

    std::vector<RubyGroupInfo> groups;
    groups.reserve(rubyTexts.size());
    for (size_t i = 0; i < words.size(); ++i) {
      if (i < rubyTexts.size() && !rubyTexts[i].empty() && (wordStyles[i] & EpdFontFamily::RUBY_CONTINUE) == 0) {
        RubyGroupInfo g;
        g.start = i;
        g.baseWidth = wordWidths[i];
        g.count = 1;
        while (i + g.count < words.size() && (wordStyles[i + g.count] & EpdFontFamily::RUBY_CONTINUE) != 0) {
          g.baseWidth += wordWidths[i + g.count];
          g.count++;
        }
        g.rubyWidth = ruby::advance(renderer, fontId, rubyTexts[i].c_str(), blockStyle.letterSpacing, rubyScale);

        const int delta = g.rubyWidth - g.baseWidth;
        if (delta > 0) {
          const int totalUnits = 2 * static_cast<int>(g.count);
          g.leftStickOut = delta / totalUnits;
          g.rightStickOut = delta - (delta * (totalUnits - 1)) / totalUnits;
        } else {
          g.leftStickOut = 0;
          g.rightStickOut = 0;
        }

        char firstChar[5] = {}, lastChar[5] = {};
        utf8EncodeCodepoint(firstCodepoint(rubyTexts[i]), firstChar);
        utf8EncodeCodepoint(lastCodepoint(rubyTexts[i]), lastChar);

        g.firstCharWidth = ruby::advance(renderer, fontId, firstChar, blockStyle.letterSpacing, rubyScale);
        g.lastCharWidth = ruby::advance(renderer, fontId, lastChar, blockStyle.letterSpacing, rubyScale);

        groups.push_back(g);
        i += g.count - 1;
      }
    }

    // Adjust widths based on adjacent characters and group-to-group spacing
    for (size_t gIdx = 0; gIdx < groups.size(); ++gIdx) {
      const auto& g = groups[gIdx];
      const size_t nextIdx = g.start + g.count;
      const int delta = g.rubyWidth - g.baseWidth;

      // 1. Spacing between base characters inside the group (if M >= 2 and ruby is wider)
      if (g.count >= 2 && delta > 0) {
        const int totalUnits = 2 * static_cast<int>(g.count);
        int prevCumulative = g.leftStickOut;
        for (size_t k = 0; k + 1 < g.count; ++k) {
          const int targetUnits = 1 + 2 * (static_cast<int>(k) + 1);
          const int nextCumulative = (delta * targetUnits) / totalUnits;
          wordWidths[g.start + k] += (nextCumulative - prevCumulative);
          prevCumulative = nextCumulative;
        }
      }

      const bool prevIsAdjacentRuby = (gIdx > 0 && groups[gIdx - 1].start + groups[gIdx - 1].count == g.start);
      const bool nextIsAdjacentRuby = (gIdx + 1 < groups.size() && groups[gIdx + 1].start == nextIdx);

      // 2. Preceding character (left overhang into regular text)
      if (g.start > 0 && !prevIsAdjacentRuby && g.leftStickOut > 0) {
        // Chromium would use something like `wordWidths[g.start - 1] / 2`, but
        // when two text blocks have ruby annotations twice as wide as their base
        // text and are separated by a half-width Latin letter, as in
        // `<ruby>諺<rt>ことわざ</rt></ruby>L<ruby>諺<rt>ことわざ</rt></ruby>`,
        // the two ruby annotation blocks would touch, potentially causing readers
        // to misread them. Chromium has additional code to handle this case, but
        // I want to avoid adding that complexity, so I use
        // `wordWidths[g.start - 1] / 4` instead of `/ 2`. A quarter of a kana's
        // width in the base text is equivalent to half a kana's width in the ruby
        // annotation, which is why I chose 4 as the divisor.
        const int maxLeftOverhang = std::min(g.firstCharWidth / 2, wordWidths[g.start - 1] / 4);
        if (g.leftStickOut > maxLeftOverhang) {
          wordWidths[g.start - 1] += (g.leftStickOut - maxLeftOverhang);
        }
      }

      // 3. Succeeding character (adjacent ruby collision or right overhang into regular text)
      if (nextIdx < words.size()) {
        if (nextIsAdjacentRuby) {
          const int collision = g.rightStickOut + groups[gIdx + 1].leftStickOut;
          if (collision > 0) {
            wordWidths[g.start + g.count - 1] += collision;
          }
        } else if (g.rightStickOut > 0) {
          const int maxRightOverhang = std::min(g.lastCharWidth / 2, wordWidths[nextIdx] / 4);
          if (g.rightStickOut > maxRightOverhang) {
            wordWidths[g.start + g.count - 1] += (g.rightStickOut - maxRightOverhang);
          }
        }
      }
    }
  }

  return wordWidths;
}

// A no-break space carried across a soft wrap must not indent the next line.
size_t ParsedText::skipCarriedSpaces(size_t lineStart, const size_t end) const {
  while (lineStart + 1 < end && wordContinues[lineStart] && wordAt(lineStart) == " ") ++lineStart;
  return lineStart;
}

// A group of attached words that is wider than the line has to break somewhere: before the last no-break
// space that fits, which the next line then skips, or else after the last word that fits. A run of spaces
// stays together.
bool ParsedText::canBreakWideGroupBefore(const size_t wordIndex) const {
  return wordContinues[wordIndex] && wordAt(wordIndex) == " " && wordAt(wordIndex - 1) != " ";
}

std::vector<size_t> ParsedText::computeLineBreaks(const GfxRenderer& renderer, const int fontId, const int pageWidth,
                                                  std::vector<uint16_t>& wordWidths, std::vector<bool>& continuesVec,
                                                  std::vector<bool>& noSpaceBeforeVec) {
  if (words.empty()) {
    return {};
  }

  // Line 0 of THIS pass, through the same resolver extractLine uses: after a drop cap's
  // lines the paragraph tail re-enters here as line 0 with no first-line indent, and a
  // width measured against one the drawing would not apply breaks the line short.
  const int firstLineIndent = resolveLineIndent(0, renderer, fontId);

  // Ensure any word that would overflow even as the first entry on a line is split using fallback hyphenation.
  for (size_t i = 0; i < wordWidths.size(); ++i) {
    // First word needs to fit in reduced width if there's an indent
    const int effectiveWidth = i == 0 ? pageWidth - firstLineIndent : pageWidth;
    while (wordWidths[i] > effectiveWidth) {
      if (!hyphenateWordAtIndex(i, effectiveWidth, renderer, fontId, wordWidths, /*allowFallbackBreaks=*/true)) {
        break;
      }
    }
  }

  const size_t totalWordCount = words.size();

  // DP table to store the minimum badness (cost) of lines starting at index i
  std::vector<int> dp(totalWordCount);
  // 'ans[i]' stores the index 'j' of the *last word* in the optimal line starting at 'i'
  std::vector<size_t> ans(totalWordCount);

  // Base Case
  dp[totalWordCount - 1] = 0;
  ans[totalWordCount - 1] = totalWordCount - 1;

  for (int i = totalWordCount - 2; i >= 0; --i) {
    int currlen = 0;
    dp[i] = MAX_COST;

    // First line has reduced width due to text-indent
    const int effectivePageWidth = i == 0 ? pageWidth - firstLineIndent : pageWidth;

    const size_t lineStart =
        i > 0 || firstLineConsumed ? skipCarriedSpaces(static_cast<size_t>(i), totalWordCount) : static_cast<size_t>(i);
    size_t wideGroupEnd = lineStart;
    bool breaksAtSpace = false;  // wideGroupEnd is followed by a no-break space

    for (size_t j = lineStart; j < totalWordCount; ++j) {
      // Add space before word j, unless it's the first word on the line or a continuation
      int gap = 0;
      if (j > lineStart && continuesVec[j]) {
        // Attached and breakable-attached boundaries both use kerning when kept on one line.
        gap = renderer.getKerning(fontId, lastCodepoint(wordAt(j - 1)), firstCodepoint(wordAt(j)),
                                  getWordStyleAt(j - 1), blockStyle.characterSpacing);
      } else if (j > lineStart && noSpaceBeforeVec[j]) {
        gap = blockStyle.characterSpacing;
      } else if (j > lineStart) {
        gap = scaleSpace(renderer.getSpaceAdvance(fontId, lastCodepoint(wordAt(j - 1)), firstCodepoint(wordAt(j)),
                                                  getWordStyleAt(j - 1), blockStyle.letterSpacing),
                         wordSpacingPercent);
      }

      // Calculate extraStartOffset for the first word on the line (protect left margin)
      const int extraStartOffset =
          j == lineStart ? calculateRubyExtraStartOffset(lineStart, totalWordCount, renderer, fontId) : 0;

      currlen += wordWidths[j] + gap + extraStartOffset;

      if (currlen > effectivePageWidth) {
        break;
      }

      if (j + 1 < totalWordCount && !TokenBoundary::allowsBreak(continuesVec[j + 1], noSpaceBeforeVec[j + 1])) {
        const bool space = canBreakWideGroupBefore(j + 1);
        if (space || !breaksAtSpace) wideGroupEnd = j;
        breaksAtSpace = breaksAtSpace || space;
        continue;
      }

      const int extraEndOffset = calculateRubyExtraEndOffset(lineStart, j + 1, renderer, fontId);

      if (currlen + extraEndOffset > effectivePageWidth) {
        continue;  // Cannot split here as it would overflow the right margin
      }

      int cost;
      if (j == totalWordCount - 1) {
        cost = 0;  // Last line
      } else {
        const int remainingSpace = effectivePageWidth - currlen;
        // Use long long for the square to prevent overflow
        const long long cost_ll = static_cast<long long>(remainingSpace) * remainingSpace + dp[j + 1];

        if (cost_ll > MAX_COST) {
          cost = MAX_COST;
        } else {
          cost = static_cast<int>(cost_ll);
        }
      }

      // Favor longer lines when line-breaking costs are equal, to avoid unnecessary short lines in Chinese and Japanese
      // text.
      if (cost <= dp[i]) {
        dp[i] = cost;
        ans[i] = j;  // j is the index of the last word in this optimal line
      }
    }

    // Handle an oversized word or group: if no valid configuration found, force a line that ends at the
    // last no-break space that fits, or else after the last word that fits.
    // This prevents cascade failure where one oversized word breaks all preceding words
    if (dp[i] == MAX_COST) {
      ans[i] = wideGroupEnd;
      // Inherit cost from next word to allow subsequent words to find valid configurations
      if (wideGroupEnd + 1 < totalWordCount) {
        dp[i] = dp[wideGroupEnd + 1];
      } else {
        dp[i] = 0;
      }
    }
  }

  // Stores the index of the word that starts the next line (last_word_index + 1)
  std::vector<size_t> lineBreakIndices;
  size_t currentWordIndex = 0;

  while (currentWordIndex < totalWordCount) {
    size_t nextBreakIndex = ans[currentWordIndex] + 1;

    // Safety check: prevent infinite loop if nextBreakIndex doesn't advance
    if (nextBreakIndex <= currentWordIndex) {
      // Force advance by at least one word to avoid infinite loop
      nextBreakIndex = currentWordIndex + 1;
    }

    lineBreakIndices.push_back(nextBreakIndex);
    currentWordIndex = nextBreakIndex;
  }

  return lineBreakIndices;
}

// Builds break indices while opportunistically splitting the word that would overflow the current line.
std::vector<size_t> ParsedText::computeHyphenatedLineBreaks(const GfxRenderer& renderer, const int fontId,
                                                            const int pageWidth, std::vector<uint16_t>& wordWidths,
                                                            std::vector<bool>& continuesVec,
                                                            std::vector<bool>& noSpaceBeforeVec) {
  // Line 0 of THIS pass, through the same resolver extractLine uses: after a drop cap's
  // lines the paragraph tail re-enters here as line 0 with no first-line indent, and a
  // width measured against one the drawing would not apply breaks the line short.
  const int firstLineIndent = resolveLineIndent(0, renderer, fontId);

  std::vector<size_t> lineBreakIndices;
  size_t currentIndex = 0;
  bool isFirstLine = !firstLineConsumed;

  while (currentIndex < wordWidths.size()) {
    if (!isFirstLine) currentIndex = skipCarriedSpaces(currentIndex, wordWidths.size());
    const size_t lineStart = currentIndex;
    int lineWidth = 0;

    // First line has reduced width due to text-indent
    const int effectivePageWidth = isFirstLine ? pageWidth - firstLineIndent : pageWidth;

    // Consume as many words as possible for current line, splitting when prefixes fit
    while (currentIndex < wordWidths.size()) {
      const bool isFirstWord = currentIndex == lineStart;
      int spacing = 0;
      if (!isFirstWord && continuesVec[currentIndex]) {
        // Attached and breakable-attached boundaries both use kerning when kept on one line.
        spacing =
            renderer.getKerning(fontId, lastCodepoint(wordAt(currentIndex - 1)), firstCodepoint(wordAt(currentIndex)),
                                getWordStyleAt(currentIndex - 1), blockStyle.characterSpacing);
      } else if (!isFirstWord && noSpaceBeforeVec[currentIndex]) {
        spacing = blockStyle.characterSpacing;
      } else if (!isFirstWord) {
        spacing = scaleSpace(renderer.getSpaceAdvance(fontId, lastCodepoint(wordAt(currentIndex - 1)),
                                                      firstCodepoint(wordAt(currentIndex)),
                                                      getWordStyleAt(currentIndex - 1), blockStyle.letterSpacing),
                             wordSpacingPercent);
      }
      const int candidateWidth = spacing + wordWidths[currentIndex];

      // Word fits on current line
      if (lineWidth + candidateWidth <= effectivePageWidth) {
        lineWidth += candidateWidth;
        ++currentIndex;
        continue;
      }

      // Word would overflow — try to split based on hyphenation points
      const int availableWidth = effectivePageWidth - lineWidth - spacing;
      const bool allowFallbackBreaks = isFirstWord;  // Only for first word on line

      if (availableWidth > 0 &&
          hyphenateWordAtIndex(currentIndex, availableWidth, renderer, fontId, wordWidths, allowFallbackBreaks)) {
        // Prefix now fits; append it to this line and move to next line
        ++currentIndex;
        break;
      }

      // Could not split: force at least one word per line to avoid infinite loop
      if (currentIndex == lineStart) {
        ++currentIndex;
      }
      break;
    }

    // Don't break before a continuation word (e.g., orphaned "?" after "question").
    // Backtrack to the start of the continuation group so the whole group moves to the next line.
    const size_t overflowIndex = currentIndex;
    while (currentIndex > lineStart && currentIndex < wordWidths.size() &&
           !TokenBoundary::allowsBreak(continuesVec[currentIndex], noSpaceBeforeVec[currentIndex])) {
      --currentIndex;
    }
    if (currentIndex == lineStart) {
      // The group alone is wider than the line.
      currentIndex = overflowIndex;
      while (currentIndex > lineStart && !canBreakWideGroupBefore(currentIndex)) --currentIndex;
      if (currentIndex == lineStart) currentIndex = overflowIndex;
    }

    lineBreakIndices.push_back(currentIndex);
    isFirstLine = false;
  }

  return lineBreakIndices;
}

// Splits words[wordIndex] into prefix (adding a hyphen only when needed) and remainder when a legal breakpoint fits the
// available width.
bool ParsedText::hyphenateWordAtIndex(const size_t wordIndex, const int availableWidth, const GfxRenderer& renderer,
                                      const int fontId, std::vector<uint16_t>& wordWidths,
                                      const bool allowFallbackBreaks) {
  // Guard against invalid indices or zero available width before attempting to split.
  if (availableWidth <= 0 || wordIndex >= words.size()) {
    return false;
  }

  // Stable copy: Hyphenator and the prefix measurements below want std::string
  // semantics. Bounded by one word.
  const std::string word{wordAt(wordIndex)};  // brace-init: `word(` is an Arduino macro
  const auto style = getWordStyleAt(wordIndex);
  const uint8_t focusBoundary = wordFocusBoundary[wordIndex];
  // Prefix/remainder widths must use the same font AND scale the whole word was measured with.
  const int wordFont = effectiveWordFont(wordIndex, fontId);
  const uint16_t wordScale = effectiveWordScale(wordIndex);

  // Collect candidate breakpoints (byte offsets and hyphen requirements). Focus emphasis is a byte
  // annotation, so the hyphenator sees the whole word and every legal break is reachable.
  // Hangul breaks come first so they win a tie against a hyphenated break at the same width.
  // Without them a Korean word could only move down whole: hangulLineEndBreaks() was still
  // compiled but nothing called it, so syllable splitting at a line end silently did nothing.
  auto breakInfos = hangulLineEndBreaks(word);
  const auto hyphenBreaks = Hyphenator::breakOffsets(word, allowFallbackBreaks);
  breakInfos.insert(breakInfos.end(), hyphenBreaks.begin(), hyphenBreaks.end());
  if (breakInfos.empty()) {
    return false;
  }

  size_t chosenOffset = 0;
  int chosenWidth = -1;
  bool chosenNeedsHyphen = true;

  // Iterate over each legal breakpoint and retain the widest prefix that still fits.
  for (const auto& info : breakInfos) {
    const size_t offset = info.byteOffset;
    if (offset == 0 || offset >= word.size()) {
      continue;
    }

    const bool needsHyphen = info.requiresInsertedHyphen;
    const int prefixWidth =
        scaleWordWidth(measureFocusWordWidth(renderer, wordFont, word.substr(0, offset), style,
                                             focusBoundaryBefore(focusBoundary, offset), blockStyle.letterSpacing,
                                             needsHyphen, wordSpacingPercent),
                       wordScale);
    if (prefixWidth > availableWidth || prefixWidth <= chosenWidth) {
      continue;  // Skip if too wide or not an improvement
    }

    chosenWidth = prefixWidth;
    chosenOffset = offset;
    chosenNeedsHyphen = needsHyphen;
  }

  if (chosenWidth < 0) {
    // No hyphenation point produced a prefix that fits in the remaining space.
    return false;
  }

  uint32_t prefixLength = 0;
  const unsigned char* offsetPtr = reinterpret_cast<const unsigned char*>(word.data());
  const unsigned char* splitPtr = offsetPtr + chosenOffset;
  while (offsetPtr < splitPtr) {
    utf8NextCodepoint(&offsetPtr);
    prefixLength++;
  }
  const uint32_t remainderOffset = sourceOffsetAfter(visibleOffsetAt(wordIndex), prefixLength);

  // Split the word at the selected breakpoint. The prefix is materialized as a
  // fresh arena entry (with its visible hyphen, so it stays NUL-terminated);
  // the remainder aliases the original word's tail bytes and inherits the
  // original entry's release obligation via WordStore::suffix().
  // Stack buffer, not std::string: this runs mid-pagination, exactly when the
  // heap is under section-build pressure. The parser caps words at
  // MAX_WORD_SIZE (200) bytes; anything larger skips the split rather than
  // overflow (the word then breaks whole, as when no breakpoint fits).
  char prefixBuf[208];
  if (chosenOffset + 1 > sizeof(prefixBuf)) {
    return false;
  }
  memcpy(prefixBuf, word.data(), chosenOffset);
  size_t prefixLen = chosenOffset;
  if (chosenNeedsHyphen) {
    prefixBuf[prefixLen++] = '-';
  }
  WordStore::StoredWord prefixStored;
  if (!wordStore.append(prefixBuf, prefixLen, prefixStored)) {
    // OOM: skip the split; the word stays whole and the line breaks without it.
    return false;
  }
  const WordStore::StoredWord remainderStored = WordStore::suffix(words[wordIndex], chosenOffset);
  words[wordIndex] = prefixStored;
  wordStyles[wordIndex] =
      static_cast<EpdFontFamily::Style>(style | (chosenNeedsHyphen ? TextBlock::DISCRETIONARY_HYPHEN_FLAG : 0));

  // Insert the remainder word (with matching style and continuation flag) directly after the prefix.
  words.insert(words.begin() + wordIndex + 1, remainderStored);
  wordStyles.insert(wordStyles.begin() + wordIndex + 1, style);
  if (!wordFonts.empty()) {
    wordFonts.insert(wordFonts.begin() + wordIndex + 1, wordFonts[wordIndex]);
  }
  insertVisibleOffset(wordIndex + 1, remainderOffset);
  wordFocusBoundary.insert(wordFocusBoundary.begin() + wordIndex + 1, focusBoundaryAfter(focusBoundary, chosenOffset));
  wordLinkIds.insert(wordLinkIds.begin() + wordIndex + 1, wordLinkIds[wordIndex]);
  wordFocusBoundary[wordIndex] = focusBoundaryBefore(focusBoundary, chosenOffset);
  if (wordFocusBoundary[wordIndex] >= words[wordIndex].len) {
    wordStyles[wordIndex] = static_cast<EpdFontFamily::Style>(wordStyles[wordIndex] | EpdFontFamily::BOLD);
    wordFocusBoundary[wordIndex] = 0;
  }
  if (wordIndex + 1 <= rubyTexts.size()) {
    rubyTexts.insert(rubyTexts.begin() + wordIndex + 1, "");
  }

  // Continuation flag handling after splitting a word into prefix + remainder.
  //
  // The prefix keeps the original word's continuation flag so that no-break-space groups
  // stay linked. The remainder always gets continues=false because it starts on the next
  // line and is not attached to the prefix.
  //
  // Example: "200&#xA0;Quadratkilometer" produces tokens:
  //   [0] "200"               continues=false
  //   [1] " "                 continues=true
  //   [2] "Quadratkilometer"  continues=true   <-- the word being split
  //
  // After splitting "Quadratkilometer" at "Quadrat-" / "kilometer":
  //   [0] "200"         continues=false
  //   [1] " "           continues=true
  //   [2] "Quadrat-"    continues=true   (KEPT — still attached to the no-break group)
  //   [3] "kilometer"   continues=false  (NEW — starts fresh on the next line)
  //
  // This lets the backtracking loop keep the entire prefix group ("200 Quadrat-") on one
  // line, while "kilometer" moves to the next line.
  // wordContinues[wordIndex] is intentionally left unchanged — the prefix keeps its original attachment.
  wordContinues.insert(wordContinues.begin() + wordIndex + 1, false);
  wordNoSpaceBefore.insert(wordNoSpaceBefore.begin() + wordIndex + 1, false);

  // Update cached widths to reflect the new prefix/remainder pairing.
  wordWidths[wordIndex] = static_cast<uint16_t>(chosenWidth);
  const uint16_t remainderWidth = scaleWordWidth(
      measureFocusWordWidth(renderer, wordFont, wordStore.view(remainderStored), style,
                            wordFocusBoundary[wordIndex + 1], blockStyle.letterSpacing, false, wordSpacingPercent),
      wordScale);
  wordWidths.insert(wordWidths.begin() + wordIndex + 1, remainderWidth);
  return true;
}

// One line while extractLine() builds it. A per-word vector is empty when no word of the line
// needs it; the order is logical until placeWordsInVisualOrder() swaps in the visual one.
// The vectors are declared in the order they are allocated.
struct ParsedText::LineLayout {
  const GfxRenderer& renderer;
  const int fontId;
  // For every word of the paragraph, in logical order: word i of the line is at firstWord + i.
  const std::vector<uint16_t>& wordWidths;
  const std::vector<bool>& continuesVec;
  const std::vector<bool>& noSpaceBeforeVec;
  const size_t firstWord;
  const size_t wordCount;
  const int indent;
  const int effectivePageWidth;  // page width without the indent
  const bool isLastLine;
  // Room kept free for ruby that is wider than its word at either edge.
  int extraStartOffset = 0;
  int extraEndOffset = 0;
  LineWidth width{};  // in logical order
  CssTextAlign alignment = CssTextAlign::Left;
  int justifyExtra = 0;
  // Words are in visual order: visualOrderScratch, reorderedWidthsScratch and
  // reorderedFocusBoundaryScratch describe this line.
  bool reordered = false;
  uint16_t paragraphStartWord = UINT16_MAX;

  std::vector<std::string> rubyTexts{};
  std::vector<std::string> words{};
  std::vector<EpdFontFamily::Style> styles{};
  std::vector<int32_t> fonts{};
  std::vector<int16_t> xPos{};
  std::vector<TextBlock::LinkSpan> links{};
  std::vector<uint8_t> linkIds{};  // one per entry of links
  std::vector<std::string> displayForms{};
  std::vector<TextBlock::SourceRange> sourceRanges{};
  std::vector<uint8_t> focusBoundaries{};
  std::vector<uint16_t> focusSplitX{};
};

void ParsedText::extractLine(const size_t breakIndex, const int pageWidth, const std::vector<uint16_t>& wordWidths,
                             const std::vector<bool>& continuesVec, const std::vector<bool>& noSpaceBeforeVec,
                             const std::vector<size_t>& lineBreakIndices,
                             const std::function<void(std::unique_ptr<TextBlock>, uint32_t)>& processLine,
                             const GfxRenderer& renderer, const int fontId) {
  const size_t lineBreak = lineBreakIndices[breakIndex];
  size_t lastBreakAt = breakIndex > 0 ? lineBreakIndices[breakIndex - 1] : 0;
  if (breakIndex > 0 || firstLineConsumed) lastBreakAt = skipCarriedSpaces(lastBreakAt, lineBreak);
  const size_t lineWordCount = lineBreak - lastBreakAt;
  const uint32_t lineVisibleOffset = visibleOffsetAt(lastBreakAt);

  const int firstLineIndent = resolveLineIndent(breakIndex, renderer, fontId);
  LineLayout line{renderer,
                  fontId,
                  wordWidths,
                  continuesVec,
                  noSpaceBeforeVec,
                  lastBreakAt,
                  lineWordCount,
                  firstLineIndent,
                  pageWidth - firstLineIndent,
                  breakIndex == lineBreakIndices.size() - 1};

  copyLineRuby(line);
  line.extraStartOffset = calculateRubyExtraStartOffset(lastBreakAt, lineBreak, renderer, fontId);
  line.extraEndOffset = calculateRubyExtraEndOffset(lastBreakAt, lineBreak, renderer, fontId);
  copyLineWords(line);
  line.width = measureLine(line);

  // For RTL, implicit/default Left alignment becomes Right alignment.
  // Explicit text-align:left must remain left for CSS correctness.
  line.alignment = (blockStyle.isRtl && !blockStyle.textAlignDefined && blockStyle.alignment == CssTextAlign::Left)
                       ? CssTextAlign::Right
                       : blockStyle.alignment;

  // For justified text, compute per-gap extra to distribute remaining space evenly.
  // extraEndOffset reserves space for any ruby group at the right edge of the line.
  const int spareSpace =
      line.effectivePageWidth - line.extraStartOffset - line.extraEndOffset - line.width.words - line.width.naturalGaps;
  line.justifyExtra = (line.alignment == CssTextAlign::Justify && !line.isLastLine)
                          ? computeJustifyExtra(spareSpace, line.width.gapCount)
                          : 0;

  // BiDi processing: reorder words with UAX#9 in full-line context.
  visualOrderScratch.clear();
  visualOrderScratch.reserve(line.wordCount);
  // Skip expensive visual-order resolution for pure LTR paragraphs that have no RTL words.
  const bool shouldResolveVisualOrder = blockStyle.isRtl || hasRtlWord;
  line.reordered =
      shouldResolveVisualOrder && BidiUtils::computeVisualWordOrder(line.words, blockStyle.isRtl, visualOrderScratch);

  line.xPos.reserve(line.wordCount);
  if (line.reordered) {
    placeWordsInVisualOrder(line);
  } else if (blockStyle.isRtl) {
    placeWordsRightToLeft(line);
  } else {
    placeWordsLeftToRight(line);
  }

  collectLineLinks(line);
  collectDisplayForms(line);

  // Fast path: no word on this line carries focus emphasis, so pass empty boundary/suffixX
  // vectors. TextBlock pays zero per-word RAM cost for these annotations when they are empty.
  bool lineHasFocusSplit = false;
  for (size_t i = 0; i < line.wordCount; i++) {
    if (focusBoundaryAt(line, i) != 0) {
      lineHasFocusSplit = true;
      break;
    }
  }

  collectSourceRanges(line);
  if (lineHasFocusSplit) measureFocusSplits(line);

  // TextBlock flattens the vectors into its arena; they stay owned by the line and die at return.
  auto block = makeUniqueNoThrow<TextBlock>(line.words, line.xPos, line.styles, line.focusBoundaries, line.focusSplitX,
                                            blockStyle, std::move(line.rubyTexts), line.fonts, std::move(line.links),
                                            line.sourceRanges, line.paragraphStartWord, line.displayForms);
  if (!block || !block->valid()) {
    LOG_ERR("PTX", "Dropping line: TextBlock or arena allocation failed");
    // Latch through the same flag as addWord() OOM: the caller releases the
    // consumed words right after this returns, so without it the section
    // would commit with this line silently missing.
    droppedWords = true;
    return;
  }
  if (breakIndex == 0 && dropCap.present()) block->setDropCap(dropCap);
  processLine(std::move(block), lineVisibleOffset);
}

void ParsedText::copyLineRuby(LineLayout& line) const {
  // Sized only when this block actually carries ruby. TextBlock's constructor discards an
  // all-empty rubyTexts anyway (see the invariant there), so building one per line for a
  // ruby-less block allocates a vector and default-constructs a string per word, has
  // hasRuby() scan all of them to prove they are empty, and frees them again -- for every line
  // of every paragraph. Every read of it is already bounds-checked.
  if (!rubyTexts.empty() && line.firstWord < rubyTexts.size()) {
    line.rubyTexts.resize(line.wordCount);
    const size_t copyCount = std::min(line.firstWord + line.wordCount, rubyTexts.size()) - line.firstWord;
    std::copy(rubyTexts.begin() + line.firstWord, rubyTexts.begin() + line.firstWord + copyCount,
              line.rubyTexts.begin());
  }
}

void ParsedText::copyLineWords(LineLayout& line) const {
  line.words.reserve(line.wordCount);
  line.styles.reserve(line.wordCount);
  // Sliced only when the block carries per-word fonts; stays empty (no allocation) otherwise.
  if (!wordFonts.empty()) {
    line.fonts.reserve(line.wordCount);
  }

  bool lineHasFontOverride = false;
  for (size_t i = 0; i < line.wordCount; ++i) {
    // Copy out of the arena: TextBlock construction and bidi reorder
    // want owning strings. Bounded by one line; the arena bytes are released
    // by the consumed-prefix pass in layoutAndExtractLines.
    std::string word{wordAt(line.firstWord + i)};  // brace-init: `word(` is an Arduino macro
    if (containsSoftHyphen(word)) {
      stripSoftHyphensInPlace(word);
    }
    line.words.push_back(std::move(word));
    line.styles.push_back(getWordStyleAt(line.firstWord + i));
    if (!wordFonts.empty()) {
      const int32_t wf = line.firstWord + i < wordFonts.size() ? wordFonts[line.firstWord + i] : 0;
      line.fonts.push_back(wf);
      if (wf != 0) lineHasFontOverride = true;
    }
  }
  // A block-level wordFonts only means SOME word in the block is sized. THIS line's slice may
  // still be all zero (the sized span sat on an earlier/later line); drop it so TextBlock keeps
  // the no-fonts arena layout and addLineToPage skips its per-word scan for this line.
  if (!lineHasFontOverride) {
    line.fonts.clear();
  }
}

ParsedText::LineWidth ParsedText::measureLine(const LineLayout& line) const {
  // Calculate total word width for this line, count actual word gaps,
  // and accumulate total natural gap widths (including space kerning adjustments).
  int lineWordWidthSum = 0;
  size_t actualGapCount = 0;
  int totalNaturalGaps = 0;

  for (size_t wordIdx = 0; wordIdx < line.wordCount; wordIdx++) {
    lineWordWidthSum += line.wordWidths[line.firstWord + wordIdx];
    if (wordIdx == 0) continue;
    const size_t boundaryIdx = line.firstWord + wordIdx;
    const bool isStretchableSpace =
        line.words[wordIdx] == " " && wordIdx + 1 < line.wordCount && line.continuesVec[boundaryIdx + 1];
    if (TokenBoundary::isJustifiableGap(line.continuesVec[boundaryIdx], isStretchableSpace)) {
      actualGapCount++;
    }
    if (line.continuesVec[boundaryIdx]) {
      totalNaturalGaps += line.renderer.getKerning(line.fontId, lastCodepoint(line.words[wordIdx - 1]),
                                                   firstCodepoint(line.words[wordIdx]), line.styles[wordIdx - 1],
                                                   blockStyle.characterSpacing);
    } else if (line.noSpaceBeforeVec[boundaryIdx]) {
      // Same tracking the placeWords functions add at a CJK boundary, so the line's measured
      // width and its drawn x positions agree.
      totalNaturalGaps += blockStyle.characterSpacing;
    } else {
      totalNaturalGaps += scaleSpace(line.renderer.getSpaceAdvance(line.fontId, lastCodepoint(line.words[wordIdx - 1]),
                                                                   firstCodepoint(line.words[wordIdx]),
                                                                   line.styles[wordIdx - 1], blockStyle.letterSpacing),
                                     wordSpacingPercent);
    }
  }
  return {lineWordWidthSum, actualGapCount, totalNaturalGaps};
}

void ParsedText::moveWordsToVisualOrder(LineLayout& line, std::vector<std::string>& reorderedRubyScratch) {
  reorderedWordsScratch.clear();
  reorderedStylesScratch.clear();
  reorderedFontsScratch.clear();
  reorderedWidthsScratch.clear();
  reorderedContinuesScratch.clear();
  reorderedNoSpaceBeforeScratch.clear();
  reorderedFocusBoundaryScratch.clear();
  reorderedWordsScratch.reserve(visualOrderScratch.size());
  reorderedStylesScratch.reserve(visualOrderScratch.size());
  reorderedWidthsScratch.reserve(visualOrderScratch.size());
  reorderedContinuesScratch.reserve(visualOrderScratch.size());
  reorderedNoSpaceBeforeScratch.reserve(visualOrderScratch.size());
  reorderedFocusBoundaryScratch.reserve(visualOrderScratch.size());
  if (!line.fonts.empty()) {
    reorderedFontsScratch.reserve(visualOrderScratch.size());
  }

  reorderedRubyScratch.reserve(visualOrderScratch.size());

  for (size_t i = 0; i < visualOrderScratch.size(); ++i) {
    const uint16_t src = visualOrderScratch[i];
    reorderedWordsScratch.push_back(std::move(line.words[src]));
    reorderedStylesScratch.push_back(line.styles[src]);
    if (!line.fonts.empty()) {
      reorderedFontsScratch.push_back(line.fonts[src]);
    }
    reorderedRubyScratch.push_back(src < line.rubyTexts.size() ? std::move(line.rubyTexts[src]) : std::string{});
    reorderedWidthsScratch.push_back(line.wordWidths[line.firstWord + src]);
    reorderedFocusBoundaryScratch.push_back(wordFocusBoundary[line.firstWord + src]);

    // Continuation means "no break/gap between two adjacent logical tokens".
    // After visual reordering (common in RTL), an adjacent logical pair can appear
    // as either (prev -> curr) or (curr -> prev) in visual order; preserve both.
    bool continues = false;
    if (i > 0) {
      const size_t prevSrc = visualOrderScratch[i - 1];
      const size_t currSrc = src;
      const bool forwardAdjacent = currSrc == prevSrc + 1;
      const bool reverseAdjacent = prevSrc == currSrc + 1;

      if (forwardAdjacent && line.continuesVec[line.firstWord + currSrc]) {
        continues = true;
      } else if (reverseAdjacent && line.continuesVec[line.firstWord + prevSrc]) {
        continues = true;
      }
    }
    reorderedContinuesScratch.push_back(continues);
    reorderedNoSpaceBeforeScratch.push_back(!continues && line.noSpaceBeforeVec[line.firstWord + src]);
  }
}

ParsedText::LineWidth ParsedText::measureReorderedLine(const LineLayout& line) const {
  int reorderedWordWidthSum = 0;
  size_t reorderedGapCount = 0;
  int reorderedNaturalGaps = 0;
  for (size_t wordIdx = 0; wordIdx < reorderedWidthsScratch.size(); wordIdx++) {
    reorderedWordWidthSum += reorderedWidthsScratch[wordIdx];
    if (wordIdx > 0 && reorderedNoSpaceBeforeScratch[wordIdx]) {
      // Unicode break opportunity with no inserted Latin-style space. It is still
      // a stretchable gap for justified CJK/Korean text.
      reorderedGapCount++;
      reorderedNaturalGaps += blockStyle.characterSpacing;
    } else if (wordIdx > 0 && !reorderedContinuesScratch[wordIdx]) {
      reorderedGapCount++;
      reorderedNaturalGaps +=
          scaleSpace(line.renderer.getSpaceAdvance(line.fontId, lastCodepoint(reorderedWordsScratch[wordIdx - 1]),
                                                   firstCodepoint(reorderedWordsScratch[wordIdx]),
                                                   reorderedStylesScratch[wordIdx - 1], blockStyle.letterSpacing),
                     wordSpacingPercent);
    } else if (wordIdx > 0 && reorderedContinuesScratch[wordIdx]) {
      if (reorderedWordsScratch[wordIdx] == " " && wordIdx + 1 < reorderedWidthsScratch.size() &&
          reorderedContinuesScratch[wordIdx + 1]) {
        reorderedGapCount++;
      }
      reorderedNaturalGaps +=
          line.renderer.getKerning(line.fontId, lastCodepoint(reorderedWordsScratch[wordIdx - 1]),
                                   firstCodepoint(reorderedWordsScratch[wordIdx]), reorderedStylesScratch[wordIdx - 1],
                                   blockStyle.characterSpacing);
    }
  }
  return {reorderedWordWidthSum, reorderedGapCount, reorderedNaturalGaps};
}

int ParsedText::reorderedLineStart(const LineLayout& line, const int contentWidth) const {
  int xpos = 0;
  if (blockStyle.isRtl) {
    if (line.alignment == CssTextAlign::Right || line.alignment == CssTextAlign::Justify) {
      xpos = line.effectivePageWidth - contentWidth;
    } else if (line.alignment == CssTextAlign::Center) {
      xpos = (line.effectivePageWidth - contentWidth) / 2;
    }
  } else {
    // effectivePageWidth is already reduced by the indent, so the aligned positions below are
    // measured from the indented origin and must be shifted back onto it. That matters only
    // for a drop cap: resolveLineIndent reserves its column whatever the alignment, while a
    // first-line text-indent resolves to 0 unless the alignment is the natural one.
    xpos = line.indent;
    if (line.alignment == CssTextAlign::Right) {
      xpos = line.indent + line.effectivePageWidth - contentWidth;
    } else if (line.alignment == CssTextAlign::Center) {
      xpos = line.indent + (line.effectivePageWidth - contentWidth) / 2;
    }
  }
  return xpos;
}

void ParsedText::placeWordsInVisualOrder(LineLayout& line) {
  std::vector<std::string> reorderedRubyScratch;
  moveWordsToVisualOrder(line, reorderedRubyScratch);

  const LineWidth width = measureReorderedLine(line);
  const int reorderedSpare =
      line.effectivePageWidth - line.extraStartOffset - line.extraEndOffset - width.words - width.naturalGaps;
  const int reorderedJustifyExtra = (line.alignment == CssTextAlign::Justify && !line.isLastLine)
                                        ? computeJustifyExtra(reorderedSpare, width.gapCount)
                                        : 0;

  const int justifyContribution = (line.alignment == CssTextAlign::Justify && !line.isLastLine)
                                      ? reorderedJustifyExtra * static_cast<int>(width.gapCount)
                                      : 0;
  const int contentWidth = width.words + width.naturalGaps + justifyContribution;

  int xpos = reorderedLineStart(line, contentWidth);
  for (size_t wordIdx = 0; wordIdx < reorderedWidthsScratch.size(); wordIdx++) {
    line.xPos.push_back(static_cast<int16_t>(xpos));
    xpos += reorderedWidthsScratch[wordIdx];

    const bool nextIsContinuation =
        wordIdx + 1 < reorderedWidthsScratch.size() && reorderedContinuesScratch[wordIdx + 1];
    if (nextIsContinuation) {
      int advance = line.renderer.getKerning(line.fontId, lastCodepoint(reorderedWordsScratch[wordIdx]),
                                             firstCodepoint(reorderedWordsScratch[wordIdx + 1]),
                                             reorderedStylesScratch[wordIdx], blockStyle.characterSpacing);
      // wordIdx > 0 mirrors measureReorderedLine() (which skips index 0): a leading
      // no-break space must not receive justifyExtra, or the line over-stretches by one
      // gap and the last word is pushed past the right margin (issue #2185).
      if (wordIdx > 0 && reorderedWordsScratch[wordIdx] == " " && reorderedContinuesScratch[wordIdx] &&
          line.alignment == CssTextAlign::Justify && !line.isLastLine) {
        advance += reorderedJustifyExtra;
      }
      xpos += advance;
    } else if (wordIdx + 1 < reorderedWidthsScratch.size()) {
      const bool nextNoSpace = reorderedNoSpaceBeforeScratch[wordIdx + 1];
      int gap =
          nextNoSpace
              ? blockStyle.characterSpacing
              : scaleSpace(line.renderer.getSpaceAdvance(line.fontId, lastCodepoint(reorderedWordsScratch[wordIdx]),
                                                         firstCodepoint(reorderedWordsScratch[wordIdx + 1]),
                                                         reorderedStylesScratch[wordIdx], blockStyle.letterSpacing),
                           wordSpacingPercent);
      if (line.alignment == CssTextAlign::Justify && !line.isLastLine) {
        gap += reorderedJustifyExtra;
      }
      xpos += gap;
    }
  }

  line.words.swap(reorderedWordsScratch);
  line.styles.swap(reorderedStylesScratch);
  line.rubyTexts.swap(reorderedRubyScratch);
  if (!line.fonts.empty()) {
    line.fonts.swap(reorderedFontsScratch);
  }
}

// Positions the words of a line that keeps its logical order in an RTL paragraph.
void ParsedText::placeWordsRightToLeft(LineLayout& line) const {
  int xpos = line.effectivePageWidth;
  if (line.alignment == CssTextAlign::Left) {
    // Explicit left alignment in RTL context
    xpos = line.width.words + line.width.naturalGaps;
  } else if (line.alignment == CssTextAlign::Center) {
    xpos = (line.effectivePageWidth + line.width.words + line.width.naturalGaps) / 2;
  }
  // For Right and Justify, start from right edge (xpos = effectivePageWidth)

  for (size_t wordIdx = 0; wordIdx < line.wordCount; wordIdx++) {
    xpos -= line.wordWidths[line.firstWord + wordIdx];
    line.xPos.push_back(static_cast<int16_t>(xpos));

    const bool nextIsContinuation = wordIdx + 1 < line.wordCount && line.continuesVec[line.firstWord + wordIdx + 1];
    if (nextIsContinuation) {
      // Cross-boundary kerning for continuation words
      int advance = line.renderer.getKerning(line.fontId, lastCodepoint(line.words[wordIdx]),
                                             firstCodepoint(line.words[wordIdx + 1]), line.styles[wordIdx],
                                             blockStyle.characterSpacing);
      // wordIdx > 0: see placeWordsLeftToRight(), a leading no-break space is not a justifiable gap.
      if (wordIdx > 0 && line.words[wordIdx] == " " && line.continuesVec[line.firstWord + wordIdx] &&
          line.alignment == CssTextAlign::Justify && !line.isLastLine) {
        advance += line.justifyExtra;
      }
      xpos -= advance;
    } else {
      int gap = 0;
      bool nextNoSpace = false;
      if (wordIdx + 1 < line.wordCount) {
        nextNoSpace = line.noSpaceBeforeVec[line.firstWord + wordIdx + 1];
        gap = nextNoSpace ? blockStyle.characterSpacing
                          : scaleSpace(line.renderer.getSpaceAdvance(line.fontId, lastCodepoint(line.words[wordIdx]),
                                                                     firstCodepoint(line.words[wordIdx + 1]),
                                                                     line.styles[wordIdx], blockStyle.letterSpacing),
                                       wordSpacingPercent);
      }
      if (wordIdx + 1 < line.wordCount && line.alignment == CssTextAlign::Justify && !line.isLastLine) {
        gap += line.justifyExtra;
      }
      xpos -= gap;
    }
  }
}

void ParsedText::placeWordsLeftToRight(LineLayout& line) const {
  // See reorderedLineStart(): effectivePageWidth is measured from the indented
  // origin, so an aligned line has to be shifted back onto it to clear a drop cap column.
  int xpos = line.indent + line.extraStartOffset;
  if (line.alignment == CssTextAlign::Right) {
    xpos = line.indent + line.effectivePageWidth - line.width.words - line.width.naturalGaps;
  } else if (line.alignment == CssTextAlign::Center) {
    xpos = line.indent + (line.effectivePageWidth - line.width.words - line.width.naturalGaps) / 2;
  }

  for (size_t wordIdx = 0; wordIdx < line.wordCount; wordIdx++) {
    line.xPos.push_back(static_cast<int16_t>(xpos));

    const bool nextIsContinuation = wordIdx + 1 < line.wordCount && line.continuesVec[line.firstWord + wordIdx + 1];
    if (nextIsContinuation) {
      int advance = line.wordWidths[line.firstWord + wordIdx];
      advance += line.renderer.getKerning(line.fontId, lastCodepoint(line.words[wordIdx]),
                                          firstCodepoint(line.words[wordIdx + 1]), line.styles[wordIdx],
                                          blockStyle.characterSpacing);
      // wordIdx > 0 mirrors measureLine() (which skips index 0): a leading
      // no-break space must not receive justifyExtra, or the line over-stretches by one
      // gap and the last word is pushed past the right margin (issue #2185).
      if (wordIdx > 0 && line.words[wordIdx] == " " && line.continuesVec[line.firstWord + wordIdx] &&
          line.alignment == CssTextAlign::Justify && !line.isLastLine) {
        advance += line.justifyExtra;
      }
      xpos += advance;
    } else {
      int gap = 0;
      bool nextNoSpace = false;
      if (wordIdx + 1 < line.wordCount) {
        nextNoSpace = line.noSpaceBeforeVec[line.firstWord + wordIdx + 1];
        gap = nextNoSpace ? blockStyle.characterSpacing
                          : scaleSpace(line.renderer.getSpaceAdvance(line.fontId, lastCodepoint(line.words[wordIdx]),
                                                                     firstCodepoint(line.words[wordIdx + 1]),
                                                                     line.styles[wordIdx], blockStyle.letterSpacing),
                                       wordSpacingPercent);
      }
      if (wordIdx + 1 < line.wordCount && line.alignment == CssTextAlign::Justify && !line.isLastLine) {
        gap += line.justifyExtra;
      }
      xpos += line.wordWidths[line.firstWord + wordIdx] + gap;
    }
  }
}

size_t ParsedText::logicalWordAt(const LineLayout& line, const size_t idx) const {
  return line.firstWord + (line.reordered ? visualOrderScratch[idx] : idx);
}

uint8_t ParsedText::focusBoundaryAt(const LineLayout& line, const size_t idx) const {
  return line.reordered ? reorderedFocusBoundaryScratch[idx] : wordFocusBoundary[line.firstWord + idx];
}

void ParsedText::collectLineLinks(LineLayout& line) const {
  for (size_t i = 0; i < line.wordCount; i++) {
    const uint8_t linkId = wordLinkIds[logicalWordAt(line, i)];
    if (linkId == 0 || linkId > linkTargets.size()) continue;

    size_t spanIndex = 0;
    while (spanIndex < line.linkIds.size() && line.linkIds[spanIndex] != linkId) spanIndex++;
    int width = line.reordered ? reorderedWidthsScratch[i] : line.wordWidths[line.firstWord + i];
    const int right = line.xPos[i] + width;
    const int topLift =
        EpdFontFamily::isSup(line.styles[i]) ? line.renderer.getFontAscenderSize(line.fontId) * 2 / 5 : 0;

    if (spanIndex == line.linkIds.size()) {
      line.links.emplace_back();
      auto& span = line.links.back();
      strncpy(span.href, linkTargets[linkId - 1].c_str(), sizeof(span.href) - 1);
      span.href[sizeof(span.href) - 1] = '\0';
      span.x = line.xPos[i];
      span.width = static_cast<int16_t>(width);
      span.topLift = static_cast<int16_t>(topLift);
      line.linkIds.push_back(linkId);
    } else {
      auto& span = line.links[spanIndex];
      const int left = std::min<int>(span.x, line.xPos[i]);
      const int mergedRight = std::max<int>(span.x + span.width, right);
      span.x = static_cast<int16_t>(left);
      span.width = static_cast<int16_t>(mergedRight - left);
      span.topLift = std::max<int16_t>(span.topLift, static_cast<int16_t>(topLift));
    }
  }
}

void ParsedText::collectDisplayForms(LineLayout& line) const {
  // Complex-script words keep the form they were measured in (shaped, via
  // this layout's shaping memo) in the page cache, so page turns draw exactly
  // that without shaping. Empty when the line has none. A form that does not
  // fill the word's measured width (this pass shaped differently, e.g. the
  // memo was full and memory ran short; ruby or an inline font-size changed
  // the slot) is dropped, and the word resolves when drawn.
  for (size_t i = 0; hasComplexWord && i < line.wordCount; i++) {
    if (!ComplexShaper::containsComplexScript(line.words[i].c_str())) continue;
    if (line.displayForms.empty()) line.displayForms.resize(line.wordCount);
    std::string& form = line.displayForms[i];
    // The font and style layout measured the word in.
    const size_t logical = logicalWordAt(line, i);
    const int wordFont = effectiveWordFont(logical, line.fontId);
    const EpdFontFamily::Style wordStyle = getWordStyleAt(logical);
    if (!line.renderer.resolveForDisplay(wordFont, line.words[i].c_str(), wordStyle, form)) continue;
    const int measured = line.reordered ? reorderedWidthsScratch[i] : line.wordWidths[line.firstWord + i];
    const int formWidth =
        line.renderer.getTextAdvanceX(wordFont, GfxRenderer::LaidOutText{line.words[i].c_str(), form.c_str()},
                                      wordStyle, blockStyle.characterSpacing);
    if (formWidth != measured) {
      LOG_DBG("PTX", "Display form measures %d px, layout %d px: resolved when drawn", formWidth, measured);
      form.clear();
    }
  }
}

void ParsedText::collectSourceRanges(LineLayout& line) const {
  // Preserve source coordinates through visual reordering and discretionary hyphens.
  line.sourceRanges.reserve(line.wordCount);
  for (size_t i = 0; i < line.wordCount; ++i) {
    const size_t logical = logicalWordAt(line, i);
    if (!firstLineConsumed && logical == 0) line.paragraphStartWord = static_cast<uint16_t>(i);
    const uint32_t start = visibleOffsetAt(logical);
    const bool discretionaryHyphen = (wordStyles[logical] & TextBlock::DISCRETIONARY_HYPHEN_FLAG) != 0;
    const bool dropCapLetter = firstWordOffsetAtDropCap && logical == 0;
    uint32_t end = sourceOffsetAfter(start, countCodepoints(wordAt(logical)) - discretionaryHyphen + dropCapLetter);
    if (discretionaryHyphen) {
      line.styles[i] = static_cast<EpdFontFamily::Style>(line.styles[i] | TextBlock::DISCRETIONARY_HYPHEN_FLAG);
    }
    if (logical + 1 < words.size() && visibleOffsetAt(logical + 1) > start) {
      end = std::min(end, visibleOffsetAt(logical + 1));
    }
    line.sourceRanges.push_back({start, end});
  }
}

void ParsedText::measureFocusSplits(LineLayout& line) const {
  // Each word is one TextBlock entry carrying its own boundary and an offset
  // to the second visual run: the bold prefix in RTL, the regular suffix in LTR.
  line.focusBoundaries.reserve(line.wordCount);
  line.focusSplitX.reserve(line.wordCount);

  for (size_t i = 0; i < line.wordCount; i++) {
    const uint8_t boundary = focusBoundaryAt(line, i);
    const int32_t slot = !line.fonts.empty() ? line.fonts[i] : 0;
    const int slotFont = TextBlock::fontOfSlot(slot);
    const int wordFont = slotFont != 0 ? slotFont : line.fontId;
    // An x INSIDE the word, so it scales with the word it indexes into.
    const uint16_t wordScale = TextBlock::scaleOfSlot(slot);
    line.focusBoundaries.push_back(boundary);
    const auto style = static_cast<EpdFontFamily::Style>(line.styles[i] & ~TextBlock::DISCRETIONARY_HYPHEN_FLAG);
    const bool rtl = BidiUtils::startsWithRtl(line.words[i].c_str());
    line.focusSplitX.push_back(
        boundary == 0 ? 0
                      : scaleWordWidth(rtl ? measureFocusRtlSplitAdvance(line.renderer, wordFont, line.words[i], style,
                                                                         boundary, blockStyle.letterSpacing)
                                           : measureFocusPrefixAdvance(line.renderer, wordFont, line.words[i], style,
                                                                       boundary, blockStyle.letterSpacing),
                                       wordScale));
  }
}

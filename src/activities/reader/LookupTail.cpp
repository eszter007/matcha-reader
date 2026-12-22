#include "LookupTail.h"

#include <Epub/Page.h>
#include <Epub/VerticalParsedText.h>
#include <Utf8.h>

#include <string_view>

#include "WordSelectionScan.h"

namespace lookuptail {

void appendWord(const std::string_view word, std::string& out) {
  if (!out.empty() && !word.empty() && isAsciiWord(out.back()) && isAsciiWord(word.front())) out += ' ';
  out += word;
}

void appendNextPage(const std::string_view next, const bool midWord, const std::string_view word, std::string& after) {
  const std::string_view page = after.empty() ? word : std::string_view{after};
  if (!midWord && !page.empty() && !next.empty() && isAsciiWord(page.back()) && isAsciiWord(next.front())) after += ' ';
  after += next;
}

void reserve(std::string& lookup, std::string* const mining) {
  // Worst case 4 UTF-8 bytes per context character: one reserve instead of repeated growth.
  lookup.reserve(WordSelectionScan::kLookupContextChars * 4);
  if (mining) mining->reserve(MINING_CHARS * 3);
}

std::string spacedWords(const Page& next) {
  std::string text;
  text.reserve(MINING_CHARS + 32);
  for (const auto& el : next.elements) {
    if (text.size() >= static_cast<size_t>(MINING_CHARS)) break;
    if (el->getTag() != TAG_PageLine) continue;
    const auto& line = static_cast<const PageLine&>(*el);
    if (!line.getBlock()) continue;
    const TextBlock& block = *line.getBlock();
    for (uint16_t wi = 0; wi < block.wordCount() && text.size() < static_cast<size_t>(MINING_CHARS); wi++) {
      const std::string_view w{block.wordText(wi), block.wordTextLen(wi)};
      if (w.empty()) continue;
      if (!text.empty()) text += ' ';
      text.append(w.data(), w.size());
    }
  }
  return text;
}

void append(const Page& next, std::string& lookup, std::string& mining) {
  // Flattened the way initFromPage() flattens the current page -- a separating space only
  // between two ASCII words, CJK runs concatenated -- so a split Japanese word still meets
  // its continuation. PageTextExtractor spaces EVERY word, which would break that; walking
  // the first few words directly also avoids building the whole next page's text.
  int taken = 0;
  for (const auto& el : next.elements) {
    if (taken >= MINING_CHARS) break;
    if (el->getTag() != TAG_PageLine) continue;
    const auto& line = static_cast<const PageLine&>(*el);
    if (!line.getBlock()) continue;
    const TextBlock& block = *line.getBlock();
    for (uint16_t wi = 0; wi < block.wordCount() && taken < MINING_CHARS; wi++) {
      // Braces, not parens: Arduino.h defines a function-like `word(...)` macro.
      const std::string_view w{block.wordText(wi), block.wordTextLen(wi)};
      if (w.empty()) continue;
      if (!mining.empty() && isAsciiWord(static_cast<unsigned char>(mining.back())) &&
          isAsciiWord(static_cast<unsigned char>(w[0]))) {
        if (taken < WordSelectionScan::kLookupContextChars) lookup += ' ';
        mining += ' ';
        taken++;
      }
      for (size_t b = 0; b < w.size() && taken < MINING_CHARS;) {
        const size_t len = utf8CharLength(static_cast<unsigned char>(w[b]));
        if (b + len > w.size()) break;
        if (taken < WordSelectionScan::kLookupContextChars) lookup.append(w.data() + b, len);
        mining.append(w.data() + b, len);
        b += len;
        taken++;
      }
    }
  }
}

uint32_t append(const VerticalPage& next, std::string& lookup, std::string* const mining) {
  const int limit = mining ? MINING_CHARS : WordSelectionScan::kLookupContextChars;
  uint32_t paragraph = 0;
  int taken = 0;
  // Sideways words are not lookup text, but belong in a saved sentence. Those before the first other character wait
  // until the paragraph is known.
  size_t sideways = 0;
  std::string first;
  uint32_t firstParagraph = 0;
  for (const auto& g : next.glyphs) {
    if (g.renderKind == VerticalGlyph::RotatedRun) {
      if (!mining || sideways >= static_cast<size_t>(MINING_CHARS)) continue;
      const std::string& word = next.glyphTextStr(g);
      if (taken == 0) {
        if (g.paragraphIndex != firstParagraph) first.clear();
        firstParagraph = g.paragraphIndex;
        appendWord(word, first);
      } else if (g.paragraphIndex == paragraph) {
        appendWord(word, *mining);
      }
      sideways += word.size();
      continue;
    }
    // An upright run (21, !?) keeps its characters in the page's text pool and has codepoint 0.
    const std::string* run = g.renderKind == VerticalGlyph::UprightRun ? &next.glyphTextStr(g) : nullptr;
    if (run ? run->empty() : g.codepoint == 0) continue;
    if (taken == 0) paragraph = g.paragraphIndex;
    // One paragraph only: a word cannot span a paragraph break, and the scan would discard the rest.
    if (g.paragraphIndex != paragraph) break;
    if (taken == 0 && !first.empty() && firstParagraph == paragraph) appendWord(first, *mining);
    size_t at = 0;
    do {
      const uint32_t cp = run ? utf8DecodeAt(*run, at) : g.codepoint;
      if (cp == 0) break;
      if (taken < WordSelectionScan::kLookupContextChars) WordSelectionScan::encodeUtf8(cp, lookup);
      if (mining) WordSelectionScan::encodeUtf8(cp, *mining);
      taken++;
    } while (taken < limit && run && at < run->size());
    if (taken >= limit) break;
  }
  return paragraph;
}

}  // namespace lookuptail

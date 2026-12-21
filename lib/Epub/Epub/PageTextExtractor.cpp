#include "PageTextExtractor.h"

#include <Utf8.h>

#include "Page.h"
#include "VerticalParsedText.h"

namespace {

void encodeUtf8(uint32_t cp, std::string& out) {
  if (cp < 0x80) {
    out.push_back(static_cast<char>(cp));
  } else if (cp < 0x800) {
    out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  } else if (cp < 0x10000) {
    out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  } else {
    out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  }
}

}  // namespace

std::string PageTextExtractor::fromVerticalPage(const VerticalPage& page, const int fontStyle, const bool listMarkers) {
  std::string text;
  text.reserve(page.glyphs.size() * 3);

  uint32_t prevParagraph = UINT32_MAX;
  for (const auto& g : page.glyphs) {
    if (fontStyle >= 0 && (g.style & 0x03) != fontStyle) continue;
    if (g.renderKind == VerticalGlyph::ListMarker) {
      if (listMarkers || fontStyle >= 0) text += page.glyphTextStr(g);
      continue;
    }
    if (g.paragraphIndex != prevParagraph) {
      if (prevParagraph != UINT32_MAX) {
        text.push_back('\n');
      }
      prevParagraph = g.paragraphIndex;
    }

    // BOTH run kinds store their text in rotatedRunText and leave codepoint == 0. Letting
    // UprightRun (tate-chu-yoko digits) fall through to encodeUtf8(0) embedded a NUL byte in
    // the returned string -- every c_str() consumer (the render prewarm!) silently truncated
    // there, so most of the page missed the selected font's prewarm and fell back to the
    // companion font mid-page (confirmed on-device: Kyokasho page flipping to NotoSans after
    // the first tate-chu-yoko number).
    if (g.renderKind == VerticalGlyph::RotatedRun || g.renderKind == VerticalGlyph::UprightRun) {
      const std::string& runText = page.glyphTextStr(g);
      if (!runText.empty()) {
        text += runText;
      }
      continue;
    }
    if (g.codepoint == 0) continue;  // never emit NUL into a string with c_str() consumers
    if (VerticalParsedText::isImageMarker(g.codepoint)) continue;  // an inline image, not text

    encodeUtf8(g.codepoint, text);

    // Furigana readings render as real glyphs (smaller font, same family) -- include them so
    // the prewarm covers them too; otherwise every ruby character is an on-demand SD read
    // through the 8-slot overflow ring on EVERY page render (measured: 120 reads, ~750ms/page
    // on a furigana-dense book).
    const std::string& rubyText = page.glyphTextStr(g);
    if (!rubyText.empty()) {
      text += rubyText;
    }
  }

  return text;
}

void PageTextExtractor::forEachVerticalPageCharacter(const VerticalPage& page, const bool furigana,
                                                     void (*visit)(void* ctx, uint8_t style, uint32_t codepoint),
                                                     void* ctx) {
  const auto visitText = [&](const uint8_t style, const std::string& text) {
    for (const auto* p = reinterpret_cast<const unsigned char*>(text.c_str()); *p != '\0';) {
      const uint32_t cp = utf8NextCodepoint(&p);
      if (cp != 0) visit(ctx, style, cp);
    }
  };
  for (const auto& g : page.glyphs) {
    const auto style = static_cast<uint8_t>(g.style & 0x03);
    const std::string& text = page.glyphTextStr(g);
    if (VerticalParsedText::isImageMarker(g.codepoint)) continue;
    if (g.renderKind == VerticalGlyph::ListMarker) {
      const auto* p = reinterpret_cast<const unsigned char*>(text.c_str());
      const uint32_t first = utf8NextCodepoint(&p);
      if (first != 0x2022 && first != 0x25CB && first != 0x25A0) visitText(EpdFontFamily::REGULAR, text);
      continue;
    }
    if (g.renderKind == VerticalGlyph::RotatedRun || g.renderKind == VerticalGlyph::UprightRun) {
      visitText(style, text);
      continue;
    }
    if (g.codepoint != 0) visit(ctx, style, g.codepoint);
    // Ruby draws the body font at half size; which face it uses depends on the style.
    if (furigana && !text.empty()) {
      visitText(style, text);
      visitText(EpdFontFamily::REGULAR, text);
    }
  }
}

std::string PageTextExtractor::fromHorizontalPage(const Page& page) {
  std::string text;
  for (const auto& el : page.elements) {
    if (el->getTag() != TAG_PageLine) continue;
    const auto& line = static_cast<const PageLine&>(*el);
    if (!line.getBlock()) continue;
    const auto& block = line.getBlock();
    for (uint16_t i = 0; i < block->wordCount(); i++) {
      if (!text.empty()) text += " ";
      text += block->wordText(i);
    }
  }
  return text;
}

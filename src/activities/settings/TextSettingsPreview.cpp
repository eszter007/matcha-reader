#include "TextSettingsPreview.h"

#include <EpdFontFamily.h>
#include <Epub/ParsedText.h>
#include <Epub/blocks/BlockStyle.h>
#include <Epub/blocks/TextBlock.h>
#include <FontCacheManager.h>
#include <GfxRenderer.h>
#include <I18n.h>

#include <algorithm>
#include <string>
#include <utility>

#include "CrossPointSettings.h"
#include "fontIds.h"

namespace textsettings {

PreviewLayout::PreviewLayout() = default;
PreviewLayout::~PreviewLayout() = default;

namespace {

// Map the paragraph-alignment setting to the engine's CssTextAlign (BOOK_STYLE = justified)
CssTextAlign toCssAlign(uint8_t align) {
  if (align == CrossPointSettings::BOOK_STYLE) return CssTextAlign::Justify;
  return static_cast<CssTextAlign>(align);
}

// Lay the sample text out through the reader engine into layout.lines
void relayout(PreviewLayout& layout, const GfxRenderer& renderer, int fontId, int textWidth, const char* text) {
  layout.lines.clear();

  BlockStyle style;
  style.alignment = toCssAlign(SETTINGS.paragraphAlignment);
  style.textAlignDefined = true;  // honor the user's choice; RTL auto-detected from text

  ParsedText parsed(SETTINGS.hyphenationEnabled != 0, SETTINGS.focusReadingEnabled != 0, style,
                    SETTINGS.paragraphIndentSpaces);

  // Feed one space-separated word at a time; addWord handles NFC/CJK/RTL/focus splitting
  std::string word;
  for (const char* p = text;; p++) {
    if (*p == ' ' || *p == '\0') {
      if (!word.empty()) {
        parsed.addWord(word, EpdFontFamily::REGULAR);
        word.clear();
      }
      if (*p == '\0') break;
    } else {
      word.push_back(*p);
    }
  }

  parsed.layoutAndExtractLines(
      renderer, fontId, static_cast<uint16_t>(textWidth),
      [&layout](std::unique_ptr<TextBlock> line, uint32_t) { layout.lines.push_back(std::move(line)); }, true,
      SETTINGS.getReaderLineCompression(), SETTINGS.getCharacterSpacing(), SETTINGS.wordSpacing);
}

}  // namespace

int renderPreview(const GfxRenderer& renderer, PreviewLayout& layout, int previewPadding, int labelGap, Rect bounds,
                  const char* caption, const int fontId, const char* sample, const PreviewSecond* second) {
  const int top = bounds.y;
  const int height = bounds.height;
  const int left = bounds.x + previewPadding;
  const int width = bounds.width - (previewPadding * 2);
  if (width <= 0 || height <= 0) return top;

  // No caption: the sample fills the pane down to its bottom padding.
  int labelReserved = previewPadding;
  if (caption && caption[0] != '\0') {
    const int labelH = renderer.getTextHeight(UI_10_FONT_ID);
    labelReserved = labelH + labelGap + previewPadding;
    renderer.drawText(UI_10_FONT_ID, left, top + height - previewPadding - labelH, caption);
  }

  if (fontId == 0) return top;

  const int lineH = renderer.getTextHeight(fontId);
  if (lineH <= 0) return top;

  const int textLeft = left + SETTINGS.screenMargin;
  const int textWidth = width - 2 * SETTINGS.screenMargin;
  if (textWidth <= 0) return top;

  const float compression = SETTINGS.getReaderLineCompression();
  const int lineAdvance = std::max(1, renderer.getLineHeight(fontId, compression));
  const int paragraphGap = SETTINGS.extraParagraphSpacing ? lineAdvance / 2 : 0;

  // Re-lay-out (and re-prewarm glyphs) only when a layout-affecting setting or the
  // geometry changed; else reuse the cache. The prewarm inputs are (fontId, sample, styleMask<-focusReading), all of
  // which are key fields, so a matching key means an identical prewarm call. This relies on nothing else evicting the
  // SD glyph cache while this activity is up — true today: the only evictor is FontCacheManager::PrewarmScope, used
  // solely by the reader/dictionary activities.
  const auto prepare = [&](PreviewLayout& target, const int targetFont, const char* text) {
    const PreviewKey key{.fontId = targetFont,
                         .fontPointSize = SETTINGS.fontPointSize,
                         .screenMargin = SETTINGS.screenMargin,
                         .textWidth = textWidth,
                         .lineCompression = compression,
                         .alignment = SETTINGS.paragraphAlignment,
                         .extraParagraphSpacing = SETTINGS.extraParagraphSpacing != 0,
                         .paragraphIndentSpaces = SETTINGS.paragraphIndentSpaces,
                         .characterSpacing = SETTINGS.getCharacterSpacing(),
                         .wordSpacingPercent = SETTINGS.wordSpacing,
                         .focusReading = SETTINGS.focusReadingEnabled != 0,
                         .hyphenation = SETTINGS.hyphenationEnabled != 0,
                         .sample = text};
    if (key == target.key) return;
    if (auto* fcm = renderer.getFontCacheManager()) {
      fcm->prewarmCache(targetFont, text, SETTINGS.focusReadingEnabled ? 0x03 : 0x01);
    }
    relayout(target, renderer, targetFont, textWidth, text);
    target.key = key;
  };
  prepare(layout, fontId, sample);
  if (second) prepare(second->layout, second->fontId, second->sample);

  // Two paragraphs, so the gap between them is visible: the sample twice, or the second one
  int y = top + previewPadding;
  int textBottom = top;
  const int textBottomLimit = top + height - labelReserved;
  for (int paragraph = 0; paragraph < 2; paragraph++) {
    const bool drawSecond = second && paragraph == 1;
    const int lineFont = drawSecond ? second->fontId : fontId;
    // The first paragraph leaves room for a line of a different second one.
    const int reserved = second && paragraph == 0 ? lineAdvance + paragraphGap : 0;
    for (const auto& line : (drawSecond ? second->layout : layout).lines) {
      if (y + lineH + reserved > textBottomLimit) {
        if (reserved > 0 && textBottom > top) break;
        return textBottom;
      }
      line->render(renderer, lineFont, textLeft, y);
      if (SETTINGS.readingGuidelinesEnabled) {
        const int guideline = line->guidelineOffset(renderer, lineFont, /*suppressRuby=*/false);
        const int guideY = y + guideline;
        if (guideline > 0) renderer.drawLine(textLeft, guideY, textLeft + textWidth - 1, guideY, 1, true);
      }
      textBottom = y + lineH;
      y += lineAdvance;
    }
    y += paragraphGap;
  }
  return textBottom;
}

}  // namespace textsettings

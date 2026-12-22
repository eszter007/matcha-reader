// Letter spacing in a laid-out line: every character of the line is wider by the spacing, once.

#include <Epub/ParsedText.h>
#include <Epub/blocks/TextBlock.h>
#include <GfxRenderer.h>
#include <SdCardFont.h>
#include <TtfEpdFont.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <cstdlib>
#include <memory>
#include <string>
#include <vector>

#include "BoxFont.h"

namespace {

constexpr int PAGE_WIDTH = 470;
constexpr int BUILT_IN = 1, ENLARGED = 2, CPFONT = 3, TTF = 4;
constexpr uint16_t ENLARGED_SCALE = 16 * 256 / 14;  // as the built-in 16 pt size

struct FontCase {
  int id;
  const char* name;
  uint16_t scale;
};
constexpr FontCase FONTS[] = {{BUILT_IN, "built-in", 256},
                              {ENLARGED, "built-in enlarged", ENLARGED_SCALE},
                              {CPFONT, "cpfont", 256},
                              {TTF, "ttf", 256}};

struct Word {
  const char* text;
  bool attached = false;
  const char* ruby = "";
};
struct TextCase {
  const char* name;
  std::vector<Word> words;
  int characters;  // with the spaces between words
  bool focus = false;
};
const TextCase TEXTS[] = {
    {"kanji", {{"漢字漢字漢"}}, 5},
    {"kana", {{"かなかなかな"}}, 6},
    {"one Latin word", {{"abbab"}}, 5},
    {"Latin words", {{"abba"}, {"bab"}, {"ab"}}, 11},
    {"attached Latin", {{"abba"}, {"bab", true}}, 7},
    {"mixed", {{"漢字abかな"}, {"ab"}}, 9},
    {"ruby", {{"漢", false, "か"}, {"字", true}, {"かな", true}}, 4},
    {"one-character words", {{"漢"}, {"か"}, {"な"}}, 5},
    {"joined characters", {{"漢"}, {"か", true}, {"な", true}}, 3},
    {"Hebrew", {{"אאא"}, {"אא"}}, 6},
    {"focus reading", {{"abbab"}, {".", true}, {"ab"}}, 9, true},
};

class LetterSpacingTest : public testing::Test {
 protected:
  void SetUp() override {
    // Glyphs as wide as their advance, so the ink ends where the width does.
    for (BoxFont* font : {&glyphs, &vector}) {
      font->add(' ', 0, 0, 8);
      font->add('a', 12, 12, 12);
      font->add('b', 8, 16, 8);
      font->add('.', 4, 4, 4);
      font->add(0x05D0, 16, 16, 16);                                                         // alef
      for (const uint32_t cp : {0x6F22, 0x5B57, 0x304B, 0x306A}) font->add(cp, 28, 24, 28);  // 漢字かな
    }
    renderer.begin();
    renderer.insertFont(BUILT_IN, glyphs.family());
    renderer.insertFont(ENLARGED, glyphs.family());
    renderer.setFaceScale(ENLARGED, ENLARGED_SCALE, 256);
    renderer.insertFont(CPFONT, glyphs.family());
    for (const uint32_t cp : {0x20, 0x2E, 0x61, 0x62, 0x05D0, 0x6F22, 0x5B57, 0x304B, 0x306A}) {
      sd.glyphs[cp] =
          static_cast<uint16_t>(renderer.getTextAdvanceX(BUILT_IN, utf8(cp).c_str(), EpdFontFamily::REGULAR) << 4);
    }
    renderer.registerSdCardFont(CPFONT, &sd);
    renderer.insertFont(TTF, vector.family());
    renderer.registerTtfFont(TTF, &ttf);
  }

  static std::string utf8(const uint32_t cp) {
    std::string out;
    utf8AppendCodepoint(cp, out);
    return out;
  }

  std::unique_ptr<TextBlock> layOut(const int font, const TextCase& text, const int8_t spacing,
                                    const int8_t bookSpacing, const CssTextAlign alignment) const {
    if (renderer.measuresFromSdTable(font)) {
      for (const Word& word : text.words) renderer.ensureSdCardFontReady(font, word.text, 1);
      renderer.ensureSdCardFontReady(font, " ", 1);
    }
    BlockStyle style;
    style.alignment = alignment;
    style.textAlignDefined = true;
    style.textIndentDefined = true;
    style.letterSpacing = bookSpacing;
    style.isRtl = std::string(text.name) == "Hebrew";
    style.directionDefined = true;
    ParsedText paragraph(false, text.focus, style, 0);
    for (const Word& word : text.words) paragraph.addWord(word.text, EpdFontFamily::REGULAR, false, word.attached);
    if (text.words[0].ruby[0] != '\0') paragraph.setRubyForWordAt(0, text.words[0].ruby);
    std::unique_ptr<TextBlock> line;
    int lines = 0;
    paragraph.layoutAndExtractLines(
        renderer, font, PAGE_WIDTH,
        [&](std::unique_ptr<TextBlock> block, uint32_t) {
          line = std::move(block);
          ++lines;
        },
        true, 1.0f, spacing);
    EXPECT_EQ(lines, 1);
    return line;
  }

  // Left and right edge of the line's words.
  std::pair<int, int> extent(const int font, const TextBlock& line) const {
    const auto placed = line.linePlacement(renderer, font, 0, 0, true);
    int left = INT16_MAX;
    int right = 0;
    for (uint16_t i = 0; i < line.wordCount(); ++i) {
      const auto at = line.wordPlacement(renderer, placed, i);
      left = std::min<int>(left, at.x);
      right = std::max<int>(right, at.x + line.wordWidth(renderer, at, i));
    }
    return {left, right};
  }
  int widthOf(const int font, const TextCase& text, const int8_t spacing, const int8_t bookSpacing = 0) const {
    const auto line = layOut(font, text, spacing, bookSpacing, CssTextAlign::Left);
    if (!line) return -1;
    const auto [left, right] = extent(font, *line);
    return right - left;
  }

  BoxFont glyphs{24}, vector{24};
  SdCardFont sd;
  TtfEpdFont ttf;
  HalDisplay display;
  mutable GfxRenderer renderer{display};
};

TEST_F(LetterSpacingTest, EveryCharacterIsWiderOnce) {
  for (const FontCase& font : FONTS) {
    for (const TextCase& text : TEXTS) {
      const int plain = widthOf(font.id, text, 0);
      for (const int8_t spacing : {-2, -1, 1, 2}) {
        const double expected = text.characters * spacing * font.scale / 256.0;
        // An enlarged face rounds each word to a pixel.
        const double rounding = font.scale == 256 ? 0 : text.characters / 2.0 + 1;
        EXPECT_NEAR(widthOf(font.id, text, spacing) - plain, expected, rounding)
            << font.name << ", " << text.name << ", reader setting " << int{spacing};
        EXPECT_NEAR(widthOf(font.id, text, 0, spacing) - plain, expected, rounding)
            << font.name << ", " << text.name << ", CSS " << int{spacing};
      }
    }
  }
}

}  // namespace

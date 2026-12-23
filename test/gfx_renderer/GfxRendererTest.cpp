// Text and picture drawing of the real GfxRenderer, read back pixel by pixel.

#include <DirectPixelWriter.h>
#include <GfxRenderer.h>
#include <SdCardFont.h>
#include <TtfEpdFont.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "BoxFont.h"

namespace {
constexpr int FONT = 1;
constexpr int SCALED_FONT = 2;   // FONT at a fixed scale, as the built-in 16 and 18 pt sizes are
constexpr uint16_t SCALE = 288;  // 9/8

struct Box {
  int left = 9999, top = 9999, right = -1, bottom = -1;  // inclusive
  int width() const { return right - left + 1; }
  int height() const { return bottom - top + 1; }
};

class GfxRendererTest : public testing::Test {
 protected:
  void SetUp() override {
    // Glyphs as wide as their advance: a word's ink is as long as the word is measured.
    latin.add(' ', 0, 0, 8);
    latin.add('A', 20, 24, 20);
    latin.add('B', 16, 24, 16);
    latin.add('a', 12, 12, 12);
    latin.add('b', 8, 16, 8);
    latin.add(0xFFFD, 20, 24, 20);
    latin.add(0x05D0, 16, 16, 16);  // alef
    renderer.begin();
    renderer.insertFont(FONT, latin.family());
    renderer.insertFont(SCALED_FONT, latin.family());
    renderer.setFaceScale(SCALED_FONT, SCALE, 256);
    renderer.clearScreen();
  }

  Box ink() const {
    Box box;
    for (int y = 0; y < renderer.getScreenHeight(); y++) {
      for (int x = 0; x < renderer.getScreenWidth(); x++) {
        if (!renderer.readPixel(x, y)) continue;
        box = {std::min(box.left, x), std::min(box.top, y), std::max(box.right, x), std::max(box.bottom, y)};
      }
    }
    return box;
  }
  std::vector<uint8_t> frame() const {
    return {renderer.getFrameBuffer(), renderer.getFrameBuffer() + renderer.getBufferSize()};
  }

  BoxFont latin{24};
  HalDisplay display;
  GfxRenderer renderer{display};
};

TEST_F(GfxRendererTest, ScaledTextDrawsSmallCapsAsScaledCapitals) {
  renderer.drawText(SCALED_FONT, 50, 50, "a", true, EpdFontFamily::SMALL_CAPS);
  const Box box = ink();
  // The capital A, 20 by 24, at 9/8 of 3/4.
  EXPECT_EQ(box.width(), 17);
  EXPECT_EQ(box.height(), 20);
  EXPECT_EQ(renderer.getTextAdvanceX(SCALED_FONT, "a", EpdFontFamily::SMALL_CAPS), 17);
}

TEST_F(GfxRendererTest, ScaledSmallCapsAreMeasuredAsDrawn) {
  renderer.drawText(SCALED_FONT, 50, 50, "Abba", true, EpdFontFamily::SMALL_CAPS);
  EXPECT_NEAR(ink().width(), renderer.getTextAdvanceX(SCALED_FONT, "Abba", EpdFontFamily::SMALL_CAPS), 1);
}

// The width counts the spacing once per character, the last one's included, at every scale.
TEST_F(GfxRendererTest, LetterSpacingIsMeasuredAsDrawn) {
  constexpr int LARGE = 384;  // 1.5
  for (const int8_t spacing : {3, -1, 0}) {
    for (const char* text : {"b", "AbbaB", "Ab aB"}) {
      for (const int scale : {256, int{SCALE}, LARGE}) {
        renderer.clearScreen();
        const int font = scale == SCALE ? SCALED_FONT : FONT;
        int width = 0;
        if (scale == LARGE) {
          renderer.drawTextScaled(FONT, 50, 50, text, LARGE, true, EpdFontFamily::REGULAR, BidiUtils::BidiBaseDir::AUTO,
                                  spacing);
          width = renderer.getTextWidthScaled(FONT, text, LARGE, EpdFontFamily::REGULAR, BidiUtils::BidiBaseDir::AUTO,
                                              spacing);
        } else {
          renderer.drawText(font, 50, 50, text, true, EpdFontFamily::REGULAR, BidiUtils::BidiBaseDir::AUTO, spacing);
          width = renderer.getTextAdvanceX(font, text, EpdFontFamily::REGULAR, spacing);
          if (spacing != 0) {
            EXPECT_EQ(renderer.getTextWidth(font, text, EpdFontFamily::REGULAR, BidiUtils::BidiBaseDir::AUTO, spacing),
                      width);
          }
        }
        const double drawn = ink().right + 1 - 50 + spacing * scale / 256.0;
        EXPECT_NEAR(width, drawn, scale == 256 ? 0 : 1) << text << " " << int{spacing} << " " << scale;
      }
    }
  }
}

// Interface text has no letter spacing: its centre stays where it was.
TEST_F(GfxRendererTest, CenteredTextIsInTheMiddle) {
  for (const int font : {FONT, SCALED_FONT}) {
    renderer.clearScreen();
    renderer.drawCenteredText(font, 50, "AbbaB");
    EXPECT_NEAR(ink().left, renderer.getScreenWidth() - 1 - ink().right, 1) << font;
  }
}

// U+05B8 (qamats) is in no font here. The replacement glyph must not be stamped over the letter.
TEST_F(GfxRendererTest, MarkTheFontLacksIsLeftOut) {
  for (const int font : {FONT, SCALED_FONT}) {
    renderer.clearScreen();
    renderer.drawText(font, 50, 50, "\xD7\x90");
    const auto bare = frame();
    renderer.clearScreen();
    renderer.drawText(font, 50, 50, "\xD7\x90\xD6\xB8");
    EXPECT_TRUE(frame() == bare) << "font " << font;
  }
}

TEST_F(GfxRendererTest, AMarkFromAFallbackFontIsDrawnAtEverySize) {
  BoxFont marks(24);
  marks.add(0x05B8, 6, 2, 0, BLACK, -4);
  const EpdFontFamily family = marks.family();
  for (const int font : {FONT, SCALED_FONT}) {
    renderer.setFamilyFallback(font, &family);
    renderer.clearScreen();
    renderer.drawText(font, 50, 50, "\xD7\x90");
    const Box bare = ink();
    renderer.clearScreen();
    renderer.drawText(font, 50, 50, "\xD7\x90\xD6\xB8");
    EXPECT_GT(ink().bottom, bare.bottom) << "font " << font;
    EXPECT_EQ(ink().right, bare.right) << "font " << font;
  }
}

// A superscript or small cap letter is drawn smaller, and so is its mark: as wide as half or 3/4 of it, centred over
// the letter and one pixel above it.
TEST_F(GfxRendererTest, AMarkIsAsSmallAsItsLetter) {
  latin.add(0x0304, 12, 4, 0, BLACK, 25);  // a macron one pixel above 'A'
  renderer.removeFont(FONT);
  renderer.insertFont(FONT, latin.family());
  struct Case {
    EpdFontFamily::Style style;
    const char* letter;
    int markWidth, markHeight;
  };
  // "a" in small caps is the capital at 3/4 size; "A" stays a full capital.
  for (const auto& [style, letter, markWidth, markHeight] :
       {Case{EpdFontFamily::REGULAR, "A", 12, 4}, Case{EpdFontFamily::SUP, "A", 6, 2},
        Case{EpdFontFamily::SUB, "A", 6, 2}, Case{EpdFontFamily::SMALL_CAPS, "a", 9, 3},
        Case{EpdFontFamily::SMALL_CAPS, "A", 12, 4}}) {
    renderer.clearScreen();
    renderer.drawText(FONT, 50, 50, letter, true, style);
    const Box bare = ink();
    renderer.clearScreen();
    renderer.drawText(FONT, 50, 50, (std::string(letter) + "\xCC\x84").c_str(), true, style);
    const Box marked = ink();
    EXPECT_EQ(bare.top - marked.top, markHeight + 1) << letter << " style " << int(style);
    EXPECT_EQ(marked.bottom, bare.bottom);
    int left = 9999, right = -1;
    for (int x = 0; x < renderer.getScreenWidth(); x++) {
      if (!renderer.readPixel(x, marked.top)) continue;
      left = std::min(left, x);
      right = x;
    }
    EXPECT_EQ(right - left + 1, markWidth) << letter << " style " << int(style);
    EXPECT_NEAR(left - bare.left, bare.right - right, 1) << letter << " style " << int(style);
  }
}

// The hints beside the side buttons are drawn upwards in a UI font: the same pixels as level text, turned.
TEST_F(GfxRendererTest, TextTurnedClockwiseHasThePixelsOfLevelText) {
  constexpr int UI_FONT = 5, UI_SMALL = 6;
  BoxFont small(12);
  small.add('A', 9, 11, 10);
  small.add('b', 5, 8, 7);
  renderer.insertFont(UI_FONT, latin.family());
  renderer.insertFont(UI_SMALL, small.family());
  for (const int id : {UI_FONT, UI_SMALL}) {
    renderer.setFaceScale(id, 256, 256, /*sizeFallbacks=*/true);
    renderer.clearScreen();
    renderer.drawText(id, 50, 50, "Ab");
    const Box level = ink();
    std::vector<bool> pixels;
    for (int x = level.left; x <= level.right; x++) {
      for (int y = level.top; y <= level.bottom; y++) pixels.push_back(renderer.readPixel(x, y));
    }
    renderer.clearScreen();
    renderer.drawTextRotated90CW(id, 100, 200, "Ab");
    const Box turned = ink();
    ASSERT_EQ(turned.height(), level.width());
    ASSERT_EQ(turned.width(), level.height());
    size_t next = 0;
    for (int y = turned.bottom; y >= turned.top; y--) {
      for (int x = turned.left; x <= turned.right; x++) ASSERT_EQ(renderer.readPixel(x, y), pixels[next++]);
    }
  }
}

// A Japanese font without Latin letters. Another font draws them, and its widths are the ones to lay out with.
constexpr uint16_t KANA_ADVANCE = 30 << 4;
constexpr uint32_t KANA = 0x3042;
constexpr char MIXED[] =
    "\xE3\x81\x82"
    "ab a";  // あab a

class LatinlessFontTest : public GfxRendererTest {
 protected:
  static constexpr int KANA_FONT = 3;
  static constexpr int COMPANION = 4;
  static constexpr int A_WIDTH = 11, B_WIDTH = 7, SPACE_WIDTH = 5;
  static constexpr int MIXED_WIDTH = 30 + A_WIDTH + B_WIDTH + SPACE_WIDTH + A_WIDTH;

  // What a TTF does: no table of glyphs, each one is made when asked for.
  struct Loader {
    std::map<uint32_t, EpdGlyph> glyphs;
    int loads = 0;
    int asked = 0;  // coverage questions
    EpdFontData data{};
    EpdFont font{&data};

    void add(const uint32_t cp, const int advance) {
      glyphs[cp].advanceX = static_cast<uint16_t>(fp4::fromPixel(advance));
    }
    EpdFontFamily family(const bool vector) {
      data.ascender = 24;
      data.advanceY = 30;
      data.glyphMissCtx = this;
      data.glyphMissHandler = [](void* ctx, const uint32_t cp) -> const EpdGlyph* {
        auto* self = static_cast<Loader*>(ctx);
        const auto it = self->glyphs.find(cp);
        if (it == self->glyphs.end()) return nullptr;
        self->loads++;
        return &it->second;
      };
      data.coverageHandler = [](void* ctx, const uint32_t cp) {
        auto* self = static_cast<Loader*>(ctx);
        self->asked++;
        return self->glyphs.count(cp) != 0;
      };
      if (vector) data.vectorBitmapHandler = [](void*, const EpdGlyph*) -> const uint8_t* { return nullptr; };
      return EpdFontFamily(14, &font);
    }
  };

  void SetUp() override {
    GfxRendererTest::SetUp();
    kana.add(KANA, 30);
    letters.add('a', A_WIDTH);
    letters.add('b', B_WIDTH);
    letters.add(' ', SPACE_WIDTH);
  }
  void TearDown() override {
    EpdFontFamily::setGlobalFallback(nullptr);
    GfxRendererTest::TearDown();
  }

  void useCpfont() {
    renderer.insertFont(KANA_FONT, kana.family(false));
    kanaSd.glyphs[KANA] = KANA_ADVANCE;
    renderer.registerSdCardFont(KANA_FONT, &kanaSd);
  }
  void useTtf() {
    renderer.insertFont(KANA_FONT, kana.family(true));
    renderer.registerTtfFont(KANA_FONT, &ttf);
  }
  void setCompanion(const bool vector) {
    renderer.insertFont(COMPANION, letters.family(vector));
    EpdFontFamily::setGlobalFallback(&renderer.getFontMap().at(COMPANION));
    if (vector) return;
    for (const auto& [cp, glyph] : letters.glyphs) lettersSd.glyphs[cp] = glyph.advanceX;
    renderer.registerSdCardFont(COMPANION, &lettersSd);
    renderer.setFallbackSdFont(&lettersSd);
  }
  int layoutWidth() {
    if (renderer.measuresFromSdTable(KANA_FONT)) renderer.ensureSdCardFontReady(KANA_FONT, MIXED, 1);
    return renderer.getTextAdvanceX(KANA_FONT, MIXED, EpdFontFamily::REGULAR);
  }

  Loader kana, letters;
  SdCardFont kanaSd, lettersSd;
  TtfEpdFont ttf;
};

TEST_F(LatinlessFontTest, CpfontTakesLetterWidthsFromATtf) {
  useCpfont();
  setCompanion(true);
  EXPECT_EQ(layoutWidth(), MIXED_WIDTH);
  EXPECT_EQ(renderer.getSpaceWidth(KANA_FONT), SPACE_WIDTH);
}

TEST_F(LatinlessFontTest, CpfontTakesLetterWidthsFromACpfont) {
  useCpfont();
  setCompanion(false);
  EXPECT_EQ(layoutWidth(), MIXED_WIDTH);
  EXPECT_EQ(letters.loads, 0);  // no read from the card for each letter
}

TEST_F(LatinlessFontTest, TtfTakesLetterWidthsFromATtf) {
  useTtf();
  setCompanion(true);
  EXPECT_EQ(layoutWidth(), MIXED_WIDTH);
}

TEST_F(LatinlessFontTest, TtfTakesLetterWidthsFromACpfont) {
  useTtf();
  setCompanion(false);
  EXPECT_EQ(layoutWidth(), MIXED_WIDTH);
  EXPECT_EQ(letters.loads, 0);
}

// Above the BMP an SD font looks for a character on the card, so the companion's table answers first.
TEST_F(LatinlessFontTest, ARareKanjiIsMeasuredWithoutAskingTheCard) {
  useCpfont();
  letters.add(0x20B9F, 28);
  setCompanion(false);
  constexpr char RARE[] = "\xF0\xA0\xAE\x9F";
  renderer.ensureSdCardFontReady(KANA_FONT, RARE, 1);
  kana.asked = letters.asked = 0;
  EXPECT_EQ(renderer.getTextAdvanceX(KANA_FONT, RARE, EpdFontFamily::REGULAR), 28);
  EXPECT_EQ(kana.asked + letters.asked, 0);
}

// A list title in a font without Latin: its letters come from a companion of another size and take their own scale.
TEST_F(LatinlessFontTest, LettersOfARedirectedTitleTakeTheirOwnScale) {
  constexpr int UI_FONT = 7;
  useTtf();
  setCompanion(/*vector=*/true);
  renderer.insertFont(UI_FONT, latin.family());
  renderer.setFallbackFont(UI_FONT, KANA_FONT, 128, 256);
  EXPECT_EQ(renderer.getTextWidth(UI_FONT, "\u3042a"), 30 / 2 + A_WIDTH);
  // The words of a book in that font are laid out at one scale.
  EXPECT_EQ(renderer.getTextWidthScaled(KANA_FONT, "a", 128), (A_WIDTH + 1) / 2);
}

// The companion's table is not built for a font that has every character of the text.
TEST_F(LatinlessFontTest, ACompleteFontLeavesTheCompanionAlone) {
  useCpfont();
  setCompanion(false);
  renderer.ensureSdCardFontReady(KANA_FONT, "\xE3\x81\x82", 1);
  EXPECT_FALSE(lettersSd.hasAdvanceTable());
}

// The one-pass gray draw writes the planes that two separate passes write.
TEST_F(GfxRendererTest, GrayPairMatchesSeparatePlanes) {
  for (const uint8_t edge : {LIGHT, DARK}) {
    BoxFont soft(24);
    soft.add('A', 20, 24, 22, edge);
    soft.add('a', 12, 13, 14, edge);
    const int id = 10 + edge;
    renderer.insertFont(id, soft.family());
    for (const uint16_t scale : {192, 256, 384}) {
      for (const auto style : {EpdFontFamily::REGULAR, EpdFontFamily::SUP, EpdFontFamily::SMALL_CAPS}) {
        const size_t size = renderer.getBufferSize();
        std::vector<uint8_t> lsb(size), msb(size), pairLsb(size), pairMsb(size);
        const auto draw = [&] {
          renderer.clearScreen(0x00);
          renderer.drawTextScaled(id, 50, 50, "Aa", scale, true, style);
          renderer.drawTextRotated90CCWScaled(id, 200, 50, "Aa", scale, true, style);
          renderer.endStripTarget();
        };
        renderer.setRenderMode(GfxRenderer::GRAYSCALE_MSB);
        renderer.beginStripTarget(msb.data(), 0, renderer.getDisplayHeight());
        draw();
        renderer.setRenderMode(GfxRenderer::GRAYSCALE_LSB);
        renderer.beginStripTarget(lsb.data(), 0, renderer.getDisplayHeight());
        draw();
        renderer.beginGrayPairTarget(pairLsb.data(), pairMsb.data(), renderer.getDisplayHeight());
        draw();
        renderer.setRenderMode(GfxRenderer::BW);
        EXPECT_TRUE(msb != std::vector<uint8_t>(size));
        EXPECT_TRUE(pairLsb == lsb) << "edge " << int(edge) << " scale " << scale << " style " << int(style);
        EXPECT_TRUE(pairMsb == msb) << "edge " << int(edge) << " scale " << scale << " style " << int(style);
      }
    }
  }
}

// 8 by 8 pixels, 4 bits each, a palette of the four panel levels.
std::vector<uint8_t> grayBmp(const uint8_t level) {
  std::vector<uint8_t> file;
  const auto put = [&file](uint32_t value, const int bytes) {
    for (int i = 0; i < bytes; i++, value >>= 8) file.push_back(static_cast<uint8_t>(value));
  };
  constexpr uint32_t OFFSET = 14 + 40 + 16 * 4;
  put(0x4D42, 2);
  put(OFFSET + 8 * 4, 4);
  put(0, 4);
  put(OFFSET, 4);
  put(40, 4);
  put(8, 4);
  put(8, 4);
  put(1, 2);
  put(4, 2);
  put(0, 4);
  put(8 * 4, 4);
  put(0, 4);
  put(0, 4);
  put(16, 4);
  put(0, 4);
  for (int i = 0; i < 16; i++) put(std::min(i, 3) * 0x555555u, 4);
  file.insert(file.end(), 8 * 4, static_cast<uint8_t>(level * 0x11));
  return file;
}

TEST_F(GfxRendererTest, DitheredPictureKeepsItsGraysInEveryOrientation) {
  for (const auto orientation : {GfxRenderer::Portrait, GfxRenderer::LandscapeClockwise, GfxRenderer::PortraitInverted,
                                 GfxRenderer::LandscapeCounterClockwise}) {
    renderer.setOrientation(orientation);
    const int inked[] = {64, 48, 16, 0};  // of 64 pixels: black, dark gray, light gray, white
    for (uint8_t level = 0; level < 4; level++) {
      const auto file = grayBmp(level);
      Bitmap bitmap(file.data(), file.size());
      ASSERT_EQ(bitmap.parseHeaders(), BmpReaderError::Ok);
      renderer.clearScreen();
      ASSERT_TRUE(renderer.drawBitmap(bitmap, 40, 40, 8, 8, 0, 0, false, false, /*ditherGrays=*/true));
      int count = 0;
      for (int y = 40; y < 48; y++) {
        for (int x = 40; x < 48; x++) count += renderer.readPixel(x, y);
      }
      EXPECT_EQ(count, inked[level]) << "orientation " << orientation << " level " << int(level);
    }
  }
}

// A stored picture carries a dither of its own that repeats every 2 pixels. Drawn one row or column
// away from where it was decoded, it must come out equally dark.
TEST(DitheredInk, EveryPhaseOfAStoredDitherIsEquallyDark) {
  const auto inked = [](const uint8_t most, const uint8_t oneInFour, const int phaseX, const int phaseY) {
    int count = 0;
    for (int y = 0; y < 16; ++y) {
      for (int x = 0; x < 16; ++x) {
        const bool odd = (x + phaseX) % 2 == 0 && (y + phaseY) % 2 == 0;
        count += DirectPixelWriter::ditheredInk(odd ? oneInFour : most, x, y);
      }
    }
    return count;
  };
  for (int phase = 0; phase < 4; ++phase) {
    SCOPED_TRACE(phase);
    const int x = phase & 1, y = phase >> 1;
    EXPECT_EQ(inked(0, 0, x, y), 256);
    EXPECT_EQ(inked(1, 1, x, y), 192);
    EXPECT_EQ(inked(1, 0, x, y), 208);  // the dark gray of a dark picture area
    EXPECT_EQ(inked(2, 2, x, y), 64);
    EXPECT_EQ(inked(2, 3, x, y), 48);
    EXPECT_EQ(inked(3, 3, x, y), 0);
  }
}
}  // namespace

// Text and picture drawing of the real GfxRenderer, read back pixel by pixel.

#include <GfxRenderer.h>
#include <SdCardFont.h>
#include <TtfEpdFont.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <map>
#include <vector>

namespace {
constexpr int FONT = 1;
constexpr int SCALED_FONT = 2;  // FONT at a fixed scale, as the built-in 16 and 18 pt sizes are
constexpr uint8_t LIGHT = 1, DARK = 2, BLACK = 3;
constexpr uint16_t SCALE = 288;  // 9/8

// A 2-bit font of rectangles: each glyph is one level inside, with an optional other level at its top and left edges.
class BoxFont {
 public:
  explicit BoxFont(const int ascender) {
    data.ascender = ascender;
    data.advanceY = static_cast<uint8_t>(ascender + 6);
    data.is2Bit = true;
  }
  BoxFont(const BoxFont&) = delete;
  BoxFont& operator=(const BoxFont&) = delete;
  void add(const uint32_t cp, const int width, const int height, const int advance, const uint8_t edge = BLACK,
           const int bottom = 0) {
    EpdGlyph glyph{};
    glyph.width = static_cast<uint8_t>(width);
    glyph.height = static_cast<uint8_t>(height);
    glyph.advanceX = static_cast<uint16_t>(fp4::fromPixel(advance));
    glyph.top = static_cast<int16_t>(bottom + height);
    glyph.dataOffset = static_cast<uint32_t>(bitmap.size());
    bitmap.resize(bitmap.size() + (width * height + 3) / 4);
    for (int i = 0; i < width * height; i++) {
      const uint8_t level = i < width || i % width == 0 ? edge : BLACK;
      bitmap[glyph.dataOffset + i / 4] |= static_cast<uint8_t>(level << (6 - i % 4 * 2));
    }
    glyphs[cp] = glyph;
  }
  EpdFontFamily family() {
    table.clear();
    intervals.clear();
    for (const auto& [cp, glyph] : glyphs) {
      intervals.push_back({cp, cp, static_cast<uint32_t>(table.size())});
      table.push_back(glyph);
    }
    data.bitmap = bitmap.data();
    data.glyph = table.data();
    data.intervals = intervals.data();
    data.intervalCount = static_cast<uint32_t>(intervals.size());
    return EpdFontFamily(12, &font);
  }

 private:
  std::map<uint32_t, EpdGlyph> glyphs;
  std::vector<EpdGlyph> table;
  std::vector<EpdUnicodeInterval> intervals;
  std::vector<uint8_t> bitmap;
  EpdFontData data{};
  EpdFont font{&data};
};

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

// The width counts the spacing once per character, the last one's included.
TEST_F(GfxRendererTest, LetterSpacingIsMeasuredAsDrawn) {
  for (const int8_t spacing : {3, -1}) {
    for (const char* text : {"b", "AbbaB", "Ab aB"}) {
      renderer.clearScreen();
      renderer.drawText(FONT, 50, 50, text, true, EpdFontFamily::REGULAR, BidiUtils::BidiBaseDir::AUTO, spacing);
      const int width = renderer.getTextAdvanceX(FONT, text, EpdFontFamily::REGULAR, spacing);
      EXPECT_EQ(width, ink().right + 1 - 50 + spacing) << text << " " << int{spacing};
      EXPECT_EQ(renderer.getTextWidth(FONT, text, EpdFontFamily::REGULAR, BidiUtils::BidiBaseDir::AUTO, spacing), width)
          << text << " " << int{spacing};
    }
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
}  // namespace

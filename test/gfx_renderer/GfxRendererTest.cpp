// Text and picture drawing of the real GfxRenderer, read back pixel by pixel.

#include <GfxRenderer.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <vector>

namespace {
class GfxRendererTest : public testing::Test {
 protected:
  void SetUp() override {
    renderer.begin();
    renderer.clearScreen();
  }

  HalDisplay display;
  GfxRenderer renderer{display};
};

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

"""Run with python3 test/test_clipping_highlight_planes.py (requires a host C++ compiler)."""

from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
source = "\n".join(
    path.read_text() for path in sorted((ROOT / "src/activities/reader").glob("EpubReaderActivity*.cpp"))
)
clippings = (ROOT / "src/activities/reader/ReaderClippings.cpp").read_text()
fill = "const auto fillHighlight =" + clippings.split("const auto fillHighlight =", 1)[1].split("\n  uint16_t pageWordIndex", 1)[0]
render = "{" + source.split("void EpubReaderActivity::drawHorizontalGrayPlane(", 1)[1].split("{", 1)[1].split("\n}\n", 1)[0] + "\n}"
pair_condition = source.split("const bool onePass = ", 1)[1].split(";", 1)[0]
harness = r"""
#include <cassert>
#include <memory>
struct BoardConfig {
  static inline bool a4 = false;
  static bool isEegoA4() { return a4; }
};
enum class Color { LightGray };
struct GfxRenderer {
  enum RenderMode { BW, GRAYSCALE_LSB, GRAYSCALE_MSB };
  RenderMode mode = BW;
  unsigned dots = 0, ditherRects = 0;
  RenderMode getRenderMode() const { return mode; }
  void drawPixel(int x, int y, bool state) {
    assert((x & 1) == 0 && (y & 1) == 0 && !state);
    ++dots;
  }
  void fillRectDither(int, int, int, int, Color) { ++ditherRects; }
};
namespace EpubReaderUtils {
void renderPage(GfxRenderer& renderer, auto& page, int fontId, int x, int y) { page.render(renderer, fontId, x, y); }
}
int main() {
  GfxRenderer renderer;
""" + fill + r"""
  for (bool a4 : {false, true}) {
    BoardConfig::a4 = a4;
    for (auto mode : {GfxRenderer::BW, GfxRenderer::GRAYSCALE_LSB, GfxRenderer::GRAYSCALE_MSB}) {
      renderer.mode = mode;
      renderer.dots = renderer.ditherRects = 0;
      fillHighlight(1, 1, 4, 4);
      // A4 highlights are light gray: dots go in the MSB plane only.
      assert(renderer.dots == (a4 && mode == GfxRenderer::GRAYSCALE_MSB ? 4u : 0u));
      assert(renderer.ditherRects == (a4 && mode != GfxRenderer::BW ? 0u : 1u));
    }
  }
  int order = 0;
  struct Page {
    int& order;
    void renderImages(GfxRenderer&, int, int, int) { assert(++order == 2); }
  };
  Page page{order};
  struct ReaderPageRender {
    static void draw(GfxRenderer&, Page& page, int, int, int, bool) { assert(++page.order == 2); }
  };
  [[maybe_unused]] bool drewClippingHighlights = true;
  auto usePairedPass = [&] { return """ + pair_condition + r"""; };
  BoardConfig::a4 = true;
  assert(!usePairedPass());
  drewClippingHighlights = false;
  assert(usePairedPass());
  BoardConfig::a4 = false;
  drewClippingHighlights = true;
  assert(usePairedPass());
  struct {
    Page& page;
    int fontId = 0, marginTop = 0, marginLeft = 0;
  } at{page};
  bool absolute = false;
  bool withText = true;
  auto useFurigana = [] { return false; };
  auto drawClippingHighlights = [&](Page&, int, int, int) { assert(++order == 1); };
  auto renderStatusBar = [&] { assert(++order == 3); };
  auto drawHorizontalGrayPlane = [&] """ + render + r""";
  BoardConfig::a4 = true;
  drawHorizontalGrayPlane();
  assert(order == 3);
  order = 0;
  withText = false;
  drawHorizontalGrayPlane();
  assert(order == 3);
  // Absolute planes replace the whole page on other boards too.
  BoardConfig::a4 = false;
  absolute = true;
  order = 0;
  drawHorizontalGrayPlane();
  assert(order == 3);
}
"""
with tempfile.TemporaryDirectory() as directory:
    cpp = Path(directory) / "highlight.cpp"
    executable = Path(directory) / "highlight"
    cpp.write_text(harness)
    subprocess.run(["c++", "-std=c++20", "-Wall", "-Wextra", "-Werror", str(cpp), "-o", str(executable)], check=True)
    subprocess.run([str(executable)], check=True)
print("Clipping highlight plane regression checks passed")

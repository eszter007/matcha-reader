"""Compile the reader's font choice from SdCardFontSystem and check it for fonts without Latin or Japanese."""

import os
from pathlib import Path
import shlex
import subprocess
import tempfile


ROOT = Path(__file__).resolve().parents[1]
source = (ROOT / "src/SdCardFontSystem.cpp").read_text()


def body(signature):
    start = source.index(signature)
    return source[start:source.index("\n}\n", start) + 3]


harness = r"""
#include <cassert>
#include <cstdint>
#include <memory>
#include <string>

#define CROSSPOINT_VECTOR_FONTS 1
enum class CjkScript : uint8_t { None, Japanese };
namespace cjk { uint32_t probeCodepoint(CjkScript) { return 0x3042; } }

struct Face {
  bool latin, japanese;
  bool coversCodepoint(uint32_t cp) const { return cp < 0x2E80 ? latin : japanese; }
};
constexpr int BUILTIN = 1, CPFONT = 2, TTF = 3, COMPANION = 4;

struct Settings {
  std::string sdFontFamilyName;
  int readerFontId = BUILTIN;
  int getReaderFontId() const { return readerFontId; }
  int getBuiltinSerifReaderFontId() const { return BUILTIN; }
} SETTINGS;

struct Manager {
  std::string name;
  Face face{};
  const std::string& currentFamilyName() const { return name; }
};

struct SdCardFontSystem {
  Manager manager_;
  std::unique_ptr<Face> ttf_;
  std::string ttfFamily_;
  int ttfFontId_ = 0;
  int companion = COMPANION;
  int companionFontId() const { return companion; }
  bool loadedFamilyCovers(const Manager& m, const std::string&, uint32_t cp) const { return m.face.coversCodepoint(cp); }
  int effectiveReaderFontId(CjkScript script) const;
  int borrowedReaderFontId(CjkScript script) const;
  bool selectedFontCovers(uint32_t cp) const;
};
""" + "".join(body(s) for s in (
    "int SdCardFontSystem::effectiveReaderFontId(",
    "int SdCardFontSystem::borrowedReaderFontId(",
    "bool SdCardFontSystem::selectedFontCovers(",
)) + r"""
void expect(const SdCardFontSystem& s, int japanese, int borrowed, int latin) {
  assert(s.effectiveReaderFontId(CjkScript::Japanese) == japanese);
  assert(s.borrowedReaderFontId(CjkScript::Japanese) == borrowed);
  assert(s.effectiveReaderFontId(CjkScript::None) == latin);
  assert(s.borrowedReaderFontId(CjkScript::None) == 0);
}

int main() {
  for (const bool vector : {false, true}) {
    const int own = vector ? TTF : CPFONT;
    const auto select = [&](Face face) {
      auto s = std::make_unique<SdCardFontSystem>();
      SETTINGS.sdFontFamilyName = "Font";
      SETTINGS.readerFontId = own;
      if (vector) {
        s->ttf_ = std::make_unique<Face>(face);
        s->ttfFamily_ = "Font";
        s->ttfFontId_ = TTF;
      } else {
        s->manager_ = {"Font", face};
      }
      return s;
    };
    // Japanese letters only: a Japanese book keeps the font and borrows Latin letters.
    expect(*select({false, true}), own, COMPANION, BUILTIN);
    expect(*select({true, true}), own, 0, own);
    expect(*select({true, false}), COMPANION, 0, own);
    expect(*select({false, false}), COMPANION, 0, BUILTIN);
    auto alone = select({false, true});
    alone->companion = 0;
    expect(*alone, own, 0, BUILTIN);
  }
  // A built-in font is selected while another profile's TTF is still loaded.
  SdCardFontSystem s;
  SETTINGS.sdFontFamilyName = "";
  SETTINGS.readerFontId = BUILTIN;
  s.ttf_ = std::make_unique<Face>(Face{false, true});
  s.ttfFamily_ = "Font";
  s.ttfFontId_ = TTF;
  expect(s, COMPANION, 0, BUILTIN);
}
"""

with tempfile.TemporaryDirectory(prefix="reader-font-choice-") as directory:
    cpp = Path(directory) / "choice.cpp"
    executable = Path(directory) / "choice"
    cpp.write_text(harness)
    subprocess.run(
        [os.environ.get("CXX", "c++"), "-std=c++20", "-Wall", "-Wextra", "-Werror",
         *shlex.split(os.environ.get("CXXFLAGS", "")),
         "-UNDEBUG", str(cpp), "-o", str(executable)],
        check=True,
    )
    subprocess.run([str(executable)], check=True)

print("Reader font choice checks passed")

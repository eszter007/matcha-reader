#include "PageGlyphSnapshot.h"

#include <VectorFontSupport.h>

#if CROSSPOINT_VECTOR_FONTS

#include <HalStorage.h>
#include <Logging.h>
#include <Memory.h>
#include <TtfEpdFont.h>

#include <algorithm>
#include <cstring>

namespace PageGlyphSnapshot {
namespace {

constexpr char FILE_NAME[] = "/pageglyphs.bin";
constexpr uint32_t MAGIC = 0x31534750;  // "PGS1"
// Bump when the glyph rasterization or packing in TtfEpdFont changes.
constexpr uint16_t VERSION = 1;
// File: magic, version, section count. Section: fontId, contentKey, size26_6, twoBit, record count.
// Record: style, codepoint, advanceX, width, height, left, top, dataLength, then the bitmap.
constexpr size_t FILE_HEADER_BYTES = 4 + 2 + 2;
constexpr size_t SECTION_HEADER_BYTES = 4 + 4 + 4 + 1 + 2;
constexpr size_t RECORD_BYTES = 1 + 4 + 2 + 1 + 1 + 2 + 2 + 2;
// A page of large CJK glyphs is about 40 KB; anything bigger is not a snapshot of one page.
constexpr size_t MAX_FILE_BYTES = 128 * 1024;

template <typename T>
void put(std::vector<uint8_t>& out, const T value) {
  const auto* p = reinterpret_cast<const uint8_t*>(&value);
  out.insert(out.end(), p, p + sizeof(T));
}

template <typename T>
void putAt(std::vector<uint8_t>& out, const size_t offset, const T value) {
  memcpy(out.data() + offset, &value, sizeof(T));
}

template <typename T>
bool take(const uint8_t*& p, const uint8_t* end, T& value) {
  if (static_cast<size_t>(end - p) < sizeof(T)) return false;
  memcpy(&value, p, sizeof(T));
  p += sizeof(T);
  return true;
}

struct SaveCtx {
  std::vector<uint8_t>* out;
  uint8_t style;
  uint16_t count;
};

void addRecord(void* ctx, const uint32_t cp, const EpdGlyph& glyph, const uint8_t* bitmap) {
  auto& c = *static_cast<SaveCtx*>(ctx);
  const uint16_t length = bitmap ? glyph.dataLength : 0;
  if (c.count == UINT16_MAX || c.out->size() + RECORD_BYTES + length > MAX_FILE_BYTES) return;
  put(*c.out, c.style);
  put(*c.out, cp);
  put(*c.out, glyph.advanceX);
  put(*c.out, glyph.width);
  put(*c.out, glyph.height);
  put(*c.out, glyph.left);
  put(*c.out, glyph.top);
  put(*c.out, length);
  if (length) c.out->insert(c.out->end(), bitmap, bitmap + length);
  c.count++;
}

std::string pathFor(const std::string& cachePath) { return cachePath + FILE_NAME; }

}  // namespace

void save(const std::string& cachePath, std::vector<Glyph>& glyphs, const FontLookup lookup, void* ctx) {
  const auto byFontStyleCp = [](const Glyph& a, const Glyph& b) {
    if (a.fontId != b.fontId) return a.fontId < b.fontId;
    if (a.style != b.style) return a.style < b.style;
    return a.codepoint < b.codepoint;
  };
  std::sort(glyphs.begin(), glyphs.end(), byFontStyleCp);
  glyphs.erase(std::unique(glyphs.begin(), glyphs.end(),
                           [](const Glyph& a, const Glyph& b) {
                             return a.fontId == b.fontId && a.style == b.style && a.codepoint == b.codepoint;
                           }),
               glyphs.end());

  // Over 4 KB, so the buffer lands in PSRAM; freed on return.
  std::vector<uint8_t> out;
  out.reserve(32 * 1024);
  out.resize(FILE_HEADER_BYTES);
  uint16_t sections = 0;
  uint32_t total = 0;
  std::vector<uint32_t> cps;
  cps.reserve(256);
  for (size_t i = 0; i < glyphs.size();) {
    const int fontId = glyphs[i].fontId;
    size_t end = i;
    while (end < glyphs.size() && glyphs[end].fontId == fontId) ++end;
    const TtfEpdFont* font = lookup(ctx, fontId);
    if (font) {
      const size_t sectionAt = out.size();
      put(out, static_cast<int32_t>(fontId));
      put(out, font->contentKey());
      put(out, font->size26_6());
      put(out, static_cast<uint8_t>(font->twoBit()));
      put(out, uint16_t{0});
      SaveCtx save{&out, 0, 0};
      for (size_t s = i; s < end;) {
        save.style = glyphs[s].style;
        cps.clear();
        for (; s < end && glyphs[s].style == save.style; ++s) cps.push_back(glyphs[s].codepoint);
        font->visitCachedGlyphs(save.style, cps.data(), cps.size(), &addRecord, &save);
      }
      if (save.count == 0) {
        out.resize(sectionAt);
      } else {
        putAt(out, sectionAt + SECTION_HEADER_BYTES - 2, save.count);
        sections++;
        total += save.count;
      }
    }
    i = end;
  }
  if (sections == 0) return;
  putAt(out, 0, MAGIC);
  putAt(out, 4, VERSION);
  putAt(out, 6, sections);

  const std::string path = pathFor(cachePath);
  HalFile file;
  if (!Storage.openFileForWrite("PGS", path, file)) return;
  if (file.write(out.data(), out.size()) != out.size()) {
    LOG_ERR("PGS", "Short write, removing snapshot");
    file.close();
    Storage.remove(path.c_str());
    return;
  }
  LOG_DBG("PGS", "Saved %u glyphs (%u bytes)", static_cast<unsigned>(total), static_cast<unsigned>(out.size()));
}

int restore(const std::string& cachePath, const FontLookup lookup, void* ctx) {
  const std::string path = pathFor(cachePath);
  if (!Storage.exists(path.c_str())) return 0;
  HalFile file;
  if (!Storage.openFileForRead("PGS", path, file)) return 0;
  const size_t size = file.fileSize();
  if (size < FILE_HEADER_BYTES || size > MAX_FILE_BYTES) return 0;
  auto buf = makeUniqueNoThrow<uint8_t[]>(size);
  if (!buf) {
    LOG_ERR("PGS", "OOM: %u bytes", static_cast<unsigned>(size));
    return 0;
  }
  if (file.read(buf.get(), size) != static_cast<int>(size)) return 0;

  const uint8_t* p = buf.get();
  const uint8_t* const end = p + size;
  uint32_t magic;
  uint16_t version, sections;
  if (!take(p, end, magic) || !take(p, end, version) || !take(p, end, sections) || magic != MAGIC ||
      version != VERSION) {
    return 0;
  }

  int restored = 0;
  for (uint16_t s = 0; s < sections; ++s) {
    int32_t fontId;
    uint32_t contentKey, size26_6;
    uint8_t twoBit;
    uint16_t count;
    if (!take(p, end, fontId) || !take(p, end, contentKey) || !take(p, end, size26_6) || !take(p, end, twoBit) ||
        !take(p, end, count)) {
      break;
    }
    TtfEpdFont* font = lookup(ctx, fontId);
    // A changed font file, size or anti-aliasing mode draws different bitmaps: skip the section.
    const bool usable = font && contentKey == font->contentKey() && size26_6 == font->size26_6() &&
                        (twoBit != 0) == font->twoBit();
    bool full = false;
    for (uint16_t i = 0; i < count; ++i) {
      uint8_t style;
      uint32_t cp;
      EpdGlyph glyph{};
      if (!take(p, end, style) || !take(p, end, cp) || !take(p, end, glyph.advanceX) || !take(p, end, glyph.width) ||
          !take(p, end, glyph.height) || !take(p, end, glyph.left) || !take(p, end, glyph.top) ||
          !take(p, end, glyph.dataLength) || static_cast<size_t>(end - p) < glyph.dataLength) {
        return restored;  // truncated file
      }
      const uint8_t* bitmap = glyph.dataLength ? p : nullptr;
      p += glyph.dataLength;
      if (!usable || full) continue;
      // Stops filling this font once its cache is full: the rest fault in as usual.
      if (font->restoreGlyph(style, cp, glyph, bitmap)) {
        restored++;
      } else {
        full = true;
      }
    }
  }
  return restored;
}

}  // namespace PageGlyphSnapshot

#else

namespace PageGlyphSnapshot {
void save(const std::string&, std::vector<Glyph>&, FontLookup, void*) {}
int restore(const std::string&, FontLookup, void*) { return 0; }
}  // namespace PageGlyphSnapshot

#endif

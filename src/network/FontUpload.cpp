#include "FontUpload.h"

#include <Logging.h>
#include <Memory.h>
#include <SdCardFontRegistry.h>

#include <algorithm>
#include <cstring>

namespace {
constexpr size_t MAGIC_SIZE = 8;
constexpr const char* INVALID_FONT = "Invalid font file";

// True if the first MAGIC_SIZE bytes of a font file match its type.
bool hasFontMagic(const uint8_t* data, const bool isVector) {
  if (!isVector) return memcmp(data, "CPFONT\0\0", MAGIC_SIZE) == 0;
  // sfnt versions: 0x00010000 (TrueType), "OTTO" (CFF), "true" (Apple)
  static constexpr uint8_t TTF_MAGIC[4] = {0x00, 0x01, 0x00, 0x00};
  return memcmp(data, TTF_MAGIC, 4) == 0 || memcmp(data, "OTTO", 4) == 0 || memcmp(data, "true", 4) == 0;
}
}  // namespace

bool FontUpload::begin(const char* path, const bool vector) {
  abort();
  fontPath = path;
  isVector = vector;
  magicChecked = false;
  bufferPos = 0;
  failure = CARD_ERROR;
  // Restore the old font before its .part file is overwritten: this upload can fail too.
  if (!SdCardFontRegistry::prepareReplace(fontPath)) return false;
  replaces = Storage.exists(fontPath.c_str());

  buffer = makeUniqueNoThrow<uint8_t[]>(BUFFER_SIZE);
  if (!buffer) {
    LOG_ERR("WEB", "OOM: font upload buffer");
    failure = "Not enough memory. Try again.";
    return false;
  }
  if (!Storage.openFileForWrite("WEB", partPath(), file)) {
    LOG_ERR("WEB", "Failed to open font file for write: %s", partPath().c_str());
    buffer.reset();
    return false;
  }
  return true;
}

bool FontUpload::flush() {
  if (file.write(buffer.get(), bufferPos) != bufferPos) {
    LOG_ERR("WEB", "Font upload write failed: %s", partPath().c_str());
    return false;
  }
  bufferPos = 0;
  return true;
}

bool FontUpload::write(const uint8_t* data, size_t length) {
  if (!active()) return false;
  while (length > 0) {
    const size_t chunk = std::min(length, BUFFER_SIZE - bufferPos);
    memcpy(buffer.get() + bufferPos, data, chunk);
    bufferPos += chunk;
    data += chunk;
    length -= chunk;

    // The buffer still starts with the first byte of the file here: it is checked before the first flush.
    if (!magicChecked && bufferPos >= MAGIC_SIZE) {
      if (!hasFontMagic(buffer.get(), isVector)) {
        LOG_ERR("WEB", "Invalid font magic bytes");
        failure = INVALID_FONT;
        abort();
        return false;
      }
      magicChecked = true;
    }
    if (bufferPos == BUFFER_SIZE && !flush()) {
      abort();
      return false;
    }
  }
  return true;
}

bool FontUpload::finish() {
  if (!active()) return false;
  if (!magicChecked) {
    LOG_ERR("WEB", "Font file too small");
    failure = INVALID_FONT;
  }
  if (!magicChecked || !flush()) {
    abort();
    return false;
  }
  buffer.reset();

  const std::string part = partPath();
  // close() writes the final size: a failed close must not replace the installed font.
  if (!file.close()) {
    LOG_ERR("WEB", "Font upload close failed: %s", part.c_str());
    Storage.remove(part.c_str());
    return false;
  }
  if (SdCardFontRegistry::replaceFont(fontPath)) return true;
  // Without a font before, a .bak file is the user's own, and a .part file left here would make it the font.
  if (!replaces) Storage.remove(part.c_str());
  return false;
}

void FontUpload::abort() {
  if (!active()) return;
  buffer.reset();
  file.close();
  Storage.remove(partPath().c_str());
}

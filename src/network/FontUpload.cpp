#include "FontUpload.h"

#include <Logging.h>
#include <Memory.h>
#include <SdCardFontRegistry.h>

#include <algorithm>
#include <cstring>

namespace {
constexpr size_t MAGIC_SIZE = 8;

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
  // Restore the old font before its .part file is overwritten: this upload can fail too.
  if (SdCardFontRegistry::isReplaceInterrupted(fontPath) && !Storage.recoverWrittenFile(path)) {
    LOG_ERR("WEB", "Could not restore font: %s", path);
    return false;
  }

  buffer = makeUniqueNoThrow<uint8_t[]>(BUFFER_SIZE);
  if (!buffer) {
    LOG_ERR("WEB", "OOM: font upload buffer");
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
  if (!magicChecked) LOG_ERR("WEB", "Font file too small");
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
  if (!Storage.replaceFile(part.c_str(), fontPath.c_str())) {
    LOG_ERR("WEB", "Font replace failed: %s", fontPath.c_str());
    // The installed font can be stuck as .bak: the font scan restores it if the .part file is there too.
    if (!Storage.exists((fontPath + ".bak").c_str())) Storage.remove(part.c_str());
    return false;
  }
  return true;
}

void FontUpload::abort() {
  if (!active()) return;
  buffer.reset();
  file.close();
  Storage.remove(partPath().c_str());
}

#pragma once

#include <HalStorage.h>
#include <Logging.h>

#include <cstddef>
#include <cstdint>
#include <string>

#include "util/StagedFile.h"

namespace ProgressFile {

// Opens a book's progress.bin. When it is missing, a save a power cut interrupted may have left
// the previous one as progress.bin.bak (see writeAtomic): that is put back and opened.
inline bool openForRead(const char* tag, const std::string& cachePath, HalFile& f) {
  const std::string path = cachePath + "/progress.bin";
  if (Storage.openFileForRead(tag, path, f)) return true;
  const std::string backup = path + ".bak";
  if (!Storage.exists(backup.c_str()) || !Storage.recoverWrittenFile(path.c_str())) return false;
  return Storage.openFileForRead(tag, path, f);
}

// Two layouts share progress.bin. Stock CrossPoint writes 4, 6 or 10 bytes: spine, page,
// chapter page count, then the visible-text offset at [6-9]. The fork keeps its own bytes
// right after the count -- [6] vertical, [7] furigana, [8] percent -- and the offset at
// [9-12], so its files are 8, 9 or 13 bytes. The size is the only thing that tells them
// apart; a card that saw both firmwares carries both kinds.
inline constexpr bool isStockLayout(const int size) { return size == 4 || size == 6 || size == 10; }

// The fork writes a 14th byte, [13] = 1: its text offset counts text as horizontal books do. A 13-byte
// file is older; in a book read vertically its offset counted each <br> and gaiji replacement and left out entities, so
// the page number opens it instead.
inline constexpr size_t CHECKED_OFFSET_SIZE = 14;
inline constexpr bool hasOldVerticalOffset(const int size, const bool verticalBook) {
  return size == 13 && verticalBook;
}

// The book's own vertical-text and furigana bytes ([6] and [7]) from progress.bin, or -1 each
// when there are none (no file, or the stock layout, which has the text offset there).
inline void readBookChoices(const std::string& cachePath, int8_t& vertical, int8_t& furigana) {
  vertical = -1;
  furigana = -1;
  HalFile f;
  if (!openForRead("PRG", cachePath, f)) return;
  uint8_t data[13];
  const int size = f.read(data, sizeof(data));
  if (size < 8 || isStockLayout(size)) return;
  vertical = static_cast<int8_t>(data[6]);
  furigana = static_cast<int8_t>(data[7]);
}

// What progress.bin holds, in either layout (see ProgressFile): stock CrossPoint has the text offset at
// [6-9] and no reader choices, the fork has vertical/furigana at [6-7] and the offset at [9-12].
struct SavedSpot {
  bool valid = false;
  uint16_t spine = 0;
  uint16_t page = 0;
  uint16_t pageCount = 0;  // 0 when not recorded
  bool hasOffset = false;
  uint32_t offset = 0;
  int8_t vertical = -1;  // -1: the book has no choice of its own
  int8_t furigana = -1;
};

inline SavedSpot readSavedSpot(const std::string& cachePath) {
  SavedSpot s;
  HalFile f;
  uint8_t data[13];
  if (!openForRead("ERS", cachePath, f)) return s;
  const int size = f.read(data, sizeof(data));
  if (size < 4) return s;
  const auto le32 = [&data](const int at) {
    return static_cast<uint32_t>(data[at]) | (static_cast<uint32_t>(data[at + 1]) << 8) |
           (static_cast<uint32_t>(data[at + 2]) << 16) | (static_cast<uint32_t>(data[at + 3]) << 24);
  };
  s.valid = true;
  s.spine = static_cast<uint16_t>(data[0] | (data[1] << 8));
  s.page = static_cast<uint16_t>(data[2] | (data[3] << 8));
  if (size >= 6) s.pageCount = static_cast<uint16_t>(data[4] | (data[5] << 8));
  if (ProgressFile::isStockLayout(size)) {
    if (size >= 10) {
      s.hasOffset = true;
      s.offset = le32(6);
    }
  } else {
    if (size >= 8) {
      s.vertical = static_cast<int8_t>(data[6]);
      s.furigana = static_cast<int8_t>(data[7]);
    }
    if (size >= 13) {
      s.hasOffset = true;
      s.offset = le32(9);
    }
  }
  return s;
}

// Writes the reader's position to `<cachePath>/progress.bin` through progress.bin.tmp, so a power cut or a card error
// damages only that file. Losing power while progress.bin itself was written left a broken FAT chain that the firmware
// could neither rewrite nor clear (issue #2275). A cut during the swap leaves progress.bin.bak, which openForRead()
// puts back. True only when the new progress.bin is in place.
inline bool writeAtomic(const std::string& cachePath, const uint8_t* data, const size_t len) {
  const std::string path = cachePath + "/progress.bin";
  StagedFile file;
  if (!file.open("PRG", path, path + ".tmp")) {
    LOG_ERR("PRG", "Could not open temp progress file for write: %s", path.c_str());
    return false;
  }
  file.put(data, len);
  return file.commit();
}

}  // namespace ProgressFile

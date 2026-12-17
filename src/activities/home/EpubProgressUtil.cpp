#include "EpubProgressUtil.h"

#include <HalStorage.h>

#include <algorithm>

#include "activities/reader/ProgressFile.h"

namespace EpubProgress {

int percentFromCache(const std::string& cachePath, const char* logTag) {
  HalFile f;
  if (!ProgressFile::openForRead(logTag, cachePath, f)) return -1;
  // Read past the fork's 9 bytes so the size can tell a stock CrossPoint file apart (see
  // ProgressFile::isStockLayout): its byte 8 is part of the text offset, not a percent.
  uint8_t data[13];
  const int got = f.read(data, sizeof(data));
  if (got < 6) return -1;
  f.close();
  // Newer progress files carry the reader's page-based book percent (pages read / total
  // pages) directly -- use it so the Library matches the reader exactly. 0xFF = unknown.
  if (!ProgressFile::isStockLayout(got) && got >= 9 && data[8] <= 100) return data[8];
  const uint16_t spineIndex = data[0] | (data[1] << 8);
  const uint16_t currentPage = data[2] | (data[3] << 8);
  const uint16_t pageCount = data[4] | (data[5] << 8);
  const float sectionProgress = pageCount > 0 ? static_cast<float>(currentPage) / static_cast<float>(pageCount) : 0.0f;

  HalFile bookFile;
  if (Storage.openFileForRead(logTag, cachePath + "/book.bin", bookFile)) {
    uint8_t version;
    uint32_t lutOffset = 0;
    uint16_t spineCount = 0;
    if (bookFile.read(&version, 1) == 1) {
      bookFile.read(reinterpret_cast<uint8_t*>(&lutOffset), 4);
      bookFile.read(reinterpret_cast<uint8_t*>(&spineCount), 2);
      // One past the last section is a finished book. Stock CrossPoint saves it without a page count.
      if (spineCount > 0 && spineIndex >= spineCount) return 100;
      if (pageCount == 0) return 0;
      if (spineCount > 0) {
        // Byte-weighted progress, same math as Epub::calculateProgress(). book.bin stores the
        // cumulative size on each spine entry: a u32 LUT of entry offsets at lutOffset; each
        // entry is a u32-length-prefixed href followed by u32 cumulativeSize. Three targeted
        // seeks fetch everything.
        auto readCumulativeSize = [&bookFile, lutOffset](const uint16_t idx, uint32_t& out) {
          uint32_t entryOffset = 0;
          if (!bookFile.seek(lutOffset + idx * 4u)) return false;
          if (bookFile.read(reinterpret_cast<uint8_t*>(&entryOffset), 4) != 4) return false;
          if (!bookFile.seek(entryOffset)) return false;
          uint32_t hrefLen = 0;
          if (bookFile.read(reinterpret_cast<uint8_t*>(&hrefLen), 4) != 4) return false;
          if (!bookFile.seek(entryOffset + 4u + hrefLen)) return false;
          return bookFile.read(reinterpret_cast<uint8_t*>(&out), 4) == 4;
        };
        uint32_t totalSize = 0, curCumulative = 0, prevCumulative = 0;
        if (readCumulativeSize(spineCount - 1, totalSize) && totalSize > 0 &&
            readCumulativeSize(spineIndex, curCumulative) &&
            (spineIndex == 0 || readCumulativeSize(spineIndex - 1, prevCumulative)) &&
            curCumulative >= prevCumulative) {
          const float bytesRead =
              static_cast<float>(prevCumulative) + sectionProgress * static_cast<float>(curCumulative - prevCumulative);
          const int pct = static_cast<int>(bytesRead / static_cast<float>(totalSize) * 100.0f + 0.5f);
          return std::clamp(pct, 0, 99);  // rounding must not finish the book early
        }
      }
      if (spineCount > 0) {
        // book.bin readable but LUT walk failed: equal-weight approximation.
        const float overall = (static_cast<float>(spineIndex) + sectionProgress) / static_cast<float>(spineCount);
        return std::clamp(static_cast<int>(overall * 100.0f + 0.5f), 0, 99);
      }
    }
  }

  // No usable book.bin: section-only progress.
  return std::clamp(static_cast<int>(sectionProgress * 100.0f + 0.5f), 0, 100);
}

}  // namespace EpubProgress

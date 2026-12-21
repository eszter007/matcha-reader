#pragma once

#include <HalStorage.h>
#include <Serialization.h>

#include <cstdint>
#include <utility>
#include <vector>

#include "FootnoteEntry.h"
#include "FootnoteHrefIo.h"
#include "PageReadHeap.h"

// The link table at the end of a section file: its offset is in the last 4 bytes, and it holds a count,
// then each link's page, number and href. False, with `out` empty, when the table is damaged or the
// heap is too low; the reader reads it again when a menu or panel opens.
inline bool readFootnoteTable(HalFile& f, std::vector<std::pair<uint16_t, FootnoteEntry>>& out) {
  out.clear();
  const size_t fileSize = f.size();
  if (fileSize < sizeof(uint32_t)) return false;
  f.seek(fileSize - sizeof(uint32_t));
  uint32_t tableOffset = 0;
  serialization::readPod(f, tableOffset);
  if (tableOffset == 0 || tableOffset >= fileSize - sizeof(uint32_t)) return false;
  f.seek(tableOffset);
  uint16_t count = 0;
  serialization::readPod(f, count);
  if (count > MAX_LINKS_PER_CHAPTER) return false;
  if (count > 0 && !pageReadFits(count * sizeof(out[0]), nullptr)) return false;
  out.reserve(count);
  for (uint16_t i = 0; i < count; i++) {
    uint16_t pageIdx = 0;
    FootnoteEntry fn;
    serialization::readPod(f, pageIdx);
    // The href grows to at most FOOTNOTE_HREF_LEN bytes.
    if (!pageReadFits(FOOTNOTE_HREF_LEN + 1, nullptr) ||
        f.read(reinterpret_cast<uint8_t*>(fn.number), sizeof(fn.number)) != sizeof(fn.number) ||
        !readFootnoteHref(f, fn.href)) {
      out.clear();
      return false;
    }
    fn.number[sizeof(fn.number) - 1] = '\0';
    out.push_back({pageIdx, std::move(fn)});
  }
  return true;
}

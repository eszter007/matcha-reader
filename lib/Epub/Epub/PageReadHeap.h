#pragma once

#include <HalMemory.h>
#include <HalStorage.h>
#include <Logging.h>
#include <Serialization.h>

#include <string>

#include "HeapFit.h"

// Strings and vectors restart the device when they cannot get memory, so a page read asks first.

// More than any field of a real page: a larger request means a damaged file.
constexpr size_t MAX_PAGE_READ_ALLOC = 16 * 1024;

// Whether `bytes` fit the heap. When not, sets lowMemory unless the size itself is wrong.
inline bool pageReadFits(const size_t bytes, bool* const lowMemory) {
  // For the allocator's own data and for other tasks. Small, as most requests are a few hundred bytes.
  constexpr size_t MARGIN = 256;
  if (fitsHeap(bytes, MARGIN)) return true;
  LOG_ERR("PGE", "Page read needs %u bytes, largest block %u", static_cast<unsigned>(bytes),
          static_cast<unsigned>(HalMemory::largestBlockFor(bytes)));
  if (lowMemory) *lowMemory = bytes <= MAX_PAGE_READ_ALLOC;
  return false;
}

// serialization::readString() for a page read. Asks for the heap only when `s` has to grow.
inline bool readPageString(HalFile& file, std::string& s, bool* const lowMemory) {
  s.clear();
  uint32_t len = 0;
  if (!serialization::readStringLength(file, len)) return false;
  if (len > s.capacity() && !pageReadFits(len + 1, lowMemory)) return false;
  s.resize(len);
  return len == 0 || file.read(&s[0], len) == static_cast<int>(len);
}

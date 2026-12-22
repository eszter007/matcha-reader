#include "CoverBmpFile.h"

#include <Logging.h>
#include <Memory.h>

bool CoverBmpFile::open(const char* module, const std::string& path) {
  this->path = path;
  isOpen = ok = Storage.openFileForWrite(module, path, file);
  // A failed open can leave an empty file.
  if (!isOpen) Storage.remove(path.c_str());
  return isOpen;
}

bool CoverBmpFile::put(const void* data, const size_t size) {
  ok = ok && file.write(static_cast<const uint8_t*>(data), size) == size;
  return ok;
}

bool CoverBmpFile::copy(HalFile& source, bool (*const shouldCancel)(void* ctx), void* const cancelCtx) {
  // Whole sectors: smaller pieces make the card's one cached sector change on every read and write.
  constexpr size_t PIECE = 512;
  const auto buffer = makeUniqueNoThrow<uint8_t[]>(PIECE);
  if (!buffer) {
    LOG_ERR("COVER", "OOM: %u bytes", static_cast<unsigned>(PIECE));
    return false;
  }
  size_t left = source.size();
  while (left > 0) {
    if (shouldCancel && shouldCancel(cancelCtx)) return false;
    const int count = source.read(buffer.get(), PIECE);
    if (count <= 0 || static_cast<size_t>(count) > left || !put(buffer.get(), count)) return false;
    left -= count;
  }
  return ok;
}

bool CoverBmpFile::finish(const bool complete) {
  if (!isOpen) return false;
  isOpen = false;
  // The close writes the last sector and the size.
  if (file.close() && ok && complete) return true;
  LOG_DBG("COVER", "Removing unfinished %s", path.c_str());
  Storage.remove(path.c_str());
  return false;
}

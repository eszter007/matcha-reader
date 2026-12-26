#include "SyncedPlace.h"

#include <Epub.h>
#include <GfxRenderer.h>

#include <optional>

#include "EpubReaderUtils.h"
#include "ProgressMapper.h"
#include "RenderLock.h"
#include "util/SyncedPosition.h"

namespace syncedplace {
using ProgressFile::readSavedSpot;
using ProgressFile::SavedSpot;

bool aheadOf(const CrossPointPosition& remote, const SavedSpot& saved) {
  if (remote.spineIndex != saved.spine) return remote.spineIndex > saved.spine;
  if (remote.hasVisibleTextOffset && saved.hasOffset) return remote.visibleTextOffset > saved.offset;
  if (remote.totalPages > 1 && saved.pageCount > 0) {
    return static_cast<uint32_t>(remote.pageNumber) * saved.pageCount >
           static_cast<uint32_t>(saved.page) * static_cast<uint32_t>(remote.totalPages);
  }
  return false;
}

bool map(const std::shared_ptr<Epub>& epub, GfxRenderer& renderer, CrossPointPosition& out, int& percent) {
  syncedPosition::Position position;
  const size_t bookSize = epub ? epub->getBookSize() : 0;
  if (bookSize == 0 || !syncedPosition::load(epub->getPath(), position)) return false;
  {
    // The mapper may lay out a section to count its pages, as the progress sync does.
    RenderLock lock;
    GfxRenderer::FrameBufferLoan loan(renderer);
    out = ProgressMapper::toCrossPoint(epub, {position.progress, position.percentage}, renderer, -1, 0);
  }
  if (out.totalPages <= 1 && out.hasVisibleTextOffset) {
    // A chapter never laid out here: its pages are unknown, so the server's share is the closest.
    percent = static_cast<int>(position.percentage * 100.0f);
  } else {
    const size_t before = out.spineIndex > 0 ? epub->getCumulativeSpineItemSize(out.spineIndex - 1) : 0;
    const size_t spineSize = epub->getSpineItemSize(out.spineIndex);
    const float inSpine =
        out.totalPages > 0 ? static_cast<float>(out.pageNumber) / static_cast<float>(out.totalPages) : 0.0f;
    percent = static_cast<int>((static_cast<float>(before) + inSpine * static_cast<float>(spineSize)) * 100.0f /
                               static_cast<float>(bookSize));
  }
  // Read past it here since it was fetched: going there would be going back.
  const SavedSpot saved = readSavedSpot(epub->getCachePath());
  if (!saved.valid && ProgressFile::exists(epub->getCachePath())) return false;  // it may be further on
  if (saved.valid && !aheadOf(out, saved)) {
    syncedPosition::dismiss(epub->getPath());
    return false;
  }
  return true;
}

bool write(const std::shared_ptr<Epub>& epub, GfxRenderer& renderer) {
  CrossPointPosition mapped;
  int percent = -1;
  if (!map(epub, renderer, mapped, percent)) return false;
  // Keep the book's own vertical-text and furigana choices, stored beside the position (fork layout only:
  // in a stock record those bytes are the text offset).
  const SavedSpot saved = readSavedSpot(epub->getCachePath());
  const int8_t vertical = saved.vertical;
  const int8_t furigana = saved.furigana;
  std::optional<uint32_t> offset;
  if (mapped.hasVisibleTextOffset) offset = mapped.visibleTextOffset;
  if (!EpubReaderUtils::saveProgress(*epub, mapped.spineIndex, mapped.pageNumber, 0, vertical, furigana, 0xFF,
                                     offset)) {
    return false;
  }
  syncedPosition::dismiss(epub->getPath());
  return true;
}

}  // namespace syncedplace

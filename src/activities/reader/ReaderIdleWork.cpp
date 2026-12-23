#include "ReaderIdleWork.h"

#include <Arduino.h>
#include <Epub.h>
#include <HalMemory.h>
#include <HalPowerManager.h>
#include <InflateStream.h>
#include <Logging.h>
#include <Memory.h>
#include <ResidentFiles.h>

#include <algorithm>
#include <utility>

#include "CrossPointSettings.h"
#include "DictionaryWordSelectActivity.h"
#include "MappedInputManager.h"
#include "RenderLock.h"
#include "util/DictionaryRegistry.h"

namespace {
constexpr unsigned long LOOKUP_REST_MS = 1500;  // after the page is up: past a run of turns
}  // namespace

void ReaderIdleWork::stepSpxBuild(const PageRest& rest, const Epub* epub, const bool cjkBook) {
  constexpr uint32_t SPX_SLICE_MS = 20;
  constexpr uint32_t SPX_MIN_ALLOC = 20 * 1024;
  if (spxChecked && !spxBuilder) return;
  if (!epub || !cjkBook || !DictIndex::isAvailable() || lookupScan || !rest.lastedFor(LOOKUP_REST_MS, millis()) ||
      input.anyButtonDownRaw() || RenderLock::peek() || ESP.getMaxAllocHeap() < SPX_MIN_ALLOC) {
    return;
  }
  if (!spxBuilder) {
    spxChecked = true;
    auto builder = makeUniqueNoThrow<DictIndex::SpxBuilder>();
    if (!builder || !builder->startNext()) return;
    spxBuilder = std::move(builder);
  }
  const auto result = spxBuilder->step(SPX_SLICE_MS);
  if (result == DictIndex::SpxBuilder::Step::Running) return;
  // Done or failed: go on with the next dictionary that needs one. A failure is not recorded, so
  // the next time the book opens tries again.
  if (!spxBuilder->startNext()) spxBuilder.reset();
}

void ReaderIdleWork::stepLookupScan(const PageRest& rest, const Epub* epub, const bool cjkBook, const int spine,
                                    const int page, const PageSource& source) {
  const ResidentFiles::LoadLimit oneLoad(1);  // one index load per slice, not a long stall
  constexpr uint32_t SCAN_SLICE_MS = 25;
  constexpr uint32_t SCAN_MIN_ALLOC = 40 * 1024;
  if (lookupScan && (scanSpine != spine || scanPage != page)) {
    lookupScan.reset();  // the reader moved on
    DictIndex::releaseCaches();
  }
  // Only where it is cheap to hold: the scan and the dictionary caches need internal heap the
  // X3/X4 cannot spare in the background, and a lookup there still scans on open.
  // Without a current .spx a page's scan takes tens of seconds: check for it first.
  if (page < 0 || !epub || !spxChecked || spxBuilder || HalMemory::getPsramHeap().totalBytes == 0 ||
      !DictIndex::isAvailable() || !cjkBook || !rest.lastedFor(LOOKUP_REST_MS, millis()) || input.anyButtonDownRaw()) {
    return;
  }
  const std::string cachePath = epub->getCachePath() + "/wlscan.bin";
  if (!lookupScan) {
    if (scanSpine == spine && scanPage == page) return;  // done (or tried) here
    if (ESP.getMaxAllocHeap() < SCAN_MIN_ALLOC) return;
    RenderLock lock{RenderLock::Try{}};
    if (!lock.held()) return;
    auto scan = makeUniqueNoThrow<WordSelectionScan>();
    if (!scan) return;
    if (!source.fill(source.ctx, page, *scan)) return;
    scanSpine = spine;
    scanPage = page;
    scan->setBookGlossary(epub->getCachePath());
    if (scan->tryLoadCache(cachePath, static_cast<uint16_t>(spine), static_cast<uint16_t>(page))) return;
    lookupScan = std::move(scan);
    scanStartMs = millis();
    return;
  }
  if (!lookupScan->step(SCAN_SLICE_MS)) return;
  // saveCache() refuses a truncated scan; the panel then scans on open.
  lookupScan->saveCache(cachePath, static_cast<uint16_t>(spine), static_cast<uint16_t>(page),
                        WordSelectionScan::kNoRestoredCursor);
  LOG_DBG("ERS", "Lookup prescan of spine=%d page=%d done in %lu ms", spine, page, millis() - scanStartMs);
  lookupScan.reset();
  DictIndex::releaseCaches();
}

void ReaderIdleWork::stepDictionaryIndexing(const PageRest& rest, const std::string& language) {
  constexpr uint32_t INDEX_SLICE_MS = 20;
  constexpr uint32_t INDEX_MIN_ALLOC = 40 * 1024;    // to start: the build holds ~5 KB for over a minute
  constexpr uint32_t INDEX_SLICE_ALLOC = 20 * 1024;  // to keep going: page and section work come first
  if (lookupScan || ESP.getMaxAllocHeap() < INDEX_SLICE_ALLOC || !rest.lastedFor(LOOKUP_REST_MS, millis()) ||
      input.anyButtonDownRaw() || RenderLock::peek()) {
    return;
  }
  if (!indexFoldersListed) {
    indexFoldersListed = true;
    dictionaryFolders(language, indexFolders);
  }
  if (!indexBuilder) {
    if (nextIndexFolder >= indexFolders.size() || ESP.getMaxAllocHeap() < INDEX_MIN_ALLOC) return;
    auto builder = makeUniqueNoThrow<Dictionary::IndexBuilder>();
    if (!builder) return;
    const std::string& folder = indexFolders[nextIndexFolder++];
    if (!builder->start(folder.c_str())) return;  // already indexed, or could not start: next tick tries the next
    LOG_INF("ERS", "Indexing dictionary %s in the background", folder.c_str());
    indexBuilder = std::move(builder);
  }
  if (indexBuilder->step(INDEX_SLICE_MS) != Dictionary::IndexStep::Running) indexBuilder.reset();
}

void ReaderIdleWork::restartForLanguage() {
  spxBuilder.reset();
  spxChecked = false;
  // The page scan waits for the .spx check, and the check for a running scan.
  if (lookupScan) {
    lookupScan.reset();
    DictIndex::releaseCaches();
  }
  scanSpine = -1;
  scanPage = -1;
  indexBuilder.reset();
  indexFolders.clear();
  nextIndexFolder = 0;
  indexFoldersListed = false;
}

void ReaderIdleWork::dictionaryFolders(const std::string& language, std::vector<std::string>& out) {
  DictionaryRegistry::foldersForLanguage(language, SETTINGS.dictionaryName,
                                         DictionaryWordSelectActivity::MAX_DICTIONARIES, out);
}

bool ReaderIdleWork::loadCharCounts(const Epub& epub) {
  if (charCountsLoadFailed) return false;
  if (!charCounts.load(epub)) {
    charCountsLoadFailed = true;
    return false;
  }
  charCountsChanged.store(true, std::memory_order_relaxed);
  return true;
}

void ReaderIdleWork::setCharCount(const int spine, const uint32_t chars) {
  if (charCounts.get(spine) == chars) return;
  charCounts.set(spine, chars);
  charCountsChanged.store(true, std::memory_order_relaxed);
}

bool ReaderIdleWork::stepCharCount(const PageRest& rest, const std::shared_ptr<Epub>& epub, const size_t minFreeHeap,
                                   bool (*inputHeld)()) {
  constexpr unsigned long COUNT_REST_MS = 3000;
  constexpr int SAVE_EVERY = 8;
  // Decompressing a file needs a 32 KB window in one block, and besides it the decompressor's state, the chunk
  // buffers and the XML parser.
  constexpr size_t COUNT_MIN_ALLOC = 34 * 1024;
  const size_t countMinFree = COUNT_MIN_ALLOC + InflateStream::stateBytes() + 8 * 1024;
  if (!rest.lastedFor(COUNT_REST_MS, millis()) || RenderLock::peek() || inputHeld() ||
      charCountErrors > epub->getSpineItemsCount()) {
    return false;
  }
  if (ESP.getFreeHeap() <= std::max(minFreeHeap, countMinFree) || ESP.getMaxAllocHeap() <= COUNT_MIN_ALLOC)
    return false;
  const int spine = charCounts.nextUnknown(nextCharCountSpine);
  if (spine < 0) {
    if (unsavedCharCounts == 0) return false;
    charCounts.save(*epub);
    unsavedCharCounts = 0;
    // The book is fully counted: one redraw drops the "~". Single counts wait for the next page.
    return true;
  }
  struct Cancel {
    bool (*inputHeld)();
    bool cancelled;
  } cancel{inputHeld, false};
  uint32_t chars = 0;
  const auto t0 = millis();
  HalPowerManager::Lock powerLock;
  const bool ok = BookCharCounts::count(
      epub, spine,
      [](void* ctx) {
        auto* c = static_cast<Cancel*>(ctx);
        if (!c->inputHeld()) return false;
        c->cancelled = true;
        return true;
      },
      &cancel, chars);
  if (ok) {
    charCounts.set(spine, chars);
    nextCharCountSpine = spine + 1;
    charCountsChanged.store(true, std::memory_order_relaxed);
    LOG_DBG("ERS", "Counted spine %d: %u chars in %lums", spine, static_cast<unsigned>(chars), millis() - t0);
    // The last file is left to the branch above, which saves and asks for the redraw.
    if (++unsavedCharCounts >= SAVE_EVERY && charCounts.nextUnknown(nextCharCountSpine) >= 0) {
      charCounts.save(*epub);
      unsavedCharCounts = 0;
    }
  } else if (!cancel.cancelled) {
    // Unreadable this session: move on. Not stored, so the next session tries it again.
    nextCharCountSpine = spine + 1;
    charCountErrors++;
  }
  return false;
}

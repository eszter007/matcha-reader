#pragma once

#include <DictIndex.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "BookCharCounts.h"
#include "PageRest.h"
#include "WordSelectionScan.h"
#include "util/Dictionary.h"

class Epub;
class MappedInputManager;

// What the EPUB reader prepares in short steps while the reader rests on a page: the indexes of the
// book's dictionaries, Word Lookup's scan of the page, and the character counts of the book's files.
// Runs on the loop task. Only counts() and takeCharCountsChanged() are also used while drawing.
class ReaderIdleWork {
 public:
  explicit ReaderIdleWork(const MappedInputManager& input) : input(input) {}

  // Builds a missing or stale .spx sidecar for the Japanese/Chinese dictionaries. The page scan
  // waits for it, since it is slow without one.
  void stepSpxBuild(const PageRest& rest, const Epub* epub, bool cjkBook);

  // Puts the text of the page on screen into a new scan, as the lookup panel does. False when there
  // is no text to scan. Called with the render lock held.
  struct PageSource {
    void* ctx;
    bool (*fill)(void* ctx, int page, WordSelectionScan& scan);
  };
  // Word Lookup's page scan, saved to the scan cache, so the first lookup on the page opens without
  // the multi-second dictionary walk. A scan of another page than `page` is dropped; -1 = no page.
  void stepLookupScan(const PageRest& rest, const Epub* epub, bool cjkBook, int spine, int page,
                      const PageSource& source);
  bool lookupScanRunning() const { return lookupScan != nullptr; }
  // Frees the scan's memory for the lookup panel. A dropped scan is not started again on the same page.
  void dropLookupScan() { lookupScan.reset(); }

  // Builds the index of each dictionary the book looks words up in, so the first lookup does not
  // wait for it.
  void stepDictionaryIndexing(const PageRest& rest, const std::string& language);
  // The book's language changed, and its dictionaries with it: the work of all three steps above starts
  // again for the new ones.
  void restartForLanguage();
  // The StarDict folders a lookup in this language asks, in order.
  static void dictionaryFolders(const std::string& language, std::vector<std::string>& out);

  // Characters of each spine file, kept across sessions and layout settings (chars.bin).
  bool charCountsLoaded() const { return charCounts.loaded(); }
  // False when there is no memory for the table; not tried again this session.
  bool loadCharCounts(const Epub& epub);
  void saveCharCounts(const Epub& epub) { charCounts.save(epub); }
  // A laid-out file's own count is the reference and replaces the stored one.
  void setCharCount(int spine, uint32_t chars);
  const BookCharCounts& counts() const { return charCounts; }
  // True once after the counts changed.
  bool takeCharCountsChanged() const { return charCountsChanged.exchange(false, std::memory_order_relaxed); }
  // Counts one uncounted file, so the status bar's book total becomes exact without opening every
  // chapter. inputHeld stops the count; the file is counted again later. True when every file is known
  // and the last counts were just saved: the page should be drawn again.
  bool stepCharCount(const PageRest& rest, const std::shared_ptr<Epub>& epub, size_t minFreeHeap, bool (*inputHeld)());

 private:
  const MappedInputManager& input;

  std::unique_ptr<DictIndex::SpxBuilder> spxBuilder;
  bool spxChecked = false;

  std::unique_ptr<WordSelectionScan> lookupScan;
  // The page scanned last, finished or not: it is not started a second time.
  int scanSpine = -1;
  int scanPage = -1;
  unsigned long scanStartMs = 0;

  std::unique_ptr<Dictionary::IndexBuilder> indexBuilder;
  std::vector<std::string> indexFolders;
  size_t nextIndexFolder = 0;
  bool indexFoldersListed = false;

  BookCharCounts charCounts;
  // Set by the loop task; the next status bar draw recomputes the totals.
  mutable std::atomic<bool> charCountsChanged{false};
  bool charCountsLoadFailed = false;
  int nextCharCountSpine = 0;
  int charCountErrors = 0;  // files that could not be read this session
  int unsavedCharCounts = 0;
};

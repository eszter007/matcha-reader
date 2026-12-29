#include "JapaneseLookup.h"

#include <Arduino.h>
#include <DefinitionParts.h>
#include <DictIndex.h>
#include <FontCacheManager.h>
#include <FontDecompressor.h>
#include <GfxRenderer.h>
#include <HalMemory.h>
#include <HalStorage.h>
#include <Logging.h>
#include <Utf8.h>
#include <WordLookup.h>

#include <algorithm>

#include "RenderLock.h"
#include "WordSelectionScan.h"

namespace japanese_lookup {

bool HeapCare::reclaim(GfxRenderer& renderer, const char* tag, const char* when) {
  auto* fcm = renderer.getFontCacheManager();
  if (!fcm) return false;
  const uint32_t before = ESP.getMaxAllocHeap();
  {
    // The render task may be drawing with glyph pointers into the font cache; freeing it without
    // the lock is a cross-task use-after-free (crash_report: renderCharImpl faulted here).
    RenderLock lock;
    fcm->releaseAllFontMemory();
  }
  const uint32_t after = ESP.getMaxAllocHeap();
  // A few hundred bytes is noise, not a reclaim. When the cap comes from fragmentation elsewhere
  // the release frees nothing contiguous and the fonts only reload from SD, so stop trying.
  if (after <= before + 2048) {
    reclaimIsFutile = true;
    LOG_INF(tag, "Font release %s freed nothing contiguous (%u -> %u); not retrying this session", when, before, after);
    return false;
  }
  LOG_INF(tag, "Font release %s: maxAlloc %u -> %u", when, before, after);
  return true;
}

// Runs before the scan builds its glyph vectors, which cannot grow on a fragmented heap. Font
// buffers regrown while drawing definitions outlive the panel and split the block the dictionary
// caches need. 40K matches RESUME_HEAP_FLOOR in ReaderGlyphWarm.cpp.
void HeapCare::reclaimAtOpen(GfxRenderer& renderer, const char* tag) {
  if (reclaimIsFutile || ESP.getMaxAllocHeap() >= 40 * 1024) return;
  reclaim(renderer, tag, "at open");
}

bool HeapCare::stepScan(GfxRenderer& renderer, WordSelectionScan& scan, const uint32_t budgetMs, const char* tag,
                        const RestartHook onRestart) {
  // Definition rendering leaves font groups resident. Release them before a scan slice needs to
  // grow a vector: a failed growth discards progress and the whole page is scanned again.
  if (!reclaimIsFutile && ESP.getMaxAllocHeap() < 20 * 1024) reclaim(renderer, tag, "before scan");
  const bool done = scan.step(budgetMs);
  if (scan.wasTruncated() && !scanHealAttempted && !scan.allGlyphs.empty()) {
    // A scan cut short by low heap is partial: free the fonts and walk the intact glyph list once
    // more. The selectable list only grows again, so the caller's cursor stays valid.
    scanHealAttempted = true;
    LOG_INF(tag, "Scan truncated by low heap; releasing fonts and rescanning (maxAlloc=%u)", ESP.getMaxAllocHeap());
    RenderLock lock;
    if (auto* fcm = renderer.getFontCacheManager()) fcm->releaseAllFontMemory();
    scan.restartStepScan();
    if (onRestart.fn) onRestart.fn(onRestart.ctx);
    return false;
  }
  return done;
}

void HeapCare::releaseBeforeRead(GfxRenderer& renderer) {
  // A definition read and its draw never need memory at the same moment. Holding the glyph buffers
  // through the read starves it, and the dictionary drops entries ("Skipping entry"). Only the
  // decompressor's buffers go: the render warms them again. clearCache() would also drop the
  // mini-bitmap arenas, which the render then fails to get back, and releaseAllFontMemory() costs
  // ~250 ms of SD reads per definition.
  if (const auto* fcm = renderer.getFontCacheManager()) {
    if (auto* fd = fcm->getDecompressor()) fd->clearCache();
  }
}

bool HeapCare::entryDropped(const bool hasResult, const bool hasText) {
  return DictIndex::consumeHeapLimited() && (!hasResult || !hasText);
}

void HeapCare::releaseAfterDrop(GfxRenderer& renderer, const char* tag) {
  LOG_INF(tag, "Definition dropped for heap (maxAlloc=%u); releasing fonts and retrying", ESP.getMaxAllocHeap());
  if (auto* fcm = renderer.getFontCacheManager()) fcm->releaseAllFontMemory();
}

std::string splitDigitPrefix(std::string& text) {
  size_t b = 0;
  while (b < text.size()) {
    const auto c = static_cast<unsigned char>(text[b]);
    if (c >= '0' && c <= '9') {
      b += 1;
    } else if (c == 0xEF && b + 2 < text.size() && static_cast<unsigned char>(text[b + 1]) == 0xBC &&
               static_cast<unsigned char>(text[b + 2]) >= 0x90 && static_cast<unsigned char>(text[b + 2]) <= 0x99) {
      b += 3;  // fullwidth ０-９
    } else {
      break;
    }
  }
  if (b == 0 || b >= text.size()) return {};
  std::string prefix = text.substr(0, b);
  text.erase(0, b);
  return prefix;
}

int charCount(const std::string& text, const size_t bytes) {
  int n = 0;
  for (size_t pos = 0; pos < std::min(bytes, text.size());) {
    pos += utf8CharLength(static_cast<unsigned char>(text[pos]));
    n++;
  }
  return n;
}

bool shortHiraganaGrammar(const std::string& text, const size_t matchBytes, const std::string& headword,
                          std::string& outHeadword, std::string& outDefinition) {
  if (charCount(text, matchBytes) > 3 || !Storage.exists(DictIndex::grammarIdxPath())) return false;
  for (size_t b = 0; b < std::min(matchBytes, text.size());) {
    if (!utf8IsHiragana(utf8DecodeAt(text, b))) return false;
  }
  DictEntry entry;
  if (!DictIndex::lookupInFile(headword.c_str(), DictIndex::grammarIdxPath(), DictIndex::grammarDatPath(), entry)) {
    return false;
  }
  outHeadword = std::move(entry.headword);
  outDefinition = std::move(entry.definition);
  return true;
}

void grammarAround(const WordSelectionScan& scan, const size_t allStart, const std::string* skipHeadword, int& bestLen,
                   std::string& outHeadword, std::string& outDefinition, const char* tag) {
  // A nicety on top of the main result. Its transient strings abort() on a near-exhausted heap
  // (crash_report: a ~30-byte allocation failed here), so it is skipped then. Entry reads that do
  // not fit are refused by DictIndex itself.
  if (ESP.getMaxAllocHeap() < 4 * 1024 || ESP.getFreeHeap() < 8 * 1024) {
    LOG_ERR(tag, "Skipping grammar scan, heap too low (free=%u maxAlloc=%u)", ESP.getFreeHeap(), ESP.getMaxAllocHeap());
    return;
  }
  if (allStart >= scan.allGlyphs.size() || !Storage.exists(DictIndex::grammarIdxPath())) return;
  const uint32_t paraIdx = scan.allGlyphs[allStart].paragraphIndex;
  // Start up to 3 characters early, to catch ことになる with the cursor on こと.
  for (int backoff = 3; backoff >= 0; backoff--) {
    size_t scanStart = allStart;
    for (int b = 0; b < backoff && scanStart > 0; b++) {
      if (scan.allGlyphs[scanStart - 1].paragraphIndex != paraIdx) break;
      scanStart--;
    }
    const int steppedBack = static_cast<int>(allStart - scanStart);  // a pattern reaches the cursor's character
    std::string gramText;
    int gramChars = 0;
    for (size_t j = scanStart; j < scan.allGlyphs.size() && gramChars < 12; j++) {
      if (scan.allGlyphs[j].paragraphIndex != paraIdx) break;
      WordSelectionScan::encodeUtf8(scan.allGlyphs[j].codepoint, gramText);
      gramChars++;
    }
    for (int wLen = std::min(gramChars, 10); wLen >= std::max(2, steppedBack + 1); wLen--) {
      size_t byteEnd = 0;
      for (int cnt = 0; byteEnd < gramText.size() && cnt < wLen; cnt++) {
        byteEnd += utf8CharLength(static_cast<unsigned char>(gramText[byteEnd]));
      }
      const std::string window = gramText.substr(0, byteEnd);
      DictEntry entry;
      if (DictIndex::lookupInFile(window.c_str(), DictIndex::grammarIdxPath(), DictIndex::grammarDatPath(), entry)) {
        if ((!skipHeadword || entry.headword != *skipHeadword) && wLen > bestLen) {
          bestLen = wLen;
          outHeadword = std::move(entry.headword);
          outDefinition = std::move(entry.definition);
        }
        break;
      }
    }
  }
}

namespace {
// One guarded reserve and appends: a temporary `a + b + c` chain needs about twice the merged size
// in contiguous heap, an abort() risk exactly when definitions are long.
bool reserveFor(std::string& definition, const size_t added, const char* tag) {
  const size_t mergedLen = definition.size() + added;
  if (HalMemory::largestBlockFor(mergedLen) <= mergedLen + 8 * 1024) {
    LOG_ERR(tag, "Skipping grammar merge, heap too low (maxAlloc=%u)", ESP.getMaxAllocHeap());
    return false;
  }
  definition.reserve(mergedLen);
  return true;
}
}  // namespace

void appendGrammar(std::string& definition, const std::string& grammarHeadword, const std::string& grammarDefinition,
                   const char* tag) {
  if (!reserveFor(definition, grammarHeadword.size() + grammarDefinition.size() + 32, tag)) return;
  definition += "\n\n" DEFINITION_GRAMMAR_HEADING;
  definition += grammarHeadword;
  definition += " —\n";
  definition += grammarDefinition;
}

std::string takeLaterEntries(std::string& definition) {
  static constexpr char kSeparator[] = DEFINITION_ENTRY_SEPARATOR;
  const size_t at = definition.find(kSeparator);
  if (at == std::string::npos || !DictIndex::fitsInHeap(definition.size() - at)) return {};
  std::string later = definition.substr(at + sizeof(kSeparator) - 1);
  definition.erase(at);
  return later;
}

void appendLaterEntries(std::string& definition, const std::string& later, const char* tag) {
  if (later.empty() || !reserveFor(definition, later.size() + 2, tag)) return;
  definition += "\n\n";
  definition += later;
}

void appendEndings(std::string& definition, std::vector<verbendings::Ending>& endings, const bool grammar,
                   const size_t keepFree, const char* tag) {
  for (auto& ending : endings) {
    if (ending.grammar != grammar) continue;
    // The pages are cut from a copy of the merged text, and the entries that follow need their room.
    const size_t merged = definition.size() + ending.headword.size() + ending.definition.size() + 32;
    if (HalMemory::largestBlockFor(merged) <= 2 * merged + keepFree + 8 * 1024) {
      LOG_ERR(tag, "Skipping verb ending, heap too low (maxAlloc=%u)", ESP.getMaxAllocHeap());
    } else if (grammar) {
      appendGrammar(definition, ending.headword, ending.definition, tag);
    } else if (reserveFor(definition, ending.headword.size() + ending.definition.size() + 32, tag)) {
      definition += kAlternativeSeparator;
      definition += ending.headword;
      definition += '\n';
      definition += ending.definition;
    }
    ending.definition = std::string();
  }
}

}  // namespace japanese_lookup

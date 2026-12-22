#include "Epub.h"

#include <BitmapHelpers.h>
#include <BmpToBmpConverter.h>
#include <BufferedFile.h>
#include <BuildScratch.h>
#include <FsHelpers.h>
#include <GifImageLayout.h>
#include <GifLimitedWriter.h>
#include <GifToBmpConverter.h>
#include <HalMemory.h>
#include <HalStorage.h>
#include <InflateStream.h>
#include <JpegToBmpConverter.h>
#include <Logging.h>
#include <PngToBmpConverter.h>
#include <Txt.h>
#include <Utf8.h>
#include <ZipFile.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <string_view>
#include <vector>

#include "Epub/ContentCache.h"
#include "Epub/parsers/ContainerParser.h"
#include "Epub/parsers/ContentOpfParser.h"
#include "Epub/parsers/FontObfuscationProbe.h"
#include "Epub/parsers/TocNavParser.h"
#include "Epub/parsers/TocNcxParser.h"

namespace {
// Case-insensitive search for an ASCII needle in [from, end) of `text`.
size_t findAsciiCaseless(const std::string_view text, const std::string_view needle, const size_t from = 0) {
  if (needle.empty() || text.size() < needle.size()) return std::string_view::npos;
  for (size_t i = from; i + needle.size() <= text.size(); ++i) {
    if (std::equal(needle.begin(), needle.end(), text.begin() + static_cast<std::ptrdiff_t>(i),
                   [](const char a, const char b) { return std::tolower(static_cast<unsigned char>(a)) == b; })) {
      return i;
    }
  }
  return std::string_view::npos;
}

// The value of attribute `name` (lowercase, with its '=') inside one tag's text, unquoted.
std::string_view tagAttribute(const std::string_view tag, const std::string_view name) {
  size_t at = 0;
  while ((at = findAsciiCaseless(tag, name, at)) != std::string_view::npos) {
    // Only a whole attribute name: `data-href=` must not answer for `href=`.
    const bool wordStart = at == 0 || std::isspace(static_cast<unsigned char>(tag[at - 1]));
    at += name.size();
    if (!wordStart || at >= tag.size()) continue;
    const char quote = tag[at];
    if (quote == '"' || quote == '\'') {
      const size_t end = tag.find(quote, at + 1);
      if (end == std::string_view::npos) return {};
      return tag.substr(at + 1, end - at - 1);
    }
    const size_t end = tag.find_first_of(" \t\r\n/>", at);
    return tag.substr(at, end == std::string_view::npos ? std::string_view::npos : end - at);
  }
  return {};
}

// The archive paths of the stylesheets an (X)HTML file's head links. Only the head is read: links
// that matter come before <body>, and a chapter is otherwise hundreds of KB.
void collectLinkedStylesheets(const std::string& htmlPath, const std::string& chapterHref,
                              std::vector<std::string>& out) {
  out.clear();
  constexpr size_t HEAD_BYTES = 4096;
  constexpr size_t MAX_LINKS = 16;
  HalFile file;
  if (!Storage.openFileForRead("EBP", htmlPath, file)) return;
  // Heap, not stack: far past the stack budget, and released before the build allocates.
  auto buf = makeUniqueNoThrow<char[]>(HEAD_BYTES);
  if (!buf) {
    LOG_ERR("EBP", "OOM: %u bytes for stylesheet link scan", static_cast<unsigned>(HEAD_BYTES));
    return;  // empty: the chapter gets every stylesheet, as before
  }
  const int n = file.read(reinterpret_cast<uint8_t*>(buf.get()), HEAD_BYTES);
  if (n <= 0) return;
  std::string_view head(buf.get(), static_cast<size_t>(n));
  if (const size_t body = findAsciiCaseless(head, "<body"); body != std::string_view::npos) {
    head = head.substr(0, body);
  }
  const size_t slash = chapterHref.find_last_of('/');
  const std::string chapterDir = slash == std::string::npos ? "" : chapterHref.substr(0, slash + 1);
  out.reserve(4);
  size_t at = 0;
  while (out.size() < MAX_LINKS && (at = findAsciiCaseless(head, "<link", at)) != std::string_view::npos) {
    const size_t end = head.find('>', at);
    if (end == std::string_view::npos) break;
    const std::string_view tag = head.substr(at, end - at);
    at = end;
    if (findAsciiCaseless(tagAttribute(tag, "rel="), "stylesheet") == std::string_view::npos) continue;
    std::string_view href = tagAttribute(tag, "href=");
    href = href.substr(0, href.find_first_of("#?"));
    if (href.empty() || findAsciiCaseless(href, "://") != std::string_view::npos) continue;
    const std::string decoded = FsHelpers::decodeUriEscapes(std::string(href));
    if (decoded.empty()) continue;
    out.push_back(FsHelpers::normalisePath(decoded[0] == '/' ? decoded : chapterDir + decoded));
  }
}

constexpr size_t COVER_WRITE_BUFFER_SIZE = 16 * 1024;

class BufferedFilePrint final : public Print {
 public:
  explicit BufferedFilePrint(HalFile& file) : output(file, COVER_WRITE_BUFFER_SIZE) {}

  size_t write(uint8_t value) override { return write(&value, 1); }
  size_t write(const uint8_t* buffer, size_t size) override {
    output.write(buffer, size);
    return size;
  }
  bool finish() { return output.flush(); }

 private:
  serialization::BufferedFileWriter output;
};

class CancellablePrint final : public Print {
 public:
  CancellablePrint(Print& output, BmpConvertCancelFn shouldCancel, void* cancelCtx)
      : output(output), shouldCancel(shouldCancel), cancelCtx(cancelCtx) {}

  size_t write(uint8_t value) override { return write(&value, 1); }
  size_t write(const uint8_t* buffer, size_t size) override {
    if (shouldCancel && shouldCancel(cancelCtx)) return 0;
    // Background work (a cover conversion, a lookup scan) runs at the main loop's priority. A long
    // decrypt-and-write would keep the idle task off the CPU until the task watchdog resets.
    if (millis() - lastYieldMs >= YIELD_EVERY_MS) {
      vTaskDelay(1);
      lastYieldMs = millis();
    }
    return output.write(buffer, size);
  }

 private:
  static constexpr uint32_t YIELD_EVERY_MS = 100;
  Print& output;
  BmpConvertCancelFn shouldCancel;
  void* cancelCtx;
  uint32_t lastYieldMs = millis();
};

// Notes when the sink took less than it was offered: an early-stop reader (an image-header probe)
// stops that way on purpose. ZipFile::readFileToStream treats such a stop as success under
// allowEarlyStop; this lets the content-access path do the same instead of reporting a failure.
class StopTrackingPrint final : public Print {
 public:
  explicit StopTrackingPrint(Print& output) : output(output) {}

  size_t write(uint8_t value) override { return write(&value, 1); }
  size_t write(const uint8_t* buffer, size_t size) override {
    const size_t written = output.write(buffer, size);
    if (written != size) stopped = true;
    return written;
  }

  bool stopped = false;

 private:
  Print& output;
};

// Drops a present-but-incomplete artifact so the conversion that follows retries instead of
// inheriting the partial file. Absent paths are a no-op.
bool bmpCacheIsUsable(const char* moduleName, const std::string& path) {
  if (FsHelpers::hasCompleteBmp(moduleName, path)) return true;
  if (Storage.exists(path.c_str())) {
    LOG_ERR("EBP", "Discarding incomplete BMP cache: %s", path.c_str());
    Storage.remove(path.c_str());
  }
  return false;
}
}  // namespace

std::string Epub::makeCachePath(const std::string& filepath, const std::string& cacheDir, const uint64_t fileSize,
                                const uint32_t modificationTime) {
  return legacyCachePath(filepath, cacheDir) + "_" + std::to_string(fileSize) + "_" + std::to_string(modificationTime);
}

std::string Epub::legacyCachePath(const std::string& filepath, const std::string& cacheDir) {
  return cacheDir + "/epub_" + std::to_string(std::hash<std::string>{}(filepath));
}

void Epub::migrateLegacyCache(const std::string& filepath, const std::string& cacheDir, const std::string& cachePath) {
  const std::string legacy = legacyCachePath(filepath, cacheDir);
  if (cachePath == legacy || Storage.exists(cachePath.c_str()) || !Storage.exists(legacy.c_str())) return;
  // Sections store image paths inside the old folder, so drop them before the move. Rebuilt
  // sections restore the position from the text offset in progress.bin.
  const std::string sections = legacy + "/sections";
  if (Storage.exists(sections.c_str()) && !Storage.removeDir(sections.c_str())) {
    LOG_ERR("EBP", "Failed to clear old sections: %s", sections.c_str());
    return;
  }
  if (Storage.rename(legacy.c_str(), cachePath.c_str())) {
    LOG_INF("EBP", "Moved cache %s -> %s", legacy.c_str(), cachePath.c_str());
  } else {
    LOG_ERR("EBP", "Failed to move cache %s -> %s", legacy.c_str(), cachePath.c_str());
  }
}

std::string Epub::makeCachePath(const std::string& filepath, const std::string& cacheDir,
                                const std::string& identitySourcePath) {
  HalFile source = Storage.open(identitySourcePath.c_str());
  if (!source) {
    // Not "a book of size 0": a card that is briefly busy must not file progress under a key no
    // later lookup produces. The old name is the one the migration reads from.
    LOG_ERR("EBP", "Could not open book to identify cache: %s", identitySourcePath.c_str());
    return legacyCachePath(filepath, cacheDir);
  }
  return makeCachePath(filepath, cacheDir, source.fileSize64(), source.modificationTime());
}

Epub::Epub(std::string filepath, const std::string& cacheDir) : filepath(std::move(filepath)) {
  cachePath = makeCachePath(this->filepath, cacheDir, this->filepath);
  migrateLegacyCache(this->filepath, cacheDir, cachePath);
}

bool Epub::findContentOpfFile(std::string* contentOpfFile, BmpConvertCancelFn shouldCancel, void* cancelCtx,
                              ZipFile* sharedZip) const {
  const auto containerPath = "META-INF/container.xml";
  size_t containerSize;

  // Get file size without loading it all into heap
  const bool sizeFound = sharedZip ? sharedZip->getInflatedFileSize(containerPath, &containerSize)
                                   : getItemSize(containerPath, &containerSize);
  if (!sizeFound) {
    LOG_ERR("EBP", "Could not find or size META-INF/container.xml");
    return false;
  }

  ContainerParser containerParser(containerSize);

  if (!containerParser.setup()) {
    return false;
  }

  // Stream read (reusing your existing stream logic)
  const bool read = sharedZip
                        ? sharedZip->readFileToStream(containerPath, containerParser, 512)
                        : readItemContentsToStream(containerPath, containerParser, 512, false, shouldCancel, cancelCtx);
  if (!read) {
    LOG_ERR("EBP", "Could not read META-INF/container.xml");
    return false;
  }

  // Extract the result
  if (containerParser.fullPath.empty()) {
    LOG_ERR("EBP", "Could not find valid rootfile in container.xml");
    return false;
  }

  *contentOpfFile = std::move(containerParser.fullPath);
  return true;
}

bool Epub::parseContentOpf(BookMetadataCache::BookMetadata& bookMetadata, const bool writeSpineEntries,
                           BmpConvertCancelFn shouldCancel, void* cancelCtx, const bool metadataOnly,
                           ZipFile* sharedZip, const bool normalizeLookup) {
  std::string contentOpfFilePath;
  if (!findContentOpfFile(&contentOpfFilePath, shouldCancel, cancelCtx, sharedZip)) {
    LOG_ERR("EBP", "Could not find content.opf in zip");
    return false;
  }

  contentBasePath = contentOpfFilePath.substr(0, contentOpfFilePath.find_last_of('/') + 1);

  LOG_DBG("EBP", "Parsing content.opf: %s", contentOpfFilePath.c_str());

  if (sharedZip && normalizeLookup) sharedZip->restartMemberSearch();
  const auto normalizedPath = normalizeLookup ? FsHelpers::normalisePath(contentOpfFilePath) : std::string();
  const auto& lookupPath = normalizeLookup ? normalizedPath : contentOpfFilePath;
  size_t contentOpfSize;
  const bool sizeFound = sharedZip ? sharedZip->getInflatedFileSize(lookupPath.c_str(), &contentOpfSize)
                                   : getItemSize(contentOpfFilePath, &contentOpfSize);
  if (!sizeFound) {
    LOG_ERR("EBP", "Could not get size of content.opf");
    return false;
  }

  ContentOpfParser opfParser(getCachePath(), getBasePath(), contentOpfSize,
                             writeSpineEntries ? bookMetadataCache.get() : nullptr, metadataOnly);
  if (!opfParser.setup()) {
    LOG_ERR("EBP", "Could not setup content.opf parser");
    return false;
  }

  const bool read =
      sharedZip ? sharedZip->readFileToStream(lookupPath.c_str(), opfParser, 1024, metadataOnly)
                : readItemContentsToStream(contentOpfFilePath, opfParser, 1024, metadataOnly, shouldCancel, cancelCtx);
  if (!read) {
    LOG_ERR("EBP", "Could not read content.opf");
    return false;
  }

  // Grab data from opfParser into epub. Normalize titles to NFC so NFD (combining
  // mark) text renders correctly — the device fonts have no mark positioning.
  bookMetadata.title = utf8ComposeNfc(opfParser.title);
  bookMetadata.author = utf8ComposeNfc(opfParser.author);
  bookMetadata.language = opfParser.language;

  if (metadataOnly) {
    LOG_DBG("EBP", "Successfully parsed package metadata");
    return true;
  }

  bookMetadata.coverItemHref = opfParser.coverItemHref;

  // Guide-based cover fallback: if no cover found via metadata/properties,
  // try extracting the image reference from the guide's cover page XHTML
  if (bookMetadata.coverItemHref.empty() && !opfParser.guideCoverPageHref.empty()) {
    if (shouldCancel && shouldCancel(cancelCtx)) return false;
    LOG_DBG("EBP", "No cover from metadata, trying guide cover page: %s", opfParser.guideCoverPageHref.c_str());
    size_t coverPageSize;
    uint8_t* coverPageData = readItemContentsToBytes(opfParser.guideCoverPageHref, &coverPageSize, true);
    if (coverPageData) {
      const std::string coverPageHtml(reinterpret_cast<char*>(coverPageData), coverPageSize);
      free(coverPageData);

      // Determine base path of the cover page for resolving relative image references
      std::string coverPageBase;
      const auto lastSlash = opfParser.guideCoverPageHref.rfind('/');
      if (lastSlash != std::string::npos) {
        coverPageBase = opfParser.guideCoverPageHref.substr(0, lastSlash + 1);
      }

      // Search for image references: xlink:href="..." (SVG) and src="..." (img)
      std::string imageRef;
      for (const char* pattern : {"xlink:href=\"", "src=\""}) {
        auto pos = coverPageHtml.find(pattern);
        while (pos != std::string::npos) {
          pos += strlen(pattern);
          const auto endPos = coverPageHtml.find('"', pos);
          if (endPos != std::string::npos) {
            const auto ref = std::string_view{coverPageHtml}.substr(pos, endPos - pos);
            // Cover BMP generation supports JPG/PNG/GIF. Skip unsupported wrappers so a later
            // supported raster image can still be selected.
            if (FsHelpers::hasPngExtension(ref) || FsHelpers::hasJpgExtension(ref) || FsHelpers::hasGifExtension(ref)) {
              imageRef = ref;
              break;
            }
          }
          pos = coverPageHtml.find(pattern, pos);
        }
        if (!imageRef.empty()) break;
      }

      if (!imageRef.empty()) {
        bookMetadata.coverItemHref = FsHelpers::normalisePath(FsHelpers::decodeUriEscapes(coverPageBase + imageRef));
        LOG_DBG("EBP", "Found cover image from guide: %s", bookMetadata.coverItemHref.c_str());
      }
    }
  }

  bookMetadata.textReferenceHref = opfParser.textReferenceHref;
  bookMetadata.pageProgressionRtl = opfParser.pageProgressionRtl;

  if (!opfParser.tocNcxPath.empty()) {
    tocNcxItem = opfParser.tocNcxPath;
  }

  if (!opfParser.tocNavPath.empty()) {
    tocNavItem = opfParser.tocNavPath;
  }

  if (!opfParser.cssFiles.empty()) {
    cssFiles = opfParser.cssFiles;
  }

  LOG_DBG("EBP", "Successfully parsed content.opf");
  return true;
}

bool Epub::parseTocNcxFile(BmpConvertCancelFn shouldCancel, void* cancelCtx, ZipFile* sharedZip) const {
  // the ncx file should have been specified in the content.opf file
  if (tocNcxItem.empty()) {
    LOG_DBG("EBP", "No ncx file specified");
    return false;
  }

  LOG_DBG("EBP", "Parsing toc ncx file: %s", tocNcxItem.c_str());

  size_t ncxSize;
  if (sharedZip) sharedZip->restartMemberSearch();
  const auto path = sharedZip ? FsHelpers::normalisePath(tocNcxItem) : std::string();
  const bool sizeFound =
      sharedZip ? sharedZip->getInflatedFileSize(path.c_str(), &ncxSize) : getItemSize(tocNcxItem, &ncxSize);
  if (!sizeFound) {
    LOG_ERR("EBP", "Could not get size of toc ncx file");
    return false;
  }

  TocNcxParser ncxParser(contentBasePath, ncxSize, bookMetadataCache.get());

  if (!ncxParser.setup()) {
    LOG_ERR("EBP", "Could not setup toc ncx parser");
    return false;
  }

  // Stream the decompressed NCX straight into the parser instead of round-tripping
  // through a temp file on the SD card (decompress -> write -> reopen -> reread -> delete).
  const bool read = sharedZip ? sharedZip->readFileToStream(path.c_str(), ncxParser, 1024)
                              : readItemContentsToStream(tocNcxItem, ncxParser, 1024, false, shouldCancel, cancelCtx);
  if (!read) {
    LOG_ERR("EBP", "Could not read toc ncx file");
    return false;
  }

  LOG_DBG("EBP", "Parsed TOC items");
  return true;
}

bool Epub::parseTocNavFile(BmpConvertCancelFn shouldCancel, void* cancelCtx, ZipFile* sharedZip) const {
  // the nav file should have been specified in the content.opf file (EPUB 3)
  if (tocNavItem.empty()) {
    LOG_DBG("EBP", "No nav file specified");
    return false;
  }

  LOG_DBG("EBP", "Parsing toc nav file: %s", tocNavItem.c_str());

  size_t navSize;
  if (sharedZip) sharedZip->restartMemberSearch();
  const auto path = sharedZip ? FsHelpers::normalisePath(tocNavItem) : std::string();
  const bool sizeFound =
      sharedZip ? sharedZip->getInflatedFileSize(path.c_str(), &navSize) : getItemSize(tocNavItem, &navSize);
  if (!sizeFound) {
    LOG_ERR("EBP", "Could not get size of toc nav file");
    return false;
  }

  // Note: We can't use `contentBasePath` here as the nav file may be in a different folder to the content.opf
  // and the HTMLX nav file will have hrefs relative to itself
  const std::string navContentBasePath = tocNavItem.substr(0, tocNavItem.find_last_of('/') + 1);
  TocNavParser navParser(navContentBasePath, navSize, bookMetadataCache.get());

  if (!navParser.setup()) {
    LOG_ERR("EBP", "Could not setup toc nav parser");
    return false;
  }

  // Stream the decompressed nav document straight into the parser instead of round-tripping
  // through a temp file on the SD card (decompress -> write -> reopen -> reread -> delete).
  const bool read = sharedZip ? sharedZip->readFileToStream(path.c_str(), navParser, 1024)
                              : readItemContentsToStream(tocNavItem, navParser, 1024, false, shouldCancel, cancelCtx);
  if (!read) {
    LOG_ERR("EBP", "Could not read toc nav file");
    return false;
  }

  LOG_DBG("EBP", "Parsed TOC nav items");
  return true;
}

void Epub::discoverCssFilesFromZip(ZipFile* sharedZip) {
  const std::string& opfDir = contentBasePath;
  ZipFile localZip(filepath);
  auto& zf = sharedZip ? *sharedZip : localZip;

  if (!zf.enumerateFilePaths([&](std::string_view filePath) {
        if (!opfDir.empty() && filePath.find(opfDir) != 0) {
          return;
        }

        if (!FsHelpers::hasCssExtension(filePath)) {
          return;
        }

        if (std::find(cssFiles.begin(), cssFiles.end(), filePath) != cssFiles.end()) {
          return;
        }

        LOG_DBG("EBP", "Discovered CSS file via ZIP enumeration: %.*s", (int)filePath.size(), filePath.data());
        cssFiles.push_back(std::string{filePath});
      })) {
    LOG_ERR("EBP", "Failed to enumerate ZIP file paths for CSS discovery");
  }
}

void Epub::parseCssFiles() const {
  // Maximum CSS file size we'll attempt to parse (uncompressed)
  // Larger files risk memory exhaustion on ESP32
  constexpr size_t MAX_CSS_FILE_SIZE = 128 * 1024;  // 128KB
  // Floor on FREE heap, kept low deliberately. Free heap was never what blocks a parse here: the
  // binding constraint is the contiguous LZ window the extraction needs, checked separately below
  // and again here before the attempt. A 64KB free-heap figure sat a few hundred bytes above the
  // ~64.5KB the C3 has free with a book open, so it refused every stylesheet after the first on
  // every open and -- the parse being partial -- discarded the cache each time, so it re-ran and
  // failed identically forever ("need 65536" against 64564 free, "Loaded 0 CSS style rules from 7
  // files"). Merely lowering it was worse: the files then got as far as the inflate window, failed
  // there anyway, and the attempts cost ~13KB of contiguous heap that the reader needed later.
  constexpr size_t MIN_HEAP_FOR_CSS_PARSING = 40 * 1024;
  // The streaming inflate's LZ window (TINFL_LZ_DICT_SIZE): the one contiguous block extracting a
  // CSS file needs, and the block whose absence makes that extraction fail.
  constexpr uint32_t INFLATE_WINDOW_BYTES = 32 * 1024;

  if (cssFiles.empty()) {
    LOG_DBG("EBP", "No CSS files to parse, but CssParser created for inline styles");
  }

  LOG_DBG("EBP", "CSS files to parse: %zu", cssFiles.size());

  // See if we have a cached version of the CSS rules
  if (cssParser->hasCache()) {
    LOG_DBG("EBP", "CSS cache exists, skipping parseCssFiles");
    return;
  }

  // Some converters emit one byte-identical stylesheet per chapter (100+ .css
  // entries), and each parse costs a zip locate plus an SD extract round-trip.
  // Map every CSS path to its central-directory (CRC32, compressed size) in a
  // single scan and parse only the first of each identical pair. Rules merge
  // into one global set, so dropping exact duplicates cannot lose styles. A
  // path that never matches a directory entry keeps key 0 and always parses.
  std::vector<uint64_t> dedupKeys(cssFiles.size(), 0);
  if (cssFiles.size() > 1) {
    std::unordered_map<std::string, size_t> pathToIndex;
    pathToIndex.reserve(cssFiles.size());
    for (size_t i = 0; i < cssFiles.size(); i++) {
      pathToIndex.emplace(FsHelpers::normalisePath(cssFiles[i]), i);
    }
    ZipFile(filepath).enumerateFileEntries([&](std::string_view entryPath, uint32_t crc32, uint32_t compressedSize) {
      if (!FsHelpers::hasCssExtension(entryPath)) {
        return;
      }
      const auto it = pathToIndex.find(std::string{entryPath});
      if (it != pathToIndex.end()) {
        dedupKeys[it->second] = (static_cast<uint64_t>(crc32) << 32) | compressedSize;
      }
    });
  }
  std::vector<uint64_t> seenKeys;
  seenKeys.reserve(cssFiles.size());
  size_t skippedDuplicates = 0;

  // No cache yet - parse CSS files ONE AT A TIME, flushing each file's rules to the cache and
  // clearing the map before the next file. Keeping every parsed file's rules resident was what
  // starved the later files: one heavy 818-rule stylesheet left ~23KB free against the 64KB the
  // next parse needs, so the tail files were skipped on every single open and the cache -- being
  // partial -- was never written, re-triggering this whole parse at each book open.
  bool skippedFileForHeap = false;
  size_t totalRulesParsed = 0;
  // Each stylesheet's rules are tagged with its index, so a chapter can apply only the ones it
  // links. An identical copy is not parsed again (below); its alias points chapters that link it
  // at the original's rules. Paths are stored normalised, the form the chapter links resolve to.
  std::vector<std::string> sourcePaths;
  sourcePaths.reserve(std::min(cssFiles.size(), CssParser::StylesheetFilter::MAX_TRACKED));
  uint8_t aliases[CssParser::StylesheetFilter::MAX_TRACKED];
  for (size_t i = 0; i < cssFiles.size() && i < CssParser::StylesheetFilter::MAX_TRACKED; i++) {
    sourcePaths.push_back(FsHelpers::normalisePath(cssFiles[i]));
    aliases[i] = static_cast<uint8_t>(i);
    if (dedupKeys[i] == 0) continue;
    const auto first = std::find(dedupKeys.begin(), dedupKeys.begin() + static_cast<std::ptrdiff_t>(i), dedupKeys[i]);
    aliases[i] = static_cast<uint8_t>(first - dedupKeys.begin());
  }
  bool cacheOk = cssParser->beginCacheAppend(&sourcePaths, aliases);
  if (!cacheOk) {
    LOG_ERR("EBP", "Could not open CSS cache for writing; parsing without caching");
  }
  // No cache yet - parse CSS files
  for (size_t cssIndex = 0; cssIndex < cssFiles.size(); cssIndex++) {
    const auto& cssPath = cssFiles[cssIndex];
    const uint64_t dedupKey = dedupKeys[cssIndex];
    if (dedupKey != 0) {
      if (std::find(seenKeys.begin(), seenKeys.end(), dedupKey) != seenKeys.end()) {
        skippedDuplicates++;
        continue;
      }
      seenKeys.push_back(dedupKey);
    }
    LOG_DBG("EBP", "Parsing CSS file: %s", cssPath.c_str());
    cssParser->setSource(cssIndex);

    // Check heap before parsing - CSS parsing allocates heavily. The window check is the one that
    // matters: without it the extraction below is attempted, fails on exactly this block, and the
    // failed attempts leave the heap more fragmented than before for no gain.
    const uint32_t freeHeap = ESP.getFreeHeap();
    const uint32_t maxBlock = HalMemory::largestBlockFor(INFLATE_WINDOW_BYTES);
    // During a framebuffer loan the extraction's inflate takes the lent block, not the heap.
    const size_t stateBytes = InflateStream::stateBytes();
    const bool windowAvailable =
        (maxBlock >= INFLATE_WINDOW_BYTES && HalMemory::largestBlockFor(stateBytes) >= stateBytes) ||
        buildscratch::available(INFLATE_WINDOW_BYTES);
    if (freeHeap < MIN_HEAP_FOR_CSS_PARSING || !windowAvailable) {
      LOG_ERR("EBP", "Insufficient heap for CSS parsing (free=%u, maxAlloc=%u, need %zu free and %u contiguous): %s",
              freeHeap, maxBlock, MIN_HEAP_FOR_CSS_PARSING, INFLATE_WINDOW_BYTES, cssPath.c_str());
      skippedFileForHeap = true;
      continue;
    }

    // Check CSS file size before decompressing - skip files that are too large
    size_t cssFileSize = 0;
    if (getItemSize(cssPath, &cssFileSize)) {
      if (cssFileSize > MAX_CSS_FILE_SIZE) {
        LOG_ERR("EBP", "CSS file too large (%zu bytes > %zu max), skipping: %s", cssFileSize, MAX_CSS_FILE_SIZE,
                cssPath.c_str());
        continue;
      }
    }

    // Extract CSS file to temp location
    const auto tmpCssPath = getCachePath() + "/.tmp.css";
    HalFile tempCssFile;
    if (!Storage.openFileForWrite("EBP", tmpCssPath, tempCssFile)) {
      LOG_ERR("EBP", "Could not create temp CSS file");
      continue;
    }
    if (!readItemContentsToStream(cssPath, tempCssFile, 1024)) {
      // Extraction needs the streaming inflate's contiguous 32KB LZ window; on a fragmented heap
      // that allocation is the failure (InflateStream::init cannot fail for any other reason --
      // a corrupt entry fails later, in the inflate itself). Dropping the file then means "not
      // right now", not "this book has no such stylesheet", so flag the parse partial and let the
      // guard below discard the cache for a retry. Caching it instead freezes the missing
      // stylesheets in as this book's permanent styling: An.epub loses style-advance.css (938 of
      // its 1936 rules) that way. Above the window size the failure is a genuinely unreadable
      // entry, which no retry fixes -- cache what parsed rather than re-parsing on every open.
      // The state and the window can come from different pools on PSRAM boards; either one short
      // is a heap failure.
      const uint32_t maxAlloc = HalMemory::largestBlockFor(INFLATE_WINDOW_BYTES);
      if (maxAlloc < INFLATE_WINDOW_BYTES ||
          HalMemory::largestBlockFor(InflateStream::stateBytes()) < InflateStream::stateBytes()) {
        LOG_ERR("EBP", "Could not read CSS file on low heap (maxAlloc=%u): %s", maxAlloc, cssPath.c_str());
        skippedFileForHeap = true;
      } else {
        LOG_ERR("EBP", "Could not read CSS file: %s", cssPath.c_str());
      }
      // Explicitly close() file before calling Storage.remove()
      tempCssFile.close();
      Storage.remove(tmpCssPath.c_str());
      continue;
    }
    // Explicitly close() file before reopening for reading
    tempCssFile.close();

    // Parse the CSS file
    if (!Storage.openFileForRead("EBP", tmpCssPath, tempCssFile)) {
      LOG_ERR("EBP", "Could not open temp CSS file for reading");
      Storage.remove(tmpCssPath.c_str());
      continue;
    }
    cssParser->loadFromStream(tempCssFile);
    // Explicitly close() file before calling Storage.remove()
    tempCssFile.close();
    Storage.remove(tmpCssPath.c_str());

    // Flush this file's rules to the cache and free the map before the next file starts.
    totalRulesParsed += cssParser->ruleCount();
    if (cacheOk) cacheOk = cssParser->appendRulesToCache();
    cssParser->clear();
  }

  // A parse that skipped whole files (heap) or dropped selectors mid-file (wasHeapTruncated,
  // latched across files) is partial: caching it would freeze the degraded rule set permanently,
  // so discard and let the next open retry. Consumers (section builds) load rules from this
  // cache, so on discard this session's sections build with reduced styling -- same outcome as
  // the skipped files themselves, and self-healing once a later open completes the parse.
  const bool partial = skippedFileForHeap || cssParser->wasHeapTruncated();
  if (partial) {
    LOG_ERR("EBP", "CSS parse incomplete on low heap; discarding partial cache for retry next open");
  }
  if (!cssParser->endCacheAppend(/*discard=*/partial || !cacheOk) && !partial && cacheOk) {
    LOG_ERR("EBP", "Failed to save CSS rules to cache");
  }

  LOG_DBG("EBP", "Loaded %zu CSS style rules from %zu files (%zu identical duplicates skipped)", cssParser->ruleCount(),
          cssFiles.size(), skippedDuplicates);
  cssParser->releasePools();
}

// load in the meta data for the epub file
bool Epub::hasCssCache() const { return Txt::isTxtOrMd(filepath) || CssParser::hasCacheAt(cachePath); }

// Opens the optional encrypted-entry accessor. A null result without an error
// means normal ZIP reads should be used. A hard error refuses the open with a
// user-presentable reason.
bool Epub::openProtection() {
  std::string err;
  decryptor = freeink::content::openProtectedBook(filepath, err);
  if (!err.empty()) {
    LOG_ERR("EBP", "protected content unavailable: %s", err.c_str());
    protectionError = err;
    return false;
  }
  if (decryptor) {
    LOG_DBG("EBP", "protected content; on-read access path open");
  }
  return true;
}

bool Epub::load(const bool buildIfMissing, const bool skipLoadingCss, BmpConvertCancelFn shouldCancel,
                void* cancelCtx) {
  LOG_DBG("EBP", "Loading ePub: %s", filepath.c_str());
  if (shouldCancel && shouldCancel(cancelCtx)) return false;

  // Before any parsing: a protected book's entries are only readable through the accessor.
  if (!openProtection()) return false;
  content_cache::checkSource(filepath, cachePath);

  // Initialize spine/TOC cache
  bookMetadataCache = makeUniqueNoThrow<BookMetadataCache>(cachePath);
  // Always create CssParser - needed for inline style parsing even without CSS files
  cssParser = makeUniqueNoThrow<CssParser>(cachePath);
  if (!bookMetadataCache || !cssParser) {
    LOG_ERR("EBP", "OOM: metadata cache or CSS parser");
    return false;
  }

  // Try to load existing cache first. A cached EPUB with an empty table of contents is built again: the parser
  // that built it may have missed the contents (see BookMetadataCache::tocNeedsReread()).
  bool cacheLoaded = bookMetadataCache->load();
  if (cacheLoaded && buildIfMissing && !Txt::isTxtOrMd(filepath) && bookMetadataCache->tocNeedsReread()) {
    LOG_INF("EBP", "Empty table of contents in the cache, reading the book again");
    // Only book.bin is built again; the CSS is checked below as for any cached book.
    bookMetadataCache = makeUniqueNoThrow<BookMetadataCache>(cachePath);
    if (bookMetadataCache) buildCache(/*skipLoadingCss=*/true, shouldCancel, cancelCtx);
    // A build cancelled or failed before it writes book.bin leaves the old one. One that failed while writing it
    // removed it: the book is then built as a new one.
    if (!bookMetadataCache || !bookMetadataCache->isLoaded()) {
      bookMetadataCache = makeUniqueNoThrow<BookMetadataCache>(cachePath);
      if (!bookMetadataCache) {
        LOG_ERR("EBP", "OOM: metadata cache");
        return false;
      }
      cacheLoaded = bookMetadataCache->load();
      // A failed read counts towards the limit; a cancelled one does not.
      if (cacheLoaded && !(shouldCancel && shouldCancel(cancelCtx))) bookMetadataCache->recordTocRead(false);
    }
  }
  if (cacheLoaded) {
    if (Txt::isTxtOrMd(filepath)) {
      if (!Txt::validateCache(filepath, cachePath, bookMetadataCache->getCumulativeSize(0))) {
        LOG_DBG("EBP", "TXT/MD cache invalid or outdated: %s", filepath.c_str());
        if (!buildIfMissing) {
          return false;
        }
        bookMetadataCache = makeUniqueNoThrow<BookMetadataCache>(cachePath);
        if (!bookMetadataCache) {
          LOG_ERR("EBP", "OOM: TXT/MD metadata cache");
          return false;
        }
        return Txt::buildTxtCache(filepath, cachePath, bookMetadataCache);
      }
      LOG_DBG("EBP", "Loaded TXT/MD from cache: %s", filepath.c_str());
      return true;
    }
    if (!skipLoadingCss) {
      // Rebuild CSS cache when missing or when cache version changed. validateCache streams
      // through the file WITHOUT materializing the rule map -- the old loadFromCache-as-check
      // built the full table (90KB+ for a heavy book) just to throw it away, which is exactly
      // what used to abort on the post-wake heap and cascade into delete/re-parse/section-nuke.
      // It removes the file itself on a version mismatch, like loadFromCache does.
      if (!cssParser->hasCache() || !cssParser->validateCache()) {
        LOG_DBG("EBP", "CSS rules cache missing or stale, attempting to parse CSS files");
        cssParser->deleteCache();

        BookMetadataCache::BookMetadata cachedMetadata = bookMetadataCache->coreMetadata;
        if (!parseContentOpf(cachedMetadata, /*writeSpineEntries=*/false, shouldCancel, cancelCtx)) {
          LOG_ERR("EBP", "Could not parse content.opf from cached bookMetadata for CSS files");
          // continue anyway - book will work without CSS and we'll still load any inline style CSS
        } else {
          discoverCssFilesFromZip();
        }
        bookMetadataCache.reset();
        parseCssFiles();
        bookMetadataCache = makeUniqueNoThrow<BookMetadataCache>(cachePath);
        if (!bookMetadataCache || !bookMetadataCache->load()) {
          LOG_ERR("EBP", "Failed to reload cache after CSS rebuild");
          return false;
        }
        // Invalidate section caches so they are rebuilt with the new CSS -- vertical ones too,
        // which apply the same rules through collectVerticalStyles().
        Storage.removeDir((cachePath + "/sections").c_str());
        Storage.removeDir((cachePath + "/vsections").c_str());
      }
      // Nothing is kept resident here: validateCache never materializes rules, and
      // parseCssFiles clears the map after each per-file cache flush. Only horizontal section
      // BUILDS consume the table, and Section.cpp reloads it from the on-disk cache right
      // before parsing. (Historically a 608-rule table held here in thousands of small string
      // allocations fragmented the heap enough that vertical section builds lost their ~33KB
      // contiguous stream reserve and silently truncated long chapters into sparse pages.)
      cssParser->clear();
    }
    // Release the resolved CSS rule map: it is only needed transiently while building
    // section caches, and createSectionFile reloads it from cache on demand. Holding it
    // resident pins tens of KB for the whole reading session (more on warm resume into
    // an already-cached chapter, where createSectionFile never runs to clear it).
    cssParser->releasePools();
    LOG_DBG("EBP", "Loaded ePub: %s", filepath.c_str());
    return true;
  }

  // If we didn't load from cache above and we aren't allowed to build, fail now
  if (!buildIfMissing) {
    return false;
  }
  if (shouldCancel && shouldCancel(cancelCtx)) return false;

  if (Txt::isTxtOrMd(filepath)) {
    return Txt::buildTxtCache(filepath, cachePath, bookMetadataCache);
  }
  // A new book.bin starts counting its reads of the table of contents again.
  bookMetadataCache->clearTocReads();
  return buildCache(skipLoadingCss, shouldCancel, cancelCtx);
}

bool Epub::buildCache(const bool skipLoadingCss, BmpConvertCancelFn shouldCancel, void* cancelCtx) {
  // Cache doesn't exist or is invalid, build it
  LOG_DBG("EBP", "Cache not found, building spine/TOC cache");
  setupCacheDir();

  const uint32_t indexingStart = millis();

  // Begin building cache - stream entries to disk immediately
  if (!bookMetadataCache->beginWrite()) {
    LOG_ERR("EBP", "Could not begin writing cache");
    return false;
  }

  // Keep size lookups and reads on the same open archive. Protected
  // entries still go through the content decryptor.
  ZipFile zip(filepath);
  ZipFile* sharedZip = !decryptor && zip.open() ? &zip : nullptr;

  // OPF Pass
  const uint32_t opfStart = millis();
  BookMetadataCache::BookMetadata bookMetadata;
  if (!bookMetadataCache->beginContentOpfPass()) {
    LOG_ERR("EBP", "Could not begin writing content.opf pass");
    return false;
  }
  if (!parseContentOpf(bookMetadata, true, shouldCancel, cancelCtx, false, sharedZip,
                       /*normalizeLookup=*/sharedZip != nullptr)) {
    LOG_ERR("EBP", "Could not parse content.opf");
    return false;
  }
  if (!skipLoadingCss) discoverCssFilesFromZip(sharedZip);
  if (!bookMetadataCache->endContentOpfPass()) {
    LOG_ERR("EBP", "Could not end writing content.opf pass");
    return false;
  }
  LOG_DBG("EBP", "OPF pass completed in %lu ms", millis() - opfStart);

  // TOC Pass - try EPUB 3 nav first, fall back to NCX
  const uint32_t tocStart = millis();
  if (!bookMetadataCache->beginTocPass()) {
    LOG_ERR("EBP", "Could not begin writing toc pass");
    return false;
  }

  bool tocParsed = false;
  if (shouldCancel && shouldCancel(cancelCtx)) return false;

  // Try EPUB 3 nav document first (preferred)
  if (!tocNavItem.empty()) {
    LOG_DBG("EBP", "Attempting to parse EPUB 3 nav document");
    tocParsed = parseTocNavFile(shouldCancel, cancelCtx, sharedZip);
  }

  // Fall back to NCX if nav parsing failed or wasn't available
  if (!tocParsed && !tocNcxItem.empty()) {
    LOG_DBG("EBP", "Falling back to NCX TOC");
    tocParsed = parseTocNcxFile(shouldCancel, cancelCtx, sharedZip);
  }

  if (!tocParsed) {
    LOG_ERR("EBP", "Warning: Could not parse any TOC format");
    // Continue anyway - book will work without TOC
  }

  if (!bookMetadataCache->endTocPass()) {
    LOG_ERR("EBP", "Could not end writing toc pass");
    return false;
  }
  if (sharedZip) zip.close();
  if (shouldCancel && shouldCancel(cancelCtx)) return false;
  LOG_DBG("EBP", "TOC pass completed in %lu ms", millis() - tocStart);

  // Close the cache files
  if (!bookMetadataCache->endWrite()) {
    LOG_ERR("EBP", "Could not end writing cache");
    return false;
  }

  // Build final book.bin
  const uint32_t buildStart = millis();
  if (!bookMetadataCache->buildBookBin(filepath, bookMetadata)) {
    LOG_ERR("EBP", "Could not update mappings and sizes");
    return false;
  }
  LOG_DBG("EBP", "buildBookBin completed in %lu ms", millis() - buildStart);
  LOG_DBG("EBP", "Total indexing completed in %lu ms", millis() - indexingStart);

  if (!bookMetadataCache->cleanupTmpFiles()) {
    LOG_DBG("EBP", "Could not cleanup tmp files - ignoring");
  }

  if (!skipLoadingCss) {
    // Parse CSS before reloading book.bin to leave more heap for CSS rule-table growth.
    bookMetadataCache.reset();
    parseCssFiles();
    Storage.removeDir((cachePath + "/sections").c_str());
  }

  // Reload the cache from disk so it's in the correct state
  bookMetadataCache = makeUniqueNoThrow<BookMetadataCache>(cachePath);
  if (!bookMetadataCache || !bookMetadataCache->load()) {
    LOG_ERR("EBP", "Failed to reload cache after writing");
    return false;
  }
  // An empty table of contents is complete when the book has no nav or NCX or one was read; a parse that failed
  // (heap, card, parse error) is tried again at a later open, up to BookMetadataCache::TOC_READ_TRIES times.
  if (bookMetadataCache->getTocCount() == 0) {
    bookMetadataCache->recordTocRead(tocParsed || (tocNavItem.empty() && tocNcxItem.empty()));
  }

  LOG_DBG("EBP", "Loaded ePub: %s", filepath.c_str());
  return true;
}

bool Epub::loadMetadata(std::string& title, std::string& author) {
  title.clear();
  author.clear();

  if (Txt::isTxtOrMd(filepath)) {
    title = utf8ComposeNfc(FsHelpers::getFileNameWithoutExtension(filepath));
    return true;
  }

  content_cache::checkSource(filepath, cachePath);  // the Library must not list a replaced file's old title
  auto metadataCache = makeUniqueNoThrow<BookMetadataCache>(cachePath);
  if (metadataCache && metadataCache->load()) {
    title = metadataCache->coreMetadata.title;
    author = metadataCache->coreMetadata.author;
    return true;
  }
  if (!metadataCache) {
    LOG_ERR("EBP", "Could not allocate metadata cache reader");
  }
  metadataCache.reset();

  ZipFile zip(filepath);
  if (!zip.open()) {
    LOG_DBG("EBP", "Could not open ePub for package metadata: %s", filepath.c_str());
    return false;
  }

  BookMetadataCache::BookMetadata metadata;
  const bool loaded =
      parseContentOpf(metadata, /*writeSpineEntries=*/false, /*shouldCancel=*/nullptr, /*cancelCtx=*/nullptr,
                      /*metadataOnly=*/true, &zip);
  zip.close();
  if (!loaded) return false;

  title = std::move(metadata.title);
  author = std::move(metadata.author);
  return true;
}

bool Epub::loadSyncMetadata(SyncMetadata& metadata) {
  metadata = {};

  ZipFile zip(filepath);
  if (!zip.open()) {
    LOG_DBG("EBP", "Could not open ePub for sync metadata: %s", filepath.c_str());
    return false;
  }

  std::string contentOpfFilePath;
  if (!findContentOpfFile(&contentOpfFilePath, nullptr, nullptr, &zip)) {
    zip.close();
    return false;
  }

  size_t contentOpfSize;
  if (!zip.getInflatedFileSize(contentOpfFilePath.c_str(), &contentOpfSize)) {
    zip.close();
    return false;
  }

  const std::string basePath = contentOpfFilePath.substr(0, contentOpfFilePath.find_last_of('/') + 1);
  ContentOpfParser parser(cachePath, basePath, contentOpfSize, nullptr, true);
  if (!parser.setup()) {
    zip.close();
    return false;
  }

  const bool read = zip.readFileToStream(contentOpfFilePath.c_str(), parser, 1024, true);
  zip.close();
  if (!read) return false;

  metadata.isbn = std::move(parser.isbn);
  metadata.asin = std::move(parser.asin);
  metadata.series = std::move(parser.series);
  metadata.seriesIndex = parser.seriesIndex;
  return true;
}

bool Epub::clearCache() const {
  if (!Storage.exists(cachePath.c_str())) {
    LOG_DBG("EPB", "Cache does not exist, no action needed");
    return true;
  }

  if (!Storage.removeDir(cachePath.c_str())) {
    LOG_ERR("EPB", "Failed to clear cache");
    return false;
  }

  LOG_DBG("EPB", "Cache cleared successfully");
  return true;
}

bool Epub::clearContentCache() const { return content_cache::clear(cachePath); }

void Epub::setupCacheDir() const {
  if (Storage.exists(cachePath.c_str())) {
    return;
  }

  Storage.mkdir(cachePath.c_str());
  content_cache::stamp(filepath, cachePath);
}

const std::string& Epub::getCachePath() const { return cachePath; }

const std::string& Epub::getPath() const { return filepath; }

const std::string& Epub::getTitle() const {
  static std::string blank;
  if (!bookMetadataCache || !bookMetadataCache->isLoaded()) return blank;
  return bookMetadataCache->coreMetadata.title;
}

const std::string& Epub::getAuthor() const {
  static std::string blank;
  if (!bookMetadataCache || !bookMetadataCache->isLoaded()) return blank;
  return bookMetadataCache->coreMetadata.author;
}

const std::string& Epub::getLanguage() const {
  static std::string blank;
  if (!bookMetadataCache || !bookMetadataCache->isLoaded()) return blank;
  return bookMetadataCache->coreMetadata.language;
}

bool Epub::pageProgressionRtl() const {
  return bookMetadataCache && bookMetadataCache->isLoaded() && bookMetadataCache->coreMetadata.pageProgressionRtl;
}

std::string Epub::getCoverBmpPath(bool cropped, bool originalThresholds) const {
  const auto coverFileName = std::string("cover") +
                             (originalThresholds ? std::string("_original") + panelGrayLevelsTag() : "_legacy_v2") +
                             (cropped ? "_crop" : "");
  return cachePath + "/" + coverFileName + ".bmp";
}

namespace {
StaticSemaphore_t gifGenerationMutexStorage;
const SemaphoreHandle_t gifGenerationMutex = xSemaphoreCreateMutexStatic(&gifGenerationMutexStorage);

void removeGifTemporaryFile(const std::string& path) {
  if (!Storage.remove(path.c_str()) && Storage.exists(path.c_str())) {
    LOG_ERR("EBP", "Failed to remove GIF temporary file: %s", path.c_str());
  }
}

bool extractGifCover(const Epub& epub, const std::string& href, const std::string& path) {
  HalFile file;
  bool success = false;
  const ScopedCleanup cleanup{[&]() {
    file.close();
    if (!success) removeGifTemporaryFile(path);
  }};
  if (!Storage.openFileForWrite("EBP", path, file)) {
    LOG_ERR("EBP", "Failed to create GIF extraction file: %s", path.c_str());
    return false;
  }
  GifLimitedWriter limited(file, GifCommon::MAX_FILE_BYTES);
  success = epub.readItemContentsToStream(href, limited, 1024);
  const bool closed = file.close();
  success = success && closed;
  if (!success) LOG_ERR("EBP", "GIF extraction failed, exceeded byte limit, or could not close: %s", path.c_str());
  return success;
}

template <typename Convert>
bool generateGifBmp(const Epub& epub, const std::string& href, const std::string& bmpPath, Convert convert) {
  if (!gifGenerationMutex || xSemaphoreTake(gifGenerationMutex, portMAX_DELAY) != pdTRUE) {
    LOG_ERR("EBP", "Failed to lock GIF cache generation");
    return false;
  }
  const ScopedCleanup unlock{[]() { xSemaphoreGive(gifGenerationMutex); }};
  // Another caller may have completed this cache while we waited.
  if (Storage.exists(bmpPath.c_str())) return true;

  const auto gifTempPath = epub.getCachePath() + "/.cover.gif";
  const auto bmpTempPath = bmpPath + ".tmp";
  if (!extractGifCover(epub, href, gifTempPath)) return false;

  HalFile gifFile;
  if (!Storage.openFileForRead("EBP", gifTempPath, gifFile)) {
    LOG_ERR("EBP", "Failed to open extracted GIF: %s", gifTempPath.c_str());
    removeGifTemporaryFile(gifTempPath);
    return false;
  }
  HalFile bmpFile;
  if (!Storage.openFileForWrite("EBP", bmpTempPath, bmpFile)) {
    LOG_ERR("EBP", "Failed to create GIF BMP: %s", bmpPath.c_str());
    gifFile.close();
    removeGifTemporaryFile(gifTempPath);
    removeGifTemporaryFile(bmpTempPath);
    return false;
  }

  bool success = convert(gifFile, bmpFile);
  const bool sourceClosed = gifFile.close();
  const bool outputClosed = bmpFile.close();
  success = success && sourceClosed && outputClosed;
  removeGifTemporaryFile(gifTempPath);
  if (success && !Storage.rename(bmpTempPath.c_str(), bmpPath.c_str())) {
    LOG_ERR("EBP", "Failed to publish GIF BMP: %s", bmpPath.c_str());
    success = false;
  }
  if (!success) removeGifTemporaryFile(bmpTempPath);
  return success;
}
}  // namespace

bool Epub::generateCoverBmp(bool cropped, bool originalThresholds) const {
  // Already generated, return true. Not exists(): openFileForWrite() creates the destination
  // before the conversion runs, so a reset or power loss in that window leaves a 0-byte or
  // half-written cover that exists() would trust forever. bmpCacheIsUsable() requires a whole
  // BMP and clears anything short of one.
  if (bmpCacheIsUsable("EBP", getCoverBmpPath(cropped, originalThresholds))) {
    return true;
  }

  if (!bookMetadataCache || !bookMetadataCache->isLoaded()) {
    LOG_ERR("EBP", "Cannot generate cover BMP, cache not loaded");
    return false;
  }

  const auto coverImageHref = bookMetadataCache->coreMetadata.coverItemHref;
  if (coverImageHref.empty()) {
    LOG_ERR("EBP", "No known cover image");
    return false;
  }

  if (Txt::isTxtOrMd(filepath)) {
    return Txt::convertCoverImageToBmp(coverImageHref, getCoverBmpPath(cropped, originalThresholds), 0, cropped,
                                       originalThresholds);
  }

  if (FsHelpers::hasJpgExtension(coverImageHref)) {
    LOG_DBG("EBP", "Generating BMP from JPG cover image (%s mode%s)", cropped ? "cropped" : "fit",
            originalThresholds ? ", original thresholds" : "");
    const auto coverJpgTempPath = getCachePath() + "/.cover.jpg";
    if (!extractItemToFile(coverImageHref, coverJpgTempPath)) return false;

    HalFile coverJpg;
    if (!Storage.openFileForRead("EBP", coverJpgTempPath, coverJpg)) {
      return false;
    }

    HalFile coverBmp;
    if (!Storage.openFileForWrite("EBP", getCoverBmpPath(cropped, originalThresholds), coverBmp)) {
      return false;
    }
    const bool success = JpegToBmpConverter::jpegFileToBmpStream(coverJpg, coverBmp, cropped, originalThresholds);
    // Explicitly close() files before calling Storage.remove()
    coverJpg.close();
    coverBmp.close();
    Storage.remove(coverJpgTempPath.c_str());

    if (!success) {
      LOG_ERR("EBP", "Failed to generate BMP from cover image");
      Storage.remove(getCoverBmpPath(cropped, originalThresholds).c_str());
    }
    LOG_DBG("EBP", "Generated BMP from JPG cover image, success: %s", success ? "yes" : "no");
    return success;
  }

  if (FsHelpers::hasPngExtension(coverImageHref)) {
    LOG_DBG("EBP", "Generating BMP from PNG cover image (%s mode%s)", cropped ? "cropped" : "fit",
            originalThresholds ? ", original thresholds" : "");
    const auto coverPngTempPath = getCachePath() + "/.cover.png";
    if (!extractItemToFile(coverImageHref, coverPngTempPath)) return false;

    HalFile coverPng;
    if (!Storage.openFileForRead("EBP", coverPngTempPath, coverPng)) {
      return false;
    }

    HalFile coverBmp;
    if (!Storage.openFileForWrite("EBP", getCoverBmpPath(cropped, originalThresholds), coverBmp)) {
      return false;
    }
    const bool success = PngToBmpConverter::pngFileToBmpStream(coverPng, coverBmp, cropped, originalThresholds);
    // Explicitly close() files before calling Storage.remove()
    coverPng.close();
    coverBmp.close();
    Storage.remove(coverPngTempPath.c_str());

    if (!success) {
      LOG_ERR("EBP", "Failed to generate BMP from PNG cover image");
      Storage.remove(getCoverBmpPath(cropped, originalThresholds).c_str());
    }
    LOG_DBG("EBP", "Generated BMP from PNG cover image, success: %s", success ? "yes" : "no");
    return success;
  }

  if (FsHelpers::hasBmpExtension(coverImageHref)) {
    LOG_DBG("EBP", "Using BMP cover image directly");
    const std::string outPath = getCoverBmpPath(cropped, originalThresholds);

    HalFile coverBmp;
    if (!Storage.openFileForWrite("EBP", outPath, coverBmp)) return false;
    const bool copied = readItemContentsToStream(coverImageHref, coverBmp, 1024);
    coverBmp.close();

    if (!copied) {
      Storage.remove(outPath.c_str());
      return false;
    }

    // Same completeness bar as the cache guard: a two-byte signature check would accept a
    // truncated copy, cache it as generated and hand a partial cover to the renderer.
    if (!FsHelpers::hasCompleteBmp("EBP", outPath)) {
      LOG_ERR("EBP", "Cover item has .bmp extension but is not a complete BMP, skipping");
      Storage.remove(outPath.c_str());
      return false;
    }

    return true;
  }

  if (FsHelpers::hasGifExtension(coverImageHref)) {
    return generateGifBmp(*this, coverImageHref, getCoverBmpPath(cropped, originalThresholds),
                          [cropped, originalThresholds](HalFile& gif, Print& bmp) {
                            return GifToBmpConverter::gifFileToBmpStream(gif, bmp, cropped, originalThresholds);
                          });
  }

  LOG_ERR("EBP", "Cover image is not a supported format, skipping");
  return false;
}

bool Epub::hasCoverImage() const {
  return bookMetadataCache && bookMetadataCache->isLoaded() && !bookMetadataCache->coreMetadata.coverItemHref.empty();
}

std::string Epub::getThumbBmpPath() const { return cachePath + "/thumb_[HEIGHT].bmp"; }
std::string Epub::getThumbBmpPath(int height) const { return cachePath + "/thumb_" + std::to_string(height) + ".bmp"; }

bool Epub::generateThumbBmp(int height, BmpConvertCancelFn shouldCancel, void* cancelCtx) const {
  // Already generated, return true. Not exists(): every branch below opens the destination for
  // writing before it knows the conversion will succeed, so a failed, cancelled or
  // power-interrupted run leaves a 0-byte or truncated file. Answering "already generated" for
  // that husk made the failure permanent AND invisible -- the caller drew a placeholder forever
  // while this function reported success and never attempted the thumbnail again.
  const std::string thumbPath = getThumbBmpPath(height);
  if (FsHelpers::hasCurrentThumbBmp("EBP", thumbPath, THUMB_BMP_FORMAT)) return true;
  if (Storage.exists(thumbPath.c_str())) {
    LOG_DBG("EBP", "Replacing outdated or incomplete thumb: %s", thumbPath.c_str());
    Storage.remove(thumbPath.c_str());
  }

  if (!bookMetadataCache || !bookMetadataCache->isLoaded()) {
    LOG_ERR("EBP", "Cannot generate thumb BMP, cache not loaded");
    return false;
  }

  return generateThumbBmpForCover(height, bookMetadataCache->coreMetadata.coverItemHref, shouldCancel, cancelCtx);
}

bool Epub::generateThumbBmpFromSource(int height) {
  if (Storage.exists(getThumbBmpPath(height).c_str())) return true;
  if (Txt::isTxtOrMd(filepath)) {
    std::string companionCover = Txt::findCompanionCoverImage(filepath);
    if (companionCover.empty()) return false;
    setupCacheDir();
    return generateThumbBmpForCover(height, companionCover);
  }
  // Parser input and metadata outlive parsing but exceed the small task stack budget.
  auto metadata = makeUniqueNoThrow<BookMetadataCache::BookMetadata>();
  auto zip = makeUniqueNoThrow<ZipFile>(filepath);
  if (!metadata || !zip) {
    LOG_ERR("EBP", "OOM: cover metadata");
    return false;
  }
  if (!zip->open()) {
    LOG_ERR("EBP", "Could not open EPUB for cover metadata");
    return false;
  }
  if (!parseContentOpf(*metadata, /*writeSpineEntries=*/false, /*shouldCancel=*/nullptr, /*cancelCtx=*/nullptr,
                       /*metadataOnly=*/false, zip.get())) {
    return false;
  }
  zip.reset();
  // The cover of a protected book is encrypted like everything else.
  if (!decryptor && !openProtection()) return false;
  setupCacheDir();
  return generateThumbBmpForCover(height, metadata->coverItemHref);
}

bool Epub::generateThumbBmpForCover(int height, const std::string& coverImageHref, BmpConvertCancelFn shouldCancel,
                                    void* cancelCtx) const {
  if (coverImageHref.empty()) {
    LOG_DBG("EBP", "No known cover image for thumbnail");
    return false;
  }

  if (Txt::isTxtOrMd(filepath)) {
    return Txt::convertCoverImageToBmp(coverImageHref, getThumbBmpPath(height), height);
  }

  if (FsHelpers::hasJpgExtension(coverImageHref)) {
    LOG_DBG("EBP", "Generating thumb BMP from JPG cover image");
    const auto coverJpgTempPath = getCachePath() + "/.cover.jpg";
    if (!extractItemToFile(coverImageHref, coverJpgTempPath, shouldCancel, cancelCtx)) return false;

    HalFile coverJpg;
    if (!Storage.openFileForRead("EBP", coverJpgTempPath, coverJpg)) {
      return false;
    }

    HalFile thumbBmp;
    if (!Storage.openFileForWrite("EBP", getThumbBmpPath(height), thumbBmp)) {
      return false;
    }
    // Generate 1-bit BMP for fast home screen rendering (no gray passes needed).
    // Cover the 2:3 cover box and let the converter trim the overflow: fitting by height alone
    // left covers narrower than the box with a white strip beside them, and any leftover crop
    // at draw time costs the slow per-pixel path (device report).
    int THUMB_TARGET_WIDTH = (height * 2) / 3;
    int THUMB_TARGET_HEIGHT = height;
    const bool success = JpegToBmpConverter::jpegFileTo1BitBmpStreamWithSize(
        coverJpg, thumbBmp, THUMB_TARGET_WIDTH, THUMB_TARGET_HEIGHT, shouldCancel, cancelCtx, &coverUnsupported_);
    // Explicitly close() files before calling Storage.remove()
    coverJpg.close();
    thumbBmp.close();
    Storage.remove(coverJpgTempPath.c_str());

    if (!success) {
      LOG_ERR("EBP", "Failed to generate thumb BMP from JPG cover image");
      Storage.remove(getThumbBmpPath(height).c_str());
    }
    LOG_DBG("EBP", "Generated thumb BMP from JPG cover image, success: %s", success ? "yes" : "no");
    return success;
  } else if (FsHelpers::hasPngExtension(coverImageHref)) {
    LOG_DBG("EBP", "Generating thumb BMP from PNG cover image");
    const auto coverPngTempPath = getCachePath() + "/.cover.png";
    if (!extractItemToFile(coverImageHref, coverPngTempPath, shouldCancel, cancelCtx)) return false;

    HalFile coverPng;
    if (!Storage.openFileForRead("EBP", coverPngTempPath, coverPng)) {
      return false;
    }

    HalFile thumbBmp;
    if (!Storage.openFileForWrite("EBP", getThumbBmpPath(height), thumbBmp)) {
      return false;
    }
    int THUMB_TARGET_WIDTH = (height * 2) / 3;  // 2:3 cover box, see the JPG branch above
    int THUMB_TARGET_HEIGHT = height;
    const bool success = PngToBmpConverter::pngFileTo1BitBmpStreamWithSize(
        coverPng, thumbBmp, THUMB_TARGET_WIDTH, THUMB_TARGET_HEIGHT, shouldCancel, cancelCtx);
    // Explicitly close() files before calling Storage.remove()
    coverPng.close();
    thumbBmp.close();
    Storage.remove(coverPngTempPath.c_str());

    if (!success) {
      LOG_ERR("EBP", "Failed to generate thumb BMP from PNG cover image");
      Storage.remove(getThumbBmpPath(height).c_str());
    }
    LOG_DBG("EBP", "Generated thumb BMP from PNG cover image, success: %s", success ? "yes" : "no");
    return success;
  } else if (FsHelpers::hasBmpExtension(coverImageHref)) {
    LOG_DBG("EBP", "Generating thumb BMP from BMP cover image");
    // The extracted source SURVIVES a failed attempt, and only a complete extraction is kept.
    // Unpacking a large cover costs seconds (device log: 7s for 35KB -> 43KB), and a cancelled
    // conversion used to delete it, so every retry paid that again and got interrupted at the
    // same point -- the cover could never be produced, however many times it was attempted.
    // Written via .part + rename so presence of the final path means "complete": a half-written
    // husk is never mistaken for a cached source, the same reason section builds use a tmp name.
    const auto sourcePath = getCachePath() + "/.cover-source.bmp";
    const auto sourceTmpPath = sourcePath + ".part";

    HalFile sourceBmp;
    if (!FsHelpers::hasContent("EBP", sourcePath)) {
      if (!Storage.openFileForWrite("EBP", sourceTmpPath, sourceBmp)) return false;
      bool extracted;
      {
        BufferedFilePrint bufferedCover(sourceBmp);
        extracted = readItemContentsToStream(coverImageHref, bufferedCover, 1024, false, shouldCancel, cancelCtx);
        if (extracted) extracted = bufferedCover.finish();
      }
      sourceBmp.close();
      if (!extracted) {
        Storage.remove(sourceTmpPath.c_str());
        return false;
      }
      Storage.remove(sourcePath.c_str());  // a stale 0-byte husk would block the rename
      if (!Storage.rename(sourceTmpPath.c_str(), sourcePath.c_str())) {
        Storage.remove(sourceTmpPath.c_str());
        return false;
      }
    }

    if (!Storage.openFileForRead("EBP", sourcePath, sourceBmp)) {
      Storage.remove(sourcePath.c_str());
      return false;
    }
    HalFile thumbBmp;
    if (!Storage.openFileForWrite("EBP", getThumbBmpPath(height), thumbBmp)) {
      sourceBmp.close();
      return false;
    }
    const bool success = BmpToBmpConverter::bmpFileTo1BitBmpStreamWithSize(sourceBmp, thumbBmp, (height * 2) / 3,
                                                                           height, shouldCancel, cancelCtx);
    sourceBmp.close();
    thumbBmp.close();

    if (!success) {
      LOG_ERR("EBP", "Failed to generate thumb BMP from BMP cover image");
      Storage.remove(getThumbBmpPath(height).c_str());
      return false;  // keep the extracted source: the next attempt resumes from the costly part
    }
    Storage.remove(sourcePath.c_str());  // consumed
    return true;
  } else if (FsHelpers::hasGifExtension(coverImageHref)) {
    return generateGifBmp(*this, coverImageHref, getThumbBmpPath(height), [height](HalFile& gif, Print& bmp) {
      // The 2:3 cover box the other formats fill; CoverWorker rejects a thumb of any other size.
      return GifToBmpConverter::gifFileTo1BitBmpStreamWithSize(gif, bmp, (height * 2) / 3, height);
    });
  } else {
    LOG_ERR("EBP", "Cover image is not a supported format, skipping thumbnail");
  }

  // No sentinel file. This used to write an empty .bmp "to avoid generation attempts in the
  // future", which recorded a failure as a finished artifact -- the exact pattern the project
  // forbids. Whether there is anything to generate is a question hasCoverImage() answers
  // truthfully and for free; callers that want to stop retrying must ask it (see
  // HomeActivity::loadRecentCovers and CoverLibraryActivity::runCoverJob) rather than reading a
  // fake file back.
  return false;
}

uint8_t* Epub::readItemContentsToBytes(const std::string& itemHref, size_t* size, const bool trailingNullByte) const {
  if (itemHref.empty()) {
    LOG_DBG("EBP", "Failed to read item, empty href");
    return nullptr;
  }

  const std::string path = FsHelpers::normalisePath(itemHref);

  // Decode encrypted entries on demand in memory.
  if (decryptor && decryptor->isEncrypted(path)) {
    const size_t plainSize = decryptor->decryptedSize(path);
    if (plainSize > SIZE_MAX - (trailingNullByte ? 1 : 0)) return nullptr;
    const size_t total = plainSize + (trailingNullByte ? 1 : 0);
    uint8_t* content = static_cast<uint8_t*>(malloc(total > 0 ? total : 1));
    if (!content) {
      LOG_ERR("EBP", "insufficient memory for %s (%u bytes)", path.c_str(), static_cast<unsigned>(total));
      return nullptr;
    }
    struct BufferSink {
      uint8_t* data;
      size_t capacity;
      size_t written;
    } state{content, plainSize, 0};
    auto append = [](void* context, const uint8_t* data, size_t size) {
      auto* target = static_cast<BufferSink*>(context);
      if (size > target->capacity - target->written) return false;
      memcpy(target->data + target->written, data, size);
      target->written += size;
      return true;
    };
    if (!decryptor->decryptToSink(path, append, &state) || state.written != plainSize) {
      free(content);
      LOG_ERR("EBP", "content read failed for %s", path.c_str());
      return nullptr;
    }
    if (trailingNullByte) content[plainSize] = 0;
    if (size) *size = plainSize;
    return content;
  }

  const auto content = ZipFile(filepath).readFileToMemory(path.c_str(), size, trailingNullByte);
  if (!content) {
    LOG_DBG("EBP", "Failed to read item %s", path.c_str());
    return nullptr;
  }

  return content;
}

std::string Epub::readUniqueIdentifier() const {
  std::string opf;
  UniqueIdentifierProbe probe;
  if (!findContentOpfFile(&opf) || !probe.setup() || !ZipFile(filepath).readFileToStream(opf.c_str(), probe, 512) ||
      !probe.finish()) {
    return {};
  }
  return probe.identifier();
}

bool Epub::readItemContentsToStream(const std::string& itemHref, Print& out, const size_t chunkSize,
                                    const bool allowEarlyStop, BmpConvertCancelFn shouldCancel, void* cancelCtx) const {
  if (itemHref.empty()) {
    LOG_DBG("EBP", "Failed to read item, empty href");
    return false;
  }

  if (Txt::isTxtOrMd(filepath)) {
    // Through the same cancellation wrapper as a zip entry: background work on a TXT book must
    // stop on a key press just like it does for an EPUB.
    if (shouldCancel) {
      CancellablePrint cancellable(out, shouldCancel, cancelCtx);
      return Txt::streamTxtToHtml(filepath, cancellable);
    }
    return Txt::streamTxtToHtml(filepath, out);
  }

  const std::string path = FsHelpers::normalisePath(itemHref);

  if (shouldCancel) {
    CancellablePrint cancellable(out, shouldCancel, cancelCtx);
    if (decryptor && decryptor->isEncrypted(path)) {
      return readProtectedItemToStream(path, cancellable, allowEarlyStop);
    }
    return ZipFile(filepath).readFileToStream(path.c_str(), cancellable, chunkSize, allowEarlyStop);
  }

  if (decryptor && decryptor->isEncrypted(path)) {
    return readProtectedItemToStream(path, out, allowEarlyStop);
  }

  return ZipFile(filepath).readFileToStream(path.c_str(), out, chunkSize, allowEarlyStop);
}

bool Epub::readProtectedItemToStream(const std::string& path, Print& out, const bool allowEarlyStop) const {
  StopTrackingPrint tracked(out);
  auto append = [](void* context, const uint8_t* data, size_t size) {
    return static_cast<Print*>(context)->write(data, size) == size;
  };
  if (decryptor->decryptToSink(path, append, static_cast<Print*>(&tracked))) return true;
  // Same contract as ZipFile::readFileToStream: a sink that stopped taking bytes has what it needs.
  if (allowEarlyStop && tracked.stopped) return true;
  LOG_ERR("EBP", "content read failed for %s", path.c_str());
  return false;
}

bool Epub::extractItemToFile(const std::string& itemHref, const std::string& destPath, BmpConvertCancelFn shouldCancel,
                             void* cancelCtx) const {
  HalFile out;
  if (!Storage.openFileForWrite("EBP", destPath, out)) {
    return false;
  }
  // Extraction targets are images (hundreds of KB): SD write throughput is dominated by
  // per-chunk latency, so 4KB chunks measured ~100KB/s on an X3 device log (9.3s for one
  // 928KB illustration). 16KB chunks cut the round-trips 4x. readFileToStream allocates
  // 2x chunkSize transiently, so gate on the heap and keep 4KB as the tight-heap fallback.
  const size_t chunkSize = ESP.getMaxAllocHeap() >= 96 * 1024 ? 16384 : 4096;
  const bool ok = readItemContentsToStream(itemHref, out, chunkSize, false, shouldCancel, cancelCtx);
  out.flush();
  out.close();
  if (!ok) {
    Storage.remove(destPath.c_str());
  }
  return ok;
}

bool Epub::getItemSize(const std::string& itemHref, size_t* size) const {
  if (Txt::isTxtOrMd(filepath)) {
    HalFile f;
    if (Storage.openFileForRead("EBP", filepath, f)) {
      if (size) *size = f.size();
      return true;
    }
    return false;
  }
  const std::string path = FsHelpers::normalisePath(itemHref);
  return ZipFile(filepath).getInflatedFileSize(path.c_str(), size);
}

int Epub::getSpineItemsCount() const {
  if (!bookMetadataCache || !bookMetadataCache->isLoaded()) {
    return 0;
  }
  return bookMetadataCache->getSpineCount();
}

size_t Epub::getCumulativeSpineItemSize(const int spineIndex) const {
  if (!bookMetadataCache || !bookMetadataCache->isLoaded()) {
    return 0;
  }
  return bookMetadataCache->getCumulativeSize(spineIndex);
}

size_t Epub::getSpineItemSize(const int spineIndex) const {
  const size_t before = spineIndex > 0 ? getCumulativeSpineItemSize(spineIndex - 1) : 0;
  return getCumulativeSpineItemSize(spineIndex) - before;
}

BookMetadataCache::SpineEntry Epub::getSpineItem(const int spineIndex) const {
  if (!bookMetadataCache || !bookMetadataCache->isLoaded()) {
    LOG_ERR("EBP", "getSpineItem called but cache not loaded");
    return {};
  }

  if (spineIndex < 0 || spineIndex >= bookMetadataCache->getSpineCount()) {
    LOG_ERR("EBP", "getSpineItem index:%d is out of range", spineIndex);
    return bookMetadataCache->getSpineEntry(0);
  }

  return bookMetadataCache->getSpineEntry(spineIndex);
}

BookMetadataCache::TocEntry Epub::getTocItem(const int tocIndex) const {
  if (!bookMetadataCache || !bookMetadataCache->isLoaded()) {
    LOG_DBG("EBP", "getTocItem called but cache not loaded");
    return {};
  }

  if (tocIndex < 0 || tocIndex >= bookMetadataCache->getTocCount()) {
    LOG_DBG("EBP", "getTocItem index:%d is out of range", tocIndex);
    return {};
  }

  return bookMetadataCache->getTocEntry(tocIndex);
}

int Epub::getTocItemsCount() const {
  if (!bookMetadataCache || !bookMetadataCache->isLoaded()) {
    return 0;
  }

  return bookMetadataCache->getTocCount();
}

int Epub::getTocIndexForSpineIndex(const int spineIndex) const { return getSpineItem(spineIndex).tocIndex; }

int Epub::getSpineIndexForSize(const size_t bytes) const {
  if (!bookMetadataCache || !bookMetadataCache->isLoaded() || static_cast<uint64_t>(bytes) > UINT32_MAX) return -1;
  return bookMetadataCache->getSpineIndexForSize(static_cast<uint32_t>(bytes));
}

size_t Epub::getBookSize() const {
  if (!bookMetadataCache || !bookMetadataCache->isLoaded() || bookMetadataCache->getSpineCount() == 0) {
    return 0;
  }
  return getCumulativeSpineItemSize(getSpineItemsCount() - 1);
}

int Epub::getSpineIndexForTextReference() const {
  if (!bookMetadataCache || !bookMetadataCache->isLoaded()) {
    LOG_ERR("EBP", "getSpineIndexForTextReference called but cache not loaded");
    return 0;
  }
  LOG_DBG("EBP", "Core Metadata: cover(%d)=%s, textReference(%d)=%s",
          bookMetadataCache->coreMetadata.coverItemHref.size(), bookMetadataCache->coreMetadata.coverItemHref.c_str(),
          bookMetadataCache->coreMetadata.textReferenceHref.size(),
          bookMetadataCache->coreMetadata.textReferenceHref.c_str());

  if (bookMetadataCache->coreMetadata.textReferenceHref.empty()) {
    // there was no textReference in epub, so we return 0 (the first chapter)
    return 0;
  }

  // loop through spine items to get the correct index matching the text href
  for (size_t i = 0; i < getSpineItemsCount(); i++) {
    if (getSpineItem(i).href == bookMetadataCache->coreMetadata.textReferenceHref) {
      LOG_DBG("EBP", "Text reference %s found at index %d", bookMetadataCache->coreMetadata.textReferenceHref.c_str(),
              i);
      return i;
    }
  }
  // This should not happen, as we checked for empty textReferenceHref earlier
  LOG_DBG("EBP", "Section not found for text reference");
  return 0;
}

// Calculate progress in book (returns 0.0-1.0)
float Epub::calculateProgress(const int currentSpineIndex, const float currentSpineRead) const {
  const size_t bookSize = getBookSize();
  if (bookSize == 0) {
    return 0.0f;
  }
  const size_t prevChapterSize = (currentSpineIndex >= 1) ? getCumulativeSpineItemSize(currentSpineIndex - 1) : 0;
  const size_t curChapterSize = getCumulativeSpineItemSize(currentSpineIndex) - prevChapterSize;
  const float sectionProgSize = currentSpineRead * static_cast<float>(curChapterSize);
  const float totalProgress = static_cast<float>(prevChapterSize) + sectionProgSize;
  return totalProgress / static_cast<float>(bookSize);
}

int Epub::resolveHrefToSpineIndex(const std::string& href) const {
  if (!bookMetadataCache || !bookMetadataCache->isLoaded()) return -1;

  // Split before decoding so escaped '#' characters in filenames stay part of the path.
  const size_t hashPos = href.find('#');
  const std::string rawTarget = hashPos != std::string::npos ? href.substr(0, hashPos) : href;
  const std::string target = FsHelpers::normalisePath(FsHelpers::decodeUriEscapes(rawTarget));

  // Same-file reference (anchor-only)
  if (target.empty()) return -1;

  // Extract just the filename for comparison
  size_t targetSlash = target.find_last_of('/');
  std::string targetFilename = (targetSlash != std::string::npos) ? target.substr(targetSlash + 1) : target;

  // An exact path match anywhere beats the first filename-only match.
  int filenameMatch = -1;
  for (int i = 0; i < getSpineItemsCount(); i++) {
    const auto& spineHref = getSpineItem(i).href;
    if (spineHref == target) return i;
    if (filenameMatch != -1) continue;
    const size_t spineSlash = spineHref.find_last_of('/');
    if (spineHref.compare(spineSlash == std::string::npos ? 0 : spineSlash + 1, std::string::npos, targetFilename) == 0)
      filenameMatch = i;
  }
  return filenameMatch;
}

CssParser::StylesheetFilter Epub::stylesheetFilterFor(const std::string& htmlPath,
                                                      const std::string& chapterHref) const {
  if (!cssParser) return {};
  std::vector<std::string> linked;
  collectLinkedStylesheets(htmlPath, chapterHref, linked);
  return cssParser->stylesheetFilterFor(linked);
}

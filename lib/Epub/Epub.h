#pragma once

#include <ContentProtection.h>
#include <JpegToBmpConverter.h>  // BmpConvertCancelFn
#include <Print.h>

#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "Epub/BookMetadataCache.h"
#include "Epub/css/CssParser.h"

class ZipFile;

class Epub {
 public:
  struct SyncMetadata {
    std::string isbn;
    std::string asin;
    std::string series;
    std::optional<float> seriesIndex;
  };

 private:
  // the ncx file (EPUB 2)
  std::string tocNcxItem;
  // the nav file (EPUB 3)
  std::string tocNavItem;
  // where is the EPUBfile?
  std::string filepath;
  // the base path for items in the EPUB file
  std::string contentBasePath;
  // Cache folder: hash of filepath plus the book file's size and modification time.
  std::string cachePath;
  // Spine and TOC cache
  std::unique_ptr<BookMetadataCache> bookMetadataCache;
  // CSS parser for styling
  std::unique_ptr<CssParser> cssParser;
  // CSS files
  std::vector<std::string> cssFiles;
  // Optional encrypted-entry accessor. Entries are decoded in memory and stay
  // encrypted at rest. Null when the accessor is not needed or unavailable.
  std::unique_ptr<freeink::content::ContentDecryptor> decryptor;
  // User-presentable reason the encrypted-entry accessor could not be opened.
  std::string protectionError;
  // Set by generateThumbBmp() via the converter's outUnsupported flag; see coverUnsupported().
  mutable bool coverUnsupported_ = false;

  // Two orthogonal sets of optional arguments meet here. shouldCancel/cancelCtx let a long parse
  // abort on a button press (the cover loader). metadataOnly/sharedZip let the library indexer
  // read title and author without the spine, reusing one open ZipFile across every book.
  bool findContentOpfFile(std::string* contentOpfFile, BmpConvertCancelFn shouldCancel = nullptr,
                          void* cancelCtx = nullptr, ZipFile* sharedZip = nullptr) const;
  bool parseContentOpf(BookMetadataCache::BookMetadata& bookMetadata, bool writeSpineEntries = true,
                       BmpConvertCancelFn shouldCancel = nullptr, void* cancelCtx = nullptr, bool metadataOnly = false,
                       ZipFile* sharedZip = nullptr, bool normalizeLookup = false);
  // sharedZip: the archive load() already holds open, used instead of opening it again.
  bool parseTocNcxFile(BmpConvertCancelFn shouldCancel = nullptr, void* cancelCtx = nullptr,
                       ZipFile* sharedZip = nullptr) const;
  bool parseTocNavFile(BmpConvertCancelFn shouldCancel = nullptr, void* cancelCtx = nullptr,
                       ZipFile* sharedZip = nullptr) const;
  // Extracted from generateThumbBmp() so the cover can also be rendered straight from a
  // parsed href. Cancellable like its caller: shouldCancel is polled during extraction and
  // decode, and partial files are removed on cancel.
  bool generateThumbBmpForCover(int height, const std::string& coverImageHref,
                                BmpConvertCancelFn shouldCancel = nullptr, void* cancelCtx = nullptr) const;
  bool openProtection();
  void discoverCssFilesFromZip(ZipFile* sharedZip = nullptr);
  void parseCssFiles() const;
  // Builds book.bin (spine, table of contents, sizes) and, unless skipLoadingCss, the CSS cache, then loads it.
  bool buildCache(bool skipLoadingCss, BmpConvertCancelFn shouldCancel, void* cancelCtx);
  void releaseIndexingLists();

 public:
  // Cache folder for the book at `filepath`, keyed by the size and date of the file at
  // `identitySourcePath` (the old path while a book is being renamed).
  static std::string makeCachePath(const std::string& filepath, const std::string& cacheDir,
                                   const std::string& identitySourcePath);
  static std::string makeCachePath(const std::string& filepath, const std::string& cacheDir, uint64_t fileSize,
                                   uint32_t modificationTime);
  // The cache folder name from before the size and date were part of it.
  static std::string legacyCachePath(const std::string& filepath, const std::string& cacheDir);
  // Renames the book's legacy cache folder to `cachePath` when only the legacy one exists, so its
  // progress and word data carry over.
  static void migrateLegacyCache(const std::string& filepath, const std::string& cacheDir,
                                 const std::string& cachePath);
  explicit Epub(std::string filepath, const std::string& cacheDir);
  ~Epub() = default;
  std::string& getBasePath() { return contentBasePath; }
  bool load(bool buildIfMissing = true, bool skipLoadingCss = false, BmpConvertCancelFn shouldCancel = nullptr,
            void* cancelCtx = nullptr);
  bool loadMetadata(std::string& title, std::string& author);
  bool loadSyncMetadata(SyncMetadata& metadata);
  bool clearCache() const;
  // clearCache() that keeps the reading state (position, per-book settings), for a book whose
  // file was replaced by a newer version: everything else in the cache is derived from the file.
  bool clearContentCache() const;
  void setupCacheDir() const;
  const std::string& getCachePath() const;
  const std::string& getPath() const;
  // Empty unless the encrypted-entry accessor failed to open.
  const std::string& getProtectionError() const { return protectionError; }
  // True when the last generateThumbBmp() failed because the cover image itself can never be
  // converted by this build (currently: beyond the JPEG decoder's dimension limits) -- as
  // opposed to a low-heap moment, a cancellation, or a decode error, which are all retryable.
  // Lets a caller record "no usable cover" instead of re-attempting it on every pass forever.
  bool coverUnsupported() const { return coverUnsupported_; }
  const std::string& getTitle() const;
  const std::string& getAuthor() const;
  const std::string& getLanguage() const;
  // True when the OPF spine declares page-progression-direction="rtl": the publisher's layout
  // is right-to-left, i.e. vertical columns for a CJK book.
  bool pageProgressionRtl() const;
  std::string getCoverBmpPath(bool cropped = false, bool originalThresholds = false) const;
  bool generateCoverBmp(bool cropped = false, bool originalThresholds = false) const;
  std::string getThumbBmpPath() const;
  std::string getThumbBmpPath(int height) const;
  // Whether the book declares a cover image at all. Lets callers tell a permanent "there is
  // nothing to render" apart from a generateThumbBmp() that merely failed this time -- the two
  // deserve opposite handling, and conflating them costs a cover forever.
  bool hasCoverImage() const;
  // shouldCancel is polled during cover extraction and decode; on cancel partial files are
  // removed and the call returns false, so a long thumbnail generation can give way to input.
  bool generateThumbBmp(int height, BmpConvertCancelFn shouldCancel = nullptr, void* cancelCtx = nullptr) const;
  // The same without opening the book: finds the cover without building spine, contents or reading caches.
  bool generateThumbBmpFromSource(int height);
  uint8_t* readItemContentsToBytes(const std::string& itemHref, size_t* size = nullptr,
                                   bool trailingNullByte = false) const;
  bool readItemContentsToStream(const std::string& itemHref, Print& out, size_t chunkSize, bool allowEarlyStop = false,
                                BmpConvertCancelFn shouldCancel = nullptr, void* cancelCtx = nullptr) const;
  // Content-access read honouring allowEarlyStop the way the zip path does.
  bool readProtectedItemToStream(const std::string& path, Print& out, bool allowEarlyStop) const;
  // Extract an item to a file on SD. On failure the partial file is removed.
  bool extractItemToFile(const std::string& itemHref, const std::string& destPath,
                         BmpConvertCancelFn shouldCancel = nullptr, void* cancelCtx = nullptr) const;
  // An estimate for a protected item (see isItemProtected()): the size of the encrypted entry when the book does not
  // state the size of the content.
  bool getItemSize(const std::string& itemHref, size_t* size) const;
  bool isItemProtected(const std::string& itemHref) const;
  // The package's unique identifier (the dc:identifier its unique-identifier names), read from
  // content.opf. Empty when there is none. Obfuscated fonts are keyed on it.
  std::string readUniqueIdentifier() const;
  BookMetadataCache::SpineEntry getSpineItem(int spineIndex) const;
  BookMetadataCache::TocEntry getTocItem(int tocIndex) const;
  int getSpineItemsCount() const;
  int getTocItemsCount() const;
  int getTocIndexForSpineIndex(int spineIndex) const;
  size_t getCumulativeSpineItemSize(int spineIndex) const;
  // Bytes of one spine file.
  size_t getSpineItemSize(int spineIndex) const;
  // First spine index whose cumulative size reaches `bytes`, or -1 past the end.
  int getSpineIndexForSize(size_t bytes) const;
  int getSpineIndexForTextReference() const;

  size_t getBookSize() const;
  float calculateProgress(int currentSpineIndex, float currentSpineRead) const;
  CssParser* getCssParser() const { return cssParser.get(); }
  // The stylesheets the chapter at chapterHref links, read from its HTML already extracted to
  // htmlPath, as a filter for the CSS cache loads (see CssParser::StylesheetFilter).
  // nullopt when a file could not be read.
  std::optional<CssParser::StylesheetFilter> stylesheetFilterFor(const std::string& htmlPath,
                                                                 const std::string& chapterHref) const;
  // Whether the parsed-CSS cache exists (always true for TXT/MD, which have none to build);
  // load() rebuilds it when missing.
  bool hasCssCache() const;
  int resolveHrefToSpineIndex(const std::string& href) const;
};

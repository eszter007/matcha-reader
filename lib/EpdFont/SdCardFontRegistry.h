#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "VectorFontSupport.h"

struct SdCardFontFileInfo {
  // Filename, stored only when SdCardFontFamilyInfo::filePath() cannot rebuild
  // it: a .cpfont not named "<Family>_<size>.cpfont", or any vector file. Null
  // for the canonical name, so downloaded families keep no per-file heap strings
  // and the entry is two pointers wide (8 bytes on the ESP32-C3).
  std::unique_ptr<char[]> name;
  uint8_t pointSize{};    // parsed from filename: 14 (0 for size-free vector fonts)
  uint8_t style{};        // .cpfont: always 0 (all 4 styles bundled in one file).
                          // Vector family: resolved role (0=regular, 1=bold,
                          // 2=italic, 3=bold-italic). A loose file is always role 0.
  uint16_t weight = 400;  // Vector metadata weight (unused for .cpfont).
};

struct SdCardFontFamilyInfo {
  // Buffer size for filePath(), matching the installer's own path buffers.
  // Discovery drops files whose path would not fit, so every registered file
  // can be opened through filePath() with a buffer of this size.
  static constexpr size_t PATH_BUFFER_SIZE = 160;

  std::string name;  // directory name, e.g. "NotoSansCJK"
  std::vector<SdCardFontFileInfo> files;
  // SdCardFontRegistry::FONTS_DIR_HIDDEN or FONTS_DIR_VISIBLE: static storage,
  // never freed, so a pointer is enough.
  const char* root = nullptr;
  // true for TrueType/OpenType files (.ttf/.otf/.ttc) rendered at any size via
  // the FreeInkFont engine (see TtfEpdFont / SdCardFontSystem): `files` holds
  // one entry per style role, each with its filename in `name` and pointSize 0
  // (size-free). false = a directory of pre-rasterized .cpfont files.
  bool vector = false;
  bool loose = false;  // vector file directly under `root`, no family directory
#if CROSSPOINT_VECTOR_FONTS
  // Compiled into the firmware (SdCardFontRegistry::setBuiltinFamilies): no files on the card,
  // `root` is null and the style roles in `files` name the built-in bytes.
  bool builtin = false;
#endif

  // Writes the file's SD path, e.g. "/.fonts/NotoSansCJK/NotoSansCJK_14.cpfont".
  // Returns false when `outSize` is too small; `out` is then truncated.
  bool filePath(const SdCardFontFileInfo& file, char* out, size_t outSize) const;

  const SdCardFontFileInfo* findFile(uint8_t size, uint8_t style = 0) const;
  // Installed file closest to `pointSize` (ties → smaller). nullptr when the
  // family ships nothing in `style`.
  const SdCardFontFileInfo* findNearestSize(uint8_t pointSize, uint8_t style = 0) const;
  bool hasSize(uint8_t size) const;
  std::vector<uint8_t> availableSizes() const;
};

class SdCardFontRegistry {
 public:
  static constexpr int MAX_SD_FAMILIES = 128;
  static constexpr size_t FAMILY_NAME_CAPACITY = 128;
  struct SavedFamilies {
    std::string_view reader;
    std::string_view ui;
    bool retain = false;
    bool readerUnavailable = false;
    bool uiUnavailable = false;
  };
  // Two top-level roots are scanned at discovery time. Hidden is preferred
  // when creating new installs; both are read from if present.
  static constexpr const char* FONTS_DIR_HIDDEN = "/.fonts";
  static constexpr const char* FONTS_DIR_VISIBLE = "/fonts";
  // The family the built-in reader row ("Noto Serif") draws with. PSRAM boards list it as a
  // built-in vector family; the ESP32-C3 boards draw it from bitmap fonts instead.
  static constexpr const char* BUILTIN_SERIF_FAMILY = "NotoSerif";

  // Returns the existing root for `familyName` (the one that contains
  // /<root>/<familyName>/), or nullptr if the family is not installed in
  // either root. Used by writers to keep re-installs in their existing dir.
  static const char* findFamilyRoot(const char* familyName);

  // Returns the root path that should be used when creating a brand-new
  // family on disk (no prior install): the existing root if exactly one of
  // the two roots exists, otherwise the hidden root.
  static const char* defaultWriteRoot();

  // True for a file the font scan reads: directly in /fonts or /.fonts, or in a folder there.
  static bool isInFontRoot(const char* path);

  // True if power was lost while Storage.replaceFile() moved "<font>.part" over an installed font:
  // the old font is only left as "<font>.bak". Storage.recoverWrittenFile() puts it back.
  static bool isReplaceInterrupted(const std::string& fontPath);

  // Call before writing "<font>.part": puts back a font that an interrupted replace left as .bak.
  // False if it could not.
  static bool prepareReplace(const std::string& fontPath);

  // Moves the finished "<font>.part" over the font. On failure the old font stays, or the next font
  // scan restores it.
  static bool replaceFont(const std::string& fontPath);

  // Scan SD card, populate families_. Invalidates pointers and references
  // obtained from getFamilies()/findFamily(). Returns true if any families found.
#if CROSSPOINT_VECTOR_FONTS
  // Report unavailable saved families; optionally keep found selections at the cap.
  bool discover(SavedFamilies* saved = nullptr);
#else
  bool discover();
#endif

  const std::vector<SdCardFontFamilyInfo>& getFamilies() const { return families_; }
  const SdCardFontFamilyInfo* findFamily(std::string_view name) const;
  int getFamilyCount() const { return static_cast<int>(families_.size()); }

#if CROSSPOINT_VECTOR_FONTS
  // Changes on every scan, including empty or incomplete scans.
  uint32_t scanGeneration() const { return scanGeneration_; }

  // Families compiled into the firmware, each with all four style roles. discover() lists every
  // one the card has no family of the same name for (letters and digits, any case): a card
  // family wins.
  // `names` must outlive the registry.
  void setBuiltinFamilies(const char* const* names, size_t count) {
    builtinNames_ = names;
    builtinCount_ = count;
  }
  // The listed family of that name when it is a built-in one, else null.
  const SdCardFontFamilyInfo* findBuiltinFamily(std::string_view name) const;
  // The listed family of that name when it is on the card, else null.
  const SdCardFontFamilyInfo* findCardFamily(std::string_view name) const;
  // Same family name when the letters and digits match, ignoring case ("Noto Sans" is "NotoSans").
  static bool sameFamilyKey(std::string_view a, std::string_view b);

  // FtFont::ReadFn over a HalFile* ctx (absolute-offset reads; count 0 is a
  // seek probe). Shared by face inspection here and streamed TTF sources
  // (SdCardFontSystem).
  static unsigned long halFileRead(void* ctx, unsigned long offset, unsigned char* buffer, unsigned long count);
#endif

 private:
  std::vector<SdCardFontFamilyInfo> families_;  // sorted alphabetically

  static bool parseFilename(const char* filename, uint8_t& size, uint8_t& style);
  // True when `filename` is exactly "<family>_<size>.cpfont", the name
  // filePath() rebuilds without a stored string.
  static bool isCanonicalCpfontName(const char* filename, const std::string& family, uint8_t size);
#if CROSSPOINT_VECTOR_FONTS
  uint32_t scanGeneration_ = 0;
  const char* const* builtinNames_ = nullptr;
  size_t builtinCount_ = 0;
  void addBuiltinFamilies();
  // Match a loose vector font filename (.ttf/.otf/.ttc, case-insensitive) and
  // return the length of the base name (extension stripped) in `baseLen`.
  static bool parseVectorFontName(const char* filename, size_t& baseLen);
  // Bits 0-1: filename bold/italic hints. Bits 2-5: explicit suffix role.
  static uint8_t guessVectorStyle(const char* baseName, size_t baseLen);
  // Reject inspection failures, then prefer suffixes over filename hints OR metadata.
  // Rank nearest 400 (unsuffixed italic: regular weight) or regular weight + 300 for bold.
  // Ties prefer heavier, then lexical. No file reuse.
  static bool refineVectorStyles(const char* dirPath, std::vector<SdCardFontFileInfo>& files);
  static bool scanDirectory(const char* dirPath, SdCardFontFamilyInfo& family);
  void scanRoot(const char* rootPath, SavedFamilies* saved);
#else
  static void scanDirectory(const char* dirPath, SdCardFontFamilyInfo& family);
  void scanRoot(const char* rootPath);
#endif
};

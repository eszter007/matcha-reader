#pragma once

#include <SdCardFontRegistry.h>

#include <cstddef>
#include <cstdint>

#if CROSSPOINT_VECTOR_FONTS
#if __has_include(<mbedtls/sha256.h>)
#include <mbedtls/sha256.h>
#else
// mbedTLS 4 (ESP-IDF 6) moved the one-shot SHA-256 API behind this opt-in.
#define MBEDTLS_DECLARE_PRIVATE_IDENTIFIERS
#include <mbedtls/private/sha256.h>
#endif

#include "network/HttpDownloader.h"
#endif

/// Shared utility for font installation (device download + browser upload).
/// Handles directory creation, file validation, deletion, and registry refresh.
class FontInstaller {
 public:
  enum class Error {
    OK,
    INVALID_FAMILY_NAME,
    INVALID_FILE,
    CHECKSUM_MISMATCH,
    SD_WRITE_ERROR,
    MAX_FAMILIES_REACHED,
  };

  explicit FontInstaller(const SdCardFontRegistry& registry);

  /// Validate a family name: alphanumeric + hyphen + underscore only, no path traversal.
  static bool isValidFamilyName(const char* name);

  /// Validate a .cpfont filename: ends with ".cpfont", no path separators or
  /// traversal sequences, basename uses only alphanumeric + hyphen + underscore
  /// + dot (only as the extension separator). Rejects "../foo.cpfont" and
  /// "evil/foo.cpfont".
  static bool isValidCpfontFilename(const char* name);

  /// Validate a vector font filename (.ttf/.otf, case-insensitive extension)
  /// with the same path-traversal and basename rules as isValidCpfontFilename.
  static bool isValidVectorFontFilename(const char* name);

  /// Ensure /<root>/<family>/ exists, where <root> is /.fonts (preferred) or /fonts.
  /// Re-uses the existing root if the family is already installed; otherwise
  /// creates it under SdCardFontRegistry::defaultWriteRoot().
  static bool ensureFamilyDir(const char* familyName);

  /// Validate a .cpfont file on disk (check magic bytes).
  static bool validateCpfontFile(const char* path);

  /// Whether the file at path has exactly this size and CRC32 (zlib's crc32()).
  static bool isFileCurrent(const char* path, size_t size, uint32_t crc32);

  /// Check a downloaded .cpfont at "<destPath>.part" and move it to destPath.
  /// On an error the old font stays, or the next font scan restores it.
  static Error installStagedFile(const char* destPath, uint32_t crc32);

#if CROSSPOINT_VECTOR_FONTS
  /// SHA-256 of a download, fed with the bytes while they arrive so the file is not read again.
  class DownloadDigest {
   public:
    DownloadDigest();
    ~DownloadDigest();
    DownloadDigest(const DownloadDigest&) = delete;
    DownloadDigest& operator=(const DownloadDigest&) = delete;
    /// The download started again from byte 0.
    void restart();
    void update(const uint8_t* data, size_t len);
    void finish(uint8_t (&out)[32]);
    /// Feeds this digest from HttpDownloader::downloadToFile().
    HttpDownloader::BodyObserver observer();

   private:
    mbedtls_sha256_context context_{};
  };

  /// Check a downloaded file at "<destPath>.part" against its size and SHA-256 and move it to
  /// destPath. `actual` is the SHA-256 of the downloaded bytes (DownloadDigest). A font file must
  /// also start with a TrueType, OpenType or TTC header.
  static Error installStagedHashedFile(const char* destPath, uint32_t size, const uint8_t (&expected)[32],
                                       const uint8_t (&actual)[32], bool fontFile);
#endif

  /// Remove a "<destPath>.part" left by a download that lost power.
  static void removeStagedFile(const char* destPath);

  /// Remove the family directory if a failed first download left it empty.
  static void removeEmptyFamilyDir(const char* familyName);

  /// Build the full SD path for a font file.
  /// Writes "/<root>/<family>/<filename>" to outBuf, choosing <root> the same
  /// way ensureFamilyDir does (existing install dir, else default-write root).
  static void buildFontPath(const char* family, const char* filename, char* outBuf, size_t outBufSize);

  /// Delete a family directory and all .cpfont files in it.
  /// Clears the reader and UI font settings that name the family, ignoring case, also when its
  /// folder is already gone.
  static Error deleteFamily(const char* familyName);
#if CROSSPOINT_VECTOR_FONTS
  /// Delete the single font files of a loose family (e.g. /fonts/Bookerly.ttf, in both fonts
  /// roots) and clear the settings that name it, like deleteFamily().
  Error deleteLooseFont(const char* familyName) const;
#endif
  /// How many families deleteFamily() and deleteLooseFont() removed since start. A font name copied
  /// before this count changed may name one of them: familyOnCard() tells.
  static uint32_t deletionCount();
  enum class OnCard { Present, Missing, Unknown };
  /// Whether the family's folder, or its single font file, is on the card. Unknown when the card
  /// does not read: an SD error makes every font look missing.
  static OnCard familyOnCard(const char* familyName);

  /// The installed family with this name, ignoring case like FAT, or nullptr. A registry rescan invalidates it.
  const SdCardFontFamilyInfo* findFamily(const char* familyName) const;

 private:
  const SdCardFontRegistry& registry_;

  // Clears the reader and UI font settings that name the family, ignoring case.
  static void forgetInSettings(const char* familyName);

  static constexpr const char* CPFONT_MAGIC = "CPFONT\0";
  static constexpr size_t CPFONT_MAGIC_LEN = 8;
};

#pragma once

#include <SdCardFontRegistry.h>

#include <cstddef>
#include <cstdint>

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
  /// Check a downloaded file at "<destPath>.part" against its size and SHA-256 and move it to
  /// destPath. A font file must also start with a TrueType, OpenType or TTC header.
  static Error installStagedHashedFile(const char* destPath, uint32_t size, const uint8_t (&sha256)[32], bool fontFile);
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
  /// How many families deleteFamily() removed since start. A font name copied before this count
  /// changed may name one of them: isFamilyOnCard() tells.
  static uint32_t deletionCount();
  static bool isFamilyOnCard(const char* familyName) {
    return SdCardFontRegistry::findFamilyRoot(familyName) != nullptr;
  }

  /// Check whether a family name already exists in the registry.
  bool isFamilyInstalled(const char* familyName) const;

 private:
  const SdCardFontRegistry& registry_;

  static constexpr const char* CPFONT_MAGIC = "CPFONT\0";
  static constexpr size_t CPFONT_MAGIC_LEN = 8;
};

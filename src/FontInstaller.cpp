#include "FontInstaller.h"

#include <CrossPointSettings.h>
#include <HalStorage.h>
#include <Logging.h>
#include <esp_rom_crc.h>
#include <strings.h>
#if CROSSPOINT_VECTOR_FONTS
#include <Arduino.h>
#include <Memory.h>
#include <mbedtls/sha256.h>
#endif

#include <cctype>
#include <cstring>
#include <string>

namespace {
uint32_t deletedFamilies = 0;
}  // namespace

FontInstaller::FontInstaller(const SdCardFontRegistry& registry) : registry_(registry) {}

bool FontInstaller::isValidFamilyName(const char* name) {
  if (name == nullptr || name[0] == '\0') return false;

  // Reject path traversal
  if (strstr(name, "..") != nullptr) return false;
  if (strchr(name, '/') != nullptr) return false;
  if (strchr(name, '\\') != nullptr) return false;

  for (const char* p = name; *p != '\0'; ++p) {
    char c = *p;
    if (!std::isalnum(static_cast<unsigned char>(c)) && c != '-' && c != '_') {
      return false;
    }
  }
  return true;
}

// Shared filename validation: rejects path separators / traversal, requires
// the given extension (case-insensitive), and restricts the basename to
// alphanumeric + hyphen + underscore. No additional dots — keeps stray
// "Foo.cpfont.tmp"-style names out. Anything that could escape the family
// directory or refer to a different one is a hard reject.
static bool isValidFontFilenameWithExt(const char* name, const char* ext) {
  if (name == nullptr || name[0] == '\0') return false;

  if (strstr(name, "..") != nullptr) return false;
  if (strchr(name, '/') != nullptr) return false;
  if (strchr(name, '\\') != nullptr) return false;

  const size_t extLen = strlen(ext);
  const size_t nameLen = strlen(name);
  if (nameLen <= extLen) return false;
  if (strcasecmp(name + nameLen - extLen, ext) != 0) return false;

  const size_t baseLen = nameLen - extLen;
  for (size_t i = 0; i < baseLen; ++i) {
    char c = name[i];
    if (!std::isalnum(static_cast<unsigned char>(c)) && c != '-' && c != '_') {
      return false;
    }
  }
  return true;
}

bool FontInstaller::isValidCpfontFilename(const char* name) { return isValidFontFilenameWithExt(name, ".cpfont"); }

bool FontInstaller::isValidVectorFontFilename(const char* name) {
  return isValidFontFilenameWithExt(name, ".ttf") || isValidFontFilenameWithExt(name, ".otf");
}

bool FontInstaller::ensureFamilyDir(const char* familyName) {
  // Reuse the family's existing root if installed; otherwise pick the
  // default-write root (hidden if no roots exist yet).
  const char* root = SdCardFontRegistry::findFamilyRoot(familyName);
  if (!root) root = SdCardFontRegistry::defaultWriteRoot();

  if (!Storage.exists(root)) {
    if (!Storage.mkdir(root)) {
      LOG_ERR("FONT", "Failed to create fonts dir: %s", root);
      return false;
    }
  }

  char dirPath[160];
  snprintf(dirPath, sizeof(dirPath), "%s/%s", root, familyName);

  if (!Storage.exists(dirPath)) {
    if (!Storage.mkdir(dirPath)) {
      LOG_ERR("FONT", "Failed to create family dir: %s", dirPath);
      return false;
    }
  }
  return true;
}

bool FontInstaller::validateCpfontFile(const char* path) {
  HalFile file;
  if (!Storage.openFileForRead("FONT", path, file)) {
    LOG_ERR("FONT", "Cannot open for validation: %s", path);
    return false;
  }

  uint8_t magic[CPFONT_MAGIC_LEN];
  size_t bytesRead = file.read(magic, CPFONT_MAGIC_LEN);
  file.close();

  if (bytesRead < CPFONT_MAGIC_LEN) {
    LOG_ERR("FONT", "File too small: %s (%zu bytes)", path, bytesRead);
    return false;
  }

  if (memcmp(magic, "CPFONT\0\0", CPFONT_MAGIC_LEN) != 0) {
    LOG_ERR("FONT", "Bad magic in: %s", path);
    return false;
  }

  return true;
}

// Standard CRC32 matching zlib/Python zlib.crc32().
static bool computeFileCrc32(const char* path, uint32_t& outCrc) {
  HalFile f;
  if (!Storage.openFileForRead("FONT", path, f)) {
    return false;
  }
  constexpr size_t BUF_SIZE = 128;
  uint8_t buf[BUF_SIZE];
  uint32_t crc = 0;
  while (f.available()) {
    const int n = f.read(buf, BUF_SIZE);
    if (n <= 0) break;
    crc = esp_rom_crc32_le(crc, buf, static_cast<uint32_t>(n));
  }
  outCrc = crc;
  return true;
}

bool FontInstaller::isFileCurrent(const char* path, const size_t size, const uint32_t crc32) {
  {
    HalFile f;
    if (!Storage.openFileForRead("FONT", path, f) || f.fileSize() != size) return false;
  }
  uint32_t actual = 0;
  return computeFileCrc32(path, actual) && actual == crc32;
}

FontInstaller::Error FontInstaller::installStagedFile(const char* destPath, const uint32_t crc32) {
  const std::string stagedPath = std::string(destPath) + ".part";
  Error error = Error::OK;
  uint32_t actual = 0;
  if (!computeFileCrc32(stagedPath.c_str(), actual)) {
    LOG_ERR("FONT", "Failed to open file for CRC check: %s", stagedPath.c_str());
    error = Error::SD_WRITE_ERROR;
  } else if (actual != crc32) {
    LOG_ERR("FONT", "CRC32 mismatch for %s: got %08x expected %08x", stagedPath.c_str(), actual, crc32);
    error = Error::CHECKSUM_MISMATCH;
  } else if (!validateCpfontFile(stagedPath.c_str())) {
    error = Error::INVALID_FILE;
  } else {
    return SdCardFontRegistry::replaceFont(destPath) ? Error::OK : Error::SD_WRITE_ERROR;
  }
  removeStagedFile(destPath);
  return error;
}

#if CROSSPOINT_VECTOR_FONTS
namespace {
bool computeFileSha256(const char* path, uint8_t (&out)[32]) {
  // Multi-MB TrueType files: a 4KB buffer keeps the HalFile lock and SD round trips per byte low.
  constexpr size_t BUF_SIZE = 4096;
  auto buf = makeUniqueNoThrow<uint8_t[]>(BUF_SIZE);
  if (!buf) {
    LOG_ERR("FONT", "OOM: %zu byte hash buffer", BUF_SIZE);
    return false;
  }
  HalFile f;
  if (!Storage.openFileForRead("FONT", path, f)) return false;
  const uint32_t startMs = millis();
  mbedtls_sha256_context sha;
  mbedtls_sha256_init(&sha);
  mbedtls_sha256_starts(&sha, /*is224=*/0);
  bool ok = true;
  while (f.available()) {
    const int n = f.read(buf.get(), BUF_SIZE);
    if (n <= 0) {
      ok = false;
      break;
    }
    mbedtls_sha256_update(&sha, buf.get(), static_cast<size_t>(n));
  }
  mbedtls_sha256_finish(&sha, out);
  mbedtls_sha256_free(&sha);
  LOG_DBG("FONT", "SHA-256 of %s took %lu ms", path, static_cast<unsigned long>(millis() - startMs));
  return ok;
}

// TrueType 1.0, "true" (Apple TrueType), "OTTO" (OpenType CFF) or "ttcf" (collection).
bool hasVectorFontHeader(const char* path) {
  HalFile f;
  uint8_t tag[4] = {};
  if (!Storage.openFileForRead("FONT", path, f) || f.read(tag, sizeof(tag)) != static_cast<int>(sizeof(tag))) {
    return false;
  }
  static constexpr uint8_t HEADER_TAGS[][4] = {
      {0, 1, 0, 0}, {'t', 'r', 'u', 'e'}, {'O', 'T', 'T', 'O'}, {'t', 't', 'c', 'f'}};
  for (const auto& known : HEADER_TAGS) {
    if (memcmp(tag, known, sizeof(tag)) == 0) return true;
  }
  return false;
}
}  // namespace

FontInstaller::Error FontInstaller::installStagedHashedFile(const char* destPath, const uint32_t size,
                                                            const uint8_t (&sha256)[32], const bool fontFile) {
  const std::string stagedPath = std::string(destPath) + ".part";
  Error error = Error::OK;
  uint8_t actual[32] = {};
  size_t stagedSize = 0;
  {
    HalFile f;
    if (Storage.openFileForRead("FONT", stagedPath.c_str(), f)) stagedSize = f.fileSize();
  }
  if (stagedSize != size) {
    LOG_ERR("FONT", "Size mismatch for %s: got %zu expected %u", stagedPath.c_str(), stagedSize, size);
    error = Error::CHECKSUM_MISMATCH;
  } else if (!computeFileSha256(stagedPath.c_str(), actual)) {
    LOG_ERR("FONT", "Failed to read file for SHA-256 check: %s", stagedPath.c_str());
    error = Error::SD_WRITE_ERROR;
  } else if (memcmp(actual, sha256, sizeof(actual)) != 0) {
    LOG_ERR("FONT", "SHA-256 mismatch for %s", stagedPath.c_str());
    error = Error::CHECKSUM_MISMATCH;
  } else if (fontFile && !hasVectorFontHeader(stagedPath.c_str())) {
    LOG_ERR("FONT", "Not a TrueType or OpenType file: %s", stagedPath.c_str());
    error = Error::INVALID_FILE;
  } else {
    return SdCardFontRegistry::replaceFont(destPath) ? Error::OK : Error::SD_WRITE_ERROR;
  }
  removeStagedFile(destPath);
  return error;
}
#endif

void FontInstaller::removeStagedFile(const char* destPath) {
  // After an interrupted replace, the font scan needs this file to restore the old font.
  if (SdCardFontRegistry::isReplaceInterrupted(destPath)) return;
  Storage.remove((std::string(destPath) + ".part").c_str());
}

void FontInstaller::removeEmptyFamilyDir(const char* familyName) {
  const char* root = SdCardFontRegistry::findFamilyRoot(familyName);
  if (!root || !isValidFamilyName(familyName)) return;
  char dirPath[160];
  snprintf(dirPath, sizeof(dirPath), "%s/%s", root, familyName);
  {
    HalFile dir = Storage.open(dirPath);
    if (!dir || !dir.isDirectory() || dir.openNextFile()) return;
  }
  Storage.rmdir(dirPath);
}

void FontInstaller::buildFontPath(const char* family, const char* filename, char* outBuf, size_t outBufSize) {
  // Use the same root selection as ensureFamilyDir: existing install dir wins,
  // otherwise the default-write root.
  const char* root = SdCardFontRegistry::findFamilyRoot(family);
  if (!root) root = SdCardFontRegistry::defaultWriteRoot();
  snprintf(outBuf, outBufSize, "%s/%s/%s", root, family, filename);
}

FontInstaller::Error FontInstaller::deleteFamily(const char* familyName) {
  if (!isValidFamilyName(familyName)) {
    return Error::INVALID_FAMILY_NAME;
  }

  // A family may exist in either root (or, edge case, both). Remove from both.
  const char* roots[] = {SdCardFontRegistry::FONTS_DIR_HIDDEN, SdCardFontRegistry::FONTS_DIR_VISIBLE};
  bool sawAny = false;
  for (const char* root : roots) {
    char dirPath[160];
    snprintf(dirPath, sizeof(dirPath), "%s/%s", root, familyName);
    if (!Storage.exists(dirPath)) continue;
    sawAny = true;
    if (!Storage.removeDir(dirPath)) {
      LOG_ERR("FONT", "Failed to remove family dir: %s", dirPath);
      return Error::SD_WRITE_ERROR;
    }
  }
  // Already gone: the settings may still name it.
  if (!sawAny) LOG_DBG("FONT", "Family not found in any fonts root: %s", familyName);

  // FAT ignores case, so a setting that spells the name in another case named the removed folder too.
  // The live fields hold the profile in use; the others wait in their stored copies.
  bool clearedSetting = false;
  if (strcasecmp(SETTINGS.sdFontFamilyName, familyName) == 0) {
    SETTINGS.sdFontFamilyName[0] = '\0';
    clearedSetting = true;
  }
  using ProfileId = CrossPointSettings::TextProfileId;
  for (int i = 0; i < static_cast<int>(ProfileId::Count); i++) {
    const auto id = static_cast<ProfileId>(i);
    auto profile = SETTINGS.textProfile(id);
    if (strcasecmp(profile.sdFontFamilyName, familyName) != 0) continue;
    profile.sdFontFamilyName[0] = '\0';
    SETTINGS.setTextProfile(id, profile);
    clearedSetting = true;
  }
  if (strcasecmp(SETTINGS.uiFontFamilyName, familyName) == 0) {
    SETTINGS.uiFontFamilyName[0] = '\0';
    clearedSetting = true;
  }
  if (clearedSetting) {
    SETTINGS.saveToFile();
    LOG_DBG("FONT", "Cleared font settings naming deleted family: %s", familyName);
  }
  deletedFamilies++;
  return Error::OK;
}

uint32_t FontInstaller::deletionCount() { return deletedFamilies; }

bool FontInstaller::isFamilyInstalled(const char* familyName) const {
  return registry_.findFamily(familyName) != nullptr;
}

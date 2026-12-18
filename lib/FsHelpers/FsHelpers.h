#pragma once
#include <HalStorage.h>
#include <WString.h>

#include <string>
#include <string_view>
#include <vector>

#include "DeviceTextFiles.h"

namespace FsHelpers {

// Public-storage check for generated artifacts. Keep this outside HalStorage so callers can
// reject empty files without adding another HAL-specific method.
inline bool hasContent(const char* moduleName, const char* path) {
  if (!Storage.exists(path)) return false;
  HalFile file;
  return Storage.openFileForRead(moduleName, path, file) && file.size() > 0;
}

inline bool hasContent(const char* moduleName, const std::string& path) { return hasContent(moduleName, path.c_str()); }

// A generated cover/thumbnail counts as usable only if its BMP is whole and in a format the
// renderer actually supports. Every converter opens its destination before it knows the decode
// will succeed, so an interrupted run leaves a non-empty but truncated file -- which hasContent()
// alone would trust forever, making one bad moment permanent and silent.
// reserved1, when given, receives the header's bfReserved1.
bool hasCompleteBmp(const char* moduleName, const char* path, uint16_t* reserved1 = nullptr);

inline bool hasCompleteBmp(const char* moduleName, const std::string& path) {
  return hasCompleteBmp(moduleName, path.c_str());
}

// A whole 1-bit cover thumbnail written by the current dithering (bfReserved1 == format).
inline bool hasCurrentThumbBmp(const char* moduleName, const std::string& path, const uint16_t format) {
  uint16_t reserved1 = 0;
  return hasCompleteBmp(moduleName, path.c_str(), &reserved1) && reserved1 == format;
}

std::string decodeUriEscapes(const std::string& path);

std::string normalisePath(const std::string& path);

// Locale-independent equality: folds ASCII A-Z only; other bytes compare exactly.
bool equalsIgnoreAsciiCase(std::string_view lhs, std::string_view rhs);

// Numeric-aware, case-insensitive comparison ("2" < "10"). Returns true when str1 orders
// before str2. Same ordering sortFileList applies within the file/directory groups.
bool naturalLess(const std::string& str1, const std::string& str2);

void sortFileList(std::vector<std::string>& strs);

/**
 * Check if the given filename ends with the specified extension (case-insensitive).
 */
bool checkFileExtension(std::string_view fileName, const char* extension);
inline bool checkFileExtension(const String& fileName, const char* extension) {
  return checkFileExtension(std::string_view{fileName.c_str(), fileName.length()}, extension);
}

// Check for either .jpg or .jpeg extension (case-insensitive)
bool hasJpgExtension(std::string_view fileName);
inline bool hasJpgExtension(const String& fileName) {
  return hasJpgExtension(std::string_view{fileName.c_str(), fileName.length()});
}

// Check for .png extension (case-insensitive)
bool hasPngExtension(std::string_view fileName);
inline bool hasPngExtension(const String& fileName) {
  return hasPngExtension(std::string_view{fileName.c_str(), fileName.length()});
}

// Check for .bmp extension (case-insensitive)
bool hasBmpExtension(std::string_view fileName);

bool hasImageExtension(std::string_view fileName);

// Check for .gif extension (case-insensitive)
bool hasGifExtension(std::string_view fileName);
inline bool hasGifExtension(const String& fileName) {
  return hasGifExtension(std::string_view{fileName.c_str(), fileName.length()});
}

// Check for .epub extension (case-insensitive)
bool hasEpubExtension(std::string_view fileName);
inline bool hasEpubExtension(const String& fileName) {
  return hasEpubExtension(std::string_view{fileName.c_str(), fileName.length()});
}

// Check for either .xtc or .xtch extension (case-insensitive)
bool hasXtcExtension(std::string_view fileName);

// Check for .matcha extension (case-insensitive): a manga volume packed into one file.
bool hasMatchaExtension(std::string_view fileName);

// A .matcha volume is the same book as the folder it was packed from: progress, bookmarks, insights
// and sync all key it as that folder. Returns the path without ".matcha"; any other path unchanged.
std::string_view stripMatchaExtension(std::string_view path);

// Check for .txt extension (case-insensitive)
bool hasTxtExtension(std::string_view fileName);
inline bool hasTxtExtension(const String& fileName) {
  return hasTxtExtension(std::string_view{fileName.c_str(), fileName.length()});
}

// Check for .md extension (case-insensitive)
bool hasMarkdownExtension(std::string_view fileName);

bool hasReflowableBookExtension(std::string_view fileName);

// Check for .css extension (case-insensitive)
bool hasCssExtension(std::string_view fileName);
std::string extractFolderPath(const std::string& filePath);
std::string getFileNameWithoutExtension(std::string_view filePath);

// Rejects an empty component, one containing '/' or '\', or the exact components
// "." and "..", so a single filename/folder-name argument can never be used to
// escape the directory it is placed into. Names like "volume..2.epub" or
// "notes...txt" that merely contain ".." are accepted.
bool isSafePathComponent(std::string_view name);
inline bool isSafePathComponent(const String& name) {
  return isSafePathComponent(std::string_view{name.c_str(), name.length()});
}

/**
 * Sanitize a filename/path component for FAT32 in a caller-provided buffer.
 * Replaces invalid path characters, spaces, and control characters with '-'.
 */
void sanitizePathComponentForFat32(const char* input, char* output, size_t maxLen);

}  // namespace FsHelpers

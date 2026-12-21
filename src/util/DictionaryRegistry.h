#pragma once

#include <cstddef>
#include <string>
#include <vector>

// One StarDict dictionary found under /dictionaries or /.dictionaries: a
// subfolder holding <stem>.idx plus <stem>.dict or <stem>.dict.dz.
struct DictionaryEntry {
  std::string name;  // folder path below /dictionaries (shown to the user, stored in settings)
  std::string stem;  // index basename without .idx
};

namespace DictionaryRegistry {

// Buffer size, in bytes with the terminator, for a dictionary folder name or
// index stem read from the SD card. SETTINGS.dictionaryName is the same size,
// so every folder the registry lists can be stored as the selected dictionary.
inline constexpr size_t MAX_NAME_BYTES = 128;

// Scan /dictionaries/*/ and /.dictionaries/*/ for dictionaries. Folders with
// multiple index stems are ambiguous and skipped. Result is sorted
// case-insensitively by name. Empty when a folder listing ended early (low
// heap): a partial list is never returned. With no list the settings show no
// dictionary row, so a save cannot clear the chosen dictionary.
void discover(std::vector<DictionaryEntry>& out);

// Resolve a folder name to its extensionless base path
// ("/dictionaries/<folder>/<stem>" or "/.dictionaries/<folder>/<stem>").
// Returns false if the folder holds no usable dictionary in either root.
bool resolveBasePath(const char* folderName, std::string& basePathOut);

// The folder a language's dictionaries live in below the dictionary root: the two-letter code
// ("en" for "en-GB" or "eng"), "jp" for Japanese, "yue" for Cantonese. Empty for no language.
std::string languageFolder(const std::string& language);

// Every dictionary for the book language, looked up together: `preferred` (the settings pick)
// first when it is one of them, then the rest in name order, at most `max`. A language with none
// gets `preferred` alone, as folderForLanguageOrFallback does. Empty when there is nothing to use.
void foldersForLanguage(const std::string& language, const char* preferred, size_t max,
                        std::vector<std::string>& foldersOut);

}  // namespace DictionaryRegistry

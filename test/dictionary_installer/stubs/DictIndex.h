#pragma once

#include <HalStorage.h>

#include <string>

// The folder choice of lib/Dict/DictIndex, over the fake card.
struct DictIndex {
  static inline std::string selected;
  static inline int releases = 0;
  static void releaseCaches() { releases++; }
  static void setLanguageFolder(const char* folder) { selected = folder; }
  static bool isInstalled(const char* folder) {
    const std::string dir = std::string("/dictionaries/") + folder;
    return Storage.exists((dir + "/vocab.idx").c_str()) && Storage.exists((dir + "/vocab.dat").c_str());
  }
  static const char* installedFolderFor(const char* folder) {
    return std::string(folder) != "yue" || isInstalled("yue") || !isInstalled("zh") ? folder : "zh";
  }
};

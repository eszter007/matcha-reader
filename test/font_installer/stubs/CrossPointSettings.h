#pragma once

#include <cstdio>

struct CrossPointSettings {
  enum class TextProfileId : int { Latin, Japanese, Count };
  struct TextProfile {
    char sdFontFamilyName[32] = "";
  };
  // Latin is the live fields (the real class keeps a held copy while a book swaps another profile in).
  TextProfile scriptProfiles[static_cast<int>(TextProfileId::Count) - 1]{};
  TextProfile textProfile(TextProfileId id) const {
    if (id != TextProfileId::Latin) return scriptProfiles[static_cast<int>(id) - 1];
    TextProfile p;
    snprintf(p.sdFontFamilyName, sizeof(p.sdFontFamilyName), "%s", sdFontFamilyName);
    return p;
  }
  void setTextProfile(TextProfileId id, const TextProfile& p) {
    if (id != TextProfileId::Latin) {
      scriptProfiles[static_cast<int>(id) - 1] = p;
      return;
    }
    snprintf(sdFontFamilyName, sizeof(sdFontFamilyName), "%s", p.sdFontFamilyName);
  }

  char sdFontFamilyName[32] = "";
  char uiFontFamilyName[32] = "";
  int saveCount = 0;
  bool saveToFile() {
    saveCount++;
    return true;
  }
};
inline CrossPointSettings testSettings;
#define SETTINGS testSettings

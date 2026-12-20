#pragma once

struct CrossPointSettings {
  char sdFontFamilyName[32] = "";
  void clearSdFontFamily() { sdFontFamilyName[0] = '\0'; }
};
inline CrossPointSettings testSettings;
#define SETTINGS testSettings

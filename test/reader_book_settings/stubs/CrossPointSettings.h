#pragma once

#include <cstdint>
#include <cstring>

// The reading settings and text profiles of the real class, which needs the firmware libraries.
// saveToFile() keeps what the settings file would hold: the Latin values while they are held.
struct CrossPointSettings {
  enum VERTICAL_MODE : uint8_t { VERTICAL_AUTOMATIC = 0, VERTICAL_ON = 1, VERTICAL_OFF = 2 };
  enum class TextProfileId : uint8_t { Latin, Japanese, TraditionalChinese, SimplifiedChinese, Korean, Count };
  struct TextProfile {
    uint8_t fontPointSize = 14;
    uint8_t lineSpacing = 2;
    uint8_t characterSpacing = 2;
    uint8_t wordSpacing = 100;
    uint8_t fontFamily = 0;
    char sdFontFamilyName[32] = "";
    uint8_t publisherFonts = 1;
    uint8_t lookupWordMarks = 0;
    uint8_t furigana = 1;
    uint8_t furiganaSize = 1;
    bool operator==(const TextProfile&) const = default;
  };

  uint8_t fontFamily = 0;
  char sdFontFamilyName[32] = "";
  uint8_t fontPointSize = 14;
  uint8_t lineSpacing = 2;
  uint8_t characterSpacing = 2;
  uint8_t wordSpacing = 100;
  uint8_t publisherFonts = 1;
  uint8_t lookupWordMarks = 0;
  uint8_t furigana = 1;
  uint8_t furiganaSize = 1;
  uint8_t screenMargin = 5;
  uint8_t bookCssMargins = 1;
  uint8_t paragraphAlignment = 0;
  uint8_t embeddedStyle = 1;
  uint8_t hyphenationEnabled = 0;
  uint8_t focusReadingEnabled = 0;
  uint8_t imageRendering = 0;
  uint8_t orientation = 0;
  uint8_t tategaki = VERTICAL_AUTOMATIC;
  uint8_t zhipai = VERTICAL_AUTOMATIC;
  uint8_t zhipaiSimplified = VERTICAL_AUTOMATIC;

  TextProfile scriptTextProfiles[static_cast<int>(TextProfileId::Count) - 1]{};
  TextProfile latinHeld{};
  bool latinIsHeld = false;

  int saves = 0;
  TextProfile savedLatin{};

  static CrossPointSettings& getInstance() {
    static CrossPointSettings settings;
    return settings;
  }
  static bool verticalFor(const uint8_t mode, const bool rightToLeft) {
    return mode == VERTICAL_ON || (mode != VERTICAL_OFF && rightToLeft);
  }

  TextProfile liveTextProfile() const {
    TextProfile p{fontPointSize, lineSpacing, characterSpacing, wordSpacing, fontFamily, {}};
    memcpy(p.sdFontFamilyName, sdFontFamilyName, sizeof(p.sdFontFamilyName));
    p.publisherFonts = publisherFonts;
    p.lookupWordMarks = lookupWordMarks;
    p.furigana = furigana;
    p.furiganaSize = furiganaSize;
    return p;
  }
  void setLiveTextProfile(const TextProfile& p) {
    fontPointSize = p.fontPointSize;
    lineSpacing = p.lineSpacing;
    characterSpacing = p.characterSpacing;
    wordSpacing = p.wordSpacing;
    fontFamily = p.fontFamily;
    memcpy(sdFontFamilyName, p.sdFontFamilyName, sizeof(sdFontFamilyName));
    publisherFonts = p.publisherFonts;
    lookupWordMarks = p.lookupWordMarks;
    furigana = p.furigana;
    furiganaSize = p.furiganaSize;
  }
  TextProfile textProfile(const TextProfileId id) const {
    if (id != TextProfileId::Latin) return scriptTextProfiles[static_cast<int>(id) - 1];
    return latinIsHeld ? latinHeld : liveTextProfile();
  }
  void setTextProfile(const TextProfileId id, const TextProfile& p) {
    scriptTextProfiles[static_cast<int>(id) - 1] = p;
  }
  void holdLatinTextProfile(const TextProfile& latin) {
    if (latinIsHeld) return;
    latinHeld = latin;
    latinIsHeld = true;
  }
  TextProfile releaseLatinTextProfile() {
    latinIsHeld = false;
    return latinHeld;
  }
  bool saveToFile() {
    ++saves;
    savedLatin = textProfile(TextProfileId::Latin);
    return true;
  }
};

#define SETTINGS CrossPointSettings::getInstance()

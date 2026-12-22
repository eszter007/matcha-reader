#include "ReaderBookSettings.h"

#include <Epub.h>
#include <Epub/RubySize.h>
#include <HalStorage.h>
#include <Logging.h>
#include <Memory.h>
#include <Print.h>
#include <Serialization.h>

#include <cstddef>
#include <cstring>

#include "FontInstaller.h"
#include "FuriganaProgressByte.h"
#include "util/TextProfiles.h"

namespace {
// Bump when Prefs gains/changes fields; stale files fall back to globals.
// v2: reader font size is a point size, not a size-enum slot (upstream 1.5.0). A v1 file's
// enum value would read as an absurdly small point size, so old per-book prefs are dropped.
// v3: adds publisherFonts at the end; a v2 file is still read.
constexpr uint8_t PREFS_VERSION = 3;
constexpr char PREFS_FILE[] = "/readerprefs.bin";

// language.bin beside progress.bin: [0] the user's Book Language choice, [1] the sniff result,
// [2] the sniff's version. Separate from progress.bin, whose layout other readers of it depend on.
// A sniff result from an older version is dropped so the book is judged again (it could not
// tell Cantonese); the user's own choice is kept.
constexpr uint8_t LANGUAGE_SNIFF_VERSION = 1;
constexpr char LANGUAGE_FILE[] = "/language.bin";

// FontInstaller::deleteFamily() clears the font settings, but not the copies held while a book is open.
// A card that does not read is no proof the font is gone.
void forgetDeletedFont(char* familyName) {
  if (familyName[0] != '\0' && FontInstaller::familyOnCard(familyName) == FontInstaller::OnCard::Missing) {
    familyName[0] = '\0';
  }
}

// Print sink for the language sniff: feeds the sample and stops the stream once it has enough.
class SniffSink : public Print {
 public:
  cjk::ScriptSniff sniff;
  size_t fed = 0;
  // A Latin chapter never reaches enough(): cap what one item costs instead of inflating it whole.
  static constexpr size_t kMaxBytesPerItem = 24 * 1024;
  size_t write(const uint8_t b) override { return write(&b, 1); }
  size_t write(const uint8_t* buffer, const size_t size) override {
    if (sniff.enough() || fed >= kMaxBytesPerItem) return 0;  // a short write ends the stream (allowEarlyStop)
    sniff.feed(buffer, size);
    fed += size;
    return size;
  }
};
}  // namespace

ReaderBookSettings::Prefs ReaderBookSettings::capturePrefs() {
  Prefs p;
  p.fontFamily = SETTINGS.fontFamily;
  strncpy(p.sdFontFamilyName, SETTINGS.sdFontFamilyName, sizeof(p.sdFontFamilyName) - 1);
  p.sdFontFamilyName[sizeof(p.sdFontFamilyName) - 1] = '\0';
  p.fontPointSize = SETTINGS.fontPointSize;
  p.lineSpacing = SETTINGS.lineSpacing;
  p.screenMargin = SETTINGS.screenMargin;
  p.bookCssMargins = SETTINGS.bookCssMargins;
  p.paragraphAlignment = SETTINGS.paragraphAlignment;
  p.embeddedStyle = SETTINGS.embeddedStyle;
  p.hyphenationEnabled = SETTINGS.hyphenationEnabled;
  p.focusReadingEnabled = SETTINGS.focusReadingEnabled;
  p.imageRendering = SETTINGS.imageRendering;
  p.orientation = SETTINGS.orientation;
  p.publisherFonts = SETTINGS.publisherFonts;
  return p;
}

void ReaderBookSettings::applyPrefs(const Prefs& prefs) {
  SETTINGS.fontFamily = prefs.fontFamily;
  strncpy(SETTINGS.sdFontFamilyName, prefs.sdFontFamilyName, sizeof(SETTINGS.sdFontFamilyName) - 1);
  SETTINGS.sdFontFamilyName[sizeof(SETTINGS.sdFontFamilyName) - 1] = '\0';
  SETTINGS.fontPointSize = prefs.fontPointSize;
  SETTINGS.lineSpacing = prefs.lineSpacing;
  SETTINGS.screenMargin = prefs.screenMargin;
  SETTINGS.bookCssMargins = prefs.bookCssMargins;
  SETTINGS.paragraphAlignment = prefs.paragraphAlignment;
  SETTINGS.embeddedStyle = prefs.embeddedStyle;
  SETTINGS.hyphenationEnabled = prefs.hyphenationEnabled;
  SETTINGS.focusReadingEnabled = prefs.focusReadingEnabled;
  SETTINGS.imageRendering = prefs.imageRendering;
  SETTINGS.orientation = prefs.orientation;
  if (prefs.publisherFonts != BOOK_FONT_UNSET) SETTINGS.publisherFonts = prefs.publisherFonts;
}

bool ReaderBookSettings::loadPrefs(const Epub& epub, Prefs& out) {
  const std::string path = epub.getCachePath() + PREFS_FILE;
  if (!Storage.exists(path.c_str())) return false;
  HalFile f;
  if (!Storage.openFileForRead("ERS", path, f)) return false;
  uint8_t version = 0;
  serialization::readPod(f, version);
  if (version != 2 && version != PREFS_VERSION) return false;
  Prefs p;
  p.publisherFonts = BOOK_FONT_UNSET;  // a v2 file does not say: the book follows its text profile
  static_assert(offsetof(Prefs, publisherFonts) + 1 == sizeof(Prefs));
  const size_t size = version == 2 ? offsetof(Prefs, publisherFonts) : sizeof(p);
  if (f.read(reinterpret_cast<uint8_t*>(&p), size) != static_cast<int>(size)) return false;
  out = p;
  return true;
}

void ReaderBookSettings::savePrefs(const Epub& epub, const Prefs& prefs) {
  const std::string path = epub.getCachePath() + PREFS_FILE;
  HalFile f;
  if (!Storage.openFileForWrite("ERS", path, f)) return;
  serialization::writePod(f, PREFS_VERSION);
  f.write(reinterpret_cast<const uint8_t*>(&prefs), sizeof(prefs));
}

void ReaderBookSettings::pinPrefs(const Epub& epub) {
  rightToLeftPages = epub.pageProgressionRtl();
  globalPrefs = capturePrefs();
  fontDeletionsOnOpen = FontInstaller::deletionCount();
  Prefs bookPrefs;
  prefsPinned = loadPrefs(epub, bookPrefs);
  fontPinned = prefsPinned && bookPrefs.publisherFonts != BOOK_FONT_UNSET;
  if (prefsPinned && !(bookPrefs == globalPrefs)) {
    LOG_DBG("ERS", "Applying per-book reader prefs");
    applyPrefs(bookPrefs);
  }
}

bool ReaderBookSettings::chooseTextProfile() {
  latinProfile = SETTINGS.liveTextProfile();
  latinProfile.fontPointSize = globalPrefs.fontPointSize;
  latinProfile.lineSpacing = globalPrefs.lineSpacing;
  latinProfile.fontFamily = globalPrefs.fontFamily;
  latinProfile.publisherFonts = globalPrefs.publisherFonts;
  memcpy(latinProfile.sdFontFamilyName, globalPrefs.sdFontFamilyName, sizeof(latinProfile.sdFontFamilyName));
  profileId = textprofile::forBook(bookScript, bookLanguage);
  if (!prefsPinned || fontPinned || SETTINGS.sdFontFamilyName[0] == '\0') return false;
  const bool latin = profileId == CrossPointSettings::TextProfileId::Latin;
  const CrossPointSettings::TextProfile profile = latin ? latinProfile : SETTINGS.textProfile(profileId);
  if (strcmp(SETTINGS.sdFontFamilyName, profile.sdFontFamilyName) == 0) return false;
  // A v2 book with a card font other than its profile's keeps that font.
  SETTINGS.publisherFonts = 0;
  fontPinned = true;
  return true;
}

bool ReaderBookSettings::applyTextProfile() {
  if (profileId == CrossPointSettings::TextProfileId::Latin) return false;
  CrossPointSettings::TextProfile profile = SETTINGS.textProfile(profileId);
  if (prefsPinned) {
    const auto pinned = SETTINGS.liveTextProfile();
    profile.fontPointSize = pinned.fontPointSize;
    profile.lineSpacing = pinned.lineSpacing;
    profile.fontFamily = pinned.fontFamily;
    if (fontPinned) profile.publisherFonts = pinned.publisherFonts;
    memcpy(profile.sdFontFamilyName, pinned.sdFontFamilyName, sizeof(profile.sdFontFamilyName));
  }
  SETTINGS.holdLatinTextProfile(latinProfile);
  SETTINGS.setLiveTextProfile(profile);
  return true;
}

void ReaderBookSettings::noteOpenTextProfile() { openProfile = SETTINGS.liveTextProfile(); }

// Whatever the reader changed while the book was open becomes its profile's value; values the
// book merely pinned for itself do not. The font stays the book's own: a profile's font is set in
// Settings.
void ReaderBookSettings::storeTextProfile() {
  const auto now = SETTINGS.liveTextProfile();
  const bool latin = profileId == CrossPointSettings::TextProfileId::Latin;
  CrossPointSettings::TextProfile profile = latin ? latinProfile : SETTINGS.textProfile(profileId);
  if (now.fontPointSize != openProfile.fontPointSize) profile.fontPointSize = now.fontPointSize;
  if (now.lineSpacing != openProfile.lineSpacing) profile.lineSpacing = now.lineSpacing;
  if (now.characterSpacing != openProfile.characterSpacing) profile.characterSpacing = now.characterSpacing;
  if (now.wordSpacing != openProfile.wordSpacing) profile.wordSpacing = now.wordSpacing;
  if (now.lookupWordMarks != openProfile.lookupWordMarks) profile.lookupWordMarks = now.lookupWordMarks;
  if (now.furigana != openProfile.furigana) profile.furigana = now.furigana;
  if (now.furiganaSize != openProfile.furiganaSize) profile.furiganaSize = now.furiganaSize;
  if (latin) {
    latinProfile = profile;
  } else {
    SETTINGS.setTextProfile(profileId, profile);
  }
}

bool ReaderBookSettings::restoreGlobals(const Epub& epub) {
  if (FontInstaller::deletionCount() != fontDeletionsOnOpen) {
    forgetDeletedFont(globalPrefs.sdFontFamilyName);
    forgetDeletedFont(latinProfile.sdFontFamilyName);
  }
  const Prefs current = capturePrefs();
  Prefs existing;
  if (!loadPrefs(epub, existing) || !(existing == current)) {
    savePrefs(epub, current);
  }
  storeTextProfile();
  if (current == globalPrefs && profileId == CrossPointSettings::TextProfileId::Latin) return false;
  applyPrefs(globalPrefs);
  SETTINGS.releaseLatinTextProfile();  // returns the held copy of latinProfile
  SETTINGS.setLiveTextProfile(latinProfile);
  // A settings screen or the orientation shortcut may have saved the book's values as the global ones.
  SETTINGS.saveToFile();
  return true;
}

void ReaderBookSettings::rememberTextProfile() {
  verticalModeBefore = profileVerticalMode();
  furiganaBefore = SETTINGS.furigana;
  furiganaSizeBefore = SETTINGS.furiganaSize;
  visitOpen = true;
}

bool ReaderBookSettings::followTextProfile() {
  if (!visitOpen) return false;
  visitOpen = false;
  const int8_t vertical = verticalChoice;
  const int8_t furigana = furiganaChoice;
  const int8_t size = furiganaSizeChoice;
  if (profileVerticalMode() != verticalModeBefore) verticalChoice = -1;
  if (SETTINGS.furigana != furiganaBefore) furiganaChoice = -1;
  if (SETTINGS.furiganaSize != furiganaSizeBefore) furiganaSizeChoice = -1;
  return verticalChoice != vertical || furiganaChoice != furigana || furiganaSizeChoice != size;
}

void ReaderBookSettings::loadLanguage(const Epub& epub) {
  languageChoice = cjk::LANG_AUTO;
  sniffedLanguage = 0;
  HalFile f;
  if (!Storage.openFileForRead("ERS", (epub.getCachePath() + LANGUAGE_FILE).c_str(), f)) return;
  uint8_t data[3] = {0, 0, 0};
  const int n = f.read(data, sizeof(data));
  if (n < 1) return;
  if (data[0] < cjk::LANGUAGE_CHOICE_COUNT) languageChoice = data[0];
  if (n < 3 || data[2] != LANGUAGE_SNIFF_VERSION) return;
  if (data[1] < cjk::LANGUAGE_CHOICE_COUNT || data[1] == SNIFFED_NONE) sniffedLanguage = data[1];
}

void ReaderBookSettings::saveLanguage(const Epub& epub) const {
  HalFile f;
  if (!Storage.openFileForWrite("ERS", (epub.getCachePath() + LANGUAGE_FILE).c_str(), f)) {
    LOG_ERR("ERS", "Cannot save language choice");
    return;
  }
  const uint8_t data[3] = {languageChoice, sniffedLanguage, LANGUAGE_SNIFF_VERSION};
  f.write(data, sizeof(data));
}

void ReaderBookSettings::sniffLanguage(const Epub& epub, const int spine) {
  if (languageChoice != cjk::LANG_AUTO || sniffedLanguage != 0) return;
  // The tag is enough -- unless it is Chinese without a script, where it is only a default, or
  // Hong Kong Chinese, which may be Cantonese.
  if (cjk::scriptForLanguage(epub.getLanguage()) != CjkScript::None && !cjk::isUnscriptedChinese(epub.getLanguage()) &&
      !cjk::isHongKongChinese(epub.getLanguage())) {
    return;
  }
  const int spineCount = epub.getSpineItemsCount();
  if (spine < 0 || spine >= spineCount) return;
  // The sink is ~50 bytes; the stream reads an item in 1KB chunks and stops after a few hundred
  // CJK characters or 24 KB. Up to three items are read, each judged on its own: an English
  // copyright page ahead of the first chapter must not outvote the chapter, and a cover page
  // with no text decides nothing. The first CJK verdict wins; Latin is settled only when every
  // item that held text was Latin and at least one did. Nothing is written down otherwise (a
  // failed read, a book of images), so the next open looks again.
  auto sink = makeUniqueNoThrow<SniffSink>();
  if (!sink) return;
  constexpr uint32_t kTextEnoughToJudge = 300;  // letters and CJK characters
  CjkScript found = CjkScript::None;
  int itemsWithText = 0;
  int latinItems = 0;
  for (int item = spine; item < spineCount && item < spine + 3; item++) {
    sink->sniff = cjk::ScriptSniff{};
    sink->fed = 0;
    epub.readItemContentsToStream(epub.getSpineItem(item).href, *sink, 1024, /*allowEarlyStop=*/true);
    const cjk::ScriptSniff& sn = sink->sniff;
    found = sn.verdict();
    if (found != CjkScript::None) break;
    if (sn.han + sn.kana + sn.latin >= kTextEnoughToJudge) {
      itemsWithText++;
      latinItems++;
    }
  }
  const cjk::ScriptSniff& sn = sink->sniff;
  const bool judged = found != CjkScript::None || (latinItems > 0 && latinItems == itemsWithText);
  switch (found) {
    case CjkScript::Japanese:
      sniffedLanguage = cjk::LANG_JA;
      break;
    case CjkScript::SimplifiedChinese:
      // Cantonese particles decide it before the script does: a short sample may hold none of
      // the traditional-only characters the script count looks for.
      sniffedLanguage = sn.isCantonese() ? cjk::LANG_YUE : cjk::LANG_ZH_HANS;
      break;
    case CjkScript::TraditionalChinese:
      sniffedLanguage = sn.isCantonese() ? cjk::LANG_YUE : cjk::LANG_ZH_HANT;
      break;
    default:
      sniffedLanguage = SNIFFED_NONE;
      break;
  }
  LOG_INF("ERS", "Language sniff: tag '%s' -> %u (han %u kana %u latin %u%s)", epub.getLanguage().c_str(),
          sniffedLanguage, sn.han, sn.kana, sn.latin, judged ? "" : ", not saved");
  if (judged) saveLanguage(epub);
}

bool ReaderBookSettings::isNewLanguage(const int8_t choice) const {
  return choice >= 0 && choice < cjk::LANGUAGE_CHOICE_COUNT && choice != static_cast<int8_t>(languageChoice);
}

void ReaderBookSettings::chooseLanguage(const Epub& epub, const int8_t choice) {
  languageChoice = static_cast<uint8_t>(choice);
  saveLanguage(epub);
}

std::string ReaderBookSettings::effectiveLanguage(const Epub& epub) const {
  if (const char* forced = cjk::languageTagForChoice(languageChoice)) return forced;
  const std::string& tag = epub.getLanguage();
  if (cjk::isUnscriptedChinese(tag)) {
    // Plain "zh": the text decides between the two scripts; anything else it found (a page of
    // English front matter) leaves the tag's own default standing.
    return sniffedLanguage == cjk::LANG_ZH_HANT || sniffedLanguage == cjk::LANG_YUE
               ? cjk::languageTagForChoice(sniffedLanguage)
               : tag;
  }
  if (cjk::isHongKongChinese(tag) && sniffedLanguage == cjk::LANG_YUE) return "yue";
  if (cjk::scriptForLanguage(tag) != CjkScript::None) return tag;
  if (const char* sniffed = cjk::languageTagForChoice(sniffedLanguage)) return sniffed;
  return tag;
}

void ReaderBookSettings::settleLanguage(const Epub& epub) {
  bookLanguage = effectiveLanguage(epub);
  bookScript = cjk::scriptForLanguage(bookLanguage);
  if (verticalChoice == 1 && !isCjk()) {
    LOG_INF("ERS", "Clearing forced-vertical flag on a non-CJK book");
    verticalChoice = -1;
  }
}

CjkScript ReaderBookSettings::fontScript() const {
  if (isCjk()) return bookScript;
  return verticalChoice == 1 ? CjkScript::Japanese : CjkScript::None;
}

void ReaderBookSettings::loadChoices(const uint8_t verticalByte, const uint8_t furiganaByte) {
  verticalChoice = static_cast<int8_t>(verticalByte);
  EpubReaderUtils::unpackFurigana(furiganaByte, furiganaChoice, furiganaSizeChoice);
}

int8_t ReaderBookSettings::furiganaByte() const {
  return EpubReaderUtils::packFurigana(furiganaChoice, furiganaSizeChoice);
}

bool ReaderBookSettings::useVerticalText() const {
  // Vertical (tategaki) is a CJK typesetting mode: it stacks characters in
  // columns and breaks per-character, so a Latin book laid out this way loses its
  // word spaces and is unreadable. Never apply it to a non-CJK book, not even
  // with the per-book override forced on -- that override is persisted in
  // progress.bin, so once set it would follow the book forever.
  if (!isCjk()) return false;
  if (verticalChoice == 0) return false;
  if (verticalChoice == 1) return true;
  // No per-book choice: Tategaki (Japanese) or the Zhipai setting of the book's Chinese script
  // decides. Automatic opens a spine declared right-to-left (Japanese novels; Taiwanese novels from
  // Readmoo, Kobo, Books.com.tw) in columns, anything else horizontal.
  return profileVerticalText();
}

bool ReaderBookSettings::setVerticalText(const int8_t on) {
  if (!isNewVerticalText(on)) return false;
  // Choosing what the global setting would pick clears the book's own choice, so a toggle and
  // back returns the book to Automatic.
  const bool matchesGlobal = isCjk() && on == (profileVerticalText() ? 1 : 0);
  verticalChoice = matchesGlobal ? int8_t{-1} : on;
  return true;
}

uint8_t ReaderBookSettings::profileVerticalMode() const {
  return isJapanese()                                 ? SETTINGS.tategaki
         : bookScript == CjkScript::SimplifiedChinese ? SETTINGS.zhipaiSimplified
                                                      : SETTINGS.zhipai;
}

bool ReaderBookSettings::profileVerticalText() const {
  return CrossPointSettings::verticalFor(profileVerticalMode(), rightToLeftPages);
}

bool ReaderBookSettings::useFurigana() const {
  if (furiganaChoice == 0) return false;
  if (furiganaChoice == 1) return true;
  return SETTINGS.furigana != 0;
}

void ReaderBookSettings::setFurigana(const int8_t on) {
  if (isNewFurigana(on)) furiganaChoice = on;
}

uint8_t ReaderBookSettings::furiganaSize() const {
  const int size = furiganaSizeChoice >= 0 ? furiganaSizeChoice : SETTINGS.furiganaSize;
  return size < ruby::SIZE_COUNT ? static_cast<uint8_t>(size) : ruby::DEFAULT_SIZE;
}

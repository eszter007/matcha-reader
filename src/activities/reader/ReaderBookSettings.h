#pragma once

#include <cstdint>
#include <string>

#include "CrossPointSettings.h"
#include "util/CjkScript.h"

class Epub;

// How the open book is read: the reading settings pinned to it, the text profile of its script, its
// language, and its own choice of vertical text and furigana.
//
// While a book is open the live fields of SETTINGS hold the book's values, and the global ones wait
// here. Order on open: pinPrefs(), loadChoices(), loadLanguage(), sniffLanguage(), settleLanguage(),
// then the text profile steps. restoreGlobals() ends it, once per open book.
//
// The loop task makes every change. The render task reads the script, vertical text and furigana with
// the render lock held. This class takes no lock: a caller that changes one of those values while the
// book is on screen takes it.
class ReaderBookSettings {
 public:
  // Remembers the global reading settings and puts the ones saved with the book (readerprefs.bin) into
  // SETTINGS. Also notes the page direction, which automatic vertical text follows. Runs before
  // orientation and any font use.
  void pinPrefs(const Epub& epub);

  // Text profile, in three steps because fonts are reloaded in between.
  // 1. Picks the profile of the book's script. True when the publisher fonts must be synced.
  bool chooseTextProfile();
  // 2. Puts a profile other than Latin into SETTINGS, keeping what the book pinned for itself. True when
  //    the reader font must be loaded and the publisher fonts synced.
  bool applyTextProfile();
  // 3. Notes the values the book opened with. Runs after the font load, which can change them.
  void noteOpenTextProfile();
  CrossPointSettings::TextProfileId textProfile() const { return profileId; }

  // Saves the reading settings with the book, stores what changed in its text profile, and puts the global
  // settings back. True when SETTINGS changed (and was saved): the reader font must be loaded again.
  bool restoreGlobals(const Epub& epub);

  // Around Text Settings: a vertical text or furigana value changed there applies to this book too, so
  // the book's own choice for that value is dropped. followTextProfile() ends an open visit and returns
  // whether a choice was dropped.
  void rememberTextProfile();
  bool textProfileVisitOpen() const { return visitOpen; }
  bool followTextProfile();

  // The book's language: its own choice, else the EPUB tag when it names a CJK language, else what the
  // text showed, else the tag as written (possibly empty). Known after settleLanguage().
  const std::string& language() const { return bookLanguage; }
  // cjk::LanguageChoice; LANG_AUTO follows the tag or the text.
  uint8_t ownLanguage() const { return languageChoice; }
  void loadLanguage(const Epub& epub);
  // Decides a tagless or mis-tagged book's language from its text, once per book, reading from `spine` on.
  void sniffLanguage(const Epub& epub, int spine);
  bool isNewLanguage(int8_t choice) const;
  // Sets and saves the book's own language. settleLanguage() makes it take effect.
  void chooseLanguage(const Epub& epub, int8_t choice);
  // Recomputes the language and script. A book that is not CJK loses a forced vertical text, so the menu
  // shows what is in effect and the next save writes it.
  void settleLanguage(const Epub& epub);

  // None for every language that is not Japanese or Chinese.
  CjkScript script() const { return bookScript; }
  bool isJapanese() const { return bookScript == CjkScript::Japanese; }
  bool isChinese() const { return cjk::isChinese(bookScript); }
  // Contiguous CJK text: scan-based word lookup, the vertical layout engine and a CJK companion font.
  bool isCjk() const { return bookScript != CjkScript::None; }
  // A CJK book, or one with vertical text forced on. Such a book must keep the control that turns it off.
  bool mayBeVertical() const { return isCjk() || verticalChoice == 1; }
  // What the page is set in: the book's script, or Japanese when vertical text is forced on a book with
  // no CJK language.
  CjkScript fontScript() const;

  // The bytes of progress.bin that hold the book's own choices.
  void loadChoices(uint8_t verticalByte, uint8_t furiganaByte);
  int8_t verticalByte() const { return verticalChoice; }
  int8_t furiganaByte() const;
  // 0/1, or -1 when the book follows its text profile.
  int8_t ownFurigana() const { return furiganaChoice; }

  bool useVerticalText() const;
  // `on` as 0/1; below 0 means no choice.
  bool isNewVerticalText(const int8_t on) const { return on >= 0 && on != (useVerticalText() ? 1 : 0); }
  // True when the choice was taken: the layout and the companion font must follow.
  bool setVerticalText(int8_t on);

  bool useFurigana() const;
  bool isNewFurigana(const int8_t on) const { return on >= 0 && on != (useFurigana() ? 1 : 0); }
  void setFurigana(int8_t on);
  // The Furigana Size index in effect: the book's own, else the text profile's.
  uint8_t furiganaSize() const;
  void setFuriganaSize(const int index) { furiganaSizeChoice = static_cast<int8_t>(index); }

 private:
  static constexpr uint8_t BOOK_FONT_UNSET = 0xFF;
  // Written to readerprefs.bin as it is in memory. A change needs a new PREFS_VERSION.
  struct Prefs {
    uint8_t fontFamily = 0;
    char sdFontFamilyName[32] = {};
    uint8_t fontPointSize = 0;
    uint8_t lineSpacing = 0;
    uint8_t screenMargin = 0;
    uint8_t bookCssMargins = 0;
    uint8_t paragraphAlignment = 0;
    uint8_t embeddedStyle = 0;
    uint8_t hyphenationEnabled = 0;
    uint8_t focusReadingEnabled = 0;
    uint8_t imageRendering = 0;
    uint8_t orientation = 0;
    // Last: a v2 file is this struct without it, and loads as BOOK_FONT_UNSET.
    uint8_t publisherFonts = 1;
    bool operator==(const Prefs&) const = default;
  };
  static Prefs capturePrefs();
  static void applyPrefs(const Prefs& prefs);
  static bool loadPrefs(const Epub& epub, Prefs& out);
  static void savePrefs(const Epub& epub, const Prefs& prefs);

  void storeTextProfile();
  std::string effectiveLanguage(const Epub& epub) const;
  void saveLanguage(const Epub& epub) const;
  // The vertical text setting of the book's script (Tategaki or Zhipai), and what it picks for this book.
  uint8_t profileVerticalMode() const;
  bool profileVerticalText() const;

  Prefs globalPrefs;
  // FontInstaller::deletionCount() on open: the font names held here may name a family deleted since.
  uint32_t fontDeletionsOnOpen = 0;
  bool prefsPinned = false;
  bool fontPinned = false;  // the book's prefs say whether it uses Publisher Font
  CrossPointSettings::TextProfileId profileId = CrossPointSettings::TextProfileId::Latin;
  // The Latin profile as it was on open, and the values the book opened with: on close only what the
  // reader changed goes back into the book's profile.
  CrossPointSettings::TextProfile latinProfile{};
  CrossPointSettings::TextProfile openProfile{};

  // The values when Text Settings opened.
  uint8_t verticalModeBefore = 0;
  uint8_t furiganaBefore = 1;
  uint8_t furiganaSizeBefore = 1;
  bool visitOpen = false;

  uint8_t languageChoice = cjk::LANG_AUTO;
  // 0 = not sniffed yet, a cjk::LanguageChoice, or SNIFFED_NONE for a Latin book.
  uint8_t sniffedLanguage = 0;
  static constexpr uint8_t SNIFFED_NONE = 0xFF;
  std::string bookLanguage;
  CjkScript bookScript = CjkScript::None;
  bool rightToLeftPages = false;

  // The book's own choices; -1 follows the text profile.
  int8_t verticalChoice = -1;
  int8_t furiganaChoice = -1;
  int8_t furiganaSizeChoice = -1;
};

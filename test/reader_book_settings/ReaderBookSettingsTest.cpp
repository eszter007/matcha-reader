#include <Epub.h>
#include <HalStorage.h>
#include <gtest/gtest.h>

#include <string>
#include <vector>

#include "CrossPointSettings.h"
#include "FontInstaller.h"
#include "ReaderBookSettings.h"

namespace {

using Id = CrossPointSettings::TextProfileId;
using Bytes = std::vector<uint8_t>;
constexpr char PREFS[] = "/cache/readerprefs.bin";
constexpr char LANGUAGE[] = "/cache/language.bin";

void setFont(const char* name) { strncpy(SETTINGS.sdFontFamilyName, name, sizeof(SETTINGS.sdFontFamilyName) - 1); }

// What FontInstaller::deleteFamily() does to the card and the settings.
void deleteFamily(const char* name) {
  fake_fonts::onCard.erase(name);
  fake_fonts::deletions++;
  if (strcmp(SETTINGS.sdFontFamilyName, name) == 0) SETTINGS.sdFontFamilyName[0] = '\0';
  if (strcmp(SETTINGS.latinHeld.sdFontFamilyName, name) == 0) SETTINGS.latinHeld.sdFontFamilyName[0] = '\0';
  for (auto& profile : SETTINGS.scriptTextProfiles) {
    if (strcmp(profile.sdFontFamilyName, name) == 0) profile.sdFontFamilyName[0] = '\0';
  }
}

std::string repeated(const std::string& text, const int times) {
  std::string out;
  for (int i = 0; i < times; i++) out += text;
  return out;
}

class ReaderBookSettingsTest : public testing::Test {
 protected:
  void SetUp() override {
    fake::reset();
    SETTINGS = CrossPointSettings{};
    fake_fonts::onCard = {"Lora", "Inter"};
    fake_fonts::deletions = 0;
    fake_fonts::cardReads = true;
  }

  // The reader's open sequence. `afterFontLoad` stands for a font load that changes a setting.
  static void open(ReaderBookSettings& book, const Epub& epub, void (*afterFontLoad)() = nullptr) {
    book.pinPrefs(epub);
    book.loadLanguage(epub);
    book.sniffLanguage(epub, 0);
    book.settleLanguage(epub);
    book.chooseTextProfile();
    if (book.applyTextProfile() && afterFontLoad) afterFontLoad();
    book.noteOpenTextProfile();
  }

  static Bytes bytes(const char* path) { return fake::files.count(path) ? fake::files[path]->bytes : Bytes{}; }

  static Epub latinBook() {
    Epub epub;
    epub.language = "en";
    epub.chapters = {repeated("<p>Plain English text.</p>", 40)};
    return epub;
  }
  static Epub japaneseBook() {
    Epub epub;
    epub.language = "ja";
    epub.rightToLeft = true;
    return epub;
  }
};

TEST_F(ReaderBookSettingsTest, PrefsFileKeepsItsFormat) {
  setFont("Lora");
  SETTINGS.fontFamily = 1;
  SETTINGS.fontPointSize = 16;
  SETTINGS.lineSpacing = 3;
  SETTINGS.screenMargin = 10;
  SETTINGS.bookCssMargins = 1;
  SETTINGS.paragraphAlignment = 2;
  SETTINGS.embeddedStyle = 1;
  SETTINGS.hyphenationEnabled = 1;
  SETTINGS.focusReadingEnabled = 0;
  SETTINGS.imageRendering = 2;
  SETTINGS.orientation = 3;
  SETTINGS.publisherFonts = 0;
  const Epub epub = latinBook();
  ReaderBookSettings book;
  open(book, epub);
  EXPECT_FALSE(book.restoreGlobals(epub));

  Bytes expected = {3, 1, 'L', 'o', 'r', 'a'};
  expected.resize(2 + 32);
  for (const uint8_t value : {16, 3, 10, 1, 2, 1, 1, 0, 2, 3, 0}) expected.push_back(value);
  EXPECT_EQ(bytes(PREFS), expected);
  EXPECT_EQ(SETTINGS.saves, 0);
}

TEST_F(ReaderBookSettingsTest, UnchangedPrefsAreNotWrittenAgain) {
  const Epub epub = latinBook();
  for (int i = 0; i < 2; i++) {
    ReaderBookSettings book;
    open(book, epub);
    book.restoreGlobals(epub);
  }
  EXPECT_EQ(fake::writesByPath[std::string(PREFS) + ".tmp"], 2u);  // version and settings, once
  EXPECT_EQ(fake::writesByPath[PREFS], 0u);
}

TEST_F(ReaderBookSettingsTest, LatinBookKeepsItsChangesAndGlobalsComeBack) {
  const Epub epub = latinBook();
  ReaderBookSettings first;
  open(first, epub);
  SETTINGS.screenMargin = 30;
  SETTINGS.hyphenationEnabled = 1;
  SETTINGS.orientation = 1;
  EXPECT_TRUE(first.restoreGlobals(epub));
  EXPECT_EQ(SETTINGS.screenMargin, 5);
  EXPECT_EQ(SETTINGS.hyphenationEnabled, 0);
  EXPECT_EQ(SETTINGS.orientation, 0);
  EXPECT_EQ(SETTINGS.saves, 1);

  ReaderBookSettings again;
  open(again, epub);
  EXPECT_EQ(SETTINGS.screenMargin, 30);
  EXPECT_EQ(SETTINGS.hyphenationEnabled, 1);
  EXPECT_EQ(SETTINGS.orientation, 1);
}

TEST_F(ReaderBookSettingsTest, OnlyChangedTextValuesReachTheProfile) {
  SETTINGS.scriptTextProfiles[0].fontPointSize = 18;
  SETTINGS.scriptTextProfiles[0].lineSpacing = 4;
  const Epub epub = japaneseBook();
  ReaderBookSettings first;
  open(first, epub);
  EXPECT_EQ(first.textProfile(), Id::Japanese);
  EXPECT_EQ(SETTINGS.fontPointSize, 18);
  EXPECT_EQ(SETTINGS.textProfile(Id::Latin).fontPointSize, 14);
  SETTINGS.fontPointSize = 20;
  SETTINGS.saveToFile();  // a settings screen saves while the book is open
  EXPECT_EQ(SETTINGS.savedLatin.fontPointSize, 14);
  EXPECT_TRUE(first.restoreGlobals(epub));
  EXPECT_EQ(SETTINGS.fontPointSize, 14);
  EXPECT_FALSE(SETTINGS.latinIsHeld);
  EXPECT_EQ(SETTINGS.textProfile(Id::Japanese).fontPointSize, 20);

  // The profile moves on; the book keeps the size it pinned and does not write it back.
  SETTINGS.scriptTextProfiles[0].fontPointSize = 12;
  ReaderBookSettings again;
  open(again, epub);
  EXPECT_EQ(SETTINGS.fontPointSize, 20);
  EXPECT_TRUE(again.restoreGlobals(epub));
  EXPECT_EQ(SETTINGS.textProfile(Id::Japanese).fontPointSize, 12);
  EXPECT_EQ(SETTINGS.fontPointSize, 14);
  EXPECT_EQ(SETTINGS.savedLatin.fontPointSize, 14);
}

TEST_F(ReaderBookSettingsTest, ASizeSnappedByTheFontLoadIsNotAReaderChange) {
  SETTINGS.scriptTextProfiles[0].fontPointSize = 17;
  const Epub epub = japaneseBook();
  ReaderBookSettings book;
  open(book, epub, [] { SETTINGS.fontPointSize = 16; });
  book.restoreGlobals(epub);
  EXPECT_EQ(SETTINGS.textProfile(Id::Japanese).fontPointSize, 17);
}

TEST_F(ReaderBookSettingsTest, Version2PrefsFollowTheProfileUnlessTheFontDiffers) {
  Bytes v2 = {2, 0, 'L', 'o', 'r', 'a'};
  v2.resize(2 + 32);
  for (const uint8_t value : {16, 3, 10, 1, 2, 1, 1, 0, 2, 3}) v2.push_back(value);
  const Epub epub = latinBook();

  fake::add(PREFS, std::string(v2.begin(), v2.end()));
  ReaderBookSettings otherFont;
  otherFont.pinPrefs(epub);
  otherFont.settleLanguage(epub);
  EXPECT_EQ(SETTINGS.publisherFonts, 1);
  EXPECT_TRUE(otherFont.chooseTextProfile());
  EXPECT_EQ(SETTINGS.publisherFonts, 0);
  EXPECT_EQ(SETTINGS.fontPointSize, 16);

  SETTINGS = CrossPointSettings{};
  setFont("Lora");
  ReaderBookSettings sameFont;
  sameFont.pinPrefs(epub);
  sameFont.settleLanguage(epub);
  EXPECT_FALSE(sameFont.chooseTextProfile());
  EXPECT_EQ(SETTINGS.publisherFonts, 1);
}

TEST_F(ReaderBookSettingsTest, UnreadablePrefsLeaveTheGlobals) {
  const Epub epub = latinBook();
  for (const std::string& file : {std::string("\x01") + std::string(44, '\x09'), std::string("\x03\x09\x09")}) {
    fake::add(PREFS, file);
    ReaderBookSettings book;
    open(book, epub);
    EXPECT_EQ(SETTINGS.liveTextProfile(), CrossPointSettings::TextProfile{});
    EXPECT_EQ(SETTINGS.screenMargin, 5);
  }
}

TEST_F(ReaderBookSettingsTest, AFontDeletedWhileTheBookIsOpenDoesNotComeBack) {
  const Epub latin = latinBook();
  const Epub japanese = japaneseBook();
  for (const bool pinnedFont : {false, true}) {
    for (const Epub* epub : {&latin, &japanese}) {
      SCOPED_TRACE(std::string(epub->language) + (pinnedFont ? " pinned" : ""));
      fake::reset();
      SETTINGS = CrossPointSettings{};
      setFont("Lora");
      fake_fonts::onCard = {"Lora", "Inter"};
      if (pinnedFont) {
        ReaderBookSettings first;
        open(first, *epub);
        setFont("Inter");
        first.restoreGlobals(*epub);
      }
      ReaderBookSettings book;
      open(book, *epub);
      deleteFamily("Lora");
      book.restoreGlobals(*epub);
      EXPECT_STREQ(SETTINGS.sdFontFamilyName, "");
      EXPECT_STREQ(SETTINGS.textProfile(Id::Latin).sdFontFamilyName, "");
    }
  }
}

TEST_F(ReaderBookSettingsTest, AFontIsKeptWhenTheCardDoesNotReadAfterADeletion) {
  setFont("Inter");
  const Epub epub = latinBook();
  ReaderBookSettings book;
  open(book, epub);
  deleteFamily("Lora");  // another font, deleted while the book is open
  fake_fonts::onCard.clear();
  fake_fonts::cardReads = false;  // an SD error while the book closes
  book.restoreGlobals(epub);
  EXPECT_STREQ(SETTINGS.sdFontFamilyName, "Inter");
  EXPECT_STREQ(SETTINGS.textProfile(Id::Latin).sdFontFamilyName, "Inter");
}

TEST_F(ReaderBookSettingsTest, AMissingFontIsKeptWhenNothingWasDeleted) {
  setFont("Lora");
  fake_fonts::onCard.clear();  // the card did not answer
  fake_fonts::cardReads = false;
  const Epub epub = japaneseBook();
  ReaderBookSettings book;
  open(book, epub);
  book.restoreGlobals(epub);
  EXPECT_STREQ(SETTINGS.sdFontFamilyName, "Lora");
}

TEST_F(ReaderBookSettingsTest, VerticalChoiceThatMatchesTheSettingIsCleared) {
  const Epub epub = japaneseBook();
  ReaderBookSettings book;
  open(book, epub);
  EXPECT_TRUE(book.useVerticalText());  // automatic, pages run right to left
  EXPECT_FALSE(book.setVerticalText(1));
  EXPECT_FALSE(book.setVerticalText(-1));
  EXPECT_FALSE(book.isNewVerticalText(1));
  EXPECT_FALSE(book.isNewVerticalText(-1));
  EXPECT_TRUE(book.isNewVerticalText(0));
  EXPECT_TRUE(book.setVerticalText(0));
  EXPECT_EQ(book.verticalByte(), 0);
  EXPECT_FALSE(book.useVerticalText());
  EXPECT_TRUE(book.setVerticalText(1));
  EXPECT_EQ(book.verticalByte(), -1);
}

TEST_F(ReaderBookSettingsTest, AStoredChoiceSurvivesTheOpen) {
  const Epub epub = japaneseBook();
  ReaderBookSettings book;
  book.loadChoices(0, 0xFF);
  open(book, epub);
  EXPECT_FALSE(book.useVerticalText());  // the right-to-left book would open vertical on its own
  EXPECT_EQ(book.verticalByte(), 0);
  EXPECT_FALSE(book.followTextProfile());  // no Text Settings visit open
  EXPECT_EQ(book.verticalByte(), 0);
}

TEST_F(ReaderBookSettingsTest, ForcedVerticalTextNeverStaysOnALatinBook) {
  const Epub epub = latinBook();
  ReaderBookSettings book;
  book.loadChoices(1, 0xFF);
  EXPECT_FALSE(book.useVerticalText());
  EXPECT_TRUE(book.mayBeVertical());
  EXPECT_EQ(book.fontScript(), CjkScript::Japanese);
  book.settleLanguage(epub);
  EXPECT_EQ(book.verticalByte(), -1);
  EXPECT_FALSE(book.mayBeVertical());
  EXPECT_EQ(book.fontScript(), CjkScript::None);
}

TEST_F(ReaderBookSettingsTest, FuriganaChoiceAndSizeShareAByte) {
  const Epub epub = japaneseBook();
  ReaderBookSettings book;
  open(book, epub);
  EXPECT_FALSE(book.isNewFurigana(1));
  EXPECT_FALSE(book.isNewFurigana(-1));
  EXPECT_TRUE(book.isNewFurigana(0));
  book.setFurigana(1);  // already on: no choice of its own
  EXPECT_EQ(static_cast<uint8_t>(book.furiganaByte()), 0xFF);
  book.setFurigana(0);
  book.setFuriganaSize(2);
  ReaderBookSettings again;
  again.loadChoices(static_cast<uint8_t>(book.verticalByte()), static_cast<uint8_t>(book.furiganaByte()));
  EXPECT_FALSE(again.useFurigana());
  EXPECT_EQ(again.furiganaSize(), 2);
  EXPECT_EQ(again.ownFurigana(), 0);
}

TEST_F(ReaderBookSettingsTest, TextSettingsVisitDropsOnlyWhatChangedThere) {
  const Epub epub = japaneseBook();
  ReaderBookSettings book;
  open(book, epub);
  book.setVerticalText(0);
  book.setFurigana(0);
  book.setFuriganaSize(2);

  book.rememberTextProfile();
  EXPECT_TRUE(book.textProfileVisitOpen());
  EXPECT_FALSE(book.followTextProfile());
  EXPECT_FALSE(book.textProfileVisitOpen());

  book.rememberTextProfile();
  SETTINGS.zhipai = CrossPointSettings::VERTICAL_ON;  // not this book's script
  SETTINGS.furiganaSize = 3;
  EXPECT_TRUE(book.followTextProfile());
  EXPECT_FALSE(book.useVerticalText());
  EXPECT_FALSE(book.useFurigana());
  EXPECT_EQ(book.furiganaSize(), 3);

  book.rememberTextProfile();
  SETTINGS.tategaki = CrossPointSettings::VERTICAL_ON;
  EXPECT_TRUE(book.followTextProfile());
  EXPECT_TRUE(book.useVerticalText());
}

TEST_F(ReaderBookSettingsTest, MistaggedBookIsReadInTheLanguageOfItsText) {
  Epub epub;
  epub.language = "en";
  epub.chapters = {"<p>Cover</p>", repeated("<p>これは日本語の文章です。</p>", 10)};
  ReaderBookSettings book;
  open(book, epub);
  EXPECT_EQ(book.language(), "ja");
  EXPECT_TRUE(book.isJapanese());
  EXPECT_EQ(book.textProfile(), Id::Japanese);
  EXPECT_EQ(bytes(LANGUAGE), (Bytes{0, cjk::LANG_JA, 1}));

  const int read = epub.itemsRead;
  ReaderBookSettings again;
  again.loadLanguage(epub);
  again.sniffLanguage(epub, 0);
  again.settleLanguage(epub);
  EXPECT_EQ(epub.itemsRead, read);
  EXPECT_EQ(again.language(), "ja");
}

TEST_F(ReaderBookSettingsTest, OnlyABookWithTextIsSettledAsLatin) {
  Epub images;
  images.language = "en";
  images.chapters = {"<p>1</p>", "<p>2</p>"};
  ReaderBookSettings unsure;
  unsure.sniffLanguage(images, 0);
  EXPECT_FALSE(fake::files.count(LANGUAGE));

  ReaderBookSettings latin;
  latin.sniffLanguage(latinBook(), 0);
  EXPECT_EQ(bytes(LANGUAGE), (Bytes{0, 0xFF, 1}));
}

TEST_F(ReaderBookSettingsTest, OwnLanguageBeatsTagAndKeepsTheSniffResult) {
  Epub epub = latinBook();
  fake::add(LANGUAGE, std::string("\x00\xFF\x01", 3));
  ReaderBookSettings book;
  open(book, epub);
  EXPECT_FALSE(book.isNewLanguage(cjk::LANG_AUTO));
  EXPECT_FALSE(book.isNewLanguage(-1));
  EXPECT_FALSE(book.isNewLanguage(cjk::LANGUAGE_CHOICE_COUNT));
  ASSERT_TRUE(book.isNewLanguage(cjk::LANG_ZH_HANT));
  book.chooseLanguage(epub, cjk::LANG_ZH_HANT);
  EXPECT_EQ(book.script(), CjkScript::None);  // until settled
  book.settleLanguage(epub);
  EXPECT_EQ(book.language(), "zh-Hant");
  EXPECT_TRUE(book.isChinese());
  EXPECT_EQ(bytes(LANGUAGE), (Bytes{cjk::LANG_ZH_HANT, 0xFF, 1}));
}

void failSaveOf(const std::string& path, const int how) {
  if (how == 0) fake::failWritePath = path + ".tmp";
  if (how == 1) fake::failClosePath = path + ".tmp";
  if (how == 2) fake::failRenameFrom = path + ".tmp";
}

TEST_F(ReaderBookSettingsTest, AFailedSaveKeepsTheOldFiles) {
  const Epub epub = latinBook();
  {
    ReaderBookSettings book;
    open(book, epub);
    book.chooseLanguage(epub, cjk::LANG_ZH_HANT);
    book.restoreGlobals(epub);
  }
  const Bytes prefs = bytes(PREFS);
  const Bytes language = bytes(LANGUAGE);
  ASSERT_FALSE(prefs.empty());
  ASSERT_FALSE(language.empty());
  for (int how = 0; how < 3; how++) {
    SETTINGS = CrossPointSettings{};
    ReaderBookSettings book;
    open(book, epub);
    failSaveOf(LANGUAGE, how);
    book.chooseLanguage(epub, cjk::LANG_JA);
    failSaveOf(PREFS, how);
    SETTINGS.screenMargin = 33;
    book.restoreGlobals(epub);
    EXPECT_EQ(bytes(PREFS), prefs) << how;
    EXPECT_EQ(bytes(LANGUAGE), language) << how;
    for (const std::string path : {PREFS, LANGUAGE}) {
      EXPECT_FALSE(fake::files.count(path + ".tmp")) << how;
      EXPECT_FALSE(fake::files.count(path + ".bak")) << how;
    }
    fake::failRenameFrom.clear();
  }
}

// Power lost between the two renames of a save: only the backup and the finished temp file are there.
TEST_F(ReaderBookSettingsTest, APowerCutDuringASaveKeepsTheBooksSettings) {
  const Epub epub = latinBook();
  {
    ReaderBookSettings book;
    open(book, epub);
    book.chooseLanguage(epub, cjk::LANG_ZH_HANT);
    SETTINGS.screenMargin = 33;
    book.restoreGlobals(epub);
  }
  for (const std::string path : {PREFS, LANGUAGE}) {
    ASSERT_TRUE(Storage.rename(path.c_str(), (path + ".bak").c_str()));
    fake::add(path + ".tmp", "x");
  }
  SETTINGS = CrossPointSettings{};
  ReaderBookSettings book;
  open(book, epub);
  EXPECT_EQ(SETTINGS.screenMargin, 33);
  EXPECT_EQ(book.language(), "zh-Hant");
  EXPECT_FALSE(fake::files.count(std::string(PREFS) + ".bak"));
  EXPECT_FALSE(fake::files.count(std::string(LANGUAGE) + ".bak"));
}

TEST_F(ReaderBookSettingsTest, ANewFileIsNotReplacedByItsBackup) {
  const Epub epub = latinBook();
  fake::add(LANGUAGE, std::string("\x01\x00\x01", 3));
  fake::add(std::string(LANGUAGE) + ".bak", std::string("\x00\x00\x01", 3));
  fake::failOpenPath = LANGUAGE;  // there, but it does not open now
  ReaderBookSettings book;
  book.loadLanguage(epub);
  EXPECT_FALSE(book.isNewLanguage(cjk::LANG_AUTO));
  EXPECT_EQ(bytes(LANGUAGE), (Bytes{1, 0, 1}));
}

TEST_F(ReaderBookSettingsTest, AnOlderSniffResultIsJudgedAgain) {
  fake::add(LANGUAGE, std::string("\x00\x02", 2));
  const Epub epub = latinBook();
  ReaderBookSettings book;
  book.loadLanguage(epub);
  book.settleLanguage(epub);
  EXPECT_EQ(book.language(), "en");
  book.sniffLanguage(epub, 0);
  EXPECT_EQ(epub.itemsRead, 1);
}

}  // namespace

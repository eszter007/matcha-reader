#pragma once

#include <SdCardFontRegistry.h>

#include <cstdint>
#include <string>
#include <vector>

#include "CrossPointSettings.h"
#include "TextSettingsPreview.h"
#include "activities/UiListActivity.h"
#include "components/OptionPopup.h"
#include "components/themes/BaseTheme.h"
#include "util/CjkScript.h"

struct LanguageEntry;

// Reader text settings for one text profile, under a live preview: Font, Fallback Font (with Book
// Font) and Size rows, then the Gothic Text (Japanese), Layout and Style rows under their headings.
class TextSettingsActivity final : public UiListActivity {
 public:
  // One row of the family list. Public so the list-position helper in the .cpp can
  // take it: the displayed list hides the JP extension families, so a family's list
  // position no longer matches its registry index and has to be looked up by name.
  struct FontEntry {
    std::string name;  // the label for built-in rows, the family name for SD rows
    bool isBuiltin{};
    uint8_t settingIndex{};
    std::string label;  // shown instead of name when set
    const char* displayName() const { return label.empty() ? name.c_str() : label.c_str(); }
  };

  // profile: the profile these settings are (the title). In a book the live settings already hold
  // it; from Settings (editStoredProfile) it is swapped in on enter and back out on exit.
  // bookScript/verticalText: the open book's script and direction, which pick the preview face
  // and hide rows the book's layout does not read. bookRtl: the book declares right-to-left page
  // order, which Automatic vertical text follows.
  TextSettingsActivity(GfxRenderer& renderer, MappedInputManager& mappedInput, const SdCardFontRegistry* registry,
                       CrossPointSettings::TextProfileId profile, CjkScript bookScript = CjkScript::None,
                       bool verticalText = false, bool editStoredProfile = false, bool bookRtl = false);

  // In a book whose hyphenation rules are a download not yet made, the Hyphenation row offers it.
  // The reader closes for the download and bookPath reopens afterwards.
  void setHyphenationPack(const LanguageEntry* language, std::string bookPath);
  // In a book that ships no usable font, the font list has no Publisher Font row.
  void setBookFontOffered(const bool offered) { bookFontOffered_ = offered; }

  void onEnter() override;
  void onExit() override;
  void render(RenderLock&&) override;

 private:
  // Not every row applies to every book: visibleLayoutRows() lists the ones shown.
  enum class LayoutRow {
    LineSpacing,
    WordSpacing,
    CharacterSpacing,
    ParaSpacing,
    ParaIndentation,
    Alignment,
    ScreenMargin,
    BookSideMargins,
    VerticalText,  // Japanese and Chinese
    Furigana,      // Japanese and Chinese: ruby over the text
    FuriganaSize,  // Japanese and Chinese, while ruby is on
    WordMarks,     // Japanese and Chinese: lines in word lookup
    Count
  };
  enum class StyleRow { FocusReading, ReadingGuidelines, Hyphenation, EmbeddedStyle, AntiAliasing, Count };
  // The rows before Layout.
  static constexpr int FONT_ROW = 0;
  static constexpr int FALLBACK_ROW = 1;  // only where hasFallbackRow()
  int sizeRow() const { return hasFallbackRow() ? 2 : 1; }
  // Gothic Text: the switch, and the font while it is on.
  int gothicSwitchRow() const { return sizeRow() + 1; }
  bool isGothicRow(const int row) const { return row > sizeRow() && row < layoutFirstRow(); }
  int layoutFirstRow() const { return sizeRow() + 1 + (hasGothicSection() ? 1 + (gothicFontShown_ ? 1 : 0) : 0); }

  // --- UiListActivity contract ---
  int listCount() const override;
  void buildScreen(UiScreen& screen) override;
  void activateIndex(int index) override;
  void drawChrome() override;
  void drawFooter() override;
  bool handleCustomInput() override;

  void showFontPopup(bool asFallback);
  void showGothicPopup();
  // Turns the Gothic font on or off. Without a known Gothic font on the card it asks which font to use.
  void toggleGothic();
  void applyGothic(bool on, const char* family);
  void openManageFonts();
  // asFallback: Publisher Font stays selected and the family is the one used where the book ships no font.
  void applyFamily(int listIndex, bool asFallback);
  void applySize(int listIndex);
  // Repopulates sizes_ (and currentSizeIndex_) from the active family's
  // installed point sizes. Call after any family change.
  void rebuildSizeList();
  void confirmLayoutRow(int row);
  void confirmStyleRow(int row);

  std::string layoutValueText(int row) const;
  // On/off rows draw a switch in place of their value. `checked` is only read when the row is one.
  bool layoutRowIsSwitch(int row, bool& checked) const;
  bool styleRowIsSwitch(int row, bool& checked) const;
  // Button-hint label for Confirm on the selected row.
  const char* confirmLabelText() const;
  // Maps a visible list position to its LayoutRow: vertical text hides most of them, so position
  // and enum value diverge.
  LayoutRow layoutRowAt(int visibleIndex) const;
  // Fills `out` (when non-null, room for LayoutRow::Count) with the Layout rows shown for this
  // book, in order, and returns how many.
  int visibleLayoutRows(LayoutRow* out) const;
  // The vertical-text setting this screen edits (tategaki or zhipai), or null.
  uint8_t* verticalTextSetting() const;
  // Whether the book is laid out in columns, so the Layout rows match it. In a book, a vertical
  // text change made here applies on return, so the rows follow it.
  bool verticalLayout() const;
  // Japanese and Chinese profiles have the rows for their scripts.
  bool cjkProfile() const;
  // CJK books hide FocusReading/Hyphenation.
  StyleRow styleRowAt(int visibleIndex) const;
  int styleRowCount() const { return visibleStyleRows(nullptr); }
  // Like visibleLayoutRows(): a CJK book hides the Latin-only rows.
  int visibleStyleRows(StyleRow* out) const;
  // Sentinel settingIndex for the "Manage Fonts" row appended to the family list. It opens
  // FontDownloadActivity instead of selecting a font, so "the font I want isn't here" is one press away.
  static constexpr uint8_t MANAGE_FONTS_ROW = 0xFF;
  // Sentinel settingIndex for "Publisher Font", the first row where hasBookFontRow().
  static constexpr uint8_t BOOK_FONT_ROW = 0xFE;
  bool isManageFontsRow(int row) const {
    return row >= 0 && row < static_cast<int>(fonts_.size()) && fonts_[row].settingIndex == MANAGE_FONTS_ROW;
  }
  // Rebuilds fonts_ (families installed on the card can change while this screen is open).
  void rebuildFamilyList();
  // Position in fonts_ of the row that is selected in SETTINGS.
  int selectedFontRow() const;
  // Position in fonts_ of the selected family, also while Publisher Font is selected.
  int familyRow() const;
  bool hasBookFontRow() const;
  // Fallback Font is shown under Font while Publisher Font is selected.
  bool hasFallbackRow() const;
  // Gothic Text: the Japanese profile, on boards with vector fonts.
  bool hasGothicSection() const;
  // The switch is on, its font is on the card and the reading font is not Gothic itself.
  bool gothicOn() const;

  const CrossPointSettings::TextProfileId profile_;
  // Script of the book these settings apply to (the profile's script outside a book). CJK books
  // share the Japanese row set; the script also picks the preview face.
  const CjkScript bookScript_ = CjkScript::None;
  const bool cjkBook_ = false;
  const bool verticalText_ = false;
  const bool editStoredProfile_;
  const bool bookRtl_ = false;
  const LanguageEntry* hyphenationPack_ = nullptr;
  std::string bookPath_;
  bool hyphenationPackMissing_ = false;
  bool bookFontOffered_ = true;
  // The vertical-text setting on entry: until it changes, the book keeps its own direction.
  uint8_t initialVerticalMode_ = 0;
  // Another profile is swapped into the live fields for editing (Settings holds the Latin ones).
  bool swappedIn_ = false;
  // A family was picked here (not just cleared by a failed load).
  bool familyChosen_ = false;

  // Row storage: rowItems_ (label/actionValue/heading) is rebuilt only when its backing data
  // changes (rebuildRowItems()); rowValues_ holds the live per-row value text, refreshed every
  // buildScreen() by assigning into the existing strings.
  std::vector<std::string> rowValues_;
  std::vector<freeink::ui::ListItem> rowItems_;
  std::string gothicHeading_;
  bool gothicFontShown_ = false;  // set by rebuildRowItems(), so the row count always fits rowItems_
  std::string gothicHint_;
  std::string layoutHeading_;
  std::string styleHeading_;
  void rebuildRowItems();

  struct SizeEntry {
    std::string name;  // the point size, rendered for display ("14 pt")
    uint8_t pointSize{};
  };

  const SdCardFontRegistry* registry_;
  OptionPopup optionPopup_;
  std::vector<FontEntry> fonts_;
  std::vector<SizeEntry> sizes_;
  textsettings::PreviewLayout previewLayout_;  // cached preview line layout; relaid only on setting/geometry change
  textsettings::PreviewLayout gothicPreviewLayout_;

  int currentFamilyIndex_ = 0;
  int currentSizeIndex_ = 0;

  ThemeMetrics metrics_ = {};
  int afterHeader = 0;
  int previewHeight = 0;
  int boxHeight_ = 0;  // the preview box as last drawn, at most previewHeight
};

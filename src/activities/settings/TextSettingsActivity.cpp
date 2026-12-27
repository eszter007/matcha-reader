#include "TextSettingsActivity.h"

#include <Epub/RubySize.h>
#include <GfxRenderer.h>
#include <I18n.h>
#include <Logging.h>
#include <Memory.h>
#include <VectorFontSupport.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <string>
#include <vector>

#include "CrossPointSettings.h"
#include "FontDownloadActivity.h"
#include "HyphenationPackDownloadActivity.h"
#include "MappedInputManager.h"
#include "ReaderFontSizes.h"
#include "ReaderLineSpacing.h"
#include "SdCardFontSystem.h"
#include "SettingLabels.h"
#include "TextSettingsPreview.h"
#include "activities/ActivityManager.h"
#include "components/UITheme.h"
#include "components/UiAppHelpers.h"
#include "fontIds.h"
#include "util/HyphenationPacks.h"
#include "util/TextProfiles.h"

namespace fui = freeink::ui;

namespace {
// Indexed by LayoutRow / StyleRow; rebuildRowItems() asserts the lengths match.
constexpr StrId LAYOUT_ROW_NAME_IDS[] = {
    StrId::STR_LINE_SPACING,   StrId::STR_WORD_SPACING,          StrId::STR_CHARACTER_SPACING,
    StrId::STR_EXTRA_SPACING,  StrId::STR_PARAGRAPH_INDENTATION, StrId::STR_ALIGNMENT,
    StrId::STR_SCREEN_MARGIN,  StrId::STR_BOOK_CSS_MARGINS,      StrId::STR_TATEGAKI,
    StrId::STR_FURIGANA_LABEL, StrId::STR_FURIGANA_SIZE,         StrId::STR_LOOKUP_WORD_MARKS};
// The Style rows that do not show in the preview say so in their label.
constexpr StrId STYLE_ROW_NAME_IDS[] = {StrId::STR_FOCUS_READING, StrId::STR_READING_GUIDELINES,
                                        StrId::STR_HYPHENATION_NO_PREVIEW, StrId::STR_EMBEDDED_STYLE_NO_PREVIEW,
                                        StrId::STR_TEXT_AA_NO_PREVIEW};

// Position of the active family within the DISPLAYED list. The list hides the JP
// extension families, so a registry index is not a list index -- match by name.
int findCurrentFontIndex(const std::vector<TextSettingsActivity::FontEntry>& fonts, const char* sdFontFamilyName,
                         uint8_t fontFamily) {
  if (sdFontFamilyName[0] != '\0') {
    const auto match = std::find_if(fonts.begin(), fonts.end(), [sdFontFamilyName](const auto& font) {
      return !font.isBuiltin && font.name == sdFontFamilyName;
    });
    if (match != fonts.end()) return static_cast<int>(match - fonts.begin());
    // Selected family is hidden or gone (JP extension carried over from an older
    // build, or the card was swapped): fall through to the built-in entry.
  }

  const uint8_t builtin = fontFamily < CrossPointSettings::BUILTIN_FONT_COUNT ? fontFamily : 0;
  const auto entry = std::find_if(fonts.begin(), fonts.end(), [builtin](const auto& font) {
    return font.isBuiltin && font.settingIndex == builtin;
  });
  return entry != fonts.end() ? static_cast<int>(entry - fonts.begin()) : 0;
}

constexpr StrId WORD_SPACING_IDS[] = {StrId::STR_SPACING_50_PERCENT,  StrId::STR_SPACING_75_PERCENT,
                                      StrId::STR_SPACING_100_PERCENT, StrId::STR_SPACING_125_PERCENT,
                                      StrId::STR_SPACING_150_PERCENT, StrId::STR_SPACING_175_PERCENT,
                                      StrId::STR_SPACING_200_PERCENT};
// Furigana picker rows, in display order, and the stored value each one sets.
constexpr StrId FURIGANA_IDS[] = {StrId::STR_FURIGANA_ALL, StrId::STR_FURIGANA_BOOK, StrId::STR_STATE_OFF};
constexpr uint8_t FURIGANA_VALUES[] = {CrossPointSettings::FURIGANA_ALL, CrossPointSettings::FURIGANA_BOOK,
                                       CrossPointSettings::FURIGANA_OFF};
static_assert(std::size(FURIGANA_IDS) == std::size(FURIGANA_VALUES));

int furiganaRow(const uint8_t value) {
  for (size_t i = 0; i < std::size(FURIGANA_VALUES); i++) {
    if (FURIGANA_VALUES[i] == value) return static_cast<int>(i);
  }
  return 0;
}

constexpr StrId VERTICAL_TEXT_IDS[] = {StrId::STR_VERTICAL_AUTOMATIC, StrId::STR_STATE_ON, StrId::STR_STATE_OFF};
// A Furigana Size index as the percentage it is labelled with.
unsigned furiganaSizePercent(const int index) {
  return (ruby::scaleForSize(static_cast<uint8_t>(index)) * 100 + 128) / 256;
}

constexpr int MARGIN_MIN = CrossPointSettings::SCREEN_MARGIN_MIN;
constexpr int MARGIN_MAX = CrossPointSettings::SCREEN_MARGIN_MAX;
constexpr int MARGIN_STEP = CrossPointSettings::SCREEN_MARGIN_STEP;
constexpr int WORD_SPACING_MIN = CrossPointSettings::WORD_SPACING_MIN;
constexpr int WORD_SPACING_MAX = CrossPointSettings::WORD_SPACING_MAX;
constexpr int WORD_SPACING_STEP = CrossPointSettings::WORD_SPACING_STEP;
static_assert(std::size(WORD_SPACING_IDS) == (WORD_SPACING_MAX - WORD_SPACING_MIN) / WORD_SPACING_STEP + 1);

// Heading text for the LAYOUT and STYLE sections: the label in capitals (ASCII only; scripts
// without case keep theirs).
std::string upperHeading(const char* label) {
  std::string out(label);
  std::transform(out.begin(), out.end(), out.begin(),
                 [](const char c) { return c >= 'a' && c <= 'z' ? static_cast<char>(c - 32) : c; });
  return out;
}

// Space between the preview box's border and the sample.
constexpr int PREVIEW_INNER_PADDING = 16;

// Latin for a UI language written in CJK, whose own sample would not be in the Latin profile's script.
// Not a UI string: a typographic sample.
constexpr const char* LATIN_SAMPLE = "The quick brown fox jumps over the lazy dog.";
// The Gothic Text sample, a shop sign. Also typographic, not a UI string.
constexpr const char* GOTHIC_SAMPLE = "本日は休業いたします。";

// The preview sample in the edited profile's script.
const char* previewSample(const CrossPointSettings::TextProfileId profile, const CjkScript script) {
  switch (script) {
    case CjkScript::Japanese:
      return tr(STR_FONT_PREVIEW_TEXT_CJK);
    case CjkScript::SimplifiedChinese:
      return tr(STR_FONT_PREVIEW_TEXT_ZH_HANS);
    case CjkScript::TraditionalChinese:
      return tr(STR_FONT_PREVIEW_TEXT_ZH_HANT);
    case CjkScript::None:
      break;
  }
  if (profile == CrossPointSettings::TextProfileId::Korean) return tr(STR_FONT_PREVIEW_TEXT_KO);
  const Language ui = I18N.getLanguage();
  if (ui == Language::JA || ui == Language::ZHS || ui == Language::ZHT) return LATIN_SAMPLE;
  return tr(STR_FONT_PREVIEW_TEXT);
}
}  // namespace

TextSettingsActivity::TextSettingsActivity(GfxRenderer& renderer, MappedInputManager& mappedInput,
                                           const SdCardFontRegistry* registry,
                                           const CrossPointSettings::TextProfileId profile, const CjkScript bookScript,
                                           const bool verticalText, const bool editStoredProfile, const bool bookRtl)
    : UiListActivity("TextSettings", renderer, mappedInput),
      profile_(profile),
      bookScript_(bookScript),
      cjkBook_(bookScript != CjkScript::None),
      verticalText_(verticalText),
      editStoredProfile_(editStoredProfile),
      bookRtl_(bookRtl),
      registry_(registry) {}

void TextSettingsActivity::setHyphenationPack(const LanguageEntry* language, std::string bookPath) {
  hyphenationPack_ = language;
  bookPath_ = std::move(bookPath);
}

void TextSettingsActivity::onEnter() {
  hyphenationPackMissing_ = hyphenationPack_ != nullptr && !hyphpacks::isInstalled(*hyphenationPack_);
  // From Settings, a profile other than Latin is edited in the live fields, as a book would read it.
  if (editStoredProfile_ && profile_ != CrossPointSettings::TextProfileId::Latin) {
    RenderLock lock;
    SETTINGS.holdLatinTextProfile(SETTINGS.liveTextProfile());
    SETTINGS.setLiveTextProfile(SETTINGS.textProfile(profile_));
    swappedIn_ = true;
    sdFontSystem.ensureLoaded(renderer);
  }
  if (hasGothicSection()) {
    RenderLock lock;
    sdFontSystem.setGothicNeeded(renderer, true);  // for the preview
  }
  // Before UiListActivity::onEnter(), which can render: the row count reads it.
  if (const uint8_t* setting = verticalTextSetting()) initialVerticalMode_ = *setting;
  UiListActivity::onEnter();

  metrics_ = UITheme::getInstance().getMetrics();
  const Rect safeArea = UITheme::getInstance().getScreenSafeArea(renderer, true, false);
  const int safeBottom = safeArea.y + safeArea.height;
  afterHeader = safeArea.y + metrics_.topPadding + metrics_.headerHeight + metrics_.verticalSpacing;
  const int usableHeight = safeBottom - afterHeader - metrics_.verticalSpacing;
  previewHeight = usableHeight * metrics_.previewHeightPercent / 100;
  boxHeight_ = previewHeight;

  if (hasGothicSection()) gothicHeading_ = upperHeading(tr(STR_GOTHIC_TEXT));
  layoutHeading_ = upperHeading(tr(STR_LAYOUT));
  styleHeading_ = upperHeading(tr(STR_STYLE));
  rebuildFamilyList();
  rebuildSizeList();
  currentFamilyIndex_ = selectedFontRow();
  rebuildRowItems();
}

// Leaving a swapped-in profile: its values go back to it and the Latin ones, which are the live
// settings everywhere else, come back.
void TextSettingsActivity::onExit() {
  if (swappedIn_) {
    RenderLock lock;
    auto edited = SETTINGS.liveTextProfile();
    // A font that failed to load is cleared from the live fields. That is not a choice, so the
    // profile keeps its font unless one was picked here.
    if (!familyChosen_) {
      const auto stored = SETTINGS.textProfile(profile_);
      edited.fontFamily = stored.fontFamily;
      memcpy(edited.sdFontFamilyName, stored.sdFontFamilyName, sizeof(edited.sdFontFamilyName));
    }
    SETTINGS.setTextProfile(profile_, edited);
    if (hasGothicSection()) sdFontSystem.setGothicNeeded(renderer, false);  // in a book the reader still uses it
    SETTINGS.setLiveTextProfile(SETTINGS.releaseLatinTextProfile());
    swappedIn_ = false;
    sdFontSystem.ensureLoaded(renderer);
  }
  UiListActivity::onExit();
}

void TextSettingsActivity::rebuildFamilyList() {
  fonts_.clear();
  fonts_.reserve(CrossPointSettings::BUILTIN_FONT_COUNT + (registry_ ? registry_->getFamilyCount() : 0) + 2);
  fonts_.push_back({I18N.get(StrId::STR_NOTO_SERIF), true, static_cast<uint8_t>(CrossPointSettings::NOTOSERIF)});
  if (registry_) {
    const auto& families = registry_->getFamilies();
    for (int i = 0; i < static_cast<int>(families.size()); i++) {
      // The CJK extension families (NotoSansJP/SC/TC and the serifs) are the CJK half of
      // the Noto Serif/Sans rows, not fonts in their own right: listing them would show
      // many Noto rows instead of two, and selecting one directly makes it the reader font
      // for Latin books too, bypassing the coverage-driven companion logic in
      // SdCardFontSystem::ensureCjkFallback(). One sans cut stands in for a missing NotoSans
      // family so the Noto Sans row stays -- see isHiddenCjkExtension.
      if (SdCardFontSystem::isHiddenCjkExtension(families[i].name, registry_)) continue;
      // Same reasoning for a wider-coverage cut of a family already on this list
      // (NotoSerifExtended over Noto Serif): one typeface is one row, and the base row's
      // selection resolves to whichever of the two suits the book being opened.
      if (SdCardFontSystem::isCoverageVariant(families[i].name, registry_)) continue;
      // settingIndex stays the REGISTRY index (what sdFontFamilyName resolves against);
      // the list position is separate now that the list is filtered.
      fonts_.push_back({families[i].name, false, static_cast<uint8_t>(CrossPointSettings::BUILTIN_FONT_COUNT + i),
                        SdCardFontSystem::pickerLabel(families[i].name, registry_)});
    }
  }
  // Built-in and SD families sort together by the label shown; Book Font goes first, Manage Fonts last.
  std::sort(fonts_.begin(), fonts_.end(),
            [](const FontEntry& a, const FontEntry& b) { return strcasecmp(a.displayName(), b.displayName()) < 0; });
  if (hasBookFontRow()) {
    fonts_.insert(fonts_.begin(), {I18N.get(StrId::STR_BOOK_FONT), false, BOOK_FONT_ROW});
  }
  fonts_.push_back({I18N.get(StrId::STR_MANAGE_FONTS), false, MANAGE_FONTS_ROW});
}

bool TextSettingsActivity::hasBookFontRow() const {
  return bookFontOffered_ && CrossPointSettings::bookFontAvailable();
}

int TextSettingsActivity::selectedFontRow() const {
  if (hasBookFontRow() && SETTINGS.bookFontSelected()) return 0;
  return familyRow();
}

int TextSettingsActivity::familyRow() const {
  return findCurrentFontIndex(fonts_, SETTINGS.sdFontFamilyName, SETTINGS.fontFamily);
}

bool TextSettingsActivity::hasFallbackRow() const { return hasBookFontRow() && SETTINGS.bookFontSelected(); }

bool TextSettingsActivity::hasGothicSection() const {
  return CROSSPOINT_VECTOR_FONTS && profile_ == CrossPointSettings::TextProfileId::Japanese;
}

bool TextSettingsActivity::gothicOn() const {
#if CROSSPOINT_VECTOR_FONTS
  return SETTINGS.gothicFontEnabled && registry_ && registry_->findFamily(SETTINGS.gothicFontFamilyName) &&
         !SdCardFontSystem::readerFontIsGothic();
#else
  return false;
#endif
}

// Structural: call only when the set of rows changes, never from
// buildScreen(), which just refreshes rowValues_ in place.
void TextSettingsActivity::rebuildRowItems() {
  static_assert(std::size(LAYOUT_ROW_NAME_IDS) == static_cast<size_t>(LayoutRow::Count),
                "LAYOUT_ROW_NAME_IDS must have one label per LayoutRow");
  static_assert(std::size(STYLE_ROW_NAME_IDS) == static_cast<size_t>(StyleRow::Count),
                "STYLE_ROW_NAME_IDS must have one label per StyleRow");
  gothicFontShown_ = gothicOn();
  const int count = listCount();
  rowValues_.assign(count, std::string());
  rowItems_.clear();
  rowItems_.reserve(count);
  const int layoutCount = visibleLayoutRows(nullptr);
  for (int i = 0; i < count; i++) {
    fui::ListItem item;
    item.actionValue = static_cast<int16_t>(i);
    if (i == FONT_ROW) {
      item.label = tr(STR_FONT);
    } else if (hasFallbackRow() && i == FALLBACK_ROW) {
      item.label = tr(STR_FALLBACK_FONT);
    } else if (i == sizeRow()) {
      item.label = tr(STR_SIZE);
    } else if (isGothicRow(i)) {
      if (i == gothicSwitchRow()) {
        item.label = tr(STR_GOTHIC_SEPARATE_FONT);
        // Beside the switch it is the hint, see buildScreen().
        if (SdCardFontSystem::readerFontIsGothic()) item.subtitle = tr(STR_GOTHIC_NOT_NEEDED);
        item.sectionHeading = gothicHeading_.c_str();
      } else {
        item.label = tr(STR_FONT);
      }
    } else if (i < layoutFirstRow() + layoutCount) {
      // Visible position -> LayoutRow: not every row is shown for every book.
      const int layoutIndex = i - layoutFirstRow();
      const LayoutRow row = layoutRowAt(layoutIndex);
      // Chinese profiles name the vertical and ruby rows for their own script.
      const bool chinese = profile_ != CrossPointSettings::TextProfileId::Japanese;
      item.label = row == LayoutRow::VerticalText && chinese   ? tr(STR_ZHIPAI)
                   : row == LayoutRow::Furigana && chinese     ? tr(STR_PINYIN_LABEL)
                   : row == LayoutRow::FuriganaSize && chinese ? tr(STR_PINYIN_SIZE)
                                                               : I18N.get(LAYOUT_ROW_NAME_IDS[static_cast<int>(row)]);
      if (layoutIndex == 0) item.sectionHeading = layoutHeading_.c_str();
    } else {
      const int styleIndex = i - layoutFirstRow() - layoutCount;
      item.label = I18N.get(STYLE_ROW_NAME_IDS[static_cast<int>(styleRowAt(styleIndex))]);
      if (styleIndex == 0) item.sectionHeading = styleHeading_.c_str();
    }
    rowItems_.push_back(item);
  }
}

// The selectable sizes belong to the active family (in a book, to the cut that book renders
// with), so this runs on entry and again after every family change. A family change goes through ensureLoaded(),
// which snaps SETTINGS.fontPointSize into the new family's set — but entry does
// not, so the highlight is resolved by snapping rather than by exact match.
void TextSettingsActivity::rebuildSizeList() {
  const std::vector<uint8_t> points = SdCardFontSystem::selectablePointSizes(registry_, bookScript_);

  // The stored size can still sit outside this family's set — e.g. the family
  // was deleted while selected, or the card was swapped. Highlight the size the
  // reader actually renders, which getReaderFontId() resolves the same way.
  const uint8_t selectedPt = snapToNearestPointSize(points, SETTINGS.fontPointSize);

  sizes_.clear();
  sizes_.reserve(points.size());
  currentSizeIndex_ = 0;
  for (const uint8_t pt : points) {
    // "pt" is deliberately not translated: it is the typographic unit symbol,
    // written the same way in every language CrossPoint ships.
    char label[12];
    snprintf(label, sizeof(label), "%u pt", pt);
    if (pt == selectedPt) currentSizeIndex_ = static_cast<int>(sizes_.size());
    sizes_.push_back({label, pt});
  }
}

bool TextSettingsActivity::handleCustomInput() {
  return optionPopup_.handleInput(mappedInput, [this] { requestUpdate(); });
}

// The families to choose from. The Fallback Font list leaves out Book Font, the first row.
void TextSettingsActivity::showFontPopup(const bool asFallback) {
  const int first = asFallback ? 1 : 0;
  const int current = asFallback ? familyRow() : currentFamilyIndex_;
  std::vector<std::string> options;
  options.reserve(fonts_.size() - first);
  std::transform(fonts_.begin() + first, fonts_.end(), std::back_inserter(options),
                 [](const FontEntry& font) { return std::string(font.displayName()); });
  optionPopup_.show(
      asFallback ? StrId::STR_FALLBACK_FONT : StrId::STR_FONT, std::move(options), current - first,
      [this, first, current, asFallback](const int option) {
        const int idx = option + first;
        if (isManageFontsRow(idx)) {
          openManageFonts();
        } else if (idx != current || (fonts_[idx].isBuiltin && SETTINGS.sdFontFamilyName[0] != '\0')) {
          // A builtin row can show while a saved SD family waits for a rescan: picking it clears that.
          applyFamily(idx, asFallback);
        }
      },
      asFallback ? tr(STR_FALLBACK_FONT_HINT) : nullptr);
  requestUpdate();
}

// The TrueType and OpenType families on the card that are, or can be, Gothic. Noto Sans JP is included, which
// the font list folds into its Noto rows.
void TextSettingsActivity::showGothicPopup() {
#if CROSSPOINT_VECTOR_FONTS
  std::vector<std::string> options;
  options.reserve((registry_ ? registry_->getFamilyCount() : 0) + 1);
  int current = 0;
  if (registry_) {
    for (const auto& family : registry_->getFamilies()) {
      if (!family.vector || SdCardFontSystem::gothicKind(family.name.c_str()) == SdCardFontSystem::GothicKind::No) {
        continue;
      }
      if (family.name == SETTINGS.gothicFontFamilyName) current = static_cast<int>(options.size());
      options.push_back(family.name);
    }
  }
  const int manageRow = static_cast<int>(options.size());
  options.push_back(tr(STR_MANAGE_FONTS));
  optionPopup_.show(
      StrId::STR_GOTHIC_FONT, options, current,
      [this, options, manageRow](const int option) {
        if (option == manageRow) {
          openManageFonts();
        } else {
          applyGothic(true, options[option].c_str());
        }
      },
      tr(STR_GOTHIC_FONT_HINT));
  requestUpdate();
#endif
}

void TextSettingsActivity::toggleGothic() {
#if CROSSPOINT_VECTOR_FONTS
  if (SdCardFontSystem::readerFontIsGothic()) return;
  if (gothicOn()) {
    applyGothic(false, SETTINGS.gothicFontFamilyName);
    return;
  }
  // The font used before, else the first Gothic one on the card, else a choice among those that may be.
  const SdCardFontFamilyInfo* family = registry_ ? registry_->findFamily(SETTINGS.gothicFontFamilyName) : nullptr;
  bool maybe = false;
  if (!family && registry_) {
    for (const auto& candidate : registry_->getFamilies()) {
      if (!candidate.vector) continue;
      const auto kind = SdCardFontSystem::gothicKind(candidate.name.c_str());
      maybe = maybe || kind == SdCardFontSystem::GothicKind::Unknown;
      if (kind != SdCardFontSystem::GothicKind::Yes) continue;
      family = &candidate;
      break;
    }
  }
  if (family) {
    applyGothic(true, family->name.c_str());
    return;
  }
  if (maybe) {
    showGothicPopup();
    return;
  }
  const char* options[] = {tr(STR_MANAGE_FONTS), tr(STR_NOT_NOW)};
  optionPopup_.showMessage(tr(STR_GOTHIC_FONT), tr(STR_GOTHIC_MISSING), options, static_cast<int>(std::size(options)),
                           0, [this](const int option) {
                             if (option == 0) openManageFonts();
                           });
  requestUpdate();
#endif
}

void TextSettingsActivity::applyGothic(const bool on, const char* family) {
#if CROSSPOINT_VECTOR_FONTS
  RenderLock lock;  // the render task draws the preview with the font this replaces
  if (family != SETTINGS.gothicFontFamilyName) {
    snprintf(SETTINGS.gothicFontFamilyName, sizeof(SETTINGS.gothicFontFamilyName), "%s", family);
  }
  SETTINGS.gothicFontEnabled = on ? 1 : 0;
  sdFontSystem.setGothicNeeded(renderer, true);
  rebuildRowItems();  // the font row shows only while the switch is on
#endif
  requestUpdate();
}

void TextSettingsActivity::openManageFonts() {
  auto fontDownload = makeUniqueNoThrow<FontDownloadActivity>(renderer, mappedInput);
  if (!fontDownload) {
    LOG_ERR("TXTSET", "OOM: font download screen");
    return;
  }
  startActivityForResult(std::move(fontDownload), [this](const ActivityResult&) {
    // Fonts may have been installed or deleted while we were away.
    {
      RenderLock lock;  // the render task reads fonts_ and sizes_
      rebuildFamilyList();
      currentFamilyIndex_ = selectedFontRow();
      rebuildSizeList();
      if (hasGothicSection()) sdFontSystem.setGothicNeeded(renderer, true);
      rebuildRowItems();
    }
    requestUpdate();
  });
}

void TextSettingsActivity::activateIndex(const int index) {
  if (optionPopup_.isActive()) return;
  // Most rows repaint a different surface (popup, preview, new value);
  // a lingering tap flash would gray an unrelated element.
  app.clearTapFlash();
  if (index == FONT_ROW) {
    showFontPopup(/*asFallback=*/false);
  } else if (hasFallbackRow() && index == FALLBACK_ROW) {
    showFontPopup(/*asFallback=*/true);
  } else if (index == sizeRow()) {
    std::vector<std::string> options;
    options.reserve(sizes_.size());
    std::transform(sizes_.begin(), sizes_.end(), std::back_inserter(options),
                   [](const SizeEntry& size) { return size.name; });
    optionPopup_.show(StrId::STR_SIZE, std::move(options), currentSizeIndex_, [this](const int idx) {
      if (idx != currentSizeIndex_) applySize(idx);
    });
    requestUpdate();
  } else if (isGothicRow(index)) {
    if (index == gothicSwitchRow()) {
      toggleGothic();
    } else {
      showGothicPopup();
    }
  } else if (index < layoutFirstRow() + visibleLayoutRows(nullptr)) {
    confirmLayoutRow(static_cast<int>(layoutRowAt(index - layoutFirstRow())));
  } else {
    confirmStyleRow(static_cast<int>(styleRowAt(index - layoutFirstRow() - visibleLayoutRows(nullptr))));
  }
}

void TextSettingsActivity::buildScreen(UiScreen& screen) {
  const Rect safeArea = UITheme::getInstance().getScreenSafeArea(renderer, true, false);
  // drawChrome() runs first in every render and sizes the box.
  const int listTop = afterHeader + boxHeight_ + metrics_.verticalSpacing;
  const int rightInset = renderer.getScreenWidth() - (safeArea.x + safeArea.width);
  const int bottomInset = renderer.getScreenHeight() - (safeArea.y + safeArea.height);
  screen.setContentMarginFromScreen(fui::Insets{static_cast<int16_t>(listTop), static_cast<int16_t>(rightInset),
                                                static_cast<int16_t>(bottomInset), static_cast<int16_t>(safeArea.x)});

  // rowItems_ was built by rebuildRowItems(); only the live value text is refreshed here, by
  // assigning into the existing rowValues_ strings (no vector growth).
  const int count = listCount();
  const int layoutCount = visibleLayoutRows(nullptr);
  for (int i = 0; i < count; i++) {
    bool checked = false;
    rowItems_[i].toggle = false;
    rowValues_[i].clear();
    if (i == FONT_ROW) {
      if (currentFamilyIndex_ < static_cast<int>(fonts_.size())) {
        rowValues_[i] = fonts_[currentFamilyIndex_].displayName();
      }
    } else if (hasFallbackRow() && i == FALLBACK_ROW) {
      rowValues_[i] = fonts_[familyRow()].displayName();
    } else if (i == sizeRow()) {
      if (currentSizeIndex_ < static_cast<int>(sizes_.size())) rowValues_[i] = sizes_[currentSizeIndex_].name;
    } else if (isGothicRow(i)) {
#if CROSSPOINT_VECTOR_FONTS
      if (i == gothicSwitchRow()) {
        rowItems_[i].toggle = !SdCardFontSystem::readerFontIsGothic();
        checked = gothicFontShown_;
      } else {
        rowValues_[i] = SETTINGS.gothicFontFamilyName;
      }
#endif
    } else if (i < layoutFirstRow() + layoutCount) {
      const int layoutRow = static_cast<int>(layoutRowAt(i - layoutFirstRow()));
      rowItems_[i].toggle = layoutRowIsSwitch(layoutRow, checked);
      if (!rowItems_[i].toggle) rowValues_[i] = layoutValueText(layoutRow);
    } else {
      const StyleRow styleRow = styleRowAt(i - layoutFirstRow() - layoutCount);
      rowItems_[i].toggle = styleRowIsSwitch(static_cast<int>(styleRow), checked);
      if (styleRow == StyleRow::Hyphenation && hyphenationPackMissing_) rowValues_[i] = tr(STR_DOWNLOAD);
    }
    if (rowItems_[i].toggle) rowItems_[i].toggleChecked = checked;
    rowItems_[i].value = rowValues_[i].empty() ? nullptr : rowValues_[i].c_str();
  }

  fui::ListProps props = makeListProps();
  props.items = rowItems_.data();
  props.count = static_cast<uint16_t>(rowItems_.size());
  props.action = ACTION_ROW;
  props.valueInset = 8;  // air between the value and the row edge
  applySwitchStyle(props);
  // Titles match the value's font size (smallText) so both sides of a row
  // read as one unit; labels that still don't fit wrap onto a second line.
  props.labelText = screen.theme().smallText;
  props.labelText.maxLines = 2;
  props.subtitleText = screen.theme().smallText;
  props.subtitleText.font = fui::GfxRendererTarget::FONT_LABEL;
  props.subtitleText.maxLines = 3;
  if (hasGothicSection() && rowItems_[gothicSwitchRow()].toggle) {
    // A list draws its second line over the full row; broken here, it stays clear of the switch.
    const int width =
        safeArea.width - 2 * metrics_.contentSidePadding - props.toggleWidth - props.valueInset - 2 * props.textGap;
    gothicHint_.clear();
    fui::layoutText(screen.target(), fui::Rect{0, 0, static_cast<int16_t>(width), 1}, tr(STR_GOTHIC_FONT_HINT),
                    props.subtitleText, [this](const char* line, const fui::Rect&) {
                      if (!gothicHint_.empty()) gothicHint_ += '\n';
                      gothicHint_ += line;
                    });
    rowItems_[gothicSwitchRow()].subtitle = gothicHint_.c_str();
  }
  props.headerText = screen.theme().smallText;
  props.headerText.font = fui::GfxRendererTarget::FONT_LABEL;  // the 8 pt UI font
  props.headerUnderline = 0;
  // The heading sits on its first row (no band under it) with room above, so it reads as that row's.
  props.headerRowHeight = static_cast<int16_t>(screen.target().lineHeight(props.headerText.font));
  props.sectionGap = 28;
  syncListViewport(screen, props);
  screen.list(props);
}

const char* TextSettingsActivity::confirmLabelText() const {
  const int index = nav.selected;
  const int layoutCount = visibleLayoutRows(nullptr);
  if (index >= layoutFirstRow() + layoutCount) return tr(STR_TOGGLE);
  if (isGothicRow(index) && index == gothicSwitchRow()) {
    return SdCardFontSystem::readerFontIsGothic() ? "" : tr(STR_TOGGLE);
  }
  if (index >= layoutFirstRow()) {
    // The switches toggle in place; every other row opens a picker.
    const LayoutRow row = layoutRowAt(index - layoutFirstRow());
    if (row == LayoutRow::ParaSpacing || row == LayoutRow::BookSideMargins || row == LayoutRow::WordMarks) {
      return tr(STR_TOGGLE);
    }
  }
  return tr(STR_SELECT);
}

void TextSettingsActivity::drawChrome() {
  GUI.drawHeader(renderer, UITheme::getInstance().getHeaderRect(renderer, true, false), textprofile::title(profile_));

  // The two inputs are independent: a Japanese book read horizontally is (Japanese, false). A
  // forced-vertical book with no CJK tag previews in the Japanese face, the face the page renders with.
  const CjkScript previewScript =
      bookScript_ != CjkScript::None ? bookScript_ : (verticalText_ ? CjkScript::Japanese : CjkScript::None);
  const Rect safeArea = UITheme::getInstance().getScreenSafeArea(renderer, true, false);
  const int side = metrics_.contentSidePadding;
  // previewHeight is the most the box may take; it shrinks to the lines the sample fills.
  const Rect box{safeArea.x + side, afterHeader, safeArea.width - 2 * side, previewHeight};
  // Inside the 1px border, so the sample cannot draw over it.
  const Rect previewBounds{box.x + 1, box.y + 1, box.width - 2, box.height - 2};
  const auto [savedX, savedY, savedWidth, savedHeight] = renderer.getClipRect();
  const int clipLeft = std::max(previewBounds.x, savedX);
  const int clipTop = std::max(previewBounds.y, savedY);
  const int clipRight = std::min(previewBounds.x + previewBounds.width, savedX + savedWidth);
  const int clipBottom = std::min(previewBounds.y + previewBounds.height, savedY + savedHeight);
  renderer.setClipRect(clipLeft, clipTop, std::max(0, clipRight - clipLeft), std::max(0, clipBottom - clipTop));
  const int readerFont = sdFontSystem.effectiveReaderFontId(previewScript);
  const int gothicFont = sdFontSystem.gothicFontId();
  const textsettings::PreviewSecond gothic{gothicPreviewLayout_, gothicFont != 0 ? gothicFont : readerFont,
                                           GOTHIC_SAMPLE};
  const int textBottom = textsettings::renderPreview(
      renderer, previewLayout_, PREVIEW_INNER_PADDING, metrics_.verticalSpacing, previewBounds, nullptr, readerFont,
      previewSample(profile_, previewScript), hasGothicSection() ? &gothic : nullptr);
  renderer.setClipRect(savedX, savedY, savedWidth, savedHeight);
  boxHeight_ = std::min(previewHeight, textBottom + PREVIEW_INNER_PADDING + 1 - box.y);
  renderer.drawRect(box.x, box.y, box.width, boxHeight_, true);
}

// Button hints live here rather than at the end of drawChrome(): UiListActivity draws the footer
// separately, so the hints repaint without redrawing the preview.
void TextSettingsActivity::drawFooter() {
  const auto labels = mappedInput.mapLabels(tr(STR_BACK), confirmLabelText(), tr(STR_DIR_UP), tr(STR_DIR_DOWN));
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
}

void TextSettingsActivity::render(RenderLock&& lock) {
  if (optionPopup_.processRender(renderer, mappedInput)) return;  // picker draws over everything
  UiListActivity::render(std::move(lock));
}

// Font switching runs on the main task from loop(), which deliberately holds no
// RenderLock. ensureLoaded() deletes the resident SdCardFont before loading the
// next one, and the render task walks that same object inside the preview's
// prewarmCache() — so without this lock a font switch can free the mini glyph
// arrays out from under prewarmStyle() (crash: null s.miniGlyphs mid-read/sort).
void TextSettingsActivity::applyFamily(const int listIndex, const bool asFallback) {
  RenderLock lock;
  const auto& font = fonts_[listIndex];
  if (font.settingIndex == BOOK_FONT_ROW) {
    // The family stays: it draws books that ship no fonts, and the preview.
    SETTINGS.publisherFonts = 1;
    currentFamilyIndex_ = listIndex;
    rebuildRowItems();  // adds the Fallback Font row
    return;
  }
  const uint8_t bookFontBefore = SETTINGS.publisherFonts;
  if (!asFallback) SETTINGS.publisherFonts = 0;
  if (font.isBuiltin) {
    SETTINGS.fontFamily = font.settingIndex;
    SETTINGS.sdFontFamilyName[0] = '\0';
    sdFontSystem.ensureLoaded(renderer, /*retryUnavailable=*/false);  // unloads the previously resident SD font
  } else if (registry_) {
    if (registry_->findFamily(font.name)) {
      strncpy(SETTINGS.sdFontFamilyName, font.name.c_str(), sizeof(SETTINGS.sdFontFamilyName) - 1);
      SETTINGS.sdFontFamilyName[sizeof(SETTINGS.sdFontFamilyName) - 1] = '\0';
      sdFontSystem.ensureLoaded(renderer, /*retryUnavailable=*/false);
    }
  }
  // A failed load clears the selection, so read back what is loaded rather than assume the pick.
  if (familyRow() == listIndex) {
    familyChosen_ = true;
  } else {
    SETTINGS.publisherFonts = bookFontBefore;
  }
  currentFamilyIndex_ = selectedFontRow();

  // The new family ships its own set of point sizes, and ensureLoaded() may have
  // snapped the selection into it.
  rebuildSizeList();
  rebuildRowItems();  // the Fallback Font row goes when Book Font is left
}

// Same RenderLock rationale as applyFamily(): a size change reloads the SD font
// file, which frees and replaces the SdCardFont the render task may be reading.
void TextSettingsActivity::applySize(int listIndex) {
  RenderLock lock;

  currentSizeIndex_ = listIndex;
  SETTINGS.fontPointSize = sizes_[listIndex].pointSize;
  sdFontSystem.ensureLoaded(renderer, /*retryUnavailable=*/false);
  rebuildRowItems();  // a font that fails to load is cleared, which can bring the Gothic font row back
}

void TextSettingsActivity::confirmLayoutRow(int row) {
  switch (static_cast<LayoutRow>(row)) {
    case LayoutRow::ParaSpacing:
      SETTINGS.extraParagraphSpacing = !SETTINGS.extraParagraphSpacing;
      requestUpdate();
      break;
    case LayoutRow::BookSideMargins:
      SETTINGS.bookCssMargins = !SETTINGS.bookCssMargins;
      requestUpdate();
      break;
    case LayoutRow::Furigana: {
      const bool chinese = profile_ != CrossPointSettings::TextProfileId::Japanese;
      optionPopup_.show(chinese ? StrId::STR_PINYIN_LABEL : StrId::STR_FURIGANA_LABEL, FURIGANA_IDS,
                        static_cast<int>(std::size(FURIGANA_IDS)), furiganaRow(SETTINGS.furigana), [this](int idx) {
                          RenderLock lock;
                          SETTINGS.furigana = FURIGANA_VALUES[idx];
                          rebuildRowItems();  // Furigana Size shows only while furigana is on
                        });
      requestUpdate();
      break;
    }
    case LayoutRow::FuriganaSize: {
      char labels[ruby::SIZE_COUNT][8];
      const char* options[ruby::SIZE_COUNT];
      for (int i = 0; i < ruby::SIZE_COUNT; ++i) {
        snprintf(labels[i], sizeof(labels[i]), tr(STR_PERCENT_VALUE_FORMAT), furiganaSizePercent(i));
        options[i] = labels[i];
      }
      const bool chinese = profile_ != CrossPointSettings::TextProfileId::Japanese;
      optionPopup_.showMessage(chinese ? tr(STR_PINYIN_SIZE) : tr(STR_FURIGANA_SIZE),
                               chinese ? tr(STR_PINYIN_SIZE_HELP) : tr(STR_FURIGANA_SIZE_HELP), options,
                               ruby::SIZE_COUNT, std::min<int>(SETTINGS.furiganaSize, ruby::SIZE_COUNT - 1),
                               [](int idx) { SETTINGS.furiganaSize = static_cast<uint8_t>(idx); });
      requestUpdate();
      break;
    }
    case LayoutRow::WordMarks:
      SETTINGS.lookupWordMarks = !SETTINGS.lookupWordMarks;
      requestUpdate();
      break;
    case LayoutRow::ParaIndentation: {
      // Rows: Book, Off, then 1-5 spaces.
      std::vector<std::string> options;
      options.reserve(paragraph_indent::MAX_SPACES + 2);
      options.push_back(tr(STR_INDENT_BOOK));
      options.push_back(tr(STR_STATE_OFF));
      for (int spaces = 1; spaces <= paragraph_indent::MAX_SPACES; ++spaces) options.push_back(std::to_string(spaces));
      const uint8_t current = SETTINGS.paragraphIndentSpaces;
      const int selected =
          current == paragraph_indent::BOOK ? 0 : std::min<int>(current, paragraph_indent::MAX_SPACES) + 1;
      optionPopup_.show(StrId::STR_PARAGRAPH_INDENTATION, options, selected, [](int idx) {
        SETTINGS.paragraphIndentSpaces = idx == 0 ? paragraph_indent::BOOK : static_cast<uint8_t>(idx - 1);
        SETTINGS.saveToFile();
      });
      requestUpdate();
      break;
    }
    case LayoutRow::LineSpacing:
      optionPopup_.show(StrId::STR_LINE_SPACING, LINE_SPACING_IDS, static_cast<int>(std::size(LINE_SPACING_IDS)),
                        SETTINGS.lineSpacing, [](int idx) { SETTINGS.lineSpacing = static_cast<uint8_t>(idx); });
      requestUpdate();
      break;
    case LayoutRow::Alignment:
      optionPopup_.show(StrId::STR_ALIGNMENT, ALIGNMENT_IDS, static_cast<int>(std::size(ALIGNMENT_IDS)),
                        SETTINGS.paragraphAlignment,
                        [](int idx) { SETTINGS.paragraphAlignment = static_cast<uint8_t>(idx); });
      requestUpdate();
      break;
    case LayoutRow::WordSpacing: {
      const int cur = (std::clamp<int>(SETTINGS.wordSpacing, WORD_SPACING_MIN, WORD_SPACING_MAX) - WORD_SPACING_MIN) /
                      WORD_SPACING_STEP;
      optionPopup_.show(StrId::STR_WORD_SPACING, WORD_SPACING_IDS, static_cast<int>(std::size(WORD_SPACING_IDS)), cur,
                        [](int idx) {
                          SETTINGS.wordSpacing = static_cast<uint8_t>(WORD_SPACING_MIN + idx * WORD_SPACING_STEP);
                          SETTINGS.saveToFile();
                        });
      requestUpdate();
      break;
    }
    case LayoutRow::CharacterSpacing:
      optionPopup_.show(StrId::STR_CHARACTER_SPACING, CHARACTER_SPACING_IDS,
                        static_cast<int>(std::size(CHARACTER_SPACING_IDS)), SETTINGS.characterSpacing, [](int idx) {
                          SETTINGS.characterSpacing = static_cast<uint8_t>(idx);
                          SETTINGS.saveToFile();
                        });
      requestUpdate();
      break;
    case LayoutRow::VerticalText: {
      uint8_t* setting = verticalTextSetting();
      if (!setting) break;
      const StrId title =
          profile_ == CrossPointSettings::TextProfileId::Japanese ? StrId::STR_TATEGAKI : StrId::STR_ZHIPAI;
      // The Layout rows can change with the direction (verticalLayout()).
      optionPopup_.show(title, VERTICAL_TEXT_IDS, static_cast<int>(std::size(VERTICAL_TEXT_IDS)), *setting,
                        [this, setting](int idx) {
                          RenderLock lock;
                          *setting = static_cast<uint8_t>(idx);
                          rebuildRowItems();
                        });
      requestUpdate();
      break;
    }
    case LayoutRow::ScreenMargin: {
      std::vector<std::string> options;
      options.reserve((MARGIN_MAX - MARGIN_MIN) / MARGIN_STEP + 1);
      for (int m = MARGIN_MIN; m <= MARGIN_MAX; m += MARGIN_STEP) options.push_back(std::to_string(m));
      const int cur = (std::clamp<int>(SETTINGS.screenMargin, MARGIN_MIN, MARGIN_MAX) - MARGIN_MIN) / MARGIN_STEP;
      optionPopup_.show(StrId::STR_SCREEN_MARGIN, options, cur,
                        [](int idx) { SETTINGS.screenMargin = static_cast<uint8_t>(MARGIN_MIN + idx * MARGIN_STEP); });
      requestUpdate();
      break;
    }

    default:
      break;
  }
}

bool TextSettingsActivity::layoutRowIsSwitch(const int row, bool& checked) const {
  switch (static_cast<LayoutRow>(row)) {
    case LayoutRow::ParaSpacing:
      checked = SETTINGS.extraParagraphSpacing != 0;
      return true;
    case LayoutRow::BookSideMargins:
      checked = SETTINGS.bookCssMargins != 0;
      return true;
    case LayoutRow::WordMarks:
      checked = SETTINGS.lookupWordMarks != 0;
      return true;
    default:
      return false;
  }
}

bool TextSettingsActivity::styleRowIsSwitch(const int row, bool& checked) const {
  switch (static_cast<StyleRow>(row)) {
    case StyleRow::FocusReading:
      checked = SETTINGS.focusReadingEnabled != 0;
      return true;
    case StyleRow::ReadingGuidelines:
      checked = SETTINGS.readingGuidelinesEnabled != 0;
      return true;
    case StyleRow::Hyphenation:
      if (hyphenationPackMissing_) return false;  // reads "Download" instead
      checked = SETTINGS.hyphenationEnabled != 0;
      return true;
    case StyleRow::EmbeddedStyle:
      checked = SETTINGS.embeddedStyle != 0;
      return true;
    case StyleRow::AntiAliasing:
      checked = SETTINGS.textAntiAliasing != 0;
      return true;
    default:
      return false;
  }
}

std::string TextSettingsActivity::layoutValueText(int row) const {
  switch (static_cast<LayoutRow>(row)) {
    case LayoutRow::LineSpacing: {
      const uint8_t v = SETTINGS.lineSpacing;
      return I18N.get(LINE_SPACING_IDS[v < std::size(LINE_SPACING_IDS) ? v : CrossPointSettings::LINE_SPACING_120]);
    }
    case LayoutRow::ParaIndentation: {
      if (SETTINGS.paragraphIndentSpaces == paragraph_indent::BOOK) return tr(STR_INDENT_BOOK);
      const int spaces = std::clamp<int>(SETTINGS.paragraphIndentSpaces, 0, paragraph_indent::MAX_SPACES);
      return spaces == 0 ? tr(STR_STATE_OFF) : std::to_string(spaces);
    }
    case LayoutRow::Alignment: {
      const uint8_t v = SETTINGS.paragraphAlignment;
      return v < std::size(ALIGNMENT_IDS) ? I18N.get(ALIGNMENT_IDS[v]) : I18N.get(StrId::STR_JUSTIFY);
    }
    case LayoutRow::WordSpacing:
      return std::to_string(SETTINGS.wordSpacing) + "%";
    case LayoutRow::CharacterSpacing: {
      const uint8_t v = SETTINGS.characterSpacing;
      return v < std::size(CHARACTER_SPACING_IDS) ? I18N.get(CHARACTER_SPACING_IDS[v])
                                                  : I18N.get(StrId::STR_SPACING_ZERO);
    }
    case LayoutRow::ScreenMargin:
      return std::to_string(SETTINGS.screenMargin);
    case LayoutRow::VerticalText: {
      const uint8_t* setting = verticalTextSetting();
      const uint8_t v = setting ? *setting : 0;
      return I18N.get(VERTICAL_TEXT_IDS[v < std::size(VERTICAL_TEXT_IDS) ? v : 0]);
    }
    case LayoutRow::Furigana:
      return I18N.get(FURIGANA_IDS[furiganaRow(SETTINGS.furigana)]);
    case LayoutRow::FuriganaSize: {
      char label[8];
      snprintf(label, sizeof(label), tr(STR_PERCENT_VALUE_FORMAT), furiganaSizePercent(SETTINGS.furiganaSize));
      return label;
    }

    // ParaSpacing, BookSideMargins and WordMarks draw switches -- see layoutRowIsSwitch().
    default:
      return "";
  }
}

void TextSettingsActivity::confirmStyleRow(int row) {
  switch (static_cast<StyleRow>(row)) {
    case StyleRow::FocusReading:
      SETTINGS.focusReadingEnabled = !SETTINGS.focusReadingEnabled;
      break;
    case StyleRow::ReadingGuidelines:
      SETTINGS.readingGuidelinesEnabled = !SETTINGS.readingGuidelinesEnabled;
      break;
    case StyleRow::Hyphenation:
      if (hyphenationPackMissing_) {
        // On, so the reader saves it to this book as it closes for the download.
        SETTINGS.hyphenationEnabled = 1;
        if (auto download = makeUniqueNoThrow<HyphenationPackDownloadActivity>(renderer, mappedInput, *hyphenationPack_,
                                                                               bookPath_)) {
          activityManager.replaceActivity(std::move(download));
        }
        return;
      }
      SETTINGS.hyphenationEnabled = !SETTINGS.hyphenationEnabled;
      break;
    case StyleRow::EmbeddedStyle:
      SETTINGS.embeddedStyle = !SETTINGS.embeddedStyle;
      break;
    case StyleRow::AntiAliasing:
      SETTINGS.textAntiAliasing = !SETTINGS.textAntiAliasing;
      break;

    default:
      return;
  }
  requestUpdate();
}

int TextSettingsActivity::listCount() const { return layoutFirstRow() + visibleLayoutRows(nullptr) + styleRowCount(); }

// Only the rows the book's layout engine reads, so a hidden row never keeps changing the page.
// Vertical text uses line spacing, character spacing (the step down a column) and the screen
// margin; horizontal text -- Japanese included -- applies every row.
int TextSettingsActivity::visibleLayoutRows(LayoutRow* out) const {
  static constexpr LayoutRow VERTICAL[] = {LayoutRow::LineSpacing, LayoutRow::CharacterSpacing,
                                           LayoutRow::ScreenMargin};
  int count = 0;
  const auto add = [&](const LayoutRow row) {
    if (out) out[count] = row;
    count++;
  };
  if (verticalTextSetting()) add(LayoutRow::VerticalText);
  if (verticalLayout()) {
    for (const LayoutRow row : VERTICAL) add(row);
  } else {
    for (int i = 0; i < static_cast<int>(LayoutRow::VerticalText); i++) add(static_cast<LayoutRow>(i));
  }
  if (cjkProfile()) {
    add(LayoutRow::Furigana);
    if (SETTINGS.furigana) add(LayoutRow::FuriganaSize);
    add(LayoutRow::WordMarks);
  }
  return count;
}

bool TextSettingsActivity::cjkProfile() const {
  return profile_ == CrossPointSettings::TextProfileId::Japanese ||
         profile_ == CrossPointSettings::TextProfileId::TraditionalChinese ||
         profile_ == CrossPointSettings::TextProfileId::SimplifiedChinese;
}

bool TextSettingsActivity::verticalLayout() const {
  if (editStoredProfile_) return false;
  const uint8_t* setting = verticalTextSetting();
  if (!setting || *setting == initialVerticalMode_) return verticalText_;
  return CrossPointSettings::verticalFor(*setting, bookRtl_);
}

uint8_t* TextSettingsActivity::verticalTextSetting() const {
  // In a book, only while the profile is the book's own: after a Book Language change it is the
  // old one until the book reopens, and the book follows its new script's setting.
  if (!editStoredProfile_ && textprofile::script(profile_) != bookScript_) return nullptr;
  if (profile_ == CrossPointSettings::TextProfileId::Japanese) return &SETTINGS.tategaki;
  if (profile_ == CrossPointSettings::TextProfileId::TraditionalChinese) return &SETTINGS.zhipai;
  if (profile_ == CrossPointSettings::TextProfileId::SimplifiedChinese) return &SETTINGS.zhipaiSimplified;
  return nullptr;
}

TextSettingsActivity::LayoutRow TextSettingsActivity::layoutRowAt(const int visibleIndex) const {
  LayoutRow rows[static_cast<int>(LayoutRow::Count)];
  const int count = visibleLayoutRows(rows);
  return visibleIndex >= 0 && visibleIndex < count ? rows[visibleIndex] : LayoutRow::Count;
}

int TextSettingsActivity::visibleStyleRows(StyleRow* out) const {
  int count = 0;
  const auto add = [&](const StyleRow row) {
    if (out) out[count] = row;
    count++;
  };
  if (!cjkBook_) add(StyleRow::FocusReading);
  add(StyleRow::ReadingGuidelines);
  if (!cjkBook_) add(StyleRow::Hyphenation);
  add(StyleRow::EmbeddedStyle);
  add(StyleRow::AntiAliasing);
  return count;
}

TextSettingsActivity::StyleRow TextSettingsActivity::styleRowAt(const int visibleIndex) const {
  StyleRow rows[static_cast<int>(StyleRow::Count)];
  const int count = visibleStyleRows(rows);
  return visibleIndex >= 0 && visibleIndex < count ? rows[visibleIndex] : StyleRow::Count;
}

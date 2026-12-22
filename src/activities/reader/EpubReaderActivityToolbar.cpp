// The toolbar reader menu of EpubReaderActivity: its panels, popups and overlay painting.

#include <BoardConfig.h>
#include <DictIndex.h>
#include <GfxRenderer.h>
#include <HalDisplay.h>
#include <HalFrontlight.h>
#include <I18n.h>
#include <Logging.h>
#include <Memory.h>
#include <strings.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <iterator>

#include "ClippingStore.h"
#include "CrossPointSettings.h"
#include "EpubReaderActivity.h"
#include "EpubReaderUtils.h"
#include "MappedInputManager.h"
#include "ReaderFontSizes.h"
#include "ReaderToolbarUi.h"
#include "ReaderUtils.h"
#include "SdCardFontSystem.h"
#include "activities/ActivityManager.h"
#include "activities/settings/TextSettingsActivity.h"
#include "util/GeminiConfig.h"
#include "util/HyphenationPacks.h"

namespace {
// Where `pt`, or the size nearest to it, is in `sizes`.
int pointSizeIndex(const std::vector<uint8_t>& sizes, const uint8_t pt) {
  const uint8_t cur = snapToNearestPointSize(sizes, pt);
  int idx = 0;
  for (size_t i = 0; i < sizes.size(); ++i) {
    if (sizes[i] == cur) idx = static_cast<int>(i);
  }
  return idx;
}

uint8_t steppedPointSize(const std::vector<uint8_t>& sizes, const uint8_t pt, const int step) {
  return sizes[std::clamp(pointSizeIndex(sizes, pt) + step, 0, static_cast<int>(sizes.size()) - 1)];
}
}  // namespace

bool EpubReaderActivity::usesToolbarMenu() const {
  // Both board classes drive the same chrome: touch through the FreeInkUI tap
  // targets, buttons through the focused-tool pill and the panel cursor.
  return SETTINGS.readerMenuStyle == CrossPointSettings::READER_MENU_TOOLBAR;
}

bool EpubReaderActivity::paintOwedOverlay() {
  switch (const OwedOverlayOp owed = takeOwedOverlayOp()) {
    case OwedOverlayOp::PaintFirstOpen:
    case OwedOverlayOp::PaintOver: {
      // The page is still in the framebuffer: paint the chrome over it instead of rendering it.
      const bool firstOpen = owed == OwedOverlayOp::PaintFirstOpen;
      if (overlayDrawn() && toolbarUi && usesToolbarMenu() && chapter() && !pageBufferStale) {
        paintOverlayOnPage(firstOpen);
        return true;
      }
      break;
    }
    case OwedOverlayOp::Close:
      // The loop drops overlay and toolbarUi once this returns; draw the page back now.
      if (restorePageUnderOverlay()) return true;
      break;  // render() draws the clean page
    case OwedOverlayOp::None:
      break;
  }
  return false;
}

panelcontrols::Book EpubReaderActivity::panelBook() const {
  return {.cjk = bookSettings_.isCjk(),
          .chinese = bookSettings_.isChinese(),
          .canBeVertical = bookSettings_.mayBeVertical(),
          .furigana = useFurigana(),
          .furiganaSize = bookSettings_.furiganaSize(),
          .focusReading = SETTINGS.focusReadingEnabled != 0};
}

panelcontrols::PageValues EpubReaderActivity::pageValues() const {
  return {.fontPointSize = SETTINGS.fontPointSize,
          .lineSpacing = SETTINGS.lineSpacing,
          .screenMargin = SETTINGS.screenMargin,
          .paragraphAlignment = SETTINGS.paragraphAlignment,
          .orientation = SETTINGS.orientation,
          .vertical = useVerticalText()};
}

void EpubReaderActivity::changeTextControl(const TextControl control, const int option, const int step) {
  // What a live re-layout depends on: an unchanged value (a step at its limit) does no work.
  const auto layoutState = [] {
    return std::array<uint8_t, 5>{SETTINGS.fontPointSize, SETTINGS.lineSpacing, SETTINGS.screenMargin,
                                  SETTINGS.paragraphAlignment, SETTINGS.focusReadingEnabled};
  };
  const auto before = layoutState();
  switch (control) {
    case TextControl::Size: {
      const auto sizes = SdCardFontSystem::selectablePointSizes(&sdFontSystem.registry(), bookSettings_.fontScript());
      if (sizes.empty()) return;
      const uint8_t next = steppedPointSize(sizes, SETTINGS.fontPointSize, option >= 0 ? (option == 0 ? -1 : 1) : step);
      if (next == SETTINGS.fontPointSize) return;
      SETTINGS.fontPointSize = next;
      break;
    }
    case TextControl::LineSpacing:
      SETTINGS.lineSpacing = panelcontrols::changedLineSpacing(SETTINGS.lineSpacing, option, step);
      break;
    case TextControl::Margins:
      SETTINGS.screenMargin = panelcontrols::changedMargin(SETTINGS.screenMargin, option, step);
      break;
    case TextControl::Alignment:
      SETTINGS.paragraphAlignment = panelcontrols::changedAlignment(SETTINGS.paragraphAlignment, option, step);
      break;
    case TextControl::FocusReading:
      SETTINGS.focusReadingEnabled = SETTINGS.focusReadingEnabled ? 0 : 1;
      break;
    case TextControl::Orientation: {
      const uint8_t target = panelcontrols::changedOrientation(SETTINGS.orientation, option, step);
      if (target == SETTINGS.orientation) return;
      applyOrientation(target);
      discardOverlayPage();  // laid out for the old orientation
      requestUpdate();
      return;
    }
    case TextControl::Writing:
    case TextControl::Furigana: {
      // Pass the other override's CURRENT state so applyVerticalFuriganaOverride() leaves it alone:
      // it acts only on a value that differs from what is in effect.
      const int8_t verticalNow = useVerticalText() ? 1 : 0;
      const int8_t furiganaNow = useFurigana() ? 1 : 0;
      int8_t vertical = verticalNow;
      int8_t furigana = furiganaNow;
      if (control == TextControl::Writing) {
        vertical = static_cast<int8_t>(option >= 0 ? (option == 1 ? 1 : 0) : 1 - verticalNow);
      } else {
        furigana = static_cast<int8_t>(1 - furiganaNow);
      }
      if (vertical == verticalNow && furigana == furiganaNow) return;
      applyVerticalFuriganaOverride(vertical, furigana);
      // Vertical drops the section; furigana is a section-cache layout parameter. Either way the
      // stored page snapshot no longer matches what will be drawn.
      discardOverlayPage();
      requestUpdate();
      return;
    }
    case TextControl::Font:
      showFontPopup();
      return;
    case TextControl::FuriganaSize:
      showFuriganaSizePopup();
      return;
    case TextControl::MoreSettings:
      openTextSettingsFromPanel();
      return;
  }
  if (layoutState() != before) applyTextSettingLive();
}

// Live apply: persist, re-paginate, and let renderBook() redraw the page with
// the open panel back on top -- the book itself is the preview.
void EpubReaderActivity::applyTextSettingLive() {
  applyReaderTextSettings(/*persist=*/false);
  textSettingsDirty = true;
  relayoutsRequested_.fetch_add(1);
  discardOverlayPage();  // the stored page is laid out with the old settings
  requestUpdate();
}

// Furigana Size for this book, with a line on what a larger size costs. Like the Furigana toggle,
// it becomes the book's own choice.
void EpubReaderActivity::showFuriganaSizePopup() {
  char labels[ruby::SIZE_COUNT][8];
  const char* options[ruby::SIZE_COUNT];
  for (int i = 0; i < ruby::SIZE_COUNT; ++i) {
    snprintf(labels[i], sizeof(labels[i]), tr(STR_PERCENT_VALUE_FORMAT),
             static_cast<unsigned>((ruby::SIZE_SCALES[i] * 100 + 128) / 256));
    options[i] = labels[i];
  }
  overlayPopup.showMessage(bookSettings_.isChinese() ? tr(STR_PINYIN_SIZE) : tr(STR_FURIGANA_SIZE),
                           bookSettings_.isChinese() ? tr(STR_PINYIN_SIZE_HELP) : tr(STR_FURIGANA_SIZE_HELP), options,
                           ruby::SIZE_COUNT, bookSettings_.furiganaSize(), [this](const int idx) {
                             if (idx < 0 || idx >= ruby::SIZE_COUNT || idx == bookSettings_.furiganaSize()) return;
                             {
                               RenderLock lock(*this);  // the render task reads the override
                               bookSettings_.setFuriganaSize(idx);
                             }
                             // A section-cache layout parameter, like the Furigana toggle.
                             discardOverlayPage();
                             requestUpdate();
                           });
  paintOverlayPopup();
}

// The point sizes this book can render at, as a picker (Select on the Size row).
void EpubReaderActivity::showSizePopup() {
  const auto sizes = SdCardFontSystem::selectablePointSizes(&sdFontSystem.registry(), bookSettings_.fontScript());
  if (sizes.empty()) return;
  std::vector<std::string> labels;
  labels.reserve(sizes.size());
  for (const uint8_t size : sizes) labels.push_back(std::to_string(size) + " pt");
  const int curIdx = pointSizeIndex(sizes, SETTINGS.fontPointSize);
  overlayPopup.show(StrId::STR_FONT_SIZE, labels, curIdx, [this, sizes](int idx) {
    if (idx < 0 || idx >= static_cast<int>(sizes.size())) return;
    applyPageDraft();  // first, or closing the toolbar would put the drafted size back
    SETTINGS.fontPointSize = sizes[idx];
    applyTextSettingLive();
  });
  paintOverlayPopup();
}

void EpubReaderActivity::stepPageDraft(const TextControl control, const int step) {
  if (!pageDraft_.active()) pageDraft_.start(pageValues());
  if (control != TextControl::Size) {
    pageDraft_.step(control, step);
    return;
  }
  const auto sizes = SdCardFontSystem::selectablePointSizes(&sdFontSystem.registry(), bookSettings_.fontScript());
  if (!sizes.empty()) pageDraft_.setPointSize(steppedPointSize(sizes, pageDraft_.values().fontPointSize, step));
}

// One re-layout for every Page change the buttons drafted.
void EpubReaderActivity::applyPageDraft() {
  if (!pageDraft_.active()) return;
  const panelcontrols::PageValues d = pageDraft_.take();
  if (d.fontPointSize != SETTINGS.fontPointSize || d.lineSpacing != SETTINGS.lineSpacing ||
      d.screenMargin != SETTINGS.screenMargin || d.paragraphAlignment != SETTINGS.paragraphAlignment) {
    SETTINGS.fontPointSize = d.fontPointSize;
    SETTINGS.lineSpacing = d.lineSpacing;
    SETTINGS.screenMargin = d.screenMargin;
    SETTINGS.paragraphAlignment = d.paragraphAlignment;
    applyTextSettingLive();
  }
  if (d.orientation != SETTINGS.orientation) {
    applyOrientation(d.orientation);
    discardOverlayPage();
    requestUpdate();
  }
  if (d.vertical != useVerticalText()) {
    applyVerticalFuriganaOverride(d.vertical ? 1 : 0, -1);
    discardOverlayPage();
    requestUpdate();
  }
}

// The installed font families, as a picker (Select on the Font row). Keep the rows and order in
// step with TextSettingsActivity::rebuildFamilyList(), without Manage Fonts.
void EpubReaderActivity::showFontPopup() {
  struct Family {
    std::string label;
    std::string name;  // empty: the built-in Noto Serif
  };
  const auto& registry = sdFontSystem.registry();
  const auto& families = registry.getFamilies();
  std::vector<Family> fonts;  // a handful of families, freed when the popup is set up
  fonts.reserve(families.size() + 1);
  const int bookFontRows = CrossPointSettings::bookFontAvailable() && bookHasFonts_ ? 1 : 0;
  fonts.push_back({tr(STR_NOTO_SERIF), ""});
  for (const auto& f : families) {
    if (SdCardFontSystem::isHiddenCjkExtension(f.name, &registry)) continue;
    if (SdCardFontSystem::isCoverageVariant(f.name, &registry)) continue;
    fonts.push_back({SdCardFontSystem::pickerLabel(f.name, &registry), f.name});
  }
  std::sort(fonts.begin(), fonts.end(),
            [](const Family& a, const Family& b) { return strcasecmp(a.label.c_str(), b.label.c_str()) < 0; });
  std::vector<std::string> labels;
  std::vector<std::string> names;
  labels.reserve(fonts.size() + bookFontRows);
  names.reserve(fonts.size() + bookFontRows);
  int curIdx = -1;  // stays when the chosen family is not installed
  if (bookFontRows) {
    labels.push_back(tr(STR_BOOK_FONT));
    names.emplace_back();
  }
  for (auto& f : fonts) {
    if (f.name == SETTINGS.sdFontFamilyName) curIdx = static_cast<int>(names.size());
    labels.push_back(std::move(f.label));
    names.push_back(std::move(f.name));
  }
  if (bookFontRows && SETTINGS.bookFontSelected()) curIdx = 0;
  overlayPopup.show(StrId::STR_FONT, std::move(labels), std::max(curIdx, 0),
                    [this, curIdx, names = std::move(names)](int idx) {
                      if (idx < 0 || idx >= static_cast<int>(names.size()) || idx == curIdx) return;
                      if (CrossPointSettings::bookFontAvailable() && bookHasFonts_ && idx == 0) {
                        SETTINGS.publisherFonts = 1;  // the family stays, for books that ship no fonts
                        applyTextSettingLive();
                        return;
                      }
                      SETTINGS.publisherFonts = 0;
                      if (names[idx].empty()) {
                        SETTINGS.fontFamily = CrossPointSettings::NOTOSERIF;
                        SETTINGS.sdFontFamilyName[0] = '\0';
                      } else {
                        strncpy(SETTINGS.sdFontFamilyName, names[idx].c_str(), sizeof(SETTINGS.sdFontFamilyName) - 1);
                        SETTINGS.sdFontFamilyName[sizeof(SETTINGS.sdFontFamilyName) - 1] = '\0';
                      }
                      applyTextSettingLive();  // loads the family; a failed load falls back to the built-in font
                    });
  paintOverlayPopup();
}

// The full text settings (font picker with live preview, spacing, hyphenation, ...): the same
// screen Settings uses. Back returns to the Text panel.
void EpubReaderActivity::openTextSettingsFromPanel() {
  applyPageDraft();  // first, or it would overwrite what the screen changes
  {
    RenderLock lock;  // the render task may be painting the panel; the picker paints the framebuffer next
    overlay = Overlay::None;
    overlayPopup.dismiss();
    discardOverlayPage();
    settleOverlayRefresh();
  }
  dropSectionsKeepingPosition();  // room for the picker; reloaded on return
  bookSettings_.rememberTextProfile();
  auto textSettings =
      makeUniqueNoThrow<TextSettingsActivity>(renderer, mappedInput, &sdFontSystem.registry(),
                                              bookSettings_.textProfile(), bookSettings_.script(), useVerticalText(),
                                              /*editStoredProfile=*/false, epub->pageProgressionRtl());
  if (!textSettings) return showLowMemory();
  textSettings->setHyphenationPack(hyphpacks::packFor(epub->getLanguage()), epub->getPath());
  textSettings->setBookFontOffered(bookHasFonts_);
  startActivityForResult(std::move(textSettings), [this](const ActivityResult&) {
    followTextProfileChanges();
    applyReaderTextSettings();
    overlay = Overlay::Text;  // back to the Text panel
    cursor_.setRow(0);
    if (toolbarUi) toolbarUi->begin();  // the picker drew its own FUI screen
    requestUpdate();                    // re-render page + Text panel
  });
}

// The page snapshot is a convenience (closing the toolbar redraws without re-rendering); it is
// skipped when it would leave the next render short.
void EpubReaderActivity::storeOverlayPage() {
  static constexpr size_t HEADROOM = 16 * 1024;
  overlayPageStored = renderer.storeBwBuffer(HEADROOM);
}

void EpubReaderActivity::discardOverlayPage() {
  if (!overlayPageStored) return;
  renderer.discardStoredBwBuffer();
  overlayPageStored = false;
}

// Push freshly painted overlay chrome. Where the panel supports it the refresh
// is fired deferred: the loop keeps polling input while the waveform runs, so
// the chrome answers taps and buttons the moment it is visible instead of only
// after a blocking displayBuffer() returns. Caller must hold the RenderLock.
void EpubReaderActivity::pushOverlayRefresh() {
  if (renderer.supportsAsyncRefresh()) {
    renderer.displayBufferAsync(HalDisplay::FAST_REFRESH);
    overlayRefreshPending = true;
  } else {
    renderer.displayBuffer(HalDisplay::FAST_REFRESH);
  }
}

// Wait out a pending deferred overlay refresh and reseed the panel's
// differential baseline from the framebuffer: the shadow-free async path skips
// the post-refresh resync, so without this the next FAST diff would run
// against the frame from before the chrome and leave stale pixels on the
// glass. Caller must hold the RenderLock.
void EpubReaderActivity::settleOverlayRefresh() {
  if (!overlayRefreshPending) return;
  overlayRefreshPending = false;
  renderer.cleanupGrayscaleWithFrameBuffer();  // waits, then reseeds the baseline
}

void EpubReaderActivity::openOverlay(Overlay target) {
  mappedInput.resetHomeButtonInput();
  requestVerticalBuildNotice();
  // The render task draws chrome only once overlayReady_ is true (overlayDrawn() reads it first, with
  // acquire). It goes false before anything else changes, and the fence keeps the plain writes to
  // overlay and toolbarUi below from moving ahead of it; the release store at the end publishes them.
  overlayReady_.store(false, std::memory_order_release);
  std::atomic_thread_fence(std::memory_order_seq_cst);
  // Reopened before the loop applied an owed close: cancel the close. If its render already ran, the
  // page on screen is bare and this is a first open.
  bool pageBare = false;
  if (overlayClosePending_) {
    pageBare = takeOwedOverlayOp() != OwedOverlayOp::Close;
    overlayClosePending_ = false;
  }
  // While chrome is drawn the render task may be painting it: change it under the lock, held for the
  // setup only. A first open takes the lock only if it is free, and otherwise relies on overlayReady_.
  // Contents and More still wait for it: they read the chapter.
  std::optional<RenderLock> setupLock;
  if (overlay != Overlay::None && !pageBare) {
    setupLock.emplace();
  } else {
    setupLock.emplace(RenderLock::Try{});
  }
  // Same as openReaderMenu(): allocate first, and leave the overlay closed if the
  // heap cannot spare it. std::make_unique would abort() here instead -- with
  // -fno-exceptions a failed bare `new` never returns null.
  if (!toolbarUi) {
    toolbarUi = makeUniqueNoThrow<ReaderToolbarUi>(renderer);
    if (!toolbarUi) {
      LOG_ERR("ERS", "OOM: reader toolbar, staying on the page");
      overlayReady_.store(true, std::memory_order_release);
      return;
    }
  }
  const Overlay previous = pageBare ? Overlay::None : overlay;
  overlay = target;
  if (previous == Overlay::None) {
    toolbarUi->begin();
    pageDraft_.drop();
    cursor_.setTranslateShown(gemini::hasKey());
  }
  const bool cursorShown = !mappedInput.hasTouch();
  switch (target) {
    case Overlay::Toolbar:
      cursor_.openToolbar(cursorShown);
      break;
    case Overlay::Contents: {
      // Fresh viewport opening on the current chapter, cursor shown or not.
      const int row = std::max(0, currentTocIndex());
      cursor_.openPanel(row, cursorShown);
      toolbarUi->nav().reset(row);
      toolbarUi->nav().top = row;
      break;
    }
    case Overlay::Text:
    case Overlay::Page:
      cursor_.openPanel(0, cursorShown);
      toolbarUi->nav().reset();
      break;
    case Overlay::More:
      cursor_.openPanel(0, cursorShown);
      buildMoreActions();
      toolbarUi->nav().reset();
      break;
    default:
      break;
  }
  overlayReady_.store(true, std::memory_order_release);
  setupLock.reset();

  // The page is already on screen and still in the framebuffer, so paint the
  // chrome straight onto it and push one refresh. requestUpdate() would
  // re-render the whole page first: slow, and visibly wrong, since that repaint
  // lands before the overlay does.
  //
  // Refresh mode: FAST for every overlay paint, first open included. The AA
  // pass only grays glyph edges, and residue a FAST differential leaves under
  // the sheet has not shown in practice; it also self-heals on the
  // Xteink-class panels, whose close path re-renders the page. If text or
  // images ever visibly ghost through the chrome, restore a HALF cleanup on
  // the first open (see #2190 for the mechanism).
  // Serialize against the render task: renderBook may be mid-page (status bar
  // included) in the shared framebuffer, and painting the chrome from the loop
  // task at the same time interleaves the two frames. Never wait for it: the
  // render task holds the lock through a whole refresh. It paints the chrome the
  // same way once it is free (render()).
  if (!chapter() || pageBufferStale) {
    requestUpdate();  // no page in the framebuffer: renderBook() draws the overlay once it is
    return;
  }
  RenderLock lock{RenderLock::Try{}};
  // Read again: a render that just ended can have left the framebuffer white.
  if (lock.held() && !pageBufferStale) {
    paintOverlayOnPage(previous == Overlay::None);
    return;
  }
  oweOverlayPaint(previous == Overlay::None);
  requestUpdate();
}

void EpubReaderActivity::oweOverlayPaint(const bool firstOpen) {
  const auto want = static_cast<uint8_t>(firstOpen ? OwedOverlayOp::PaintFirstOpen : OwedOverlayOp::PaintOver);
  uint8_t current = owedOverlayOp_.load();
  // PaintOver never replaces a first open; any paint replaces None or a cancelled close.
  while (current != static_cast<uint8_t>(OwedOverlayOp::PaintFirstOpen) &&
         !owedOverlayOp_.compare_exchange_weak(current, want)) {
  }
}

void EpubReaderActivity::paintOverlayOnPage(const bool firstOpen) {
  owedOverlayOp_.store(static_cast<uint8_t>(OwedOverlayOp::None));
  settleOverlayRefresh();
  if (firstOpen) {
    // Snapshot the clean page so stepping back from a panel to the toolbar
    // (and closing, where supported) can restore it without a re-render.
    storeOverlayPage();
  } else if (overlayPageStored) {
    // Overlay -> overlay: wipe the previous chrome (toolbar header, sheet,
    // progress row) back to the clean page so none of it shows around or
    // through the new sheet; re-store for the next transition. No baseline
    // resync: the glass still shows the old chrome, and the differential
    // must keep diffing against it to erase it.
    renderer.restoreBwBuffer(/*resyncPanelBaseline=*/false);
    storeOverlayPage();
  }
  renderOverlay();
  pushOverlayRefresh();
}

// Grayscale panels re-render to restore AA; other boards restore the B/W snapshot.
void EpubReaderActivity::closeOverlayToPage() {
  applyPageDraft();
  // loop() saves it once the relayout is done (see canSaveTextSettings()).
  if (canSaveTextSettings()) saveTextSettingsIfDirty();
  mappedInput.resetHomeButtonInput();
  // Never waits for the render task, which holds the lock through a whole refresh: a busy one draws
  // the page back at the start of its next render(), and the loop drops the overlay after it.
  RenderLock lock{RenderLock::Try{}};
  if (!lock.held()) {
    closeSnapshotStale_ = false;
    overlayClosePending_ = true;
    oweOverlayClose();
    requestUpdate();
    return;
  }
  const bool restored = restorePageUnderOverlay();
  overlay = Overlay::None;
  overlayPopup.dismiss();          // an option picker cannot outlive its panel
  toolbarUi.reset();               // ~1 KB of interaction table + props, only needed while open
  if (!restored) requestUpdate();  // redraw the clean page
}

void EpubReaderActivity::applyPendingOverlayClose() {
  // The close render has run once the owed op is taken; until then the chrome may still be drawn.
  if (!overlayClosePending_ || static_cast<OwedOverlayOp>(owedOverlayOp_.load()) == OwedOverlayOp::Close) return;
  RenderLock lock{RenderLock::Try{}};
  if (!lock.held()) return;  // the next loop frame
  overlayClosePending_ = false;
  overlay = Overlay::None;
  overlayPopup.dismiss();
  toolbarUi.reset();
}

bool EpubReaderActivity::restorePageUnderOverlay() {
  // Render lock held. The snapshot is the page under the chrome. Xteink-class panels re-render it to
  // restore AA; the EEGO restores it with a HALF pass, which also clears what its fast waveform
  // leaves behind. A build that finished or lent the framebuffer under the overlay needs the page
  // rendered again.
  owedOverlayOp_.store(static_cast<uint8_t>(OwedOverlayOp::None));
  const bool restore = (!ReaderUtils::xteinkClassPanel() || BoardConfig::isEegoA4()) && overlayPageStored &&
                       !pageBufferStale && !verticalLoad_.finished() && !closeSnapshotStale_.exchange(false);
  if (restore) {
    settleOverlayRefresh();
    // No baseline resync: the glass shows the chrome, and erasing it needs
    // the differential to keep diffing against the last pushed frame.
    renderer.restoreBwBuffer(/*resyncPanelBaseline=*/false);
    overlayPageStored = false;
    activityManager.syncGlyphSlab();  // back on the page, which renders nothing to apply it
    renderer.displayBuffer(BoardConfig::isEegoA4() ? HalDisplay::HALF_REFRESH : HalDisplay::FAST_REFRESH);
    return true;
  }
  // A build that finished under the overlay keeps its early page: render() repaints it with the
  // status bar, which erases the chrome.
  if (verticalLoad_.finished() && !pageBufferStale) {
    earlyPageNeedsRepaint_ = true;
  } else if (BoardConfig::isEegoA4()) {
    pagesUntilFullRefresh = 1;
  }
  discardOverlayPage();
  return false;
}

void EpubReaderActivity::renderOverlay() {
  if (!epub || !chapter() || !toolbarUi) return;
  activityManager.syncGlyphSlab();  // panels are drawn from the loop task too, not only render()

  // Read once: the loop task can change it during the paint (dismissPanel()).
  const Overlay shown = overlay;
  ReaderToolbarUi::Model model;
  // The dock's button cursor is tap-first (same convention as the panel lists): it only
  // shows once a button has moved it. On a panel the open tool is underlined instead.
  model.toolbarFocus = cursor_.drawnControl(shown == Overlay::Toolbar);
  model.activeTool = shown == Overlay::Toolbar ? -1 : cursor_.openTool();
  model.hideTranslate = !cursor_.translateShown();
  // Strings the model points at live here until render() returns.
  std::string chapterTitle, pageInfo, fontName;

  if (shown == Overlay::Toolbar) {
    chapterTitle = currentChapterTitle();
    // The same numbers as the status bar: pages of the ToC chapter, not of this spine file.
    const auto [currentPage, pageCount, bookPercent] = chapterPageInfo();
    const float bookProgress = bookPercent / 100.0f;
    pageInfo = std::to_string(currentPage) + "/" + std::to_string(pageCount) + " \xC2\xB7 " +
               std::to_string(EpubReaderUtils::shownBookPercent(bookPercent)) + "%";
    model.chapterTitle = chapterTitle.c_str();
    model.bookmarked = bookmarks_.pageBookmarked();
    model.pageInfo = pageInfo.c_str();
    model.progressPermille = std::clamp(static_cast<int>(bookProgress * 1000.0f + 0.5f), 0, 1000);
    toolbarUi->setModel(model);
    toolbarUi->render();
    return;
  }

  // Panels (Contents / Text / More): a bottom sheet over the page.
  model.panel = true;
  if (!mappedInput.hasTouch()) {
    model.denseRows = true;
  }
  // Tap-first: the cursor is only drawn once a button has moved it, so a
  // tapped row does not stay inverted after its action.
  model.selectedIndex = cursor_.drawnRow();
  if (shown == Overlay::Contents) {
    model.itemCount = epub->getTocItemsCount();
    model.rowText = [this](int i) {
      const auto item = epub->getTocItem(i);
      const int depth = item.level > 1 ? (item.level - 1) * 2 : 0;
      return std::string(depth, ' ') + item.title;
    };
  } else if (isControlPanel(shown)) {
    if (bookHasFonts_ && SETTINGS.bookFontSelected()) {
      fontName = tr(STR_BOOK_FONT);
    } else if (SETTINGS.sdFontFamilyName[0] != '\0') {
      fontName = SdCardFontSystem::pickerLabel(SETTINGS.sdFontFamilyName, &sdFontSystem.registry());
    } else {
      fontName = tr(STR_NOTO_SERIF);
    }
    // A draft shows what closing the toolbar will apply.
    controlRows_.build(controlPanel(shown), panelBook(), pageDraft_.active() ? pageDraft_.values() : pageValues(),
                       fontName.c_str());
    // A control can drop out (Writing off removes it). The cursor is the loop task's, which moves it onto
    // a row that exists with the next input.
    model.selectedIndex = std::min(model.selectedIndex, controlRows_.count() - 1);
    model.textRows = controlRows_.rows();
    model.textRowCount = controlRows_.count();
    model.pageGrid = shown == Overlay::Page;
    toolbarUi->setModel(model);
    toolbarUi->render();
    return;
  } else {
    model.itemCount = static_cast<int>(moreItems.size());
    model.fitAllRows = true;
    model.rowText = [this](int i) { return moreRowName(i); };
    model.rowValue = [this](int i) { return moreRowValue(i); };
    model.rowToggleState = [this](int i) {
      if (i < 0 || i >= static_cast<int>(moreItems.size())) return -1;
      switch (moreItems[i].action) {
        case EpubReaderMenuActivity::MenuAction::NIGHT_MODE:
          return SETTINGS.screenInverted ? 1 : 0;
        case EpubReaderMenuActivity::MenuAction::BLUETOOTH:
          return SETTINGS.ble.enabled ? 1 : 0;
        case EpubReaderMenuActivity::MenuAction::FRONTLIGHT:
          return Frontlight.isOn() ? 1 : 0;
        default:
          return -1;
      }
    };
  }
  toolbarUi->setModel(model);
  toolbarUi->render();
}

// Redraws the open overlay. Never waits for the render task (it holds the lock through a whole
// refresh): a busy one paints the chrome itself next, over the snapshot when there is one.
void EpubReaderActivity::redrawOverlay() {
  RenderLock lock{RenderLock::Try{}};  // the render task shares the framebuffer
  if (!lock.held()) {
    oweOverlayPaint(/*firstOpen=*/false);
    requestUpdate();
    return;
  }
  settleOverlayRefresh();
  renderOverlay();
  pushOverlayRefresh();
}

// Jump to another spine item (chapter scrub). The overlay stays up and is
// re-drawn over the new page by renderBook().
void EpubReaderActivity::scrubToSpine(int target) {
  const int spineCount = epub->getSpineItemsCount();
  target = std::clamp(target, 0, spineCount - 1);
  if (target != currentSpineIndex) {
    RenderLock lock;
    moveTo(target);
    // The snapshot shows the old chapter; holding its ~48 KB through the
    // section load starves the new page's font caches and gray pass.
    discardOverlayPage();
  }
  requestUpdate();
}

void EpubReaderActivity::handleOverlayPopupInput() {
  overlayPopup.handleInput(mappedInput, [this] {
    if (overlayPopup.isActive()) {
      paintOverlayPopup();  // highlight moved
      return;
    }
    // Dismissed or selected: erase the dialog -- clean page back, then the
    // panel over it (the dialog can overhang the sheet onto the page).
    RenderLock lock;
    settleOverlayRefresh();
    if (overlayPageStored) {
      renderer.restoreBwBuffer(/*resyncPanelBaseline=*/false);
      storeOverlayPage();
      renderOverlay();
      pushOverlayRefresh();
    } else {
      requestUpdate();
    }
  });
}

bool EpubReaderActivity::handleToolbarTouch(const ReaderToolbarUi::Routed& routed) {
  switch (routed.event) {
    case ReaderToolbarUi::Event::Dismiss:
      closeOverlayToPage();
      return true;
    case ReaderToolbarUi::Event::Tool:
      cursor_.setControlTool(routed.value);
      openTool(routed.value);
      return true;
    case ReaderToolbarUi::Event::Bookmark:
      toggleBookmarkInToolbar();
      return true;
    case ReaderToolbarUi::Event::PrevChapter:
      scrubToSpine(currentSpineIndex - 1);
      return true;
    case ReaderToolbarUi::Event::NextChapter:
      scrubToSpine(currentSpineIndex + 1);
      return true;
    case ReaderToolbarUi::Event::Scrub:
      scrubToSpine(static_cast<int>(
          (static_cast<float>(routed.permille) / 1000.0f) * static_cast<float>(epub->getSpineItemsCount() - 1) + 0.5f));
      return true;
    default:
      break;
  }
  return routed.routed;  // a touch frame the chrome consumed (or dead space)
}

void EpubReaderActivity::handleToolbarButtons() {
  if (mappedInput.wasLongPressed(MappedInputManager::Button::Back, 0)) {
    closeOverlayToPage();
    return;
  }
  const bool previousControl = mappedInput.wasLongPressed(MappedInputManager::Button::ScreenLeft, 0) ||
                               mappedInput.wasLongPressed(MappedInputManager::Button::ScreenUp, 0);
  const bool nextControl = mappedInput.wasLongPressed(MappedInputManager::Button::ScreenRight, 0) ||
                           mappedInput.wasLongPressed(MappedInputManager::Button::ScreenDown, 0);
  if (previousControl || nextControl) {
    cursor_.stepControl(nextControl);
    redrawOverlay();
    return;
  }
  if (mappedInput.wasLongPressed(MappedInputManager::Button::Confirm, 0)) {
    if (cursor_.control() == ReaderMenuCursor::kPrevChapter) {
      scrubToSpine(currentSpineIndex - 1);
    } else if (cursor_.control() == ReaderMenuCursor::kNextChapter) {
      scrubToSpine(currentSpineIndex + 1);
    } else if (cursor_.control() == ReaderMenuCursor::kBookmark) {
      toggleBookmarkInToolbar();
    } else {
      openTool(cursor_.controlTool());
    }
    return;
  }
}

EpubReaderActivity::PanelRows EpubReaderActivity::currentPanelRows() const {
  PanelRows rows;
  rows.textCount = controlPanelOpen() ? panelcontrols::list(controlPanel(), panelBook(), rows.textCtl) : 0;
  rows.count = overlay == Overlay::Contents ? epub->getTocItemsCount()
               : controlPanelOpen()         ? rows.textCount
                                            : static_cast<int>(moreItems.size());
  rows.pageRows = std::max(1, toolbarUi->visibleRows());
  return rows;
}

// Activate the highlighted row: change a value / jump to a chapter / run an
// action. Shared by the Confirm button and a row tap.
void EpubReaderActivity::activatePanelRow(const PanelRows& rows) {
  const int row = cursor_.row();
  if (row < 0 || row >= rows.count) return;
  if (controlPanelOpen()) {
    // Select: a picker for Size and Font, More opens the text settings, a toggle flips. On the
    // Page panel it applies what Left/Right drafted.
    const TextControl control = rows.textCtl[row];
    if (control == TextControl::Size) {
      showSizePopup();
    } else if (overlay == Overlay::Page && pageDraft_.active()) {
      // Applied on the way out: a vertical chapter re-lays out without the panel on top.
      closeOverlayToPage();
    } else if (overlay == Overlay::Page && cursor_.shown()) {
      // Buttons with nothing drafted: Left/Right choose, Confirm only applies.
    } else {
      changeTextControl(control, -1, 1);
    }
  } else if (overlay == Overlay::Contents) {
    applyPageDraft();
    const auto item = epub->getTocItem(row);
    if (item.spineIndex != -1) {
      rememberJumpOrigin();
      RenderLock lock;
      moveTo(item.spineIndex, PlaceToOpen::atLink(item.anchor));
    }
    {
      RenderLock lock;  // the render task may be inside renderOverlay()
      overlay = Overlay::None;
      toolbarUi.reset();
    }
    discardOverlayPage();
    requestUpdate();
  } else if (overlay == Overlay::More) {
    activateMoreRow(row);
  }
}

// Steps up to the toolbar -- the Back button and a tap on the page above
// the sheet.
void EpubReaderActivity::dismissPanel() {
  if (pageDraft_.active()) {
    closeOverlayToPage();  // applies the draft, see activatePanelRow()
    return;
  }
  // Never waits for the render task. One that is painting the panel now finishes it as a panel (see
  // renderOverlay()) and paints the toolbar next.
  RenderLock lock{RenderLock::Try{}};
  cursor_.leavePanel();
  overlay = Overlay::Toolbar;
  // Restore the snapshotted page under the toolbar instead of re-rendering
  // it (2+ refreshes -> one FAST). Re-store right away so another panel
  // round-trip can restore again.
  if (overlayPageStored) {
    if (!lock.held()) {
      // The render task paints it next: snapshot restore and chrome, as below.
      oweOverlayPaint(/*firstOpen=*/false);
      requestUpdate();
      return;
    }
    paintOverlayOnPage(/*firstOpen=*/false);  // restores the snapshot under the toolbar
    return;
  }
  requestUpdate();
}

// Pages the list by one screen of rows through the nav (measured page size,
// no-op at the ends). A shown cursor rides along so the buttons continue
// from what is visible; on touch boards only the viewport moves.
void EpubReaderActivity::pagePanelList(const PanelRows& rows, const int direction) {
  if (rows.count <= 0) return;
  if (controlPanelOpen()) return;  // shown whole, never paged
  const bool moved = toolbarUi->nav().scrollBy(direction * rows.pageRows, rows.count);
  if (cursor_.shown()) {
    cursor_.scrollRows(direction * rows.pageRows, rows.count);
    redrawOverlay();
    return;
  }
  if (moved) redrawOverlay();
}

bool EpubReaderActivity::handlePanelTouch(const ReaderToolbarUi::Routed& routed, const PanelRows& rows) {
  switch (routed.event) {
    case ReaderToolbarUi::Event::Dismiss:
      dismissPanel();
      return true;
    case ReaderToolbarUi::Event::Tool:
      // Sheet-bottom tool switcher: hop straight to another panel (or translate).
      if (routed.value != cursor_.openTool()) openTool(routed.value);
      return true;
    case ReaderToolbarUi::Event::Option: {
      const int row = routed.value / ReaderToolbarUi::kOptionStride;
      if (controlPanelOpen() && row >= 0 && row < rows.textCount) {
        cursor_.setRow(row);
        cursor_.leaveToolRow();
        // The Size stepper only drafts the number; the toolbar closing lays the book out once.
        if (rows.textCtl[row] == TextControl::Size) {
          stepPageDraft(TextControl::Size, routed.value % ReaderToolbarUi::kOptionStride == 0 ? -1 : 1);
          redrawOverlay();
          return true;
        }
        applyPageDraft();  // a tap applies at once; buttons' pending edits go first
        changeTextControl(rows.textCtl[row], routed.value % ReaderToolbarUi::kOptionStride, 0);
      }
      return true;
    }
    case ReaderToolbarUi::Event::Row:
      cursor_.leaveToolRow();
      if (controlPanelOpen()) {
        cursor_.setRow(routed.value);
        cursor_.hide();
        activatePanelRow(rows);
        return true;
      }
      // A tap on the right-edge strip pages the sheet instead (upper half =
      // previous page, lower half = next): swipes are unreliable on etched
      // glass, and a long contents list needs a fast way through.
      if (routed.x >= renderer.getScreenWidth() - 44) {
        pagePanelList(rows, routed.y >= renderer.getScreenHeight() - (renderer.getScreenHeight() * 62) / 200 ? 1 : -1);
        return true;
      }
      cursor_.setRow(routed.value);
      cursor_.hide();
      activatePanelRow(rows);
      return true;
    default:
      break;
  }
  // Swipe up/down pages the list. Checked before the routed-frame return:
  // FUI routes every touch frame over the sheet, so a swipe's frames count as
  // routed (without dispatching -- too much travel for a tap) and the gesture
  // would otherwise never be seen.
  const auto swipe = mappedInput.wasSwipe();
  if (swipe == MappedInputManager::SwipeDir::Up || swipe == MappedInputManager::SwipeDir::Down) {
    pagePanelList(rows, swipe == MappedInputManager::SwipeDir::Up ? 1 : -1);
    return true;
  }
  return routed.routed;  // consumed by the chrome (title band, dead space)
}

void EpubReaderActivity::changeRowOrPanel(const PanelRows& rows, const bool nextPanel) {
  const int row = cursor_.row();
  if (controlPanelOpen() && row >= 0 && row < rows.textCount) {
    const TextControl control = rows.textCtl[row];
    // Page rows: Left/Right draft the value; only the panel redraws until it is applied.
    if (overlay == Overlay::Page) {
      cursor_.show();
      stepPageDraft(control, nextPanel ? 1 : -1);
      redrawOverlay();
      return;
    }
    // Text toggles flip; Size and Font take Confirm and their picker.
    if (control == TextControl::Furigana || control == TextControl::FocusReading) {
      cursor_.show();
      changeTextControl(control, -1, 1);
      return;
    }
  }
  // Otherwise they switch to the next tool with a panel (Translate has none).
  openTool(cursor_.neighbourPanelTool(nextPanel));
}

// Up/Down (side) move the cursor; past either end it reaches the tool row. A tap steps one row,
// holding past PANEL_HOLD_MS jumps ReaderMenuCursor::kHoldRows rows in one go, which is how you cross a
// hundreds-of-chapters contents list without a press per row. The jump fires once on the hold
// and swallows the release that ends it, so it never doubles up with the tap step.
void EpubReaderActivity::movePanelCursor(const int count, const bool pressedUp, const bool pressedDown) {
  if (count > 0) {
    if (pressedUp || pressedDown) {
      cursor_.stepRow(pressedUp, pressedDown, count);
      redrawOverlay();
      return;
    }

    const bool up = mappedInput.isPressed(MappedInputManager::Button::ScreenUp);
    const bool down = mappedInput.isPressed(MappedInputManager::Button::ScreenDown);
    if (!up && !down) cursor_.holdReleased();
    if (!cursor_.holdJumped() && (up || down) && mappedInput.getHeldTime() >= PANEL_HOLD_MS) {
      cursor_.holdJump(down, count);
      redrawOverlay();
      return;
    }
  }
}

void EpubReaderActivity::handlePanelButtons(const PanelRows& rows) {
  if (mappedInput.wasLongPressed(MappedInputManager::Button::Back, 0)) {
    dismissPanel();
    return;
  }

  const bool previousPanel = mappedInput.wasLongPressed(MappedInputManager::Button::ScreenLeft, 0);
  const bool nextPanel = mappedInput.wasLongPressed(MappedInputManager::Button::ScreenRight, 0);
  const bool pressedUp = mappedInput.wasLongPressed(MappedInputManager::Button::ScreenUp, 0);
  const bool pressedDown = mappedInput.wasLongPressed(MappedInputManager::Button::ScreenDown, 0);
  const bool confirm = mappedInput.wasLongPressed(MappedInputManager::Button::Confirm, 0);

  // The tool row below the rows: Left/Right pick a tool, Confirm opens it, Up/Down go back to the rows.
  if (cursor_.onToolRow()) {
    if (previousPanel || nextPanel) {
      cursor_.stepTool(nextPanel);
      redrawOverlay();
    } else if (confirm && cursor_.controlTool() != cursor_.openTool()) {
      openTool(cursor_.controlTool());
    } else if (confirm) {
      cursor_.leaveToolRow();
      redrawOverlay();
    } else if ((pressedUp || pressedDown) && rows.count > 0) {
      cursor_.leaveToolRow();
      cursor_.setRow(pressedUp ? rows.count - 1 : 0);
      redrawOverlay();
    }
    return;
  }

  if (previousPanel || nextPanel) {
    changeRowOrPanel(rows, nextPanel);
    return;
  }

  if (confirm) {
    activatePanelRow(rows);
    return;
  }

  movePanelCursor(rows.count, pressedUp, pressedDown);
}

void EpubReaderActivity::handleOverlayInput() {
  if (!toolbarUi) return;

  // A modal option picker over the panel owns all input while open.
  if (overlayPopup.isActive()) {
    handleOverlayPopupInput();
    return;
  }

  // Touch first: FreeInkUI routes the frame against the tap targets the last
  // render registered and hands back the action it mapped to.
  const auto routed = toolbarUi->route(mappedInput);
  if (overlay == Overlay::Toolbar) {
    if (!handleToolbarTouch(routed)) handleToolbarButtons();
    return;
  }

  // --- Panels (Contents / Text / Page / More) ---
  const PanelRows rows = currentPanelRows();
  if (controlPanelOpen()) cursor_.keepRowBelow(rows.count);
  if (!handlePanelTouch(routed, rows)) handlePanelButtons(rows);
}

// First paint of the option picker over the panel (and highlight repaints).
// The dialog draws over the current framebuffer without clearing; erasing it
// on dismissal is the restore in handleOverlayPopupInput().
void EpubReaderActivity::paintOverlayPopup() {
  RenderLock lock;
  settleOverlayRefresh();
  overlayPopup.render(renderer);
  pushOverlayRefresh();
}

// Not while a relayout is owed or its vertical build runs: the settings document would claim heap
// while the build and its early page hold the most.
bool EpubReaderActivity::canSaveTextSettings() const {
  return relayoutsTaken_.load() == relayoutsRequested_.load() && !verticalLoad_.loading();
}

void EpubReaderActivity::saveTextSettingsIfDirty() {
  if (!textSettingsDirty) return;
  textSettingsDirty = false;
  SETTINGS.saveToFile();
  LOG_DBG("ERS", "Text settings saved (free=%u)", static_cast<unsigned>(ESP.getFreeHeap()));
}

void EpubReaderActivity::applyReaderTextSettings(const bool persist) {
  {
    RenderLock lock;
    // Release the old parser and page table before settings serialization needs heap. A vertical chapter
    // stays: render() lays it out again in place, with the page still on screen.
    if (section) dropSectionsKeepingPosition();
  }
  if (persist) SETTINGS.saveToFile();
  // (Re)load or unload the selected SD-card font for the current family/size.
  // The reader otherwise only loads SD fonts on book open, so without this an
  // in-reader font change wouldn't take effect until re-opening the book.
  // Locked because the render task can load or unload SD font variants too.
  RenderLock lock;
  sdFontSystem.ensureLoaded(renderer);
  syncBookFonts();
}

// The More panel carries everything the classic list menu offers except the
// entries the dock covers: chapters (Contents), text and orientation (Text),
// translation (Translate) and the page bookmark (the dock's bookmark toggle).
void EpubReaderActivity::buildMoreActions() {
  using MA = EpubReaderMenuActivity::MenuAction;
  const bool hasFootnotes = refreshSectionFootnotesIfBuilt();
  // Mirrors the full menu's row set -- this fork's buildMenuItems takes the Japanese-reading
  // flags -- minus the two rows the toolbar's own Contents and Text panels already cover.
  const bool isCjkContent = bookSettings_.mayBeVertical();
  const bool hasWordLookup = isCjkContent && chapter() && DictIndex::isAvailable();
  moreItems = EpubReaderMenuActivity::buildMenuItems(
      hasFootnotes, !bookmarks_.empty(), hasWordLookup,
      /*imageReaderMinimal=*/false, /*mangaMode=*/false, /*hideGenericLookup=*/hideGenericLookup(),
      /*showPanelsOnlyToggle=*/false, CLIPPINGS.hasClippings(), places_.hasJumpOrigin(), places_.hasRecentPages());
  moreItems.erase(std::remove_if(moreItems.begin(), moreItems.end(),
                                 [](const auto& item) {
                                   return item.action == MA::SELECT_CHAPTER || item.action == MA::TEXT_SETTINGS ||
                                          item.action == MA::TRANSLATE_PAGE || item.action == MA::TOGGLE_BOOKMARK ||
                                          item.action == MA::ROTATE_SCREEN;
                                 }),
                  moreItems.end());
}

std::string EpubReaderActivity::moreRowName(int row) const {
  return row >= 0 && row < static_cast<int>(moreItems.size()) ? I18N.get(moreItems[row].labelId) : "";
}

std::string EpubReaderActivity::moreRowValue(int row) const {
  using MA = EpubReaderMenuActivity::MenuAction;
  static constexpr StrId kOrient[] = {StrId::STR_PORTRAIT, StrId::STR_LANDSCAPE_CW, StrId::STR_ORIENTATION_INVERTED,
                                      StrId::STR_LANDSCAPE_CCW};
  static_assert(std::size(kOrient) == CrossPointSettings::ORIENTATION_COUNT, "orientation labels");
  if (row < 0 || row >= static_cast<int>(moreItems.size())) return "";
  switch (moreItems[row].action) {
    case MA::ROTATE_SCREEN:
      return I18N.get(kOrient[SETTINGS.orientation % CrossPointSettings::ORIENTATION_COUNT]);
    case MA::AUTO_PAGE_TURN:
      return (autoTurnOption == 0 || autoTurnOption >= static_cast<int>(AutoPageTurn::OPTION_COUNT))
                 ? std::string(tr(STR_STATE_OFF))
                 : std::to_string(AutoPageTurn::RATES[autoTurnOption]);
    case MA::NIGHT_MODE:
      return SETTINGS.screenInverted ? tr(STR_STATE_ON) : tr(STR_STATE_OFF);
    case MA::FRONTLIGHT:
      return Frontlight.isOn() ? tr(STR_STATE_ON) : tr(STR_STATE_OFF);
    case MA::JUMP_BACK: {
      char target[8];
      places_.formatJumpBackTarget(target, sizeof(target));
      return target;
    }
    default:
      return "";
  }
}

void EpubReaderActivity::activateMoreRow(int row) {
  using MA = EpubReaderMenuActivity::MenuAction;
  if (row < 0 || row >= static_cast<int>(moreItems.size())) return;
  {
    RenderLock lock;  // several actions launch screens that paint the framebuffer
    settleOverlayRefresh();
  }
  const auto action = moreItems[row].action;
  // In-place toggles keep the panel open and re-render the page beneath it.
  switch (action) {
    case MA::AUTO_PAGE_TURN: {
      std::vector<std::string> labels;
      labels.reserve(AutoPageTurn::OPTION_COUNT);
      labels.emplace_back(tr(STR_STATE_OFF));
      for (size_t i = 1; i < AutoPageTurn::OPTION_COUNT; ++i) labels.push_back(std::to_string(AutoPageTurn::RATES[i]));
      overlayPopup.show(StrId::STR_AUTO_TURN_PAGES_PER_MIN, labels, autoTurnOption, [this](int idx) {
        autoTurnOption = idx;
        toggleAutoPageTurn(static_cast<uint8_t>(idx));
      });
      paintOverlayPopup();
      return;
    }
    case MA::RECENT_PAGES: {
      auto labels = places_.recentPageLabels(epub.get());
      if (labels.empty()) return;
      // Picking a place leaves the panel like any other leaf action. Nothing on that path
      // dismisses overlayPopup, whose callback is still running.
      overlayPopup.show(StrId::STR_RECENT_PAGES, std::move(labels), 0, [this](int idx) {
        pendingRecentPageIndex = idx;
        runOverlayLeafAction(MA::RECENT_PAGES);
      });
      paintOverlayPopup();
      return;
    }
    case MA::BLUETOOTH:
      EpubReaderMenuActivity::toggleBluetooth();
      {
        RenderLock lock;
        renderOverlay();
        pushOverlayRefresh();
      }
      return;
    case MA::NIGHT_MODE:
      SETTINGS.screenInverted = SETTINGS.screenInverted == 0 ? 1 : 0;
      SETTINGS.saveToFile();
      discardOverlayPage();
      requestUpdate();
      return;
    case MA::FRONTLIGHT: {
      const bool lightOn = !Frontlight.isOn();
      Frontlight.setOn(lightOn);
      SETTINGS.frontlightOn = lightOn ? 1 : 0;
      SETTINGS.saveToFile();
      {
        RenderLock lock;  // the render task shares the framebuffer
        renderOverlay();
        renderer.displayBuffer(HalDisplay::FAST_REFRESH);
      }
      return;
    }
    default:
      break;
  }
  runOverlayLeafAction(action);
}

void EpubReaderActivity::openTool(const int tool) {
  using MA = EpubReaderMenuActivity::MenuAction;
  if (tool == ReaderMenuCursor::kTranslateTool) {
    if (!cursor_.translateShown()) return;
    // An image-only page has nothing to translate: stay on the dock, as the list menu greys it out.
    if (currentPageText().empty()) return;
    runOverlayLeafAction(MA::TRANSLATE_PAGE);
    return;
  }
  cursor_.setOpenTool(tool);
  openOverlay(kToolPanels[tool % ReaderMenuCursor::kToolCount]);
}

void EpubReaderActivity::runOverlayLeafAction(const EpubReaderMenuActivity::MenuAction action) {
  using MA = EpubReaderMenuActivity::MenuAction;
  applyPageDraft();
  saveTextSettingsIfDirty();
  {
    RenderLock lock;  // several actions launch screens that paint the framebuffer
    settleOverlayRefresh();
  }
  // Leaf actions open their own screen / perform the action; close the overlay first. The sheet's
  // tables go too: left allocated they split the heap the next screen or a chapter build needs.
  {
    RenderLock lock;  // the render task may be inside renderOverlay()
    overlay = Overlay::None;
    toolbarUi.reset();
  }
  if (action == MA::GO_TO_PERCENT && overlayPageStored) {
    // The percent dialog is a popup over the current frame: wipe the toolbar
    // chrome back to the clean page first so the dialog draws over the page,
    // not the sheet. No refresh push — the dialog's first frame carries it.
    RenderLock lock;
    settleOverlayRefresh();
    renderer.restoreBwBuffer(/*resyncPanelBaseline=*/false);
    overlayPageStored = false;
  } else {
    discardOverlayPage();
  }
  if (action == MA::TOGGLE_BOOKMARK) {
    // No child activity here to trigger the re-render the list menu relies on:
    // show the same confirmation popup the long-press path does.
    if (addBookmark()) bookmarks_.showMessage();
    requestUpdate();
    return;
  }
  onReaderMenuConfirm(action);
  // Child screens re-render the reader on Pop; GO_HOME/DELETE_CACHE leave the
  // reader entirely. In-place actions would otherwise leave the closed panel
  // on screen.
  if (action != MA::GO_HOME && action != MA::DELETE_CACHE) requestUpdate();
}

void EpubReaderActivity::toggleBookmarkInToolbar() {
  // The icon shows a change. A failure shows the message, which the full render draws and the
  // overlay redraw does not.
  if (addBookmark() && bookmarks_.changeFailed()) {
    bookmarks_.showMessage();
    requestUpdate();
    return;
  }
  redrawOverlay();
}

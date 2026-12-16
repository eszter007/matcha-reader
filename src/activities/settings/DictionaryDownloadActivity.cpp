#include "DictionaryDownloadActivity.h"

#include <Arduino.h>
#include <BlockCache.h>
#include <DictIndex.h>
#include <GfxRenderer.h>
#include <HalStorage.h>
#include <Logging.h>
#include <Memory.h>
#include <WiFi.h>

#include <cstring>
#include <utility>

#include "CrossPointState.h"
#include "MappedInputManager.h"
#include "SdCardFontSystem.h"
#include "SettingsSection.h"
#include "SilentRestart.h"
#include "activities/ActivityManager.h"
#include "activities/SuccessAutoClose.h"
#include "activities/network/WifiSelectionActivity.h"
#include "activities/util/ConfirmationActivity.h"
#include "components/UITheme.h"
#include "fontIds.h"
#include "network/HttpDownloader.h"

namespace fui = freeink::ui;

namespace {
constexpr size_t MANIFEST_MAX_BYTES = 8192;
// Inflating needs one 32 KB window block; its state and two 4 KB buffers fit elsewhere in free heap.
constexpr uint32_t UNPACK_MIN_MAX_ALLOC = 33 * 1024;
constexpr uint32_t UNPACK_MIN_FREE_HEAP = 56000;
// Room kept free on the card beyond the zip and the unpacked files.
constexpr uint64_t SPACE_MARGIN = 4ull * 1024 * 1024;
constexpr int PROGRESS_STEP_PERCENT = 5;
constexpr unsigned long PROGRESS_MIN_UPDATE_MS = 5000;

std::string formatMegabytes(const uint64_t bytes) {
  char text[16];
  snprintf(text, sizeof(text), "%.1f MB", static_cast<double>(bytes) / (1024.0 * 1024.0));
  return text;
}
}  // namespace

DictionaryDownloadActivity::DictionaryDownloadActivity(GfxRenderer& renderer, MappedInputManager& mappedInput,
                                                       const char* folder, const StrId title, std::string bookPath)
    : UiListActivity("DictionaryDownload", renderer, mappedInput),
      folder_(folder),
      title_(title),
      bookPath_(std::move(bookPath)) {}

void DictionaryDownloadActivity::onEnter() {
  UiListActivity::onEnter();
  {
    RenderLock lock(*this);
    sdFontSystem.releaseAllResidentFonts(renderer);
  }
  // Wi-Fi start-up claims tens of KB and cannot fail gracefully once the heap is gone.
  if (ESP.getFreeHeap() < HttpDownloader::MIN_TLS_FREE_HEAP ||
      ESP.getMaxAllocHeap() < HttpDownloader::MIN_TLS_MAX_ALLOC) {
    LOG_ERR("DICTDL", "Low heap before Wi-Fi (%u free, %u max block)", ESP.getFreeHeap(), ESP.getMaxAllocHeap());
    RenderLock lock(*this);
    sdFontSystem.ensureLoaded(renderer);
    errorMessage_ = tr(STR_LOW_MEMORY_RETRY);
    state_ = ERROR;
    requestUpdate();
    return;
  }
  wifiStarted_ = true;
  WiFi.mode(WIFI_STA);
  startActivityForResult(std::make_unique<WifiSelectionActivity>(renderer, mappedInput),
                         [this](const ActivityResult& result) { onWifiSelectionComplete(!result.isCancelled); });
}

void DictionaryDownloadActivity::onExit() {
  Activity::onExit();
  if (!manifestTmp_.empty()) Storage.remove(manifestTmp_.c_str());
  if (!packTmp_.empty()) Storage.remove(packTmp_.c_str());
  // The restart brings back the heap Wi-Fi took and the fonts released on enter.
  if (wifiStarted_) {
    if (WiFi.getMode() != WIFI_MODE_NULL) WiFi.disconnect(false);
    delay(30);
    if (bookPath_.empty()) {
      silentRestartToSettings(static_cast<int>(SettingsSection::Reader));
    } else {
      if (APP_STATE.openEpubPath != bookPath_) {
        APP_STATE.openEpubPath = bookPath_;
        APP_STATE.saveToFile();
      }
      silentRestartToReader();
    }
  }
}

// Opened from a book: go back to it. Boards that restart after Wi-Fi land there from onExit();
// touch boards stop Wi-Fi in place and would otherwise fall through to Home.
void DictionaryDownloadActivity::onBackButton() { leave(); }

void DictionaryDownloadActivity::leave() {
  if (bookPath_.empty()) {
    finish();
  } else {
    activityManager.goToReader(bookPath_);
  }
}

void DictionaryDownloadActivity::onWifiSelectionComplete(const bool connected) {
  if (!connected) {
    leave();
    return;
  }
  {
    RenderLock lock(*this);
    state_ = LOADING_MANIFEST;
  }
  requestUpdateAndWait();
  if (!loadManifest()) return;
  refreshMarker();
  {
    RenderLock lock(*this);
    state_ = PACK_LIST;
  }
  moveSelectionTo(0);
  requestUpdate();
}

bool DictionaryDownloadActivity::loadManifest() {
  // Temp files go in the dictionaries folder the reader uses.
  const std::string root = dictinstall::ensureRootDir();
  if (root.empty()) {
    LOG_ERR("DICTDL", "No dictionaries folder");
    fail(tr(STR_DICT_DOWNLOAD_FAILED));
    return false;
  }
  manifestTmp_ = root + "/.manifest.tmp";
  packTmp_ = root + "/.pack.zip";
  const char* MANIFEST_TMP = manifestTmp_.c_str();
  Storage.remove(MANIFEST_TMP);
  if (HttpDownloader::downloadToFile(DICT_MANIFEST_URL, MANIFEST_TMP) != HttpDownloader::OK) {
    LOG_ERR("DICTDL", "Failed to fetch %s", DICT_MANIFEST_URL);
    fail(tr(STR_DICT_DOWNLOAD_FAILED));
    return false;
  }
  auto json = makeUniqueNoThrow<char[]>(MANIFEST_MAX_BYTES);
  if (!json) {
    LOG_ERR("DICTDL", "OOM: manifest buffer");
    fail(tr(STR_LOW_MEMORY_RETRY));
    return false;
  }
  const size_t length = Storage.readFileToBuffer(MANIFEST_TMP, json.get(), MANIFEST_MAX_BYTES);
  Storage.remove(MANIFEST_TMP);
  std::vector<dictinstall::Pack> all;
  if (length == 0 || length >= MANIFEST_MAX_BYTES - 1 || !dictinstall::parseManifest(json.get(), length, all)) {
    fail(tr(STR_DICT_DOWNLOAD_FAILED));
    return false;
  }
  std::vector<dictinstall::Pack> mine;
  mine.reserve(2);
  for (auto& pack : all) {
    if (pack.folder == folder_) mine.push_back(std::move(pack));
  }
  if (mine.empty()) {
    fail(tr(STR_DICT_NO_PACKS));
    return false;
  }
  RenderLock lock(*this);
  packs_ = std::move(mine);
  return true;
}

void DictionaryDownloadActivity::refreshMarker() {
  dictinstall::Marker marker;
  const bool found = dictinstall::readMarker(folder_, marker);
  RenderLock lock(*this);
  marker_ = marker;
  hasMarker_ = found;
}

const char* DictionaryDownloadActivity::packLabel(const dictinstall::Pack& pack) const {
  if (pack.id == "zh-hans") return tr(STR_BOOK_LANG_ZH_HANS);
  if (pack.id == "zh-hant") return tr(STR_BOOK_LANG_ZH_HANT);
  return I18N.get(title_);
}

const char* DictionaryDownloadActivity::languageName(const dictinstall::Pack& pack) const {
  if (pack.id == "zh-hans") return tr(STR_BOOK_LANG_ZH_HANS);
  if (pack.id == "zh-hant") return tr(STR_BOOK_LANG_ZH_HANT);
  if (pack.folder == "yue") return tr(STR_BOOK_LANG_YUE);
  if (pack.folder == "jp") return tr(STR_BOOK_LANG_JA);
  return I18N.get(title_);
}

void DictionaryDownloadActivity::activateIndex(const int index) {
  if (state_ != PACK_LIST || index < 0 || index >= static_cast<int>(packs_.size())) return;
  app.clearTapFlash();
  // A folder with dictionary files but no marker holds the user's own: ask before replacing.
  if (!hasMarker_ && DictIndex::isInstalled(folder_)) {
    char body[160];
    snprintf(body, sizeof(body), tr(STR_DICT_REPLACE_BODY), folder_);
    startActivityForResult(
        std::make_unique<ConfirmationActivity>(renderer, mappedInput, tr(STR_DICT_REPLACE_HEADING), body),
        [this, index](const ActivityResult& result) {
          if (result.isCancelled) {
            requestUpdate();
            return;
          }
          install(index);
        });
    return;
  }
  install(index);
}

void DictionaryDownloadActivity::fail(const char* message) {
  {
    RenderLock lock(*this);
    errorMessage_ = message;
    state_ = ERROR;
  }
  requestUpdate();
}

void DictionaryDownloadActivity::reportProgress(const uint64_t done, const uint64_t total) {
  progressDone_ = done;
  progressTotal_ = total;
  mappedInput.update(true);
  if (mappedInput.isPressed(MappedInputManager::Button::Back) ||
      mappedInput.wasPressed(MappedInputManager::Button::Back)) {
    cancelRequested_ = true;
  }
  const int percent = total > 0 ? static_cast<int>(done * 100 / total) : 0;
  const unsigned long now = millis();
  if (percent >= 100 || lastRenderedPercent_ < 0 || percent >= lastRenderedPercent_ + PROGRESS_STEP_PERCENT ||
      now - lastProgressMs_ >= PROGRESS_MIN_UPDATE_MS) {
    lastRenderedPercent_ = percent;
    lastProgressMs_ = now;
    requestUpdate(true);
  }
}

void DictionaryDownloadActivity::onUnpackProgress(void* ctx, const uint64_t done, const uint64_t total) {
  static_cast<DictionaryDownloadActivity*>(ctx)->reportProgress(done, total);
  // Unpacking runs for minutes on this task; let the idle task run so the watchdog is fed.
  vTaskDelay(1);
}

void DictionaryDownloadActivity::install(const int packIndex) {
  const dictinstall::Pack& pack = packs_[packIndex];
  {
    RenderLock lock(*this);
    activePack_ = packIndex;
    state_ = DOWNLOADING;
    progressDone_ = 0;
    progressTotal_ = pack.size;
    lastRenderedPercent_ = -1;
    cancelRequested_ = false;
  }
  requestUpdateAndWait();

  // The zip and the unpacked files sit on the card together, beside the old files.
  const uint64_t needed = static_cast<uint64_t>(pack.size) + pack.unpacked + SPACE_MARGIN;
  uint64_t used = 0;
  const uint64_t capacity = Storage.sdTotalBytes();
  if (capacity > 0 && Storage.sdUsedBytes(used) && used + needed > capacity) {
    LOG_ERR("DICTDL", "Not enough space: need %llu, free %llu", static_cast<unsigned long long>(needed),
            static_cast<unsigned long long>(capacity - used));
    fail(tr(STR_DICT_NO_SPACE));
    return;
  }

  if (ESP.getFreeHeap() < HttpDownloader::MIN_TLS_FREE_HEAP ||
      ESP.getMaxAllocHeap() < HttpDownloader::MIN_TLS_MAX_ALLOC) {
    LOG_ERR("DICTDL", "Low heap for download (%u free, %u max block)", ESP.getFreeHeap(), ESP.getMaxAllocHeap());
    fail(tr(STR_LOW_MEMORY_RETRY));
    return;
  }

  Storage.remove(packTmp_.c_str());
  const auto result = HttpDownloader::downloadToFile(
      pack.url, packTmp_.c_str(), [this](size_t done, size_t total) { reportProgress(done, total); },
      &cancelRequested_);
  if (result == HttpDownloader::ABORTED) {
    Storage.remove(packTmp_.c_str());
    {
      RenderLock lock(*this);
      state_ = PACK_LIST;
    }
    requestUpdate();
    return;
  }
  if (result != HttpDownloader::OK) {
    LOG_ERR("DICTDL", "Download of %s failed (%d)", pack.url.c_str(), result);
    Storage.remove(packTmp_.c_str());
    fail(tr(STR_DICT_DOWNLOAD_FAILED));
    return;
  }
  {
    HalFile zip;
    const bool opened = Storage.openFileForRead("DICTDL", packTmp_.c_str(), zip);
    const size_t size = opened ? zip.fileSize() : 0;
    if (size != pack.size) {
      LOG_ERR("DICTDL", "Pack is %u bytes, manifest says %u", static_cast<unsigned>(size),
              static_cast<unsigned>(pack.size));
      zip.close();
      Storage.remove(packTmp_.c_str());
      fail(tr(STR_DICT_DAMAGED));
      return;
    }
  }

  {
    RenderLock lock(*this);
    state_ = UNPACKING;
    progressDone_ = 0;
    progressTotal_ = 0;
    lastRenderedPercent_ = -1;
  }
  requestUpdateAndWait();

  // Wi-Fi is not needed past this point, and inflating needs the heap it holds.
  WiFi.disconnect(false);
  WiFi.mode(WIFI_OFF);
  radioOff_ = true;
  // Lookups keep the dictionary files open between sessions; close them before replacing them.
  DictIndex::releaseCaches();
  BlockCache::clear();  // dictionary files may be replaced while this screen is open
  if (ESP.getFreeHeap() < UNPACK_MIN_FREE_HEAP || ESP.getMaxAllocHeap() < UNPACK_MIN_MAX_ALLOC) {
    LOG_ERR("DICTDL", "Low heap for unpacking (%u free, %u max block)", ESP.getFreeHeap(), ESP.getMaxAllocHeap());
    Storage.remove(packTmp_.c_str());
    fail(tr(STR_LOW_MEMORY_RETRY));
    return;
  }

  const auto installed =
      dictinstall::installFromZip(packTmp_.c_str(), pack, &onUnpackProgress, this, &cancelRequested_);
  Storage.remove(packTmp_.c_str());
  refreshMarker();
  switch (installed) {
    case dictinstall::Result::Ok: {
      {
        RenderLock lock(*this);
        state_ = COMPLETE;
        completeAt_ = millis();
      }
      requestUpdate();
      return;
    }
    case dictinstall::Result::Cancelled:
      // Wi-Fi is off by now, so the list could not download anything: leave instead.
      leave();
      return;
    case dictinstall::Result::BadArchive:
    case dictinstall::Result::Corrupt:
      fail(tr(STR_DICT_DAMAGED));
      return;
    case dictinstall::Result::WriteFailed:
      fail(tr(STR_DICT_WRITE_FAILED));
      return;
  }
}

bool DictionaryDownloadActivity::handleCustomInput() {
  if (state_ == PACK_LIST) return false;
  if (state_ == COMPLETE || state_ == ERROR) {
    int x = 0;
    int y = 0;
    if (mappedInput.wasReleased(MappedInputManager::Button::Back) ||
        mappedInput.wasReleased(MappedInputManager::Button::Confirm) || mappedInput.wasScreenTapped(x, y) ||
        (state_ == COMPLETE && successScreenExpired(completeAt_))) {
      // A completed install, an error before the list loaded, or one after Wi-Fi went off has
      // nothing to go back to.
      if (state_ == COMPLETE || packs_.empty() || radioOff_) {
        leave();
        return true;
      }
      {
        RenderLock lock(*this);
        state_ = PACK_LIST;
      }
      requestUpdate();
    }
  }
  return true;
}

void DictionaryDownloadActivity::buildScreen(UiScreen& screen) {
  const auto& metrics = UITheme::getInstance().getMetrics();
  screen.setContentMarginFromScreen(fui::Insets{static_cast<int16_t>(metrics.topPadding + metrics.headerHeight), 0,
                                                static_cast<int16_t>(metrics.buttonHintsHeight), 0});
  screen.spacer(static_cast<int16_t>(UITheme::gapBelowHeader()));

  rowItems_.clear();
  rowSubtitles_.clear();
  rowItems_.reserve(packs_.size());
  rowSubtitles_.reserve(packs_.size());
  for (size_t i = 0; i < packs_.size(); i++) {
    const auto& pack = packs_[i];
    // A named pack shows its sources as the title and the language beside the size.
    rowSubtitles_.push_back(pack.name.empty() ? formatMegabytes(pack.size)
                                              : std::string(languageName(pack)) + ", " + formatMegabytes(pack.size));
    fui::ListItem item;
    item.label = pack.name.empty() ? packLabel(pack) : pack.name.c_str();
    item.subtitle = rowSubtitles_.back().c_str();
    if (hasMarker_ && pack.id == marker_.id) {
      item.value = pack.version == marker_.version ? tr(STR_INSTALLED) : tr(STR_UPDATE_AVAILABLE);
    }
    item.actionValue = static_cast<int16_t>(i);
    rowItems_.push_back(item);
  }

  fui::ListProps props;
  props.items = rowItems_.data();
  props.count = static_cast<uint16_t>(rowItems_.size());
  props.action = ACTION_ROW;
  props.inputMask = fui::InputTouch;
  props.valueInset = 8;
  syncListViewport(screen, props);
  screen.list(props);
}

void DictionaryDownloadActivity::drawChrome() {
  const auto& metrics = UITheme::getInstance().getMetrics();
  GUI.drawHeader(renderer, Rect{0, metrics.topPadding, renderer.getScreenWidth(), metrics.headerHeight},
                 I18N.get(title_));
}

void DictionaryDownloadActivity::drawFooter() {
  if (state_ != PACK_LIST) return;
  const int selected = nav.selected;
  const bool installedRow =
      selected >= 0 && selected < static_cast<int>(packs_.size()) && hasMarker_ && packs_[selected].id == marker_.id;
  const char* confirm = !installedRow                                 ? tr(STR_INSTALL)
                        : packs_[selected].version == marker_.version ? tr(STR_REINSTALL)
                                                                      : tr(STR_UPDATE);
  const auto labels = mappedInput.mapLabels(tr(STR_BACK), confirm, tr(STR_DIR_UP), tr(STR_DIR_DOWN));
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
}

void DictionaryDownloadActivity::render(RenderLock&& lock) {
  if (state_ == PACK_LIST) {
    UiListActivity::render(std::move(lock));
    return;
  }

  const auto& metrics = UITheme::getInstance().getMetrics();
  const int pageWidth = renderer.getScreenWidth();
  const int lineHeight = renderer.getLineHeight(UI_10_FONT_ID);
  const int centerY = (renderer.getScreenHeight() - lineHeight) / 2;
  renderer.clearScreen();
  drawChrome();

  if (state_ == WIFI_SELECTION || state_ == LOADING_MANIFEST) {
    renderer.drawCenteredText(UI_10_FONT_ID, centerY, tr(STR_DICT_LOADING_LIST));
  } else if (state_ == DOWNLOADING || state_ == UNPACKING) {
    const char* status = state_ == DOWNLOADING ? tr(STR_DOWNLOADING) : tr(STR_DICT_UNPACKING);
    renderer.drawCenteredText(UI_10_FONT_ID, centerY - lineHeight, status);
    const int percent = progressTotal_ > 0 ? static_cast<int>(progressDone_ * 100 / progressTotal_) : 0;
    GUI.drawProgressBar(renderer,
                        Rect{metrics.contentSidePadding, centerY + metrics.verticalSpacing,
                             pageWidth - metrics.contentSidePadding * 2, metrics.progressBarHeight},
                        percent, 100);
    const auto labels = mappedInput.mapLabels(tr(STR_CANCEL), "", "", "");
    GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
  } else if (state_ == COMPLETE) {
    renderer.drawCenteredText(UI_10_FONT_ID, centerY, tr(STR_DICT_INSTALL_DONE), true, EpdFontFamily::BOLD);
    const auto labels = mappedInput.mapLabels(tr(STR_BACK), "", "", "");
    GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
  } else if (state_ == ERROR) {
    renderer.drawCenteredText(UI_10_FONT_ID, centerY - lineHeight, tr(STR_DICT_INSTALL_FAILED), true,
                              EpdFontFamily::BOLD);
    if (errorMessage_) renderer.drawCenteredText(UI_10_FONT_ID, centerY + metrics.verticalSpacing, errorMessage_);
    const auto labels = mappedInput.mapLabels(tr(STR_BACK), "", "", "");
    GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
  }
  renderer.displayBuffer();
}

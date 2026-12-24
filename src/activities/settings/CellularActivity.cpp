#if CROSSPOINT_CELLULAR
#include "CellularActivity.h"

#include <GfxRenderer.h>
#include <I18n.h>
#include <Logging.h>
#include <WiFi.h>

#include <cstdio>

#include "DictionaryDownloadActivity.h"
#include "MappedInputManager.h"
#include "components/UITheme.h"
#include "network/HttpDownloader.h"

namespace fui = freeink::ui;

namespace {
enum MenuItem { ITEM_CONNECTION = 0, ITEM_SIM, ITEM_CARRIER, ITEM_SIGNAL, ITEM_DOWNLOAD };

constexpr StrId menuNames[CellularActivity::ITEM_COUNT] = {
    StrId::STR_4G_CONNECTION, StrId::STR_4G_SIM,           StrId::STR_4G_CARRIER,
    StrId::STR_4G_SIGNAL,     StrId::STR_4G_TEST_DOWNLOAD,
};

StrId stateName(const CellularModem::State state) {
  switch (state) {
    case CellularModem::State::Off:
      return StrId::STR_STATE_OFF;
    case CellularModem::State::Checking:
      return StrId::STR_4G_CHECKING;
    case CellularModem::State::Connecting:
      return StrId::STR_4G_SEARCHING;
    case CellularModem::State::Connected:
      return StrId::STR_STATE_ON;
    case CellularModem::State::NoModem:
      return StrId::STR_4G_NO_MODEM;
    case CellularModem::State::NoSim:
      return StrId::STR_4G_NO_SIM;
    case CellularModem::State::Denied:
      return StrId::STR_4G_DENIED;
    case CellularModem::State::Failed:
      return StrId::STR_CONNECTION_FAILED;
  }
  return StrId::STR_CONNECTION_FAILED;
}
}  // namespace

CellularActivity::CellularActivity(GfxRenderer& renderer, MappedInputManager& mappedInput)
    : UiListActivity("Cellular", renderer, mappedInput) {}

void CellularActivity::onEnter() {
  UiListActivity::onEnter();
  for (int i = 0; i < ITEM_COUNT; i++) {
    rowItems_[i].label = I18N.get(menuNames[i]);
    rowItems_[i].actionValue = static_cast<int16_t>(i);
  }
  // Wi-Fi would take the default route, and the test download with it.
  if (WiFi.getMode() != WIFI_MODE_NULL) WiFi.mode(WIFI_OFF);
  if (!modem.begin()) LOG_ERR("4G", "Modem not started");
}

void CellularActivity::onExit() {
  modem.end();
  UiListActivity::onExit();
}

bool CellularActivity::preventAutoSleep() {
  const auto state = modem.status().state;
  return download == Download::Running || state == CellularModem::State::Checking ||
         state == CellularModem::State::Connecting;
}

const char* CellularActivity::headerTitle() const { return tr(STR_4G); }

void CellularActivity::loop() {
  if (download == Download::Running) {
    requestUpdateAndWait();
    runDownload();
    requestUpdate();
    return;
  }
  const uint32_t revision = modem.revision();
  if (revision != shownRevision) {
    shownRevision = revision;
    requestUpdate();
  }
  UiListActivity::loop();
}

void CellularActivity::activateIndex(const int index) {
  nav.selected = index;
  app.clearTapFlash();
  const auto status = modem.status();
  if (status.state == CellularModem::State::Checking) return;
  switch (index) {
    case ITEM_CONNECTION:
      if (status.state == CellularModem::State::Connected || status.state == CellularModem::State::Connecting) {
        modem.disconnect();
      } else {
        modem.connect();
      }
      break;
    case ITEM_SIM:
      modem.switchSim();
      break;
    case ITEM_DOWNLOAD:
      if (status.state == CellularModem::State::Connected) download = Download::Running;
      break;
    default:
      return;
  }
  requestUpdate();
}

void CellularActivity::runDownload() {
  downloadBytes = 0;
  const unsigned long start = millis();
  const bool ok = HttpDownloader::fetchUrl(DICT_MANIFEST_URL, [this](const uint8_t*, const size_t length) {
    downloadBytes += length;
    return true;
  });
  downloadMs = millis() - start;
  download = ok && downloadBytes > 0 ? Download::Done : Download::Failed;
  LOG_INF("4G", "Test download %s: %u bytes in %lu ms, HTTP %d", download == Download::Done ? "done" : "failed",
          static_cast<unsigned>(downloadBytes), downloadMs, HttpDownloader::lastStatus());
}

void CellularActivity::buildScreen(UiScreen& screen) {
  const auto& metrics = UITheme::getInstance().getMetrics();
  screen.setContentMarginFromScreen(fui::Insets{static_cast<int16_t>(metrics.topPadding + metrics.headerHeight), 0,
                                                static_cast<int16_t>(metrics.buttonHintsHeight), 0});
  screen.spacer(static_cast<int16_t>(UITheme::gapBelowHeader()));

  shown_ = modem.status();
  rowItems_[ITEM_CONNECTION].value = I18N.get(stateName(shown_.state));
  rowItems_[ITEM_SIM].value = shown_.simSlot == CellularModem::SimSlot::External  ? tr(STR_4G_SIM_EXTERNAL)
                              : shown_.simSlot == CellularModem::SimSlot::BuiltIn ? tr(STR_4G_SIM_BUILT_IN)
                                                                                  : "-";
  rowItems_[ITEM_CARRIER].value = shown_.carrier[0] != '\0' ? shown_.carrier : "-";

  if (shown_.hasSignal) {
    snprintf(signalText_, sizeof(signalText_), "%d dBm, B%d", shown_.rsrp, shown_.band);
    rowItems_[ITEM_SIGNAL].value = signalText_;
  } else {
    const bool searching = shown_.state == CellularModem::State::Connecting ||
                           shown_.state == CellularModem::State::Connected ||
                           shown_.state == CellularModem::State::Denied || shown_.state == CellularModem::State::Failed;
    rowItems_[ITEM_SIGNAL].value = searching ? tr(STR_4G_NO_SIGNAL) : "-";
  }

  switch (download) {
    case Download::None:
      rowItems_[ITEM_DOWNLOAD].value = "-";
      break;
    case Download::Running:
      rowItems_[ITEM_DOWNLOAD].value = tr(STR_DOWNLOADING);
      break;
    case Download::Done:
      snprintf(downloadText_, sizeof(downloadText_), "%u B, %lu ms", static_cast<unsigned>(downloadBytes), downloadMs);
      rowItems_[ITEM_DOWNLOAD].value = downloadText_;
      break;
    case Download::Failed:
      rowItems_[ITEM_DOWNLOAD].value = tr(STR_DOWNLOAD_FAILED);
      break;
  }

  fui::ListProps props;
  props.items = rowItems_;
  props.count = ITEM_COUNT;
  props.action = ACTION_ROW;
  props.inputMask = fui::InputTouch;  // physical buttons stay in loop()
  props.valueInset = 8;
  props.labelText = screen.theme().smallText;
  props.labelText.maxLines = 2;
  syncListViewport(screen, props);
  screen.list(props);
}
#endif

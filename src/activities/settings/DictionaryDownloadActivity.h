#pragma once

#include <I18n.h>

#include <string>
#include <vector>

#include "activities/UiListActivity.h"
#include "util/DictionaryInstaller.h"

#ifndef DICT_MANIFEST_URL
// dictionaries.json on the assets release. Each entry points at a versioned pack zip; publishing
// a new pack means uploading it and updating this one file.
#define DICT_MANIFEST_URL \
  "https://github.com/eszter007/matcha-reader-assets/releases/download/dictionaries-manifest/dictionaries.json"
#endif

// Installs or updates the dictionary pack of one language folder ("jp", "zh" or "yue") from the
// dictionaries release: Wi-Fi, the manifest, a choice of pack (Mandarin has two), download to the
// card, unpack. Leaving the screen restarts the device, as the font download does, to bring back
// the heap Wi-Fi took and the fonts released for it.
class DictionaryDownloadActivity final : public UiListActivity {
 public:
  // bookPath: opened from that book's reader, so leaving reopens it instead of Home.
  DictionaryDownloadActivity(GfxRenderer& renderer, MappedInputManager& mappedInput, const char* folder, StrId title,
                             std::string bookPath = {});

  void onEnter() override;
  void onExit() override;
  void render(RenderLock&&) override;
  bool preventAutoSleep() override { return state_ == DOWNLOADING || state_ == UNPACKING; }
  bool skipLoopDelay() override { return true; }

 private:
  enum State { WIFI_SELECTION, LOADING_MANIFEST, PACK_LIST, DOWNLOADING, UNPACKING, COMPLETE, ERROR };

  const char* folder_;
  StrId title_;
  std::string bookPath_;
  State state_ = WIFI_SELECTION;
  std::vector<dictinstall::Pack> packs_;  // this folder's entries only
  dictinstall::Marker marker_;
  bool hasMarker_ = false;
  int activePack_ = -1;
  uint64_t progressDone_ = 0;
  uint64_t progressTotal_ = 0;
  int lastRenderedPercent_ = -1;
  unsigned long lastProgressMs_ = 0;
  bool cancelRequested_ = false;
  // Download temp files in the dictionaries folder, set when the list is fetched.
  std::string manifestTmp_;
  std::string packTmp_;
  bool wifiStarted_ = false;
  unsigned long completeAt_ = 0;  // millis() when COMPLETE was entered
  bool radioOff_ = false;         // set once unpacking starts
  const char* errorMessage_ = nullptr;
  std::vector<freeink::ui::ListItem> rowItems_;
  std::vector<std::string> rowSubtitles_;

  int listCount() const override { return state_ == PACK_LIST ? static_cast<int>(packs_.size()) : 0; }
  void buildScreen(UiScreen& screen) override;
  void activateIndex(int index) override;
  bool handleCustomInput() override;
  void onBackButton() override;
  void drawChrome() override;
  void drawFooter() override;

  void leave();
  void onWifiSelectionComplete(bool connected);
  bool loadManifest();
  void refreshMarker();
  void install(int packIndex);
  void fail(const char* message);
  void reportProgress(uint64_t done, uint64_t total);
  static void onUnpackProgress(void* ctx, uint64_t done, uint64_t total);
  const char* packLabel(const dictinstall::Pack& pack) const;
  const char* languageName(const dictinstall::Pack& pack) const;
};

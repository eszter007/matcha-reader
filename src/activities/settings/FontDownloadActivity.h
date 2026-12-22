#pragma once

#include <memory>
#include <string>
#include <vector>

#include "FontInstaller.h"
#include "SdCardFont.h"
#include "activities/UiListActivity.h"

// JSON schema version of the fonts.json manifest. The canonical version for
// the build tooling lives in lib/EpdFont/scripts/cpfont_version.py. This
// firmware-side copy must be bumped manually when the firmware is updated to
// support a new manifest schema.
#define FONTS_MANIFEST_VERSION 1

#ifndef FONT_MANIFEST_URL
// Manifest + .cpfont assets are published by .github/workflows/release-fonts.yml
// to the crosspoint-fonts repo under the "sd-fonts-m<META>-b<BIN>" tag. The tag
// pattern must stay in sync with the workflow; it derives its version numbers
// from lib/EpdFont/scripts/cpfont_version.py.
#define FONT_MANIFEST_URL_STRINGIFY_INNER(x) #x
#define FONT_MANIFEST_URL_STRINGIFY(x) FONT_MANIFEST_URL_STRINGIFY_INNER(x)
#define FONT_MANIFEST_URL                                                                                           \
  "https://github.com/crosspoint-reader/crosspoint-fonts/releases/download/sd-fonts-m" FONT_MANIFEST_URL_STRINGIFY( \
      FONTS_MANIFEST_VERSION) "-b" FONT_MANIFEST_URL_STRINGIFY(CPFONT_VERSION) "/fonts.json"
#endif

class FontDownloadActivity final : public UiListActivity {
 public:
  explicit FontDownloadActivity(GfxRenderer& renderer, MappedInputManager& mappedInput);

  void onEnter() override;
  void onExit() override;
  void render(RenderLock&&) override;
  bool preventAutoSleep() override {
    return state_ == LOADING_MANIFEST || state_ == DOWNLOADING ||
           // The download is synchronous and blocks the main loop until it
           // completes, so activityManager.preventAutoSleep() is never polled
           // during downloading.
           state_ == COMPLETE || state_ == ERROR;
  }
  bool skipLoopDelay() override { return true; }

 private:
  enum State {
    WIFI_SELECTION,
    LOADING_MANIFEST,
    GROUP_LIST,
    FAMILY_LIST,
    DOWNLOADING,
    COMPLETE,
    ERROR,
  };

  // Byte offset into stringArena_; 0 is the empty string.
  using StrRef = uint32_t;

  struct ManifestFile {
    StrRef name = 0;
    uint32_t size = 0;
    uint32_t crc32 = 0;
#if CROSSPOINT_VECTOR_FONTS
    // Index into ttf_catalog::FILES, or -1 for a manifest .cpfont file.
    int16_t ttfFile = -1;
#endif
  };

  struct ManifestFamily {
    StrRef name = 0;
    StrRef description = 0;
    // Range into files_, which holds every family's files back to back.
    uint32_t fileStart = 0;
    uint32_t fileCount = 0;
    uint32_t totalSize = 0;
    uint32_t scriptMask = 0;
    bool installed = false;
    bool hasUpdate = false;
#if CROSSPOINT_VECTOR_FONTS
    // Index into ttf_catalog::FAMILIES, or -1.
    int16_t ttfIndex = -1;
    // On the card but in neither catalog, e.g. a TTF copied to /fonts by hand.
    bool cardOnly = false;
    // A single .ttf/.otf directly in /fonts: not a folder, so it cannot be deleted here.
    bool loose = false;
    // Format shown in the row: TrueType, else .cpfont sizes minPt to maxPt (0 when unknown).
    bool vector = false;
    uint8_t minPt = 0;
    uint8_t maxPt = 0;
#endif
  };

  static constexpr size_t MAX_SCRIPT_GROUPS = 32;

  State state_ = WIFI_SELECTION;
  FontInstaller fontInstaller_;

  // Manifest data
  std::string baseUrl_;
  // Reused for every file of every family: downloadToFile takes a std::string,
  // so a char buffer would just build a temporary per call.
  std::string downloadUrl_;
  // Manifest strings, null-terminated and packed back to back.
  std::unique_ptr<char[]> stringArena_;
  uint32_t arenaUsed_ = 0;
  uint32_t arenaCapacity_ = 0;
  std::vector<ManifestFamily> families_;
  // Every family's files back to back; sized once from the manifest, so it is
  // allocated nothrow like the arena rather than through vector::reserve.
  std::unique_ptr<ManifestFile[]> files_;
  uint32_t fileEntryCount_ = 0;
  // Manifest-defined labels are dynamic; cap them at the 32-bit membership
  // mask and retain only labels after parsing so group tags consume no steady-state heap.
  std::vector<StrRef> scriptGroupLabels_;
  // One 4-byte index per manifest family, allocated once and reused for every group.
  std::vector<int> filteredIndices_;
  freeink::ui::ListNav groupNav_;
  // Group list index the family list was opened from, for restoring it after a download.
  int groupListIndex_ = 0;
  // While a download runs, the catalog holds only the families being fetched (see
  // trimCatalogTo()); back on the family list, the full list is parsed again from the card.
  bool catalogTrimmed_ = false;
  int selectedBeforeTrim_ = 0;

  // Download progress
  size_t currentFileIndex_ = 0;
  size_t currentFileTotal_ = 0;
  size_t fileProgress_ = 0;
  size_t fileTotal_ = 0;
  unsigned long lastProgressRepaintMs_ = 0;
  unsigned long completeAt_ = 0;  // millis() when COMPLETE was entered
  int downloadingFamilyIndex_ = 0;
  std::string errorMessage_;
  // The error screen reports a failed delete: it has no Retry.
  bool deleteFailed_ = false;
  bool cancelRequested_ = false;
  // Set when the cancel came from the home gesture (consumed by the download
  // callback's own input pump); exit to home after the abort unwinds.
  bool goHomeRequested_ = false;

  // Shared cache for group and family rows. It is rebuilt only when the visible
  // list changes, never for cursor movement or tap flash repaints.
  std::vector<std::string> rowLabels_;
  std::vector<freeink::ui::ListItem> rowItems_;
  bool rowsDirty_ = true;
  void rebuildRowItems();
  void rebuildGroupRowItems();
  void rebuildFamilyRowItems();

  int listCount() const override;
  void buildScreen(UiScreen& screen) override;
  void drawChrome() override;
  void drawFooter() override;
  void activateIndex(int index) override;
  freeink::ui::ListNav& activeNav() override;
  void onBackButton() override;
  // Long press (touch or Confirm held) on a family on the card asks to delete it.
  void onRowLongPress(int index) override;
  bool handleButtons() override;
  // Non-list states (loading, downloading, complete, error) consume the loop
  // pass here; the group and family lists use the base list protocol.
  bool handleCustomInput() override;

  void activateSelected();

  void onWifiSelectionComplete(bool success);
  bool fetchAndParseManifest();
  bool parseManifestFile();
  void trimCatalogTo(const std::vector<int>& familyIndices);
  void restoreCatalog();
  bool parseManifest(HalFile& manifestFile);
  // cppcheck-suppress arithOperationsOnVoidPointer // unique_ptr<char[]>::get() is char*, not void*
  const char* str(StrRef ref) const { return stringArena_ ? stringArena_.get() + ref : ""; }
  // Returns false if the string does not fit the arena reserved for the manifest.
  bool internString(const char* text, StrRef& outRef);
  void clearManifest();
  bool fontsSuspended_ = false;
  void suspendFontsForMutation(const char* familyName);
  void downloadFamily(ManifestFamily& family);
  void downloadAll();
  void updateAll();
  bool hasMissingOrChangedFile(const ManifestFamily& family) const;
#if CROSSPOINT_VECTOR_FONTS
  // Download all and Update all fetch only .cpfont families: the TTF families are large.
  static bool inBulkActions(const ManifestFamily& family) { return family.ttfIndex < 0 && !family.cardOnly; }
  // On the card and removable from this screen.
  bool isDeletable(const ManifestFamily& family) const;
  // Families and files that the TTF catalog and the card add to the manifest's, and their
  // string bytes.
  size_t countExtraFamilies(size_t& arenaBytes, size_t& fileCount) const;
  // Appends the TTF catalog families and the card's other families, sorted by name, after the
  // manifest's. groupTags are the manifest's script group tags.
  bool appendExtraFamilies(const char* const* groupTags, size_t groupCount, size_t fileCapacity);
  bool findFamilyByName(const char* name) const;
  // Free space on the card covers the files still to download. Reports both figures.
  bool hasRoomFor(const ManifestFamily& family, uint64_t& needed, uint64_t& freeBytes) const;
  // "TTF, any size" or "cpfont, 8-18 pt", for the row subtitle.
  void formatTag(const ManifestFamily& family, std::string& out) const;
#else
  static bool inBulkActions(const ManifestFamily&) { return true; }
  static bool isDeletable(const ManifestFamily& family) { return family.installed; }
#endif
  // After a failed download or delete: keeps every font file that is left, reads the family's
  // state again from the card and removes its folder if no font is left.
  void rereadFamilyFromCard(ManifestFamily& family);
  bool showDownloadAllRow() const;
  bool showUpdateAllRow() const;
  int specialRowCount() const;
  bool isDownloadAllRow(int index) const;
  bool isUpdateAllRow(int index) const;
  // Installed or partly installed; not a Download all / Update all row.
  bool isSelectedFamilyOnCard() const;
  // On the card with nothing to update: a short press deletes it too.
  bool isSelectedFamilyDeletable() const;
  void promptDeleteSelectedFamily();
  void onDeleteConfirmationResult(const ActivityResult& result);
  int familyIndexFromList(int listIndex) const;
  int listItemCount() const;
  bool hasGroupScreen() const { return !scriptGroupLabels_.empty(); }
  int groupListItemCount() const { return 1 + static_cast<int>(scriptGroupLabels_.size()); }
  int groupMemberCount(int scriptGroupIndex) const;
  void buildFilteredIndices(int groupListIndex);
  void enterGroup(int groupListIndex);
  size_t totalDownloadSize() const;
  size_t totalUpdateSize() const;
  static std::string formatSize(size_t bytes);
};

#pragma once

#include <SdSystemDir.h>

#include <cstdint>
#include <string>

// ESP.restart() with an RTC_NOINIT flag that survives the reboot, so setup()
// skips the boot splash and routes straight to a destination. Used to clear
// heap fragmentation accumulated during a wifi session. The live frontlight
// state rides along in the same flag so the reboot is invisible: the light
// comes back exactly as it was, regardless of the Restore Light on Wake
// preference.

void silentRestart();          // home screen
void silentRestartToReader();  // currently-open EPUB (APP_STATE.openEpubPath)
// Settings, opened on a SettingsSection value; -1 is Connectivity, where the Wi-Fi rows are.
void silentRestartToSettings(int section = -1);
// A tab screen of the Cover Grid theme: a bottom-bar tab, or one of the Library's own tabs.
void silentRestartToHomeTab(int homeTab);        // HomeTab value
void silentRestartToLibraryTab(int libraryTab);  // LibraryTabs::Tab value
void silentRestartToOpdsServers();               // File Transfer's OPDS server list

// Straight into the Translation activity, re-reading the page text the activity
// stashed at TRANSLATE_STASH_PATH before restarting. Used when the TLS/WiFi heap
// gates fail on a fragmented heap: right after boot the largest allocatable block
// is ~110KB, so a translation that is impossible mid-session succeeds trivially.
// If the stash is missing/empty at boot, openFirstScreen() falls back to the reader.
void silentRestartToTranslation();

// One page of extracted source text, written by EpubReaderTranslationActivity
// just before silentRestartToTranslation() and consumed (read + deleted) by
// openFirstScreen(). On SD, not RTC_NOINIT: a page of CJK text (2-6KB) doesn't fit the
// ~2.6KB of RTC slow memory left.
// A function, not a constant: the folder is "/.system" or "/system" depending on the card,
// and that is only known once it is mounted.
inline std::string translateStashPath() { return sdsystem::path("translate_pending.txt"); }
// Reboot into the File Transfer > Join Network flow on a pristine heap, so the
// WiFi + TLS working set has the contiguous RAM it needs on tight boards. A
// no-op on touch boards (a soft reset would cycle their externally-powered
// rails); the caller then proceeds without a reboot.
void silentRestartToJoinNetwork();

// Reboots immediately after an activity releases exclusive raw storage. The
// RTC target ensures setup() lands on Home instead of resuming a reader.
void restartToHomeAfterStorageHandoff();

// False on boards that end a Wi-Fi session in place instead of rebooting.
bool wifiSessionEndsInRestart();

// --- Boot side: where a silent restart wants to land. ---

inline constexpr uint32_t SILENT_REBOOT_TARGET_HOME = 0;
inline constexpr uint32_t SILENT_REBOOT_TARGET_READER = 1;
inline constexpr uint32_t SILENT_REBOOT_TARGET_TRANSLATE = 2;
// Upstream numbers Settings 2, which is this fork's Translate. The value survives the restart in
// RTC memory, so renumbering Translate would land a device that armed one target in the other;
// Settings takes the next free number instead.
inline constexpr uint32_t SILENT_REBOOT_TARGET_SETTINGS = 3;
// A Cover Grid tab screen; which one rides in SilentReboot::tab.
inline constexpr uint32_t SILENT_REBOOT_TARGET_TAB = 4;
// File Transfer > Join Network, entered through a reboot for a fresh heap (upstream's 3).
inline constexpr uint32_t SILENT_REBOOT_TARGET_JOIN_NETWORK = 5;
// 6 was the flashcard sync; above the max, a device restarted with it lands on Home.
// Upper bound for the range check in takeSilentReboot().
inline constexpr uint32_t SILENT_REBOOT_TARGET_MAX = SILENT_REBOOT_TARGET_JOIN_NETWORK;

// Tab destination for SILENT_REBOOT_TARGET_TAB: a HomeTab value, a LibraryTabs value plus
// SILENT_REBOOT_LIBRARY_TAB_BASE, or SILENT_REBOOT_OPDS_SERVERS. For SILENT_REBOOT_TARGET_SETTINGS
// the same field holds the SettingsSection plus one; 0 is Connectivity.
inline constexpr uint32_t SILENT_REBOOT_LIBRARY_TAB_BASE = 16;
inline constexpr uint32_t SILENT_REBOOT_OPDS_SERVERS = 64;

// What a silent restart left in RTC memory for this boot. All zero on any other boot.
struct SilentReboot {
  bool active;
  uint32_t target;
  uint32_t tab;
  bool lightOn;
  bool suppressPower;
};

// Reads what the last restart armed and clears it.
SilentReboot takeSilentReboot();

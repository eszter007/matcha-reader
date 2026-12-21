#include "ReaderPlaces.h"

#include <Arduino.h>
#include <Epub.h>
#include <HalClock.h>
#include <HalStorage.h>
#include <I18n.h>
#include <Logging.h>
#include <StaticMutex.h>

#include <algorithm>
#include <cstdio>
#include <ctime>
#include <mutex>
#include <utility>

#include "CrossPointSettings.h"
#include "activities/ActivityResult.h"
#include "activities/RenderLock.h"

namespace {
// The render task notes recent pages; the main loop reads them for the menu. One reader is open at a time.
StaticMutex recentPagesMutex;

// Version 1: a text offset in a vertical book counted <br> and gaiji replacements and left out entities.
constexpr uint8_t JUMP_OLD_COUNTING_VERSION = 1;
constexpr uint8_t JUMP_FILE_VERSION = 2;
// [version] [spine u16] [page u16] [totalPages u16] [percent u8] [hasOffset u8] [offset u32], LE
constexpr size_t JUMP_FILE_SIZE = 13;
}  // namespace

void ReaderPlaces::load(const std::string& cachePath, const int spineCount, const bool verticalBook) {
  loadLinks(cachePath, spineCount);
  loadJumpOrigin(cachePath, spineCount, verticalBook);
  loadRecentPages(cachePath, spineCount, verticalBook);
}

void ReaderPlaces::save(const std::string& cachePath) const {
  if (linkDepth > 0) saveLinks(cachePath);
  if (jumpOrigin) saveJumpOrigin(cachePath);
  saveRecentPages(cachePath);
}

void ReaderPlaces::pushLink(const Link& link) {
  if (linkDepth == MAX_LINKS) {
    std::copy(links + 1, links + MAX_LINKS, links);
    linkDepth--;
  }
  links[linkDepth] = link;
  linkDepth++;
  LOG_DBG("ERS", "Saved position [%d]: spine %d, page %d", linkDepth, link.spineIndex, link.page);
}

std::optional<ReaderPlaces::Link> ReaderPlaces::popLink() {
  if (linkDepth <= 0) return std::nullopt;
  linkDepth--;
  const Link& link = links[linkDepth];
  LOG_DBG("ERS", "Restoring position [%d]: spine %d, page %d", linkDepth, link.spineIndex, link.page);
  return link;
}

void ReaderPlaces::saveLinks(const std::string& cachePath) const {
  // [depth] then depth x (spine u16 LE, page u16 LE)
  uint8_t data[1 + MAX_LINKS * 4];
  size_t size = 0;
  data[size++] = static_cast<uint8_t>(linkDepth);
  for (int i = 0; i < linkDepth; i++) {
    const Link& link = links[i];
    data[size++] = link.spineIndex & 0xFF;
    data[size++] = (link.spineIndex >> 8) & 0xFF;
    data[size++] = link.page & 0xFF;
    data[size++] = (link.page >> 8) & 0xFF;
  }
  HalFile f;
  if (!Storage.openFileForWrite("ERS", cachePath + "/links.bin", f)) return;
  if (f.write(data, size) != size) LOG_ERR("ERS", "Failed to write link stack");
}

void ReaderPlaces::loadLinks(const std::string& cachePath, const int spineCount) {
  const std::string path = cachePath + "/links.bin";
  if (!Storage.exists(path.c_str())) return;
  {
    HalFile f;
    uint8_t data[1 + MAX_LINKS * 4];
    if (Storage.openFileForRead("ERS", path, f)) {
      const int size = f.read(data, sizeof(data));
      const int depth = size > 0 ? data[0] : 0;
      if (depth >= 1 && depth <= MAX_LINKS && size == 1 + depth * 4) {
        bool valid = true;
        for (int i = 0; i < depth; i++) {
          const uint8_t* p = data + 1 + i * 4;
          links[i] = {p[0] | (p[1] << 8), p[2] | (p[3] << 8)};
          valid = valid && links[i].spineIndex < spineCount;
        }
        if (valid) {
          linkDepth = depth;
          LOG_DBG("ERS", "Loaded link stack, depth %d", depth);
        }
      }
    }
  }
  // Consumed once: a later exit rewrites it, and an unclean shutdown must not
  // resurrect a stale stack.
  Storage.remove(path.c_str());
}

bool ReaderPlaces::jumpBackTarget(ProgressChangeResult& target) const {
  if (!jumpOrigin) return false;
  target.spineIndex = jumpOrigin->spineIndex;
  target.page = jumpOrigin->page;
  target.totalPages = jumpOrigin->totalPages;
  target.hasVisibleTextOffset = jumpOrigin->visibleTextOffset.has_value();
  target.visibleTextOffset = jumpOrigin->visibleTextOffset.value_or(0);
  return true;
}

void ReaderPlaces::formatJumpBackTarget(char* buf, const size_t size) const {
  if (size == 0) return;
  buf[0] = '\0';
  if (jumpOrigin) snprintf(buf, size, "%d%%", jumpOrigin->bookPercent);
}

void ReaderPlaces::saveJumpOrigin(const std::string& cachePath) const {
  uint8_t data[JUMP_FILE_SIZE];
  const uint32_t offset = jumpOrigin->visibleTextOffset.value_or(0);
  data[0] = JUMP_FILE_VERSION;
  data[1] = jumpOrigin->spineIndex & 0xFF;
  data[2] = (jumpOrigin->spineIndex >> 8) & 0xFF;
  data[3] = jumpOrigin->page & 0xFF;
  data[4] = (jumpOrigin->page >> 8) & 0xFF;
  data[5] = jumpOrigin->totalPages & 0xFF;
  data[6] = (jumpOrigin->totalPages >> 8) & 0xFF;
  data[7] = static_cast<uint8_t>(jumpOrigin->bookPercent);
  data[8] = jumpOrigin->visibleTextOffset.has_value() ? 1 : 0;
  for (int i = 0; i < 4; i++) data[9 + i] = (offset >> (8 * i)) & 0xFF;
  HalFile f;
  if (!Storage.openFileForWrite("ERS", cachePath + "/jump.bin", f)) return;
  if (f.write(data, sizeof(data)) != sizeof(data)) LOG_ERR("ERS", "Failed to write jump origin");
}

void ReaderPlaces::loadJumpOrigin(const std::string& cachePath, const int spineCount, const bool verticalBook) {
  const std::string path = cachePath + "/jump.bin";
  if (!Storage.exists(path.c_str())) return;
  bool readable = false;
  {
    HalFile f;
    uint8_t data[JUMP_FILE_SIZE];
    readable = Storage.openFileForRead("ERS", path, f) && f.read(data, sizeof(data)) == static_cast<int>(sizeof(data));
    if (readable && (data[0] == JUMP_FILE_VERSION || data[0] == JUMP_OLD_COUNTING_VERSION)) {
      JumpOrigin origin;
      origin.spineIndex = data[1] | (data[2] << 8);
      origin.page = data[3] | (data[4] << 8);
      origin.totalPages = data[5] | (data[6] << 8);
      origin.bookPercent = std::min<int>(data[7], 100);
      // An older file's offset in a vertical book was counted differently; the page number opens it.
      if (data[8] && !(data[0] == JUMP_OLD_COUNTING_VERSION && verticalBook)) {
        origin.visibleTextOffset = static_cast<uint32_t>(data[9]) | (static_cast<uint32_t>(data[10]) << 8) |
                                   (static_cast<uint32_t>(data[11]) << 16) | (static_cast<uint32_t>(data[12]) << 24);
      }
      if (origin.spineIndex < spineCount) jumpOrigin = origin;
    }
  }
  // Consumed once: a later exit rewrites it, and an unclean shutdown must not resurrect a stale one.
  // A read that failed now keeps the file for the next open.
  if (readable) Storage.remove(path.c_str());
}

void ReaderPlaces::noteRecentPage(const int spineIndex, const int page, const int pageCount, const int bookPage,
                                  const uint8_t percent, const std::optional<uint32_t> offset) {
  RecentPages::Place place;
  place.spineIndex = static_cast<uint16_t>(spineIndex);
  place.page = static_cast<uint16_t>(std::clamp(page, 0, 0xFFFF));
  place.totalPages = static_cast<uint16_t>(std::clamp(pageCount, 0, 0xFFFF));
  place.bookPage = static_cast<uint16_t>(std::clamp(bookPage, 0, 0xFFFF));
  place.percent = percent;
  place.hasOffset = offset.has_value();
  place.offset = offset.value_or(0);
  struct tm local = {};
  // An unset clock reads as a date before 2020; such places show no time.
  if (halClock.localTime(local) && local.tm_year + 1900 >= 2020) {
    place.year = static_cast<uint16_t>(local.tm_year + 1900);
    place.month = static_cast<uint8_t>(local.tm_mon + 1);
    place.day = static_cast<uint8_t>(local.tm_mday);
    place.hour = static_cast<uint8_t>(local.tm_hour);
    place.minute = static_cast<uint8_t>(local.tm_min);
  }
  std::lock_guard<StaticMutex> lock(recentPagesMutex);
  recentPages.note(place, millis());
}

bool ReaderPlaces::hasRecentPages() const {
  std::lock_guard<StaticMutex> lock(recentPagesMutex);
  return recentPages.count() > 1;
}

std::vector<std::string> ReaderPlaces::recentPageLabels(const Epub* epub) const {
  static constexpr StrId kMonths[] = {StrId::STR_MONTH_JAN, StrId::STR_MONTH_FEB, StrId::STR_MONTH_MAR,
                                      StrId::STR_MONTH_APR, StrId::STR_MONTH_MAY, StrId::STR_MONTH_JUN,
                                      StrId::STR_MONTH_JUL, StrId::STR_MONTH_AUG, StrId::STR_MONTH_SEP,
                                      StrId::STR_MONTH_OCT, StrId::STR_MONTH_NOV, StrId::STR_MONTH_DEC};
  struct tm now = {};
  const bool haveNow = halClock.localTime(now) && now.tm_year + 1900 >= 2020;
  const int today = haveNow ? RecentPages::dayNumber(now.tm_year + 1900, now.tm_mon + 1, now.tm_mday) : 0;
  const bool use12Hour = SETTINGS.clockFormat == 1;

  // Copied out first: the table-of-contents lookups below read book.bin, which the render task also
  // reads, so they run under the render lock -- never inside recentPagesMutex, which the render task
  // takes (EpubReaderActivity::saveProgress -> noteRecentPage) while it holds the render lock.
  std::vector<RecentPages::Place> places;  // off the stack: a few dozen bytes, only while a menu opens
  {
    std::lock_guard<StaticMutex> lock(recentPagesMutex);
    places.reserve(RecentPages::MAX_PLACES);
    // Place 0 is the page on screen.
    for (int i = 1; i < recentPages.count(); i++) places.push_back(recentPages.at(i));
  }
  const int count = static_cast<int>(places.size());
  std::vector<std::string> labels;
  if (count == 0) return labels;
  // At most five short strings, built only while a menu is open.
  labels.reserve(count);
  RenderLock renderLock;
  for (int i = 0; i < count; i++) {
    const RecentPages::Place& place = places[i];
    // "Chapter · Page 3 · 21:14". A long chapter name is shortened, so the page and time after it
    // stay on the dialog's one line.
    std::string label;
    const int tocIndex = epub ? epub->getTocIndexForSpineIndex(place.spineIndex) : -1;
    if (tocIndex != -1) {
      const std::string title = epub->getTocItem(tocIndex).title;
      constexpr int kMaxTitleChars = 16;
      size_t end = 0;
      int chars = 0;
      while (end < title.size() && chars < kMaxTitleChars) {
        end++;
        while (end < title.size() && (static_cast<unsigned char>(title[end]) & 0xC0) == 0x80) end++;
        chars++;
      }
      label = title.substr(0, end);
      if (end < title.size()) label += "\u2026";
      if (!label.empty()) label += " \u00b7 ";
    }
    // The page within the chapter, as the status bar counts it. Without its total: a chapter still
    // being laid out when the place was recorded had fewer pages than it ends up with.
    char part[64];
    snprintf(part, sizeof(part), tr(STR_PAGE_NUMBER_FORMAT), place.page + 1);
    label += part;
    if (place.year != 0) {
      // Same format as the status bar clock (HalClock::formatTime()).
      char time[12];
      const int hour = place.hour;
      const int minute = place.minute;
      if (use12Hour) {
        snprintf(time, sizeof(time), "%d:%02d %s", hour % 12 == 0 ? 12 : hour % 12, minute, hour >= 12 ? "PM" : "AM");
      } else {
        snprintf(time, sizeof(time), "%02d:%02d", hour, minute);
      }
      const int day = RecentPages::dayNumber(place.year, place.month, place.day);
      if (haveNow && day == today) {
        snprintf(part, sizeof(part), " \u00b7 %s", time);
      } else if (haveNow && day == today - 1) {
        snprintf(part, sizeof(part), " \u00b7 %s %s", tr(STR_YESTERDAY), time);
      } else {
        snprintf(part, sizeof(part), " \u00b7 %s %d, %s", I18N.get(kMonths[place.month - 1]),
                 static_cast<int>(place.day), time);
      }
      label += part;
    }
    labels.push_back(std::move(label));
  }
  return labels;
}

bool ReaderPlaces::recentPageTarget(const int index, ProgressChangeResult& target) const {
  std::lock_guard<StaticMutex> lock(recentPagesMutex);
  // Labels skip place 0, the page on screen.
  const int placeIndex = index + 1;
  if (index < 0 || placeIndex >= recentPages.count()) return false;
  const RecentPages::Place& place = recentPages.at(placeIndex);
  target.spineIndex = place.spineIndex;
  target.page = place.page;
  target.totalPages = place.totalPages;
  target.hasVisibleTextOffset = place.hasOffset;
  target.visibleTextOffset = place.offset;
  return true;
}

void ReaderPlaces::saveRecentPages(const std::string& cachePath) const {
  uint8_t data[RecentPages::MAX_SERIALIZED_SIZE];
  size_t size = 0;
  {
    std::lock_guard<StaticMutex> lock(recentPagesMutex);
    size = recentPages.serialize(data, sizeof(data));
  }
  if (size == 0) return;
  HalFile f;
  if (!Storage.openFileForWrite("ERS", cachePath + "/recent.bin", f)) return;
  if (f.write(data, size) != size) LOG_ERR("ERS", "Failed to write recent pages");
}

void ReaderPlaces::loadRecentPages(const std::string& cachePath, const int spineCount, const bool verticalBook) {
  const std::string path = cachePath + "/recent.bin";
  if (!Storage.exists(path.c_str())) return;
  HalFile f;
  uint8_t data[RecentPages::MAX_SERIALIZED_SIZE];
  if (!Storage.openFileForRead("ERS", path, f)) return;
  const int size = f.read(data, sizeof(data));
  std::lock_guard<StaticMutex> lock(recentPagesMutex);
  if (size <= 0 || !recentPages.deserialize(data, static_cast<size_t>(size), spineCount, verticalBook)) {
    LOG_ERR("ERS", "Ignoring unreadable recent.bin (%d bytes)", size);
  }
}

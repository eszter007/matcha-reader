#pragma once

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <utility>

#include "activities/reader/ReadingPace.h"

// Where the page on screen starts within its file's text (in manga, each page is a file). The two totals are 0 until
// the file is laid out to its end.
struct TextPosition {
  int file = -1;
  int64_t offset = -1;  // visible characters before the page, furigana and whitespace included; -1 unknown
  uint32_t fileVisibleChars = 0;
  uint32_t fileChars = 0;  // without furigana and whitespace
  bool wholeFile = false;  // the page is all of its file: a manga page with its panels

  bool measured() const { return offset >= 0 && fileVisibleChars > 0 && fileChars > 0; }
};

// What was read since the last flush. Written by the render task, taken by ReaderUtils::flushReadingStats().
struct PendingReading {
  std::atomic<uint32_t> pages{0};
  std::atomic<uint32_t> chars{0};
  std::atomic<uint32_t> charSeconds{0};
};

// Counts the characters of the pages read, and the time they were on screen, for the characters per hour in
// Insights. A page counts once the reader turns forward from it, after 2 seconds to 30 minutes on screen.
// Reading a page again adds nothing while it is in the stretch last read in its file; the two files read last
// are remembered. Render task, or under the RenderLock.
class ReadCharacters {
 public:
  static constexpr uint32_t MIN_PAGE_SECONDS = 2;
  static constexpr uint32_t MAX_PAGE_SECONDS = 30 * 60;

  // A page reached the screen. turnedPages: the pages turned forward to get here, 0 for a redraw, a jump or a
  // turn back.
  void pageShown(const uint32_t nowMs, const TextPosition& at, const uint32_t turnedPages, PendingReading& out) {
    if (turnedPages > 0 && shown.offset >= 0) addPage((nowMs - shownMs) / 1000, at, turnedPages);
    // A redraw (a closed menu or lookup) and a step between a manga page's panels keep the page's clock running.
    const bool samePage =
        (turnedPages == 0 || at.wholeFile) && at.offset >= 0 && at.file == shown.file && at.offset == shown.offset;
    if (!samePage) shownMs = nowMs;
    if (at.file != shown.file) settle(out);
    shown = at;
    if (at.measured()) {
      ratioChars = at.fileChars;
      ratioVisibleChars = at.fileVisibleChars;
      settle(out);
    }
  }

  // Turns the visible characters read into counted ones. They wait for their file's totals; when the file is
  // left before those are known, the last known file's share of furigana and whitespace has to do.
  void settle(PendingReading& out) {
    if (unsettledChars == 0) return;
    const uint64_t scaled = static_cast<uint64_t>(unsettledChars) * ratioChars + ratioVisibleChars / 2;
    out.chars.fetch_add(static_cast<uint32_t>(scaled / ratioVisibleChars), std::memory_order_relaxed);
    out.charSeconds.fetch_add(unsettledSeconds, std::memory_order_relaxed);
    unsettledChars = unsettledSeconds = 0;
  }

 private:
  // A stretch of text already counted.
  struct Stretch {
    int file = -1;
    int64_t from = 0;
    int64_t to = 0;
  };

  void addPage(const uint32_t seconds, const TextPosition& at, const uint32_t turnedPages) {
    if (seconds < MIN_PAGE_SECONDS || seconds > MAX_PAGE_SECONDS) return;
    int64_t end = at.offset;
    if (at.file != shown.file) {
      if (!shown.measured()) return;
      end = shown.fileVisibleChars;
    }
    // Turns made during a draw arrive together; only the first of those pages was on screen.
    if (end > shown.offset && !shown.wholeFile) end = shown.offset + (end - shown.offset) / turnedPages;
    if (end <= shown.offset) return;
    // Manga pages form one stretch, counted in pages.
    if (!(shown.wholeFile ? addStretch(0, shown.file, shown.file + 1) : addStretch(shown.file, shown.offset, end))) {
      return;
    }
    unsettledChars += static_cast<uint32_t>(end - shown.offset);
    unsettledSeconds += std::min(seconds, ReadingPace::MAX_READING_PAGE_SECONDS);
  }

  // False when all of it was counted before.
  bool addStretch(const int file, const int64_t from, const int64_t to) {
    if (counted[0].file != file) std::swap(counted[0], counted[1]);
    Stretch& last = counted[0];
    if (last.file != file || from > last.to || to < last.from) {
      last = {file, from, to};
      return true;
    }
    if (from >= last.from && to <= last.to) return false;
    last.from = std::min(last.from, from);
    last.to = std::max(last.to, to);
    return true;
  }

  TextPosition shown;
  uint32_t shownMs = 0;
  Stretch counted[2];  // the file being read first, then the one before it
  uint32_t unsettledChars = 0;
  uint32_t unsettledSeconds = 0;
  uint32_t ratioChars = 1;
  uint32_t ratioVisibleChars = 1;
};

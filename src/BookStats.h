#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "stats/CharsRead.h"

class HalFile;

// Same shape as DailyReading: both feed the same calendar widget.
struct BookDay {
  uint16_t year;
  uint8_t month;
  uint8_t day;
  uint16_t minutes;
};

// FNV-1a of a path's last component: the name a book keeps across devices, so "/books/a.epub" and "a.epub"
// agree. Persisted (the per-book stats download), so it must not change.
inline uint32_t bookNameHash(const char* path, const size_t len) {
  size_t start = 0;
  for (size_t i = 0; i < len; i++) {
    if (path[i] == '/') start = i + 1;
  }
  uint32_t h = 2166136261u;
  for (size_t i = start; i < len; i++) h = (h ^ static_cast<uint8_t>(path[i])) * 16777619u;
  return h;
}

// Per-book reading history: sessions, minutes, days.
//
// Not a singleton, not resident: one book's history is loaded on demand and dropped, so the
// steady-state DRAM cost is zero. This is the day dimension that would not fit in
// ReadingStatsStore's per-book block (see LanguageDaily).
//
// Stored in /system/bookstats/, not the book's .crosspoint/ cache: clearing that cache is a
// documented fix for rendering faults and must not erase reading history.
class BookStats {
 public:
  // Bounded by MEMORY: std::vector allocates with new and this firmware builds -fno-exceptions,
  // so a failed reserve() aborts rather than returning null. 2000 days is five and a half years
  // of reading one book every day, for 12KB; a longer file keeps its most recent 2000.
  static constexpr size_t MAX_DAYS = 2000;

  // Loads this book's history. Returns false only on a read error; a book with no history yet, or with
  // a damaged file, loads clean and empty. withServerCopy also takes in what the last Refresh Stats
  // downloaded for it (bookdownload): for screens that show it and the first open, not for every save,
  // which would scan that file each time.
  bool load(const char* bookPath, bool withServerCopy = false);
  bool save() const;

  // Called from each reader's onEnter: brings a moved book's history along and takes in a finished
  // state the server knows. It does not count a session; recordSession() does.
  static bool recordOpen(const char* bookPath);

  // One session = one opening in which a page was turned or a minute passed. Called at most once per
  // open: readers survive their own menus (startActivityForResult), so those do not re-count, and a
  // sleep-wake that leaves without reading counts nothing.
  static bool recordSession(const char* bookPath);

  // Sessions are counted by recordSession, not here: a page turn earns one even with no minute banked.
  void recordMinutes(uint16_t year, uint8_t month, uint8_t day, uint16_t minutes);

  // Adds to the dictionary counters and saves: words whose definition was shown, and sentences
  // saved for Anki. One SD write per call, so lookup screens batch theirs until they close.
  static bool addCounts(const char* bookPath, uint32_t lookups, uint32_t sentences);

  // Sets one day's minutes and saves (the web Stats editor); 0 removes the day. oldMinutes gets what
  // the day held before, so the caller can correct the overall totals by the difference.
  static bool setDayMinutes(const char* bookPath, uint16_t year, uint8_t month, uint8_t day, uint16_t minutes,
                            uint16_t& oldMinutes);

  // Adds reading minutes to the day, and forward page turns, and saves (the readers' periodic flush).
  // chars: characters read, over charSeconds of reading.
  static bool addMinutes(const char* bookPath, uint16_t year, uint8_t month, uint8_t day, uint16_t minutes,
                         uint32_t pages = 0, uint32_t chars = 0, uint32_t charSeconds = 0);

  // Loads the book's stats into `out` and stores today as its finish day on a first finish, with the
  // lookup and sentence counts at that moment. A stored day always wins. Without one, a reopened book
  // shows its last reading day before today, which is not saved: a guess must not become the stored
  // date. A book finished before the counts were kept has them frozen from this visit.
  static bool recordFinish(const char* bookPath, uint16_t year, uint8_t month, uint8_t day, bool firstFinish,
                           BookStats& out);
  // Forgets the finish day and the counts kept with it (Mark as Unread).
  static bool clearFinish(const char* bookPath);
  // False when no finish day is stored or guessed.
  bool getFinishDay(uint16_t& year, uint8_t& month, uint8_t& day) const;

  uint32_t getSessions() const { return sessions; }
  // Forward page turns on this card; those of other readers are only on the sync server.
  uint32_t getPages() const { return pages; }
  // Names this count for the uploads: it moves along with the book, and a count started over gets a new one.
  // 0 before the first page.
  uint32_t getPagesId() const { return pagesId; }
  // Characters read on this card (Japanese and Chinese books only) and the time they took. Not synced.
  const CharsRead& getCharsRead() const { return charsRead; }
  uint32_t getLookups() const { return lookups; }
  uint32_t getSentencesSaved() const { return sentencesSaved; }
  // The counts when the book was finished; the current ones before that.
  uint32_t getLookupsAtFinish() const { return hasFinishCounts ? finishLookups : lookups; }
  uint32_t getSentencesAtFinish() const { return hasFinishCounts ? finishSentences : sentencesSaved; }
  const CharsRead& getCharsReadAtFinish() const { return hasFinishCounts ? finishCharsRead : charsRead; }
  // The read that finished the book, up to and including the finish day: its minutes, and its reading
  // days (days with time, or another device's opens after showEveryDevice()). Reopenings after it add nothing.
  void readUntil(uint16_t year, uint8_t month, uint8_t day, uint32_t& minutes, int& daysToFinish) const;
  uint32_t getTotalMinutes() const;
  int getDaysRead() const { return static_cast<int>(days.size()); }
  // Mean minutes per opening, rounded. Zero-minute opens stay in the divisor: excluding them
  // would report an average longer than any real session.
  uint32_t getAverageSessionMinutes() const;

  void getMonthStatus(uint16_t year, uint8_t month, bool out[32]) const;
  int getDaysReadInMonth(uint16_t year, uint8_t month) const;

  const std::vector<BookDay>& getDays() const { return days; }

  // Display only: every device's history of this book (bookactivity) on top of this card's. A day keeps
  // the larger time; a day another device only opened the book is a reading day with no time; the
  // earlier start wins. save() refuses afterwards: that history must never become this card's upload.
  void showEveryDevice(const BookDay& started, const std::vector<BookDay>& otherDays);

  static std::string filePathFor(const char* bookPath);

  // Files a book's history under its new path, after the book was moved or renamed on the card.
  // Nothing to do for a book without history; false when it could not be moved, or when the new
  // path already has history of its own (kept).
  static bool movePath(const char* fromPath, const char* toPath);

 private:
  // Takes in what the sync server has for this book (bookdownload): the larger value per day and the
  // larger session count. True when that changed anything.
  bool mergeDownloaded(bool& finishedOnServer);
  // load() for a caller that holds the file mutex already.
  bool loadLocked(const char* bookPath, bool withServerCopy = false);
  bool loadLocal(const char* bookPath);
  void clear();
  // Takes in what the open history file holds, up to where it ends or stops making sense. cardError: a read
  // failed that the file has the bytes for.
  void parse(HalFile& f, const std::string& file, bool& cardError);
  // movePath() for a caller that holds the file mutex already (recordOpen()).
  static bool movePathLocked(const char* fromPath, const char* toPath);
  // A book moved outside the reader (over USB, on a computer) arrives with no history under its new
  // path; returns the old path of its history: the only one whose book has the same name and is gone.
  static std::string findMovedHistory(const char* bookPath);
  // Set by load(withServerCopy): the server's copy changed this book; restoredFinished: and calls it finished.
  bool serverMerged = false;
  bool restoredFinished = false;
  bool everyDevice = false;  // showEveryDevice() ran: not this card's history any more

  std::string bookPath;
  uint32_t sessions = 0;
  uint32_t lookups = 0;
  uint32_t sentencesSaved = 0;
  uint32_t pages = 0;
  uint32_t pagesId = 0;
  std::vector<BookDay> days;
  BookDay finished{};  // first finish day; year 0 when unknown (minutes unused)
  bool hasFinishCounts = false;
  uint32_t finishLookups = 0;
  uint32_t finishSentences = 0;
  CharsRead charsRead;
  CharsRead finishCharsRead;
};

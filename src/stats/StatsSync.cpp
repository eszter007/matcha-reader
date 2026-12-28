#include "StatsSync.h"

#include <BookStats.h>
#include <HalMemory.h>
#include <HalStorage.h>
#include <KOReaderCredentialStore.h>
#include <KOReaderDocumentId.h>
#include <Logging.h>
#include <MangaPanel.h>
#include <Memory.h>
#include <ReadingStatsStore.h>
#include <SecureHttpClient.h>
#include <TrustedTime.h>

#include <algorithm>
#include <cstring>
#include <ctime>

#include "BookActivity.h"
#include "BookActivityParser.h"
#include "BookListParser.h"
#include "BookStatsDownload.h"
#include "CrossPointSettings.h"
#include "DailyStatsParser.h"
#include "DevicePagesParser.h"
#include "OverviewParser.h"
#include "PageUploads.h"
#include "PendingSessions.h"
#include "ProgressChangesParser.h"
#include "util/RemoteProgress.h"
#include "util/StatsDay.h"
#include "util/SyncedPosition.h"

namespace {
// Same floor as KOReaderSyncClient and clippingSync.
constexpr size_t MIN_FREE_FOR_TLS = 35000;
constexpr size_t MIN_BLOCK_FOR_TLS = 20000;
constexpr size_t MAX_RESPONSE = 512;
// Enough batches for the full 730-day window.
constexpr int MAX_BATCHES = (statsSync::HISTORY_DAYS + statsSync::DAYS_PER_UPLOAD - 1) / statsSync::DAYS_PER_UPLOAD;

// Points the client at `path` with the account's headers.
bool begin(freeink::SecureHttpClient& http, const char* path) {
  if (!http.begin(KOREADER_STORE.getBaseUrl() + path)) {
    LOG_ERR("STATS", "Invalid sync URL");
    return false;
  }
  for (const auto& header : KOREADER_STORE.getCustomHeaders()) {
    if (!header.name.empty()) http.addHeader(header.name, header.value);
  }
  http.addHeader("x-auth-user", KOREADER_STORE.getUsername());
  http.addHeader("x-auth-key", KOREADER_STORE.getMd5Password());
  return true;
}

// A crosspoint-sync account and a trusted clock; `local` is today. Without the clock "today" is
// unknown, and the history bitmap would be anchored wrong.
bool ready(tm& local) {
  if (KOREADER_STORE.getServerType() != KOReaderServerType::CROSSPOINT || !KOREADER_STORE.hasCredentials()) {
    return false;
  }
  const time_t now = static_cast<time_t>(trustedtime::trustedNow());
  if (now == 0) {
    LOG_ERR("STATS", "Clock not trusted; skipping stats sync");
    return false;
  }
  statsday::localDate(now, local);
  return true;
}

bool heapForTls() {
  const auto heap = HalMemory::getDefaultHeap();
  if (heap.freeBytes >= MIN_FREE_FOR_TLS && heap.largestBlockBytes >= MIN_BLOCK_FOR_TLS) return true;
  LOG_ERR("STATS", "Not enough heap for TLS: %zu free, %zu block", heap.freeBytes, heap.largestBlockBytes);
  return false;
}

enum class Put : uint8_t {
  Accepted,
  Refused,     // a 4xx: the server stored nothing
  Unanswered,  // it may have stored the body
};

// PUT a JSON body on the shared connection. Accepted: the server answered 200 and `ackKey` equals `expected`.
Put put(freeink::SecureHttpClient& http, const char* path, const std::string& body, const char* ackKey,
        const int expected) {
  if (!begin(http, path)) return Put::Refused;
  http.addHeader("Content-Type", "application/json");
  std::string response;
  response.reserve(MAX_RESPONSE);
  const int status = http.sendRequest("PUT", reinterpret_cast<const uint8_t*>(body.data()), body.size(),
                                      [&](const uint8_t* data, const size_t length) {
                                        if (response.size() + length > MAX_RESPONSE) return false;
                                        response.append(reinterpret_cast<const char*>(data), length);
                                        return true;
                                      });
  if (status != 200 || !http.responseComplete()) {
    LOG_ERR("STATS", "%s: HTTP %d", path, status);
    return status >= 400 && status < 500 ? Put::Refused : Put::Unanswered;
  }
  JsonDocument ack;
  if (deserializeJson(ack, response) || ack[ackKey].as<int>() != expected) {
    LOG_ERR("STATS", "%s: not acknowledged", path);
    return Put::Unanswered;
  }
  return Put::Accepted;
}

struct PendingBook {
  std::string path;
  std::string language;
  int32_t lastReadDay;  // ReadingStatsStore's day number
  bool finished;
};

// Books per page of the book list; the response is streamed, so this only trades requests for page size.
constexpr int BOOKS_PER_PAGE = 50;
// Pages read at most: 2000 books.
constexpr int MAX_BOOK_PAGES = 40;

// A query value: everything but unreserved characters percent-encoded (the cursor carries a ':').
std::string urlEncode(const std::string& v) {
  static constexpr char DIGITS[] = "0123456789ABCDEF";
  std::string out;
  out.reserve(v.size() * 3);
  for (const char c : v) {
    if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '.' ||
        c == '_' || c == '~') {
      out += c;
    } else {
      out += '%';
      out += DIGITS[static_cast<uint8_t>(c) >> 4];
      out += DIGITS[static_cast<uint8_t>(c) & 15];
    }
  }
  return out;
}

// Minutes UTC is ahead of local time, as JS getTimezoneOffset() gives it: the server's `tz`.
int utcOffsetMinutes() {
  const time_t now = time(nullptr);
  tm local{};
  tm utc{};
  localtime_r(&now, &local);
  gmtime_r(&now, &utc);
  const int32_t days = statsSync::daysSince2000(local.tm_year + 1900, local.tm_mon + 1, local.tm_mday) -
                       statsSync::daysSince2000(utc.tm_year + 1900, utc.tm_mon + 1, utc.tm_mday);
  // A later day start moves the server's day boundary with it, as if the zone were that much further west.
  return -((days * 24 + local.tm_hour - utc.tm_hour) * 60 + local.tm_min - utc.tm_min) +
         statsday::startOffsetSeconds() / 60;
}

// The account's numbers as the server's Stats page counts them, every device and every source, for
// Insights' "All devices" view. Display only: never merged into this reader's stats. Best effort: on
// failure the view keeps the last answer and its baselines, which still belong together.
void downloadOverview(freeink::SecureHttpClient& http, const std::vector<AccountBaseline>& baselines) {
  // All languages plus the server's 20 groups, about 2.7 KB.
  std::vector<StatsDigest> digests;
  if (HalMemory::getDefaultHeap().largestBlockBytes < 21 * sizeof(StatsDigest) + 1024) {
    LOG_ERR("STATS", "Not enough heap for the account overview");
    return;
  }
  digests.reserve(21);
  auto parser = makeUniqueNoThrow<OverviewParser>(digests);
  // Two years of reading days, as the calendar pages back through: 730 bits of the 736 a digest holds.
  static_assert(sizeof(StatsDigest::history) * 8 >= 730, "history too small");
  char path[96];
  snprintf(path, sizeof(path), "/api/v1/stats/overview?tz=%d&days=730&group_by=language&week_start=1",
           utcOffsetMinutes());
  if (!parser || !begin(http, path)) return;
  const int status = http.sendRequest("GET", nullptr, 0, [&](const uint8_t* data, const size_t length) {
    parser->feed(reinterpret_cast<const char*>(data), length);
    return true;
  });
  if (status != 200 || !http.responseComplete() || !parser->complete()) {
    LOG_ERR("STATS", "Account overview download failed: HTTP %d", status);
    return;
  }
  parser.reset();
  if (!ReadingStatsStore::saveAccount(digests, baselines, statsSync::accountKey())) {
    LOG_ERR("STATS", "Account overview not saved");
    return;
  }
  LOG_INF("STATS", "Downloaded the account overview, %zu languages", digests.size() - 1);
}

// This reader's own rows of the server's book list, page by page into the download file
// (bookdownload). True with nothing written when the server has no book list yet.
bool downloadBooks(freeink::SecureHttpClient& http) {
  // Only what changed since the last download, when the list it has is whole and merged; else all of it.
  const uint32_t since =
      Storage.exists(bookdownload::path().c_str()) && !Storage.exists(bookdownload::newPath().c_str())
          ? KOREADER_STORE.getStatsBooksSince()
          : 0;
  bookdownload::Writer writer;
  if (!writer.begin(bookdownload::newPath(), since > 0)) return false;
  const BookListParser::Sink sink{
      &writer,
      [](void* w, const uint32_t hash, const bool finished, const uint32_t sessions, const char* language) {
        return static_cast<bookdownload::Writer*>(w)->beginBook(hash, finished, sessions, language);
      },
      [](void* w, const BookDay& day) { return static_cast<bookdownload::Writer*>(w)->addDay(day); },
      [](void* w) { return static_cast<bookdownload::Writer*>(w)->endBook(); }};
  std::string cursor;
  int books = 0;
  uint32_t until = 0;
  for (int page = 0; page < MAX_BOOK_PAGES; page++) {
    // Heap, not stack: the parser holds a 2 KB token buffer. A fresh one per page.
    auto parser = makeUniqueNoThrow<BookListParser>(sink);
    char path[128];
    snprintf(path, sizeof(path), "/api/v1/stats/books?device_id=%s&limit=%d&since=%lu%s", statsSync::DEVICE_ID,
             BOOKS_PER_PAGE, static_cast<unsigned long>(since), cursor.empty() ? "" : "&cursor=");
    if (!parser || !begin(http, (std::string(path) + urlEncode(cursor)).c_str())) {
      writer.abort();
      return false;
    }
    const int status = http.sendRequest("GET", nullptr, 0, [&](const uint8_t* data, const size_t length) {
      parser->feed(reinterpret_cast<const char*>(data), length);
      return true;
    });
    if (status == 404 && page == 0) {
      LOG_INF("STATS", "Server has no book list; per-book stats not downloaded");
      writer.abort();
      return true;
    }
    if (status != 200 || !http.responseComplete() || !parser->complete()) {
      LOG_ERR("STATS", "Book list download failed: HTTP %d", status);
      writer.abort();
      return false;
    }
    books += parser->books();
    // The first page's time: anything uploaded while the rest were read comes again next time.
    if (page == 0) until = parser->until();
    cursor = parser->next();
    if (cursor.empty()) break;
  }
  if (!writer.commit()) {
    LOG_ERR("STATS", "Downloaded book stats not saved");
    return false;
  }
  KOREADER_STORE.setStatsBooksSince(until);
  KOREADER_STORE.saveToFile();
  LOG_INF("STATS", "Downloaded stats of %d books%s", books, since > 0 ? " changed since the last refresh" : "");
  return true;
}

// A book whose every-device history is asked for: the hashes the server may know it by.
struct ActivityBook {
  char hashes[2][33];  // filename MD5, and the content MD5 with binary matching; "" when unused
  uint32_t keys[2];    // remoteProgress::keyOf() of each, 0 when unused
  uint32_t nameHash;   // bookNameHash(), the key of the saved file
};

// Books per GET /stats/activity/books; two hashes each keeps the query under 1 KB.
constexpr size_t ACTIVITY_BOOKS_PER_REQUEST = 12;
// Books asked about per sync: the most recently read, which are the ones a finish screen can show.
constexpr size_t MAX_ACTIVITY_BOOKS = 40;

// Unix seconds as a local calendar date; year 0 for none.
BookDay localDate(const int64_t at) {
  if (at <= 0) return {};
  tm local{};
  statsday::localDate(static_cast<time_t>(at), local);
  return {static_cast<uint16_t>(local.tm_year + 1900), static_cast<uint8_t>(local.tm_mon + 1),
          static_cast<uint8_t>(local.tm_mday), 0};
}

// Every device's history of `books` into bookactivity's file. Display only, like the overview. Best
// effort: a server without the endpoint (404) or a failure keeps the previous file.
void downloadActivity(freeink::SecureHttpClient& http, const std::vector<ActivityBook>& books) {
  if (books.empty()) return;
  if (HalMemory::getDefaultHeap().largestBlockBytes < BookActivityParser::MAX_DAYS * sizeof(BookDay) + 2048) {
    LOG_ERR("STATS", "Not enough heap for book activity");
    return;
  }
  bookactivity::Writer writer;
  if (!writer.begin()) return;
  struct Ctx {
    const std::vector<ActivityBook>* books;
    bookactivity::Writer* writer;
  } ctx{&books, &writer};
  const BookActivityParser::Sink sink{
      &ctx, [](void* p, const uint32_t* keys, const size_t keyCount, const int64_t startedAt, const int64_t finishedAt,
               const BookDay* days, const size_t dayCount) {
        auto& c = *static_cast<Ctx*>(p);
        const auto it = std::find_if(c.books->begin(), c.books->end(), [&](const ActivityBook& b) {
          return std::any_of(keys, keys + keyCount,
                             [&b](const uint32_t k) { return k == b.keys[0] || k == b.keys[1]; });
        });
        if (it == c.books->end()) return true;  // not one asked about
        return c.writer->addBook({it->nameHash, localDate(startedAt), localDate(finishedAt)}, days, dayCount);
      }};
  const int tz = utcOffsetMinutes();
  int saved = 0;
  for (size_t from = 0; from < books.size(); from += ACTIVITY_BOOKS_PER_REQUEST) {
    std::string path = "/api/v1/stats/activity/books?tz=" + std::to_string(tz) + "&documents=";
    bool first = true;
    for (size_t i = from; i < std::min(books.size(), from + ACTIVITY_BOOKS_PER_REQUEST); i++) {
      for (const auto& h : books[i].hashes) {
        if (!h[0]) continue;
        if (!first) path += ',';
        path += h;
        first = false;
      }
    }
    auto parser = makeUniqueNoThrow<BookActivityParser>(sink);
    if (!parser || !begin(http, path.c_str())) {
      writer.abort();
      return;
    }
    const int status = http.sendRequest("GET", nullptr, 0, [&](const uint8_t* data, const size_t length) {
      parser->feed(reinterpret_cast<const char*>(data), length);
      return true;
    });
    if (status == 404 && from == 0) {
      LOG_INF("STATS", "Server has no per-book activity; every-device history not downloaded");
      writer.abort();
      return;
    }
    if (status != 200 || !http.responseComplete() || !parser->complete()) {
      LOG_ERR("STATS", "Book activity download failed: HTTP %d", status);
      writer.abort();
      return;
    }
    saved += parser->books();
  }
  if (!writer.commit()) {
    LOG_ERR("STATS", "Book activity not saved");
    return;
  }
  LOG_INF("STATS", "Downloaded every-device history of %d books", saved);
}

// Changes per page of the progress feed; the server also stops a page before 8 KB.
constexpr int CHANGES_PER_PAGE = 20;
// Pages read per sync at most: the first one goes through every book on the account, and what is left
// comes with the next sync.
constexpr int MAX_CHANGE_PAGES = 50;

// Each book's newest progress on any device, from the server's progress feed into the progress index (the
// Library's badges), loaded by the caller before TLS took its buffers. Only what changed since the last pull.
// What is applied is saved with its cursor, so a failure costs only the pages after it, which come again
// next time.
void pullProgress(freeink::SecureHttpClient& http, remoteProgress::Feed& feed) {
  const uint64_t start = feed.cursor();
  const ProgressChangesParser::Sink sink{&feed, [](void* f, const uint32_t* keys, const size_t count, const float pct) {
                                           auto* index = static_cast<remoteProgress::Feed*>(f);
                                           for (size_t i = 0; i < count; i++) {
                                             if (!index->set(keys[i], remoteProgress::percentOf(pct))) return false;
                                           }
                                           return true;
                                         }};
  int changes = 0;
  for (int page = 0; page < MAX_CHANGE_PAGES; page++) {
    // Heap, not stack: the parser holds a 2 KB token buffer. A fresh one per page.
    auto parser = makeUniqueNoThrow<ProgressChangesParser>(sink);
    char path[96];
    snprintf(path, sizeof(path), "/api/v1/progress/changes?since=%llu&limit=%d",
             static_cast<unsigned long long>(feed.cursor()), CHANGES_PER_PAGE);
    if (!parser || !begin(http, path)) break;
    const int status = http.sendRequest("GET", nullptr, 0, [&](const uint8_t* data, const size_t length) {
      parser->feed(reinterpret_cast<const char*>(data), length);
      return true;
    });
    if (status == 404) {
      LOG_INF("STATS", "Server has no progress feed; other devices' progress not synced");
      break;
    }
    if (status != 200 || !http.responseComplete() || !parser->complete()) {
      LOG_ERR("STATS", "Progress feed stopped: HTTP %d", status);
      break;
    }
    feed.advance(parser->cursor());
    changes += parser->changes();
    if (!parser->more()) break;
  }
  if (feed.overflowed()) LOG_ERR("STATS", "Progress index full; some books left out");
  // The changed books are kept before the cursor moves past them: a walk of the card cut short, or a reset
  // before it ends, leaves them for the next sync's walk.
  if (feed.cursor() != start && (!feed.keepChanges() || !feed.save())) {
    LOG_ERR("STATS", "Progress index not saved");
    return;
  }
  LOG_INF("STATS", "Progress feed: %d changes", changes);
}

// Where the upload stands: the book being sent and how many of its new days already went.
struct BookCursor {
  size_t book = 0;
  size_t day = 0;
};

// The hash progress sync uses for this book.
// A manga folder has no file to hash by content, so it goes by its title, as progress sync does.
std::string documentHashFor(const std::string& path) {
  if (KOREADER_STORE.getMatchMethod() == DocumentMatchMethod::BINARY) {
    std::string hash = KOReaderDocumentId::calculate(path);
    if (!hash.empty() || !manga::MangaBook::isMangaFolder(path)) return hash;
  }
  return KOReaderDocumentId::calculateFromFilename(path);
}

// A deleted book, or a folder that is not a manga, has no document hash and is skipped. Any other
// failure is a read error that the next sync retries.
bool unidentifiable(const std::string& path) {
  if (!Storage.exists(path.c_str())) return true;
  HalFile file = Storage.open(path.c_str());
  return file && file.isDirectory() && !manga::MangaBook::isMangaFolder(path);
}

// One /stats/books body and the matching /documents body, built with no TLS session open: a book's
// history can take up to 12 KB. Each book sends its days from `fromDay` (ReadingStatsStore's day number)
// on, 20 per item. `at` moves past what went in; `doneDay` rises to the last read day of each book
// finished here. itemKeys gets each item's PageUploads key, 0 without pages. False on a read error, which stops the
// upload.
bool buildBatch(const std::vector<PendingBook>& books, BookCursor& at, const int32_t fromDay,
                const std::string& openPath, const std::string& openHash, std::string& statsBody, std::string& docsBody,
                int& items, int& docs, int32_t& doneDay, const PageUploads& pages,
                uint32_t (&itemKeys)[statsSync::ITEMS_PER_UPLOAD]) {
  JsonDocument statsDoc;
  JsonDocument docsDoc;
  JsonArray docItems = docsDoc["items"].to<JsonArray>();
  items = 0;
  docs = 0;
  while (at.book < books.size() && items < static_cast<int>(statsSync::ITEMS_PER_UPLOAD)) {
    const PendingBook& book = books[at.book];
    const std::string hash = book.path == openPath ? openHash : documentHashFor(book.path);
    if (hash.empty()) {
      if (!unidentifiable(book.path)) {
        LOG_ERR("STATS", "No document hash for %s", book.path.c_str());
        return false;
      }
      at = {at.book + 1, 0};
      continue;
    }
    // load() reserves the whole history and aborts on failure under -fno-exceptions.
    if (HalMemory::getDefaultHeap().largestBlockBytes < BookStats::MAX_DAYS * sizeof(BookDay) + 1024) {
      LOG_ERR("STATS", "Not enough heap for book stats");
      return false;
    }
    BookStats stats;
    if (!stats.load(book.path.c_str())) return false;
    const auto& days = stats.getDays();
    if (days.empty()) {
      at = {at.book + 1, 0};
      continue;
    }
    // Days not sent yet: from the marker's day on (all of them the first time).
    const auto firstNew = std::find_if(days.begin(), days.end(), [fromDay](const BookDay& d) {
      return ReadingStatsStore::dayNumber(d.year, d.month, d.day) >= fromDay;
    });
    // Filename and language, so the server can filter and a restore can find the file: once, with the
    // book's first upload (all its days new), not every time it is read.
    if (at.day == 0 && firstNew == days.begin()) {
      JsonObject meta = docItems.add<JsonObject>();
      meta["document"] = hash;
      const size_t slash = book.path.find_last_of('/');
      meta["filename"] = slash == std::string::npos ? book.path : book.path.substr(slash + 1);
      if (!book.language.empty()) meta["language"] = book.language;
      docs++;
    }
    const size_t newDays = static_cast<size_t>(days.end() - firstNew);
    const uint32_t pagesKey = stats.getPagesId();
    BookDay finishDay{};
    const bool hasFinishDay = stats.getFinishDay(finishDay.year, finishDay.month, finishDay.day);
    // One item even with no new day: the totals still change with each session.
    do {
      const size_t count = std::min(statsSync::DAYS_PER_ITEM, newDays - std::min(at.day, newDays));
      statsSync::addBook(statsDoc, hash, days, stats.getSessions(), pagesKey != 0 ? pages.total(pagesKey) : 0,
                         book.finished, count > 0 ? &*(firstNew + static_cast<std::ptrdiff_t>(at.day)) : nullptr, count,
                         hasFinishDay ? &finishDay : nullptr);
      itemKeys[items++] = pagesKey;
      at.day += count;
    } while (at.day < newDays && items < static_cast<int>(statsSync::ITEMS_PER_UPLOAD));
    if (at.day < newDays) break;  // the rest of this book goes in the next batch
    doneDay = std::max(doneDay, book.lastReadDay);
    at = {at.book + 1, 0};
  }
  statsBody.clear();
  docsBody.clear();
  if (items > 0) serializeJson(statsDoc, statsBody);
  if (docs > 0) serializeJson(docsDoc, docsBody);
  return true;
}

// A book with page turns the server may not have yet.
struct PageBook {
  char hash[33];
  uint32_t key;    // its PageUploads key
  uint32_t pages;  // this card's count
  int32_t lastReadDay;
};

// The most books whose pages go out with the sync before sleep, one request each; later syncs take the rest.
constexpr size_t MAX_PAGE_BOOKS_ON_SLEEP = 20;

// Of the books about to be uploaded, at most `limit`. Read before any TLS, like the stats tables. `heldFrom`
// drops to the last read day of the first book left out (books come oldest first).
// Two files of one name in different folders are one book to the server, and one of them goes per sync.
std::vector<PageBook> booksWithNewPages(const std::vector<PendingBook>& books, const PageUploads& pages,
                                        const std::string& openPath, const std::string& openHash, const size_t limit,
                                        int32_t& heldFrom) {
  std::vector<PageBook> out;
  if (books.empty()) return out;
  const size_t bytes = std::min(limit, books.size()) * sizeof(PageBook);
  if (HalMemory::getDefaultHeap().largestBlockBytes < bytes + 1024) {
    LOG_ERR("STATS", "Not enough heap for the page counts");
    heldFrom = std::min(heldFrom, books.front().lastReadDay);
    return out;
  }
  out.reserve(bytes / sizeof(PageBook));
  for (const auto& book : books) {
    // As in buildBatch().
    if (HalMemory::getDefaultHeap().largestBlockBytes < BookStats::MAX_DAYS * sizeof(BookDay) + 1024) {
      heldFrom = std::min(heldFrom, book.lastReadDay);
      break;
    }
    BookStats stats;
    if (!stats.load(book.path.c_str())) {
      heldFrom = std::min(heldFrom, book.lastReadDay);
      continue;
    }
    if (stats.getPages() == 0 || stats.getDays().empty()) continue;
    const std::string hash = book.path == openPath ? openHash : documentHashFor(book.path);
    if (hash.empty() && !unidentifiable(book.path)) heldFrom = std::min(heldFrom, book.lastReadDay);
    if (hash.size() != 32 || !pages.pending(stats.getPagesId(), stats.getPages())) continue;
    const auto same = std::find_if(out.begin(), out.end(), [&](const PageBook& b) { return hash == b.hash; });
    if (same == out.end() && out.size() == limit) {
      heldFrom = std::min(heldFrom, book.lastReadDay);
      continue;  // a later one can still take the place of its copy
    }
    PageBook entry{};
    memcpy(entry.hash, hash.c_str(), sizeof(entry.hash));
    entry.key = stats.getPagesId();
    entry.pages = stats.getPages();
    entry.lastReadDay = book.lastReadDay;
    if (same == out.end()) {
      out.push_back(entry);
      continue;
    }
    if (pages.unanswered(entry.key)) std::swap(*same, entry);
    heldFrom = std::min(heldFrom, entry.lastReadDay);
  }
  return out;
}

enum class PagesRead : uint8_t { Ok, Failed, Offline };

// The page turns the server holds for this account's CrossPoint readers, overall or (document) in one book.
PagesRead serverPages(freeink::SecureHttpClient& http, const char* document, uint32_t& out) {
  // Heap, not stack: the parser holds a 2 KB token buffer.
  auto parser = makeUniqueNoThrow<DevicePagesParser>(statsSync::DEVICE_ID, document);
  char path[96];
  if (document) {
    snprintf(path, sizeof(path), "/api/v1/stats/books/%s", document);
  } else {
    // Only the totals: no day was uploaded in the year 2100.
    snprintf(path, sizeof(path), "/api/v1/stats/global?device_id=%s&since=4102444800", statsSync::DEVICE_ID);
  }
  if (!parser || !begin(http, path)) return PagesRead::Failed;
  const int status = http.sendRequest("GET", nullptr, 0, [&](const uint8_t* data, const size_t length) {
    parser->feed(reinterpret_cast<const char*>(data), length);
    return true;
  });
  if (status == 404) {  // a server that knows nothing of it
    out = 0;
    return PagesRead::Ok;
  }
  if (status != 200 || !http.responseComplete() || !parser->complete()) {
    LOG_ERR("STATS", "Page count not read: HTTP %d", status);
    return status > 0 ? PagesRead::Failed : PagesRead::Offline;
  }
  out = parser->pages();
  return PagesRead::Ok;
}

// Prepares the page numbers this upload carries. Without the server's own number a book sends its last one
// again; `heldFrom` drops to the first such book's last read day, so the next sync takes it once more.
// False when the marks could not be saved: then none may be sent.
bool preparePages(freeink::SecureHttpClient& http, PageUploads& pages, const uint32_t ownPages,
                  const std::vector<PageBook>& books, int32_t& heldFrom) {
  uint32_t server = 0;
  bool changed = false;
  PagesRead read = PagesRead::Ok;
  if (pages.pending(PageUploads::OVERALL, ownPages)) {
    read = serverPages(http, nullptr, server);
    changed = read == PagesRead::Ok;
    if (changed) pages.prepare(PageUploads::OVERALL, ownPages, server);
  }
  for (size_t i = 0; i < books.size(); i++) {
    if (read != PagesRead::Offline) read = serverPages(http, books[i].hash, server);
    if (read != PagesRead::Ok) {
      heldFrom = std::min(heldFrom, books[i].lastReadDay);
      if (read == PagesRead::Offline) break;
      continue;
    }
    pages.prepare(books[i].key, books[i].pages, server);
    changed = true;
  }
  return !changed || pages.save();
}
}  // namespace

bool statsSync::run(const std::string& bookPath, const std::string& documentHash, const bool uploadOnly) {
  tm local{};
  if (!ready(local)) return false;
  pendingsessions::flush();  // a sync just measured the clock: their days are known now

  // The stats tables are read before any TLS: they can be tens of KB and are gone by then. The day and
  // book lists are reserved first, so they sit below the tables instead of splitting the heap they free.
  Totals totals;
  totals.today = daysSince2000(local.tm_year + 1900, local.tm_mon + 1, local.tm_mday);
  std::vector<Day> days;
  // reserve() aborts on failure under -fno-exceptions, so check the block first.
  if (HalMemory::getDefaultHeap().largestBlockBytes < HISTORY_DAYS * sizeof(Day) + 1024) {
    LOG_ERR("STATS", "Not enough heap for the day list");
    return false;
  }
  days.reserve(HISTORY_DAYS);
  std::vector<PendingBook> books;
  if (HalMemory::getDefaultHeap().largestBlockBytes < ReadingStatsStore::MAX_BOOKS * sizeof(PendingBook) + 1024) {
    LOG_ERR("STATS", "Not enough heap for the book list");
    return false;
  }
  books.reserve(ReadingStatsStore::MAX_BOOKS);
  std::vector<AccountBaseline> baselines;
  std::vector<ActivityBook> activityBooks;
  if (!uploadOnly &&
      HalMemory::getDefaultHeap().largestBlockBytes >= MAX_ACTIVITY_BOOKS * sizeof(ActivityBook) + 1024) {
    activityBooks.reserve(MAX_ACTIVITY_BOOKS);
  }
  uint32_t ownTimeOfDay[ReadingStatsStore::TIME_OF_DAY_BUCKETS] = {};
  uint32_t ownPages = 0;
  const int32_t booksFrom = KOREADER_STORE.getStatsBooksDay();
  {
    ReadingStatsStore::Loaded stats;
    if (!stats.loaded()) {
      LOG_ERR("STATS", "Reading stats unavailable");
      return false;
    }
    for (const auto& d : READING_STATS_STORE.getDays()) {
      const int32_t day = daysSince2000(d.year, d.month, d.day);
      totals.seconds += d.minutesRead * 60u;
      // A day after today comes from a clock jump; uploading it would park the marker in the future.
      if (d.minutesRead > 0 && day <= totals.today && totals.today - day < HISTORY_DAYS && days.size() < HISTORY_DAYS) {
        days.push_back({day, d.minutesRead * 60u});
      }
    }
    ownPages = READING_STATS_STORE.getPagesTurned();
    totals.booksFinished = READING_STATS_STORE.getBooksFinished();
    totals.longestStreak = READING_STATS_STORE.getLongestStreak();
    uint32_t base[ReadingStatsStore::TIME_OF_DAY_BUCKETS] = {};
    for (uint8_t i = 0; i < ReadingStatsStore::TIME_OF_DAY_BUCKETS; i++) {
      ownTimeOfDay[i] = READING_STATS_STORE.getTimeOfDayMinutes(i);
      base[i] = READING_STATS_STORE.getTimeOfDayBase(i);
    }
    // A download not folded in yet (Sync Insights uploads right after it) holds the base the fold will set.
    ReadingStatsStore::pendingDownloadBase(ownTimeOfDay, base);
    for (uint8_t i = 0; i < ReadingStatsStore::TIME_OF_DAY_BUCKETS; i++) {
      totals.timeOfDay[i] = (base[i] + ownTimeOfDay[i]) * 60u;
    }
    // What is uploaded below: the overview fetched after it counts exactly this much of this reader.
    READING_STATS_STORE.accountBaselines(baselines);
    // Books read on or after the marker's day (it may have grown since) and the open book.
    for (const auto& b : READING_STATS_STORE.getBooks()) {
      if (b.lastReadDay >= booksFrom || b.path == bookPath) {
        books.push_back({b.path, b.language, b.lastReadDay, READING_STATS_STORE.isFinished(b.path)});
      }
    }
    // The most recently read books, for every device's history of them (display only).
    if (activityBooks.capacity() > 0) {
      std::vector<const BookReading*> recent;
      recent.reserve(READING_STATS_STORE.getBooks().size());
      for (const auto& b : READING_STATS_STORE.getBooks()) recent.push_back(&b);
      std::sort(recent.begin(), recent.end(),
                [](const BookReading* a, const BookReading* b) { return a->lastReadDay > b->lastReadDay; });
      const bool binary = KOREADER_STORE.getMatchMethod() == DocumentMatchMethod::BINARY;
      for (size_t i = 0; i < recent.size() && activityBooks.size() < MAX_ACTIVITY_BOOKS; i++) {
        const std::string& p = recent[i]->path;
        ActivityBook a{};
        a.nameHash = bookNameHash(p.data(), p.size());
        const std::string byName = KOReaderDocumentId::calculateFromFilename(p);
        const std::string byContent = binary ? KOReaderDocumentId::calculate(p) : std::string();
        int n = 0;
        for (const std::string* h : {&byName, &byContent}) {
          if (h->size() != 32) continue;
          memcpy(a.hashes[n], h->c_str(), 33);
          a.keys[n] = remoteProgress::keyOf(h->data(), h->size());
          n++;
        }
        if (n > 0) activityBooks.push_back(a);
      }
    }
  }
  // Oldest first, so the marker can follow each accepted batch.
  std::sort(books.begin(), books.end(),
            [](const PendingBook& a, const PendingBook& b) { return a.lastReadDay < b.lastReadDay; });

  PageUploads pages;
  bool pagesReady = pages.load(accountKey(), books.size() + 1);
  // The saved marker may not pass a book whose new pages stay behind: the next sync would not look at it.
  int32_t heldFrom = pagesReady ? INT32_MAX : booksFrom;
  std::vector<PageBook> pageBooks;
  if (pagesReady) {
    pageBooks = booksWithNewPages(books, pages, bookPath, documentHash,
                                  uploadOnly ? MAX_PAGE_BOOKS_ON_SLEEP : books.size(), heldFrom);
  }
  const auto dropPages = [&] {
    if (!pageBooks.empty()) heldFrom = std::min(heldFrom, pageBooks.front().lastReadDay);
    std::vector<PageBook>().swap(pageBooks);
    pages = PageUploads{};
    pagesReady = false;
  };

  // The progress index too: loaded once TLS holds its buffers, it would need a large block next to them.
  remoteProgress::Feed feed;
  const bool feedReady = !uploadOnly && feed.begin(accountKey());
  if (!feedReady && !uploadOnly) LOG_ERR("STATS", "Not enough heap for the progress index");

  auto http = makeUniqueNoThrow<freeink::SecureHttpClient>();
  if (!http) return false;
  if (!heapForTls()) {
    // The rest of the upload matters more than the page counts.
    if (!pagesReady) return false;
    dropPages();
    if (!heapForTls()) return false;
  }
  http->setInsecure();
  if (pagesReady && (!pageBooks.empty() || pages.pending(PageUploads::OVERALL, ownPages))) {
    if (!preparePages(*http, pages, ownPages, pageBooks, heldFrom)) {
      LOG_ERR("STATS", "Page marks not saved; pages not uploaded");
      dropPages();
    }
    if (!books.empty()) http->end();  // the first batch is built without TLS buffers, see below
  }
  std::vector<PageBook>().swap(pageBooks);
  totals.pages = pages.total(PageUploads::OVERALL);
  // Book stats first. A failed batch does not hold back the totals; the next sync starts again from it.
  std::string body;
  bool ok = true;
  int32_t booksDay = booksFrom;
  std::string docsBody;
  uint32_t unanswered[ITEMS_PER_UPLOAD + 1];  // page numbers the server may have, without having said so
  size_t unansweredCount = 0;
  for (BookCursor at; at.book < books.size();) {
    int items = 0;
    int docs = 0;
    int32_t doneDay = booksDay;
    uint32_t itemKeys[ITEMS_PER_UPLOAD];
    // Metadata first: a book's stats are only worth recording once the server can place it.
    bool sent = buildBatch(books, at, booksFrom, bookPath, documentHash, body, docsBody, items, docs, doneDay, pages,
                           itemKeys) &&
                (docs == 0 || put(*http, "/api/v1/documents", docsBody, "accepted", docs) == Put::Accepted);
    if (sent && items > 0) {
      const Put answer = put(*http, "/api/v1/stats/books", body, "accepted", items);
      sent = answer == Put::Accepted;
      for (int i = 0; answer == Put::Unanswered && i < items; i++) {
        if (itemKeys[i] != 0) unanswered[unansweredCount++] = itemKeys[i];
      }
    }
    if (!sent) {
      LOG_ERR("STATS", "Book stats incomplete");
      ok = false;
      break;
    }
    for (int i = 0; i < items; i++) {
      if (itemKeys[i] != 0) pages.confirm(itemKeys[i]);
    }
    // The next book batch is built without TLS buffers on the heap. The daily totals' small body is not:
    // after the last batch the connection carries straight on to them.
    if (at.book < books.size()) http->end();
    booksDay = doneDay;
  }
  booksDay = std::max(booksFrom, std::min(booksDay, heldFrom));
  const bool booksDone = booksDay != booksFrom;

  // Days from the last one uploaded (resent: today's minutes grow) onwards, 20 per request.
  const int32_t uploaded = KOREADER_STORE.getStatsUploadedDay();
  size_t from = std::lower_bound(days.begin(), days.end(), uploaded,
                                 [](const Day& d, const int32_t day) { return d.day < day; }) -
                days.begin();
  const size_t start = from;
  bool globalSent = false;
  for (int batch = 0; batch < MAX_BATCHES; batch++) {
    const size_t count = std::min(DAYS_PER_UPLOAD, days.size() - from);
    body.clear();
    {
      JsonDocument doc;
      buildGlobal(doc, days, totals, from, count);
      serializeJson(doc, body);
    }
    const Put answer = put(*http, "/api/v1/stats/global", body, "accepted_daily", static_cast<int>(count));
    if (answer != Put::Accepted) {
      if (answer == Put::Unanswered) unanswered[unansweredCount++] = PageUploads::OVERALL;
      ok = false;
      break;
    }
    globalSent = true;
    pages.confirm(PageUploads::OVERALL);
    from += count;
    if (from >= days.size()) break;
  }
  // Only after a complete upload: then the server holds everything the baselines count.
  if (ok && !uploadOnly) downloadOverview(*http, baselines);
  if (!uploadOnly) downloadActivity(*http, activityBooks);
  if (feedReady) pullProgress(*http, feed);
  // Free the TLS session before the progress request that follows.
  http->end();
  http.reset();
  // Still online: the exact positions of the books the feed shows further ahead, for an offline open.
  if (feedReady) feed.walkEnded(syncedPosition::fetchAhead(feed));
  // One SD write: a day or book sent twice is harmless, the server keeps the larger value or the newest snapshot.
  if (from > start) KOREADER_STORE.setStatsUploadedDay(days[from - 1].day);
  if (booksDone) KOREADER_STORE.setStatsBooksDay(booksDay);
  // The server now holds this card's own minutes up to here: the next download's base leaves them out.
  if (globalSent) KOREADER_STORE.setStatsTimeOfDay(ownTimeOfDay);
  if (from > start || booksDone || globalSent) KOREADER_STORE.saveToFile();
  // Best effort: without it the next sync recognises this upload by the server's numbers.
  pages.withdrawExcept(unanswered, unansweredCount);
  if (pagesReady && pages.changed()) pages.save();
  if (ok) LOG_INF("STATS", "Reading stats uploaded");
  return ok;
}

bool statsSync::download() {
  tm local{};
  if (!ready(local)) return false;
  const int32_t today = daysSince2000(local.tm_year + 1900, local.tm_mon + 1, local.tm_mday);
  std::vector<DailyReading> days;
  // reserve() aborts on failure under -fno-exceptions, so check the block first.
  if (HalMemory::getDefaultHeap().largestBlockBytes < HISTORY_DAYS * sizeof(DailyReading) + 1024) {
    LOG_ERR("STATS", "Not enough heap for the day list");
    return false;
  }
  days.reserve(HISTORY_DAYS);
  // Heap, not stack: the parser holds a 2 KB token buffer.
  auto parser = makeUniqueNoThrow<DailyStatsParser>(DEVICE_ID, days, today - HISTORY_DAYS + 1, today);
  auto http = makeUniqueNoThrow<freeink::SecureHttpClient>();
  if (!parser || !http || !heapForTls()) return false;
  http->setInsecure();
  // This reader's days only, and once a download is folded in, only those uploaded since the last one. An
  // unmerged download would be replaced by this one, and a missing stats file has lost what the last one
  // brought: either way all of them again.
  const uint32_t since = ReadingStatsStore::hasPendingDownload() || !ReadingStatsStore::hasStatsFile()
                             ? 0
                             : KOREADER_STORE.getStatsDaysSince();
  char path[96];
  snprintf(path, sizeof(path), "/api/v1/stats/global?device_id=%s&since=%lu", DEVICE_ID,
           static_cast<unsigned long>(since));
  if (!begin(*http, path)) return false;
  // Streamed: without the filters (an older server) it holds every device's whole history.
  const int status = http->sendRequest("GET", nullptr, 0, [&](const uint8_t* data, const size_t length) {
    parser->feed(reinterpret_cast<const char*>(data), length);
    return true;
  });
  const bool complete = status == 200 && http->responseComplete() && parser->complete();
  const uint32_t until = parser->until();
  uint32_t serverTimeOfDay[ReadingStatsStore::TIME_OF_DAY_BUCKETS];
  const bool hasTimeOfDay = parser->timeOfDayMinutes(serverTimeOfDay);
  parser.reset();
  uint32_t uploadedTimeOfDay[ReadingStatsStore::TIME_OF_DAY_BUCKETS];
  if (!KOREADER_STORE.getStatsTimeOfDay(uploadedTimeOfDay)) {
    for (auto& m : uploadedTimeOfDay) m = ReadingStatsStore::NO_UPLOAD_MARKER;
  }
  if (!complete) {
    LOG_ERR("STATS", "Stats download failed: HTTP %d", status);
    return false;
  }
  if (!ReadingStatsStore::saveDownload(days, hasTimeOfDay ? serverTimeOfDay : nullptr, uploadedTimeOfDay)) {
    LOG_ERR("STATS", "Downloaded stats not saved");
    return false;
  }
  KOREADER_STORE.setStatsDaysSince(until);
  KOREADER_STORE.saveToFile();
  LOG_INF("STATS", "Downloaded %zu days of reading stats", days.size());
  std::vector<DailyReading>().swap(days);
  // Same connection for the book list: no further handshake.
  const bool books = downloadBooks(*http);
  http->end();
  return books;
}

uint32_t statsSync::accountKey() {
  if (!KOREADER_STORE.hasCredentials()) return 0;
  // FNV-1a over user@server: the overview is the account's, not this card's.
  const std::string account = KOREADER_STORE.getUsername() + "@" + KOREADER_STORE.getBaseUrl();
  uint32_t h = 2166136261u;
  for (const char c : account) h = (h ^ static_cast<uint8_t>(c)) * 16777619u;
  return h | 1;  // never 0, which means no account view
}

uint32_t statsSync::insightsAccountKey() { return SETTINGS.insightsAllDevices != 0 ? accountKey() : 0; }

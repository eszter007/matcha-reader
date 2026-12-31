#include <ArduinoJson.h>
#include <HalMemory.h>
#include <HalStorage.h>
#include <KOReaderCredentialStore.h>
#include <KOReaderDocumentId.h>
#include <KOReaderSyncClient.h>
#include <PersistableStore.h>
#include <TrustedTime.h>

#include <algorithm>
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <string>
#include <vector>

#include "sync/BookmarkSync.h"
#include "sync/ReadingSessionLog.h"
#include "sync/SyncEngine.h"
#include "sync/SyncRequest.h"
#include "util/BookmarkFile.h"
#include "util/BookmarkUtil.h"
#include "util/MangaBookmarks.h"
#include "util/StatsDay.h"

// The KOSync progress client and document ids are replaced by fakes: the engine's sequencing is under test.
std::vector<std::string> progressFetches;
bool primaryProgressMissing = false;
int KOReaderSyncClient::lastHttpCode = 0;
KOReaderSyncClient::Error KOReaderSyncClient::getProgress(const std::string& documentHash, KOReaderProgress& out) {
  progressFetches.push_back(documentHash);
  const bool primary = documentHash == "filename-id";
  if (primary && primaryProgressMissing) return NOT_FOUND;
  out.progress = primary ? "/primary" : "/alternate";
  return OK;
}
KOReaderSyncClient::Error KOReaderSyncClient::updateProgress(const KOReaderProgress&) { return OK; }
std::string KOReaderDocumentId::calculate(const std::string&) { return "binary-id"; }
std::string KOReaderDocumentId::calculateFromFilename(const std::string&) { return "filename-id"; }

// The system clock, which dates the sessions.
#ifndef __THROW
#define __THROW
#endif
extern "C" time_t time(time_t* out) __THROW {
  if (out) *out = static_cast<time_t>(fake::now);
  return static_cast<time_t>(fake::now);
}

namespace {
int32_t dayStartSeconds = 0;
}
int32_t statsday::startOffsetSeconds() { return dayStartSeconds; }

namespace {
constexpr const char* book = "/book.epub";
const std::string document(32, 'a');
std::vector<std::string> uploads;

std::string hexId(const std::string& xpath) {
  char hex[BookmarkUtil::SYNC_ID_HEX_SIZE];
  BookmarkUtil::formatSyncId(BookmarkUtil::syncId(xpath), hex);
  return hex;
}

BookmarkEntry bookmark(const std::string& xpath, const bool synced) {
  BookmarkEntry entry;
  entry.xpath = xpath;
  entry.percentage = 0.5f;
  entry.summary = "summary";
  entry.synced = synced;
  return entry;
}

size_t acceptedCount(const std::string& body) {
  JsonDocument doc;
  deserializeJson(doc, body);
  return doc["items"].size();
}

void localDeletionIsRemembered() {
  fake::reset();
  // Never synced: nothing to tell a server.
  assert(BookmarkFile::save(book, {bookmark("/unsynced", false)}));
  assert(BookmarkFile::save(book, {}));
  BookmarkFile::SyncState none;
  std::vector<BookmarkEntry> empty;
  BookmarkFile::load(book, empty, &none);
  assert(none.deleted.empty());

  // A renamed bookmark is saved without its synced flag; deleting it must still reach the server.
  assert(BookmarkFile::saveSynced(book, {bookmark("/kept", true), bookmark("/removed", true)}, "reader@server"));
  assert(BookmarkFile::save(book, {bookmark("/kept", true), bookmark("/removed", false)}));
  assert(BookmarkFile::save(book, {bookmark("/kept", true)}));

  std::vector<BookmarkEntry> bookmarks;
  BookmarkFile::SyncState state;
  assert(BookmarkFile::load(book, bookmarks, &state));
  assert(bookmarks.size() == 1 && bookmarks[0].synced);
  assert(state.deleted.size() == 1 && state.deleted[0] == BookmarkUtil::syncId("/removed"));
}

void bookmarksMerge() {
  fake::reset();
  uploads.clear();
  const std::string account = SyncRequest::account() + "#" + document;
  BookmarkEntry renamed = bookmark("/renamed-there", true);
  renamed.name = "old name";
  assert(
      BookmarkFile::saveSynced(book, {bookmark("/gone-here", true), bookmark("/gone-there", true), renamed}, account));
  BookmarkEntry added = bookmark("/new-here", false);
  added.name = "mine";
  added.visibleTextOffset = 77;
  added.hasVisibleTextOffset = true;
  assert(BookmarkFile::save(book, {added, bookmark("/gone-there", true), renamed}));

  fake::server = [](const std::string& method, const std::string& url, const std::string& body) -> std::string {
    assert(url.find("/api/v1/bookmarks/" + document) != std::string::npos);
    if (method == "PUT") {
      uploads.push_back(body);
      return "{\"accepted\":" + std::to_string(acceptedCount(body)) + "}";
    }
    if (url.find("cursor=0") != std::string::npos) {
      return "{\"sync_version\":2,\"cursor\":5,\"more\":true,\"items\":[{\"id\":\"" + hexId("/new-there") +
             "\",\"xpath\":\"/new-there\",\"percentage\":0.25,\"summary\":\" far  away \",\"si\":3,\"pc\":9,\"pp\":2,"
             "\"name\":\"theirs\",\"vo\":1234,\"deleted\":0},{\"id\":\"" +
             hexId("/renamed-there") +
             "\",\"xpath\":\"/renamed-there\",\"percentage\":0.5,\"name\":\"new name\","
             "\"deleted\":0},{\"id\":\"" +
             hexId("/other") + "\",\"xpath\":\"/mismatch\",\"percentage\":0.1,\"deleted\":0}]}";
    }
    assert(url.find("cursor=5") != std::string::npos);
    return "{\"cursor\":9,\"more\":false,\"items\":[{\"id\":\"" + hexId("/gone-there") + "\",\"deleted\":1}]}";
  };

  SyncRequest sync;
  assert(sync.ready());
  assert(bookmarkSync::run(sync, book, document));

  // The local deletion is uploaded before the new bookmark.
  assert(uploads.size() == 2);
  assert(uploads[0] == "{\"items\":[{\"id\":\"" + hexId("/gone-here") + "\",\"deleted\":1}]}");
  assert(uploads[1].find("\"xpath\":\"/new-here\"") != std::string::npos);
  assert(uploads[1].find("\"name\":\"mine\",\"vo\":77") != std::string::npos);
  assert(uploads[1].find("/gone-there") == std::string::npos);

  std::vector<BookmarkEntry> bookmarks;
  BookmarkFile::SyncState state;
  assert(BookmarkFile::load(book, bookmarks, &state));
  assert(state.deleted.empty() && state.account == account);
  assert(bookmarks.size() == 3);
  assert(bookmarks[0].xpath == "/new-there" && bookmarks[0].synced && bookmarks[0].summary == "far away");
  assert(bookmarks[0].computedSpineIndex == 3 && bookmarks[0].computedChapterProgress == 2);
  assert(bookmarks[0].name == "theirs" && bookmarks[0].hasVisibleTextOffset && bookmarks[0].visibleTextOffset == 1234);
  assert(bookmarks[1].xpath == "/new-here" && bookmarks[1].synced && bookmarks[1].name == "mine");
  // A rename made on another device arrives; a server item without a name would leave it alone.
  assert(bookmarks[2].xpath == "/renamed-there" && bookmarks[2].name == "new name");

  // A second sync has nothing left to upload.
  uploads.clear();
  fake::server = [](const std::string& method, const std::string&, const std::string&) -> std::string {
    assert(method == "GET");
    return "{\"sync_version\":2,\"cursor\":0,\"more\":false,\"items\":[]}";
  };
  assert(bookmarkSync::run(sync, book, document));

  // Another account has none of these bookmarks, so all of them are uploaded again.
  syncCredentials.username = "other";
  fake::server = [](const std::string& method, const std::string&, const std::string& body) -> std::string {
    if (method == "GET") return "{\"sync_version\":2,\"cursor\":0,\"more\":false,\"items\":[]}";
    uploads.push_back(body);
    return "{\"accepted\":" + std::to_string(acceptedCount(body)) + "}";
  };
  assert(bookmarkSync::run(sync, book, document));
  assert(uploads.size() == 1 && acceptedCount(uploads[0]) == 3);
  syncCredentials.username = "reader";
}

void engineGatesEveryUpload() {
  fake::reset();
  assert(BookmarkFile::save(book, {bookmark("/local", false)}));
  syncCredentials.enabled = false;  // Sync Clippings off
  progressFetches.clear();

  // A server without the extensions is probed, receives nothing else, and still syncs progress.
  int requests = 0;
  fake::server = [&](const std::string& method, const std::string&, const std::string&) -> std::string {
    assert(method == "GET");
    ++requests;
    return "{\"items\":[]}";
  };
  syncEngine::Pull pull = syncEngine::pull(book, false);
  assert(requests == 1 && pull.extensionsSynced);
  assert(pull.documentHash == "filename-id" && pull.result == KOReaderSyncClient::OK);
  assert(pull.remote.progress == "/primary" && !pull.alternate);

  // A plain KOSync server gets the standard progress request and no extension request at all.
  syncCredentials.serverType = KOReaderServerType::KOSYNC;
  progressFetches.clear();
  pull = syncEngine::pull(book, false);
  assert(requests == 1);
  assert(progressFetches == std::vector<std::string>{"filename-id"} && pull.remote.progress == "/primary");
  syncCredentials.serverType = KOReaderServerType::CROSSPOINT;

  // Smart sync adopts the record stored under the other document id when the primary has none.
  primaryProgressMissing = true;
  pull = syncEngine::pull(book, true);
  assert(pull.result == KOReaderSyncClient::OK && pull.remote.progress == "/alternate" && !pull.alternate);
  primaryProgressMissing = false;
  pull = syncEngine::pull(book, true);
  assert(pull.remote.progress == "/primary" && pull.alternate && pull.alternate->progress == "/alternate");

  // A supporting server receives the bookmark and, without an Insights upload, the reading session.
  uploads.clear();
  syncCredentials.serverType = KOReaderServerType::OTHER;
  assert(readingSessionLog::append(document, book, "Title", {1700000000, 0, 600, 0, 0}));
  fake::server = [](const std::string& method, const std::string& url, const std::string& body) -> std::string {
    if (method == "GET") return "{\"sync_version\":2,\"cursor\":0,\"more\":false,\"items\":[]}";
    uploads.push_back(url);
    if (url.find("/stats/sessions") != std::string::npos) {
      return "{\"accepted_session_ids\":[\"1700000000-a0a1a2a3a4a5\"]}";
    }
    return "{\"accepted\":" + std::to_string(acceptedCount(body)) + "}";
  };
  assert(syncEngine::pull(book, false).extensionsSynced);
  assert(uploads.size() == 2);
  assert(uploads[0].find("/api/v1/bookmarks/") != std::string::npos);
  assert(uploads[1].find("/api/v1/stats/sessions") != std::string::npos);
  syncCredentials.serverType = KOReaderServerType::CROSSPOINT;
  syncCredentials.enabled = true;
}

void summaryIsCutOnCharacterBoundary() {
  // 71 ASCII bytes and a two-byte character: a cut at 72 bytes would split it.
  assert(BookmarkUtil::sanitizeBookmarkSummary(std::string(71, 'a') + "\xC3\xA9").size() == 71);
  assert(BookmarkUtil::sanitizeBookmarkSummary(std::string(70, 'a') + "\xC3\xA9").size() == 72);
}
}  // namespace

// A server that stores every session it gets. gets counts the questions about day_start_minutes.
struct SessionServer {
  bool acknowledges = true;
  bool dayStarts = false;
  int gets = 0;
  std::vector<JsonDocument> puts;

  void install() {
    fake::server = [this](const std::string& method, const std::string& url, const std::string& body) -> std::string {
      assert(url == "https://sync.test/api/v1/stats/sessions");
      if (method == "GET") {
        ++gets;
        return dayStarts ? "{\"day_starts\":true}" : "";
      }
      JsonDocument request;
      assert(!deserializeJson(request, body));
      puts.push_back(request);
      if (!acknowledges) return "{\"until\":1}";
      JsonDocument response;
      for (JsonObjectConst item : request["items"].as<JsonArrayConst>()) {
        response["accepted_session_ids"].add(item["session_id"].as<std::string>());
      }
      std::string json;
      serializeJson(response, json);
      return json;
    };
  }
  size_t items(const size_t put) const { return puts.at(put)["items"].size(); }
};

std::string storedLog() {
  const auto& bytes = fake::files["/.crosspoint/reading_sessions.jsonl"]->bytes;
  return {bytes.begin(), bytes.end()};
}

bool logSession(const int64_t start, const uint32_t seconds = 45, const int64_t clockPeriod = 0) {
  return readingSessionLog::append(document, book, "Title", {start, clockPeriod, seconds, 0, 0});
}

void sessionsUploadOnce() {
  fake::reset();
  SessionServer server;
  server.acknowledges = false;
  server.install();

  assert(readingSessionLog::upload(false));  // no log yet
  assert(!readingSessionLog::append("not-a-document", book, "Title", {1700000000, 0, 60, 0, 10}));
  assert(readingSessionLog::append(document, book, "A \"quoted\" title", {1700000000, 0, 600, 100, 250}));
  assert(logSession(fake::now + 3600, 600));  // wrong clock: kept, not uploaded
  for (int i = 1; i <= 21; ++i) assert(logSession(1700000000 + i * 1000));

  // Path and title are stored escaped, and a path too long for one line is left out.
  assert(storedLog().find("\"title\":\"A \\\"quoted\\\" title\",\"path\":\"/book.epub\"}\n") != std::string::npos);
  assert(storedLog().find("\"day\"") == std::string::npos && storedLog().find("\"est\"") == std::string::npos);
  assert(readingSessionLog::append(document, std::string(600, 'p'), "Long", {1700050000, 0, 30, 0, 0}));
  assert(storedLog().find("\"title\":\"Long\"}\n") != std::string::npos &&
         storedLog().find("ppp") == std::string::npos);

  SyncRequest sync;
  // A server that does not list the stored ids leaves everything queued.
  assert(!readingSessionLog::upload(sync));
  assert(server.puts.size() == 1);

  server.puts.clear();
  server.acknowledges = true;
  assert(readingSessionLog::upload(false));
  assert(server.puts.size() == 2 && server.items(0) == 20 && server.items(1) == 3);
  const JsonDocument& first = server.puts[0];
  assert(first["device_id"] == "crosspoint-reader" && first["device_time"] == fake::now);
  assert(server.puts[1]["device_time"] == fake::now);
  assert(first["items"][0]["session_id"] == "1700000000-a0a1a2a3a4a5" && first["items"][0]["document"] == document);
  assert(first["items"][0]["started_at"] == 1700000000 && first["items"][0]["ended_at"] == 1700000600);
  assert(first["items"][0]["seconds"] == 600 && first["items"][0]["utc_offset_minutes"].is<int>());
  assert(first["items"][0]["day_start_minutes"].isUnbound() || first["items"][0]["day_start_minutes"].isNull());
  assert(first["items"][0]["title"].isNull() && first["items"][0]["path"].isNull());

  // Nothing new: no request, also without a connection from the caller.
  server.puts.clear();
  assert(readingSessionLog::upload(sync) && readingSessionLog::upload(false));
  assert(server.puts.empty() && server.gets == 0);

  // Only sessions added since the last upload are sent.
  assert(logSession(1700100000));
  assert(readingSessionLog::upload(false));
  assert(server.puts.size() == 1 && server.items(0) == 1);

  // A power cut left an unfinished line. The next session starts on its own line and is uploaded.
  auto& bytes = fake::files["/.crosspoint/reading_sessions.jsonl"]->bytes;
  const char cut[] = "{\"doc\":\"";
  bytes.insert(bytes.end(), cut, cut + sizeof(cut) - 1);
  assert(logSession(1700200000));
  server.puts.clear();
  assert(readingSessionLog::upload(sync));
  assert(server.puts.size() == 1 && server.items(0) == 1);

  // An unfinished last line is not uploaded, and the upload position stays in front of it.
  bytes.insert(bytes.end(), cut, cut + sizeof(cut) - 1);
  server.puts.clear();
  assert(readingSessionLog::upload(sync));
  assert(server.puts.empty());
  assert(logSession(1700300000));
  assert(readingSessionLog::upload(sync));
  assert(server.puts.size() == 1 && server.items(0) == 1);

  // A clock that was never set sends no reading of it.
  const int64_t savedNow = fake::now;
  fake::now = 0;
  assert(logSession(1700400000));
  server.puts.clear();
  assert(readingSessionLog::upload(sync));
  fake::now = savedNow;
  assert(server.puts.size() == 1 && server.items(0) == 1 && !server.puts[0]["device_time"].is<int64_t>());

  // Another account gets the whole history. Before sleep, one request of it.
  syncCredentials.username = "third";
  server.puts.clear();
  assert(readingSessionLog::upload(true));
  assert(server.puts.size() == 1 && server.items(0) == 20);
  syncCredentials.username = "other";
  server.puts.clear();
  assert(readingSessionLog::upload(false));
  syncCredentials.username = "reader";
  assert(server.puts.size() == 2 && server.items(0) == 20 && server.items(1) == 7);
}

// Insights counts reading before the day start towards the day before. A server that cannot do the same would
// add it to both days, so those sessions wait until it can.
void sessionsBeforeTheDayStartWaitForTheServer() {
  fake::reset();
  SessionServer server;
  server.install();
  SyncRequest sync;
  constexpr int64_t midnight = 1700006400;  // 2023-11-15 00:00 UTC
  dayStartSeconds = 4 * 3600;
  assert(logSession(midnight - 7200, 600));      // 22:00
  assert(logSession(midnight - 300, 600));       // 23:55 to 00:05
  assert(logSession(midnight + 3600, 600));      // 01:00
  assert(logSession(midnight + 4 * 3600, 600));  // 04:00
  assert(storedLog().find("\"day\":240") != std::string::npos);

  assert(readingSessionLog::upload(sync));
  assert(server.gets == 1 && server.puts.size() == 1 && server.items(0) == 2);
  assert(server.puts[0]["items"][0]["started_at"] == midnight - 7200);
  assert(server.puts[0]["items"][1]["started_at"] == midnight + 4 * 3600);

  // With nothing new, the sync of each book does not ask again. The one with Insights does.
  assert(readingSessionLog::upload(sync));
  assert(server.gets == 1);
  dayStartSeconds = 0;  // the setting they were read under counts, not the one now
  assert(readingSessionLog::upload(false));
  assert(server.gets == 2 && server.puts.size() == 1);

  server.dayStarts = true;
  server.puts.clear();
  assert(readingSessionLog::upload(false));
  assert(server.gets == 3 && server.puts.size() == 1 && server.items(0) == 3);
  assert(server.puts[0]["items"][0]["started_at"] == midnight - 300);
  assert(server.puts[0]["items"][0]["day_start_minutes"] == 240);
  assert(readingSessionLog::upload(false));
  assert(server.gets == 3 && server.puts.size() == 1);

  // Known to the server from now on.
  dayStartSeconds = 4 * 3600;
  assert(logSession(midnight + 86400 + 3600, 600));
  assert(readingSessionLog::upload(sync));
  assert(server.gets == 3 && server.puts.size() == 2 && server.items(1) == 1);
  dayStartSeconds = 0;
}

// Sessions stamped by an estimated clock wait until a sync has measured it, and are then moved.
void sessionsOfAnEstimatedClockAreCorrected() {
  fake::reset();
  SessionServer server;
  server.install();
  SyncRequest sync;
  const int64_t savedNow = fake::now;
  constexpr int64_t period = 1750000000;
  fake::estimatePeriod = period;
  fake::now = period + 5000;
  assert(logSession(period + 100, 60, period));
  assert(logSession(period + 1000, 60, period));
  assert(readingSessionLog::upload(sync));
  assert(server.puts.empty());

  // Just measured: the correction is still in the clock's own store.
  fake::now = savedNow;
  fake::estimatePeriod = 0;
  fake::correctedPeriod = period;
  fake::clockCorrection = 86400;
  server.acknowledges = false;
  assert(!readingSessionLog::upload(sync));
  assert(server.puts.size() == 1 && server.puts[0]["items"][0]["started_at"] == period + 100 + 86400);
  assert(server.puts[0]["items"][0]["session_id"] == "1750086500-a0a1a2a3a4a5");

  // Forgotten there: the log has it, after other sessions.
  assert(logSession(savedNow - 5000));
  assert(readingSessionLog::recordClockCorrection(period, 86400));
  fake::correctedPeriod = 0;
  server.acknowledges = true;
  server.puts.clear();
  assert(readingSessionLog::upload(sync));
  assert(server.puts.size() == 1 && server.items(0) == 3);
  assert(server.puts[0]["items"][1]["started_at"] == period + 1000 + 86400);
  assert(server.puts[0]["items"][2]["started_at"] == savedNow - 5000);

  // A period that ended in another power loss is never measured: its sessions go as they are.
  assert(logSession(period + 200000, 60, period + 199000));
  fake::estimatePeriod = period + 300000;
  assert(readingSessionLog::upload(sync));
  assert(server.puts.size() == 2 && server.puts[1]["items"][0]["started_at"] == period + 200000);
  fake::estimatePeriod = 0;
}

// A restart that never closes the book leaves the copy of its session, which the next boot logs.
void openSessionSurvivesARestart() {
  fake::reset();
  constexpr char openCopy[] = "/.crosspoint/reading_session_open.json";
  constexpr int64_t period = 1760000000;
  readingSessionLog::recoverOpenSession();  // nothing to log
  assert(fake::files.empty());

  assert(readingSessionLog::saveOpenSession(document, book, "Title", {1700000000, 0, 300, 0, 10}));
  assert(readingSessionLog::saveOpenSession(document, book, "Title", {1700000000, 0, 600, 0, 20}));
  PersistableStoreBase::cardFails = true;
  readingSessionLog::recoverOpenSession();
  assert(fake::files.contains(openCopy));
  PersistableStoreBase::cardFails = false;
  readingSessionLog::recoverOpenSession();
  assert(!fake::files.contains(openCopy));
  assert(storedLog().find("\"secs\":600") != std::string::npos);
  assert(storedLog().find("\"secs\":300") == std::string::npos);

  // Closed normally, the session is logged once.
  assert(readingSessionLog::saveOpenSession(document, book, "Title", {1700010000, 0, 300, 0, 10}));
  assert(logSession(1700010000, 400));
  assert(!fake::files.contains(openCopy));

  // Logged after its clock was measured: the corrected time goes into the line.
  assert(readingSessionLog::recordClockCorrection(period, 1000));
  assert(logSession(period + 50, 60, period));
  assert(storedLog().find("\"start\":1760001050") != std::string::npos);
  assert(storedLog().find("\"est\":1760000000,\"shift\":1000") != std::string::npos);
}

// A bookmark file that cannot be read now is not replaced: the list being saved was not made from it.
// One that will never read is.
void unreadableFileIsKept() {
  fake::reset();
  const std::string path = BookmarkUtil::getBookmarkPath(book);
  fake::add(path, "{\"bookmarks\":[]}");
  std::vector<BookmarkEntry> bookmarks;
  PersistableStoreBase::cardFails = true;
  assert(BookmarkFile::loadChecked(book, bookmarks) == BookmarkFile::Loaded::Unreadable);
  assert(!BookmarkFile::save(book, {bookmark("/new", false)}));
  const auto& bytes = fake::files[path]->bytes;
  assert(std::string(bytes.begin(), bytes.end()) == "{\"bookmarks\":[]}");
  PersistableStoreBase::cardFails = false;

  fake::add(path, "{\"bookmarks\":[");
  assert(BookmarkFile::loadChecked(book, bookmarks) == BookmarkFile::Loaded::None);
  assert(BookmarkFile::save(book, {bookmark("/new", false)}));
  assert(BookmarkFile::load(book, bookmarks) && bookmarks.size() == 1);
}

// "Vol. 1" and "Vol. 2" shared one file in older firmware. Each reads it until its first save, then has its own.
void mangaVolumesHaveTheirOwnBookmarks() {
  fake::reset();
  const std::string one = "/Manga/Vol. 1";
  const std::string two = "/Manga/Vol. 2.matcha";
  const std::string shared = "/.crosspoint/bookmarks/Manga_Vol.json";
  fake::add(shared, "{\"bookmarks\":[{\"xpath\":\"/old\"}]}");
  std::vector<BookmarkEntry> bookmarks;
  for (const std::string& volume : {one, two}) {
    assert(BookmarkFile::load(volume, bookmarks) && bookmarks.size() == 1 && bookmarks[0].xpath == "/old");
  }
  assert(BookmarkFile::save(one, {bookmark("/old", false), bookmark("/new", false)}));
  assert(BookmarkFile::load(one, bookmarks) && bookmarks.size() == 2);
  assert(BookmarkFile::load(two, bookmarks) && bookmarks.size() == 1);
  // Removing the last one does not bring the old file back.
  assert(BookmarkFile::save(two, {}));
  BookmarkFile::loadChecked(two, bookmarks);
  assert(bookmarks.empty());
  assert(BookmarkFile::load(one, bookmarks) && bookmarks.size() == 2);
  assert(fake::files.contains(shared));

  // The old file is also the one of another book. Its first save leaves the others a copy, later ones do not look.
  fake::reset();
  const std::string ten = "/Manga/Vol.epub";
  fake::add(ten);
  fake::add("/Manga/Vol. 1/panels.idx");
  fake::add(shared, "{\"bookmarks\":[{\"xpath\":\"/old\"}]}");
  assert(BookmarkFile::save(ten, {}));
  assert(BookmarkFile::load(one, bookmarks) && bookmarks.size() == 1 && bookmarks[0].xpath == "/old");
  fake::files.erase(BookmarkUtil::getBookmarkPath(one));
  assert(BookmarkFile::save(ten, {bookmark("/new", false)}));
  assert(!fake::files.contains(BookmarkUtil::getBookmarkPath(one)));
  // Now the file is of that book alone: a volume added later does not read or copy it.
  assert(BookmarkFile::loadChecked(one, bookmarks) == BookmarkFile::Loaded::None);
  assert(mangabookmarks::takeOwnCopy(one, "TEST") && !fake::files.contains(BookmarkUtil::getBookmarkPath(one)));

  // What a first save that was cut short left does not hide the old file.
  fake::add(shared, "{\"bookmarks\":[{\"xpath\":\"/old\"}]}");
  for (const char* cut : {"", "{\"own\":true,\"bookm"}) {
    fake::files.erase(BookmarkUtil::getBookmarkPath(one));
    fake::add(BookmarkUtil::getBookmarkPath(one) + ".tmp", cut);
    assert(BookmarkFile::load(one, bookmarks) && bookmarks.size() == 1 && bookmarks[0].xpath == "/old");
    assert(mangabookmarks::takeOwnCopy(one, "TEST") && fake::files.contains(BookmarkUtil::getBookmarkPath(one)));
  }

  assert(BookmarkUtil::getBookmarkPath("/a/Vol. 1.epub") == "/.crosspoint/bookmarks/a_Vol. 1.json");
  assert(BookmarkUtil::getOldMangaBookmarkPath("/a/Vol. 1.epub").empty());
  assert(BookmarkUtil::getOldMangaBookmarkPath("/a/Vol 1").empty());
}

// A list the heap cannot hold is not built (a failed growth would abort): the file reads later.
void listTooLargeForTheHeapIsUnreadable() {
  fake::reset();
  assert(BookmarkFile::save(book, {bookmark("/a", false), bookmark("/b", false)}));
  std::vector<BookmarkEntry> bookmarks;
  const size_t heap = fake::syncHeap;
  fake::syncHeap = 4096 + (fake::syncBufferAllocated ? 16384 : 0);
  assert(BookmarkFile::loadChecked(book, bookmarks) == BookmarkFile::Loaded::Unreadable);
  fake::syncHeap = heap;
  assert(BookmarkFile::loadChecked(book, bookmarks) == BookmarkFile::Loaded::Ok && bookmarks.size() == 2);

  // Room for the list, not for the removed ids the sync keeps.
  std::string json = "{\"acct\":\"me\",\"bookmarks\":[{\"xpath\":\"/a\"}],\"del\":[";
  for (int i = 0; i < 600; i++) json += (i ? ",\"" : "\"") + hexId("/gone" + std::to_string(i)) + "\"";
  json += "]}";
  fake::add(BookmarkUtil::getBookmarkPath(book), json);
  fake::syncHeap = 6000 + (fake::syncBufferAllocated ? 16384 : 0);
  assert(BookmarkFile::loadChecked(book, bookmarks) == BookmarkFile::Loaded::Ok);  // no sync state asked
  BookmarkFile::SyncState state;
  assert(BookmarkFile::loadChecked(book, bookmarks, &state) == BookmarkFile::Loaded::Unreadable);
  assert(!BookmarkFile::save(book, {}));
  fake::syncHeap = heap;
  assert(BookmarkFile::loadChecked(book, bookmarks, &state) == BookmarkFile::Loaded::Ok && state.deleted.size() == 600);

  // Room for the list, not for the account.
  fake::add(BookmarkUtil::getBookmarkPath(book),
            "{\"acct\":\"" + std::string(5000, 'a') + "\",\"bookmarks\":[{\"xpath\":\"/a\"}]}");
  fake::syncHeap = 6000 + (fake::syncBufferAllocated ? 16384 : 0);
  assert(BookmarkFile::loadChecked(book, bookmarks, &state) == BookmarkFile::Loaded::Unreadable);
  fake::syncHeap = heap;
  assert(BookmarkFile::loadChecked(book, bookmarks, &state) == BookmarkFile::Loaded::Ok &&
         state.account.size() == 5000);
}

// A remote bookmark the heap cannot take now is left for the next sync, which scans the server's list again.
void remoteBookmarkWaitsForHeap() {
  fake::reset();
  uploads.clear();
  assert(BookmarkFile::save(book, {bookmark("/here", false)}));
  static size_t heap = 0;
  static size_t lowHeap = 0;  // 0: the heap stays as it is
  static size_t summaryBytes = 0;
  heap = fake::syncHeap;
  fake::server = [](const std::string& method, const std::string&, const std::string& body) -> std::string {
    if (method == "PUT") return "{\"accepted\":" + std::to_string(acceptedCount(body)) + "}";
    if (lowHeap) fake::syncHeap = lowHeap + (fake::syncBufferAllocated ? 16384 : 0);
    return "{\"cursor\":1,\"more\":false,\"items\":[{\"id\":\"" + hexId("/there") +
           "\",\"xpath\":\"/there\",\"percentage\":0.5,\"summary\":\"" + std::string(summaryBytes, 'w') +
           "\",\"deleted\":0}]}";
  };
  SyncRequest sync;
  assert(sync.ready());
  std::vector<BookmarkEntry> bookmarks;
  // Room for the new bookmark's strings, not for the list to grow (six slots: one page more).
  lowHeap = 4096 + 6 * sizeof(BookmarkEntry) - 1;
  assert(bookmarkSync::run(sync, book, document));
  fake::syncHeap = heap;
  assert(BookmarkFile::load(book, bookmarks) && bookmarks.size() == 1 && bookmarks[0].xpath == "/here");

  // Room for the list to grow, not for a long summary from the server.
  lowHeap = 8000;
  summaryBytes = 6000;
  assert(bookmarkSync::run(sync, book, document));
  fake::syncHeap = heap;
  assert(BookmarkFile::load(book, bookmarks) && bookmarks.size() == 1);

  lowHeap = 0;
  assert(bookmarkSync::run(sync, book, document));
  assert(BookmarkFile::load(book, bookmarks) && bookmarks.size() == 2 && bookmarks[0].xpath == "/there");
  assert(bookmarks[0].summary == std::string(72, 'w'));
}

// A new name from the server waits for the next sync when the heap is short.
void remoteNameWaitsForHeap() {
  fake::reset();
  uploads.clear();
  const std::string account = SyncRequest::account() + "#" + document;
  assert(BookmarkFile::saveSynced(book, {bookmark("/here", true)}, account));
  static size_t heap = 0;
  static bool lowHeap = false;
  heap = fake::syncHeap;
  fake::server = [](const std::string& method, const std::string&, const std::string& body) -> std::string {
    if (method == "PUT") return "{\"accepted\":" + std::to_string(acceptedCount(body)) + "}";
    if (lowHeap) fake::syncHeap = 4150 + (fake::syncBufferAllocated ? 16384 : 0);
    return "{\"cursor\":1,\"more\":false,\"items\":[{\"id\":\"" + hexId("/here") +
           "\",\"xpath\":\"/here\",\"percentage\":0.5,\"name\":\"" + std::string(100, 'n') + "\",\"deleted\":0}]}";
  };
  SyncRequest sync;
  assert(sync.ready());
  std::vector<BookmarkEntry> bookmarks;
  lowHeap = true;
  assert(bookmarkSync::run(sync, book, document));
  fake::syncHeap = heap;
  assert(BookmarkFile::load(book, bookmarks) && bookmarks.size() == 1 && bookmarks[0].name.empty());

  lowHeap = false;
  assert(bookmarkSync::run(sync, book, document));
  assert(BookmarkFile::load(book, bookmarks) && bookmarks.size() == 1 && bookmarks[0].name == std::string(100, 'n'));
}

// The id list is only made when the heap holds it: the sync stops and comes again.
void idListNeedsHeap() {
  fake::reset();
  uploads.clear();
  assert(BookmarkFile::save(book, {bookmark("/here", false)}));
  static size_t heap = 0;
  static bool lowHeap = false;
  heap = fake::syncHeap;
  fake::server = [](const std::string& method, const std::string&, const std::string& body) -> std::string {
    if (method == "PUT") {
      if (lowHeap) fake::syncHeap = 4100 + (fake::syncBufferAllocated ? 16384 : 0);
      return "{\"accepted\":" + std::to_string(acceptedCount(body)) + "}";
    }
    return "{\"cursor\":1,\"more\":false,\"items\":[]}";
  };
  SyncRequest sync;
  assert(sync.ready());
  lowHeap = true;
  assert(!bookmarkSync::run(sync, book, document));
  fake::syncHeap = heap;
  lowHeap = false;
  assert(bookmarkSync::run(sync, book, document));
}

// A damaged bookmark file holds no bookmarks: sync replaces it. One that may read later stops the sync.
void damagedFileIsSynced() {
  fake::reset();
  uploads.clear();
  const std::string path = BookmarkUtil::getBookmarkPath(book);
  fake::server = [](const std::string& method, const std::string&, const std::string& body) -> std::string {
    if (method == "PUT") return "{\"accepted\":" + std::to_string(acceptedCount(body)) + "}";
    return "{\"cursor\":1,\"more\":false,\"items\":[{\"id\":\"" + hexId("/there") +
           "\",\"xpath\":\"/there\",\"percentage\":0.5,\"deleted\":0}]}";
  };
  SyncRequest sync;
  assert(sync.ready());

  fake::add(path, "{\"bookmarks\":[]}");
  PersistableStoreBase::cardFails = true;
  assert(!bookmarkSync::run(sync, book, document));
  PersistableStoreBase::cardFails = false;
  const auto& bytes = fake::files[path]->bytes;
  assert(std::string(bytes.begin(), bytes.end()) == "{\"bookmarks\":[]}");

  fake::add(path, "{\"bookmarks\":[");
  assert(bookmarkSync::run(sync, book, document));
  std::vector<BookmarkEntry> bookmarks;
  assert(BookmarkFile::load(book, bookmarks) && bookmarks.size() == 1 && bookmarks[0].xpath == "/there");
}

int main() {
  setenv("TZ", "UTC0", 1);
  tzset();
  fake::syncHeap = 100000;  // room for the heap transfer buffer and TLS
  localDeletionIsRemembered();
  unreadableFileIsKept();
  mangaVolumesHaveTheirOwnBookmarks();
  damagedFileIsSynced();
  listTooLargeForTheHeapIsUnreadable();
  remoteBookmarkWaitsForHeap();
  remoteNameWaitsForHeap();
  idListNeedsHeap();
  bookmarksMerge();
  engineGatesEveryUpload();
  summaryIsCutOnCharacterBoundary();
  sessionsUploadOnce();
  sessionsBeforeTheDayStartWaitForTheServer();
  sessionsOfAnEstimatedClockAreCorrected();
  openSessionSurvivesARestart();
  puts("Sync extension tests passed");
}

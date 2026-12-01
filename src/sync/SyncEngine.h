#pragma once

#include <KOReaderSyncClient.h>

#include <optional>
#include <string>

class Epub;
class GfxRenderer;
struct CrossPointPosition;
struct SavedProgressPosition;

// One sync of one book with the configured server.
//
// Reading progress is the standard KOSync exchange (KOReaderSyncClient) and is
// all that a plain KOSync server ever receives. Servers that offer the
// CrossPoint Sync extensions also get clippings (when enabled) and bookmarks.
namespace syncEngine {

// The document id for the configured match method; empty when the book cannot be read.
std::string documentId(const std::string& bookPath);

// True when this sync has clippings or bookmarks to exchange.
bool hasExtensions();
// Clippings (when enabled), then bookmarks when the server offers them. False only when clipping
// sync is enabled and failed; bookmarks are best effort.
bool syncExtensions(const std::string& bookPath, const std::string& documentHash);

// What the server holds at the start of a sync.
struct Pull {
  std::string documentHash;      // empty: the document id could not be calculated
  bool extensionsSynced = true;  // false: Sync Clippings is enabled and failed; progress was not fetched
  KOReaderSyncClient::Error result = KOReaderSyncClient::OK;  // NOT_FOUND: the server has no progress
  KOReaderProgress remote;
  // Smart sync only: the record stored under the other match method's id, for
  // the caller to compare once both positions can be mapped into the book.
  std::optional<KOReaderProgress> alternate;
};

// Syncs the extensions, then fetches remote progress. Bookmarks are best effort; what was not
// sent stays queued on the SD card.
Pull pull(const std::string& bookPath, bool smartSync);

// Uploads the position the user or smart sync chose.
KOReaderSyncClient::Error push(const KOReaderProgress& progress);

// Builds the upload for a local position: the rich position and book metadata
// are included when the server type and settings allow them. epub may be null;
// the metadata then carries the filename only.
KOReaderProgress localProgress(const std::string& documentHash, const std::string& bookPath, Epub* epub,
                               const CrossPointPosition& position, const SavedProgressPosition& saved);

// Sync On Sleep. The reader records its book and position before sleep starts;
// syncOnSleep() runs after the reader has closed, when its memory is free.
void noteSleepBook(const std::string& bookPath, const CrossPointPosition& position);
// The reader may move a finished book while it closes; the recorded path follows it.
void sleepBookMoved(const std::string& from, const std::string& to);
bool sleepSyncPending();

// Maps the recorded position into the upload. The chapter mapper borrows the
// framebuffer: the caller holds a FrameBufferLoan with rendering locked, and
// nothing may be drawn from the framebuffer afterwards. False: nothing to sync.
bool prepareSleepSync();

// Syncs the recorded book without asking anything: extensions first, then the
// local position is uploaded unless the server is further ahead, which is left
// for a manual sync. A CrossPoint server then also gets the reading stats.
// The caller has WiFi up.
void syncOnSleep();

// Fetches the server's position for the book, then uploads `progress` unless the server is further
// ahead. True when the server ends up with this position or a further one.
bool uploadUnlessBehind(const std::string& bookPath, KOReaderProgress progress);

// The saved position of a book that was opened on this device, as the upload for it. Loads the
// book's metadata; the chapter mapper borrows the framebuffer, so the caller holds a
// FrameBufferLoan with rendering locked. False: never opened here, or the book cannot be read.
bool savedBookProgress(const std::string& bookPath, KOReaderProgress& out);

// Called before each book is synced: its position in the library and the library's book count.
using BookProgressFn = void (*)(void* context, uint16_t done, uint16_t total);
// Uploads the saved position of every EPUB in the library index that was opened on this device,
// unless the server is further ahead. Stops at the first failed upload. The caller has Wi-Fi up
// and does not hold the render lock.
bool syncAllBooks(GfxRenderer& renderer, BookProgressFn onBook, void* context);

}  // namespace syncEngine

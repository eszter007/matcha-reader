#include "SyncEngine.h"

#include <KOReaderCredentialStore.h>
#include <KOReaderDocumentId.h>
#include <Logging.h>
#include <MangaPanel.h>

#include <utility>

#include "BookmarkSync.h"
#include "ReadingSessionLog.h"
#include "SyncRequest.h"
#include "clippings/ClippingSync.h"

namespace {
// A plain KOSync server has no clippings endpoint; Sync Clippings applies to the other server types.
bool syncsClippings() {
  return KOREADER_STORE.getSyncClippings() && KOREADER_STORE.getServerType() != KOReaderServerType::KOSYNC;
}

std::string documentIdFor(const std::string& bookPath, const DocumentMatchMethod method) {
  return method == DocumentMatchMethod::FILENAME ? KOReaderDocumentId::calculateFromFilename(bookPath)
                                                 : KOReaderDocumentId::calculate(bookPath);
}

}  // namespace

bool syncEngine::hasExtensions() {
  // Clippings also need a server other than plain KOSync, so the server type alone decides.
  return KOREADER_STORE.getServerType() != KOReaderServerType::KOSYNC;
}

bool syncEngine::syncExtensions(const std::string& bookPath, const std::string& documentHash) {
  // Gate before allocating buffers or contacting the server.
  const bool clippings = syncsClippings();
  const bool extensions = KOREADER_STORE.getServerType() != KOReaderServerType::KOSYNC;
  if (!clippings && !extensions) return true;

  SyncRequest sync;
  if (!KOREADER_STORE.hasCredentials() || !sync.ready()) {
    LOG_ERR("SYNC", "Sync extensions skipped: no credentials or insufficient heap");
    return !clippings;
  }

  const bool clippingsSynced = !clippings || clippingSync::run(sync, bookPath, documentHash);

  // Probe first: a server that does not offer the extensions must never receive this data.
  const std::string bookmarksUrl = KOREADER_STORE.getBaseUrl() + "/api/v1/bookmarks/" + documentHash;
  const bool offered = extensions && sync.supportsDeltaSync(bookmarksUrl + "?cursor=0&limit=1");
  LOG_INF("SYNC", "Extensions: clippings=%d offered=%d", clippingsSynced, offered);
  if (offered) {
    if (!bookmarkSync::run(sync, bookPath, documentHash)) LOG_ERR("SYNC", "Bookmark sync failed");
    // With a CrossPoint server the Insights upload sends them, for every book type.
    if (KOREADER_STORE.getServerType() == KOReaderServerType::OTHER && !readingSessionLog::upload(sync)) {
      LOG_ERR("SYNC", "Reading session upload failed");
    }
  }
  return clippingsSynced;
}

std::string syncEngine::documentId(const std::string& bookPath) {
  const std::string id = documentIdFor(bookPath, KOREADER_STORE.getMatchMethod());
  // A manga folder has no file to hash by content, so it goes by its title.
  return id.empty() && manga::MangaBook::isMangaFolder(bookPath) ? KOReaderDocumentId::calculateFromFilename(bookPath)
                                                                 : id;
}

syncEngine::Pull syncEngine::pull(const std::string& bookPath, const bool smartSync) {
  Pull pull;
  const DocumentMatchMethod method = KOREADER_STORE.getMatchMethod();
  pull.documentHash = documentIdFor(bookPath, method);
  if (pull.documentHash.empty()) return pull;

  pull.extensionsSynced = syncExtensions(bookPath, pull.documentHash);
  if (!pull.extensionsSynced) return pull;

  pull.result = KOReaderSyncClient::getProgress(pull.documentHash, pull.remote);
  LOG_DBG("SYNC", "Remote progress: result=%d http=%d doc=%s", pull.result, KOReaderSyncClient::lastHttpCode,
          pull.documentHash.c_str());

  if (smartSync) {
    // The same book may have been synced under the other match method by another device.
    const std::string alternateHash =
        documentIdFor(bookPath, method == DocumentMatchMethod::FILENAME ? DocumentMatchMethod::BINARY
                                                                        : DocumentMatchMethod::FILENAME);
    KOReaderProgress alternate;
    if (!alternateHash.empty() && alternateHash != pull.documentHash &&
        KOReaderSyncClient::getProgress(alternateHash, alternate) == KOReaderSyncClient::OK) {
      if (pull.result == KOReaderSyncClient::NOT_FOUND) {
        pull.remote = std::move(alternate);
        pull.result = KOReaderSyncClient::OK;
      } else {
        pull.alternate = std::move(alternate);
      }
    }
  }
  return pull;
}

KOReaderSyncClient::Error syncEngine::push(const KOReaderProgress& progress) {
  return KOReaderSyncClient::updateProgress(progress);
}

#include "BookmarkFile.h"

#include <ArduinoJson.h>
#include <HalMemory.h>
#include <HalStorage.h>
#include <Logging.h>
#include <PersistableStore.h>

#include <algorithm>
#include <cstring>

#include "BookmarkUtil.h"
#include "MangaBookmarks.h"

namespace {
constexpr size_t MAX_FILE_BYTES = PersistableStoreBase::READ_FILE_MAX_BYTES;  // larger files do not read back
// Left free after a list is built from the parsed file.
constexpr size_t LIST_HEAP_HEADROOM = 4096;
// A heap block's overhead, counted for each string the list allocates.
constexpr size_t STRING_BLOCK_OVERHEAD = 16;
// "oc" of a bookmark whose offset counts text as this firmware does. Older files have true or nothing.
constexpr int OFFSET_COUNTING = 2;

// True when the heap has room for one block of `bytes`. Vectors and strings use plain new, which aborts
// when it fails (no exceptions).
bool blockFits(const size_t bytes) {
  return bytes == 0 || HalMemory::largestBlockFor(bytes) >= bytes + LIST_HEAP_HEADROOM;
}

// True when the heap has room for the bookmark list built from `arr`: its vector and its strings.
bool listFits(JsonArrayConst arr) {
  if (arr.size() == 0) return true;
  const size_t listBytes = arr.size() * sizeof(BookmarkEntry);
  size_t stringBytes = 0;
  for (JsonObjectConst obj : arr) {
    for (const char* key : {"xpath", "summary", "name"}) {
      stringBytes += strlen(obj[key] | "") + 1 + STRING_BLOCK_OVERHEAD;
    }
  }
  return blockFits(listBytes) && HalMemory::freeBytesFor(listBytes) >= listBytes + stringBytes + LIST_HEAP_HEADROOM;
}

// False when the heap has no room for the account and the removed ids, plus `more` that the caller adds
// once the book has an account.
bool readSyncState(const JsonDocument& doc, BookmarkFile::SyncState& state, const size_t more = 0) {
  const char* account = doc["acct"] | "";
  if (!blockFits(strlen(account) + 1)) return false;
  state.account = account;
  const JsonArrayConst deleted = doc["del"].as<JsonArrayConst>();
  const size_t count = deleted.size() + (account[0] == '\0' ? 0 : more);
  if (!blockFits(count * sizeof(uint64_t))) return false;
  state.deleted.reserve(count);
  for (JsonVariantConst item : deleted) {
    uint64_t id;
    if (BookmarkUtil::parseSyncId(item | "", id)) state.deleted.push_back(id);
  }
  return true;
}

// Reads the book's own file or, for a manga volume that has none yet, the one it shared in older firmware.
PersistableStoreBase::ReadResult readBookmarks(const std::string& bookPath, JsonDocument& doc) {
  using ReadResult = PersistableStoreBase::ReadResult;
  const std::string own = BookmarkUtil::getBookmarkPath(bookPath);
  const auto read = PersistableStoreBase::readDoc(own.c_str(), doc);
  // Damaged without the file itself: the first save was cut short.
  if (read != ReadResult::Missing && (read != ReadResult::Damaged || Storage.exists(own.c_str()))) return read;
  const std::string old = mangabookmarks::sharedFile(bookPath);
  return old.empty() ? read : PersistableStoreBase::readDoc(old.c_str(), doc);
}

bool write(const std::string& bookPath, const std::vector<BookmarkEntry>& bookmarks,
           const BookmarkFile::SyncState& state);
}  // namespace

bool BookmarkFile::load(const std::string& bookPath, std::vector<BookmarkEntry>& bookmarks, SyncState* state) {
  return loadChecked(bookPath, bookmarks, state) == Loaded::Ok;
}

BookmarkFile::Loaded BookmarkFile::loadChecked(const std::string& bookPath, std::vector<BookmarkEntry>& bookmarks,
                                               SyncState* state) {
  bookmarks.clear();
  if (state) *state = {};

  // Read/write go through PersistableStoreBase so the JSON parser and
  // serializer stay instantiated once, in PersistableStore.cpp.
  const std::string path = BookmarkUtil::getBookmarkPath(bookPath);
  JsonDocument doc;
  switch (readBookmarks(bookPath, doc)) {
    case PersistableStoreBase::ReadResult::Ok:
      break;
    case PersistableStoreBase::ReadResult::Unreadable:
      return Loaded::Unreadable;
    default:
      return Loaded::None;
  }

  JsonArray arr = doc["bookmarks"].as<JsonArray>();
  if (!listFits(arr)) {
    LOG_ERR("BKM", "No heap for %zu bookmarks of %s", arr.size(), path.c_str());
    return Loaded::Unreadable;
  }
  bookmarks.reserve(arr.size());
  for (JsonObject obj : arr) {
    bookmarks.emplace_back();
    auto& bookmark = bookmarks.back();
    bookmark.xpath = obj["xpath"] | "";
    bookmark.percentage = obj["percentage"] | static_cast<float>(0);
    bookmark.summary = obj["summary"] | "";
    bookmark.name = obj["name"] | "";
    if (bookmark.name.size() > BookmarkEntry::MAX_NAME_LENGTH) {
      bookmark.name.resize(BookmarkEntry::MAX_NAME_LENGTH);
    }
    bookmark.computedSpineIndex = obj["si"] | static_cast<uint16_t>(0);
    bookmark.computedChapterPageCount = obj["pc"] | static_cast<uint16_t>(0);
    bookmark.computedChapterProgress = obj["pp"] | static_cast<uint16_t>(0);
    if (!obj["vo"].isNull()) {
      bookmark.visibleTextOffset = obj["vo"] | static_cast<uint32_t>(0);
      bookmark.hasVisibleTextOffset = true;
      bookmark.offsetChecked = (obj["oc"] | 0) == OFFSET_COUNTING;
    }
    bookmark.synced = obj["sy"] | false;
  }
  if (state && !readSyncState(doc, *state)) {
    LOG_ERR("BKM", "No heap for the sync state of %s", path.c_str());
    bookmarks = {};
    return Loaded::Unreadable;
  }

  LOG_DBG("BKM", "Loaded %zu bookmarks from file", bookmarks.size());
  return Loaded::Ok;
}

bool BookmarkFile::save(const std::string& bookPath, const std::vector<BookmarkEntry>& bookmarks) {
  // The lists callers hold do not carry deletions, so recover them from the file being replaced.
  SyncState state;
  {
    JsonDocument previous;
    const std::string path = BookmarkUtil::getBookmarkPath(bookPath);
    const auto read = readBookmarks(bookPath, previous);
    if (read == PersistableStoreBase::ReadResult::Unreadable) {
      LOG_ERR("BKM", "Cannot read %s now; not saving over it", path.c_str());
      return false;
    }
    if (read == PersistableStoreBase::ReadResult::Damaged) LOG_ERR("BKM", "Replacing damaged %s", path.c_str());
    if (read == PersistableStoreBase::ReadResult::Ok) {
      const JsonArrayConst previousList = previous["bookmarks"].as<JsonArrayConst>();
      // Each bookmark of the file can add one removed id below.
      if (!readSyncState(previous, state, previousList.size())) {
        LOG_ERR("BKM", "No heap for the sync state of %s; not saving over it", path.c_str());
        return false;
      }
      for (JsonObjectConst obj : previousList) {
        // After a first sync every removal is recorded: a renamed bookmark loses its synced
        // flag while the server still holds it, and deleting an unknown id is harmless there.
        const char* xpath = obj["xpath"] | "";
        if (state.account.empty() || !xpath[0]) continue;
        const bool kept = std::any_of(bookmarks.begin(), bookmarks.end(),
                                      [xpath](const BookmarkEntry& bookmark) { return bookmark.xpath == xpath; });
        if (!kept) state.deleted.push_back(BookmarkUtil::syncId(xpath));
      }
    }
  }
  return write(bookPath, bookmarks, state);
}

bool BookmarkFile::saveSynced(const std::string& bookPath, const std::vector<BookmarkEntry>& bookmarks,
                              const std::string& account) {
  return write(bookPath, bookmarks, {{}, account});
}

namespace {
bool write(const std::string& bookPath, const std::vector<BookmarkEntry>& bookmarks,
           const BookmarkFile::SyncState& state) {
  for (const auto& bookmark : bookmarks) {
    if (bookmark.name.size() > BookmarkEntry::MAX_NAME_LENGTH) {
      LOG_ERR("BKM", "Bookmark name exceeds %zu bytes", BookmarkEntry::MAX_NAME_LENGTH);
      return false;
    }
  }

  if (!mangabookmarks::giveCopies(bookPath, "BKM")) {
    LOG_ERR("BKM", "Another volume may still read the bookmarks of %s; not saved", bookPath.c_str());
    return false;
  }

  JsonDocument doc;
  doc[mangabookmarks::OWN_KEY] = true;  // first, where giveCopies() looks for it
  JsonArray arr = doc["bookmarks"].to<JsonArray>();
  LOG_DBG("BKM", "Saving %zu bookmarks to file", bookmarks.size());
  for (const auto& bookmark : bookmarks) {
    JsonObject obj = arr.add<JsonObject>();
    obj["xpath"] = bookmark.xpath;
    obj["percentage"] = bookmark.percentage;
    obj["summary"] = bookmark.summary;
    if (!bookmark.name.empty()) {
      obj["name"] = bookmark.name;
    }
    obj["si"] = bookmark.computedSpineIndex;
    obj["pc"] = bookmark.computedChapterPageCount;
    obj["pp"] = bookmark.computedChapterProgress;
    if (bookmark.hasVisibleTextOffset) {
      obj["vo"] = bookmark.visibleTextOffset;
      if (bookmark.offsetChecked) obj["oc"] = OFFSET_COUNTING;
    }
    if (bookmark.synced) {
      obj["sy"] = true;
    }
  }
  if (!state.account.empty()) {
    doc["acct"] = state.account;
  }
  if (!state.deleted.empty()) {
    JsonArray del = doc["del"].to<JsonArray>();
    for (const uint64_t id : state.deleted) {
      char hex[BookmarkUtil::SYNC_ID_HEX_SIZE];
      BookmarkUtil::formatSyncId(id, hex);
      del.add(static_cast<const char*>(hex));  // const char* makes ArduinoJson copy the text
    }
  }

  // An incomplete or oversized document must not replace the file: the storage
  // layer cannot read back more than 50,000 bytes.
  if (doc.overflowed() || measureJson(doc) > MAX_FILE_BYTES) {
    LOG_ERR("BKM", "Bookmark file too large or out of memory; not saved");
    return false;
  }

  // writeDocToFile ensures /.crosspoint; the bookmarks subdirectory is ours.
  Storage.mkdir(BookmarkUtil::getBookmarksDir().c_str());
  const std::string path = BookmarkUtil::getBookmarkPath(bookPath);
  return PersistableStoreBase::writeDocToFile(path.c_str(), doc);
}
}  // namespace

#include "DictionaryInstaller.h"

#include <ArduinoJson.h>
#include <DictFolder.h>
#include <DirListing.h>
#include <HalStorage.h>
#include <Logging.h>
#include <ZipFile.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <string_view>

namespace dictinstall {
namespace {

constexpr int MANIFEST_VERSION = 1;
constexpr size_t CHUNK_SIZE = 4096;
constexpr size_t PATH_BYTES = 96;             // the folder, a name under 64 bytes and a suffix
constexpr char NEW_SUFFIX[] = ".new";         // an unpacked file not moved in yet
constexpr char OLD_SUFFIX[] = ".matcha-old";  // an installed file set aside during the swap
// Nibble table for the zip CRC-32 (reflected polynomial 0xEDB88320): 64 bytes of flash.
constexpr uint32_t CRC_TABLE[16] = {0x00000000, 0x1DB71064, 0x3B6E20C8, 0x26D930AC, 0x76DC4190, 0x6B6B51F4,
                                    0x4DB26158, 0x5005713C, 0xEDB88320, 0xF00F9344, 0xD6D6A3E8, 0xCB61B38C,
                                    0x9B64C2B0, 0x86D3D2D4, 0xA00AE278, 0xBDBDF21C};

uint32_t crcUpdate(uint32_t crc, const uint8_t* data, size_t length) {
  crc = ~crc;
  for (size_t i = 0; i < length; i++) {
    crc ^= data[i];
    crc = (crc >> 4) ^ CRC_TABLE[crc & 0x0F];
    crc = (crc >> 4) ^ CRC_TABLE[crc & 0x0F];
  }
  return ~crc;
}

bool knownFolder(const char* folder) {
  for (const char* known : FOLDERS) {
    if (std::strcmp(folder, known) == 0) return true;
  }
  return false;
}

// A pack file name: one path segment, no hidden or parent names.
bool safeFileName(const std::string& name) {
  return !name.empty() && name.size() < 64 && name[0] != '.' && name.find('/') == std::string::npos &&
         name.find('\\') == std::string::npos;
}

struct PackFile {
  std::string name;  // inside the folder
  uint32_t crc = 0;
  size_t size = 0;
};

// Writes inflated bytes to the staging file while keeping the CRC and the progress.
class StagingSink : public Print {
 public:
  StagingSink(HalFile& file, uint64_t& done, uint64_t total, ProgressFn progress, void* ctx, const bool* cancel)
      : file(file), done(done), total(total), progress(progress), ctx(ctx), cancel(cancel) {}
  size_t write(uint8_t b) override { return write(&b, 1); }
  size_t write(const uint8_t* data, size_t length) override {
    if (cancel && *cancel) {
      cancelled = true;
      return 0;
    }
    if (file.write(data, length) != length) {
      writeFailed = true;
      return 0;
    }
    crc = crcUpdate(crc, data, length);
    done += length;
    if (progress) progress(ctx, done, total);
    return length;
  }
  uint32_t crc = 0;
  bool cancelled = false;
  bool writeFailed = false;

 private:
  HalFile& file;
  uint64_t& done;
  uint64_t total;
  ProgressFn progress;
  void* ctx;
  const bool* cancel;
};

void folderPath(const char* folder, const char* name, const char* suffix, char* out, size_t size) {
  char dir[32];
  dictLanguageDir(folder, dir, sizeof(dir));
  snprintf(out, size, "%s/%s%s", dir, name, suffix);
}

void removeStaged(const char* folder, const std::vector<PackFile>& files, size_t count) {
  char path[128];
  for (size_t i = 0; i < count; i++) {
    folderPath(folder, files[i].name.c_str(), NEW_SUFFIX, path, sizeof(path));
    Storage.remove(path);
  }
}

}  // namespace

bool parseManifest(const char* json, const size_t length, std::vector<Pack>& out) {
  out.clear();
  JsonDocument doc;
  if (deserializeJson(doc, json, length) != DeserializationError::Ok) {
    LOG_ERR("DICTDL", "Manifest is not JSON");
    return false;
  }
  if ((doc["version"] | 0) != MANIFEST_VERSION) {
    LOG_ERR("DICTDL", "Unsupported manifest version: %d", doc["version"] | 0);
    return false;
  }
  const JsonArrayConst packs = doc["dictionaries"];
  out.reserve(packs.size());
  for (const JsonObjectConst entry : packs) {
    const char* id = entry["id"] | "";
    const char* folder = entry["folder"] | "";
    const char* version = entry["version"] | "";
    const char* url = entry["url"] | "";
    const uint32_t size = entry["size"] | 0u;
    if (!knownFolder(folder) || id[0] == '\0' || std::strlen(id) > MAX_ID_LEN || std::strchr(id, ' ') ||
        version[0] == '\0' || std::strlen(version) > MAX_VERSION_LEN || std::strchr(version, ' ') || url[0] == '\0' ||
        size == 0 || (entry["unpacked"] | 0u) < size) {
      LOG_ERR("DICTDL", "Skipping manifest entry '%s'", id);
      continue;
    }
    Pack pack;
    pack.id = id;
    pack.folder = folder;
    pack.version = version;
    pack.url = url;
    const char* name = entry["name"] | "";
    if (std::strlen(name) <= MAX_NAME_LEN) pack.name = name;
    pack.size = size;
    pack.unpacked = entry["unpacked"] | 0u;
    out.push_back(std::move(pack));
  }
  return true;
}

std::string ensureRootDir() {
  if (Storage.exists("/.dictionaries")) return "/.dictionaries";
  if (!Storage.ensureDirectoryExists("/dictionaries")) return {};
  return "/dictionaries";
}

namespace {

bool parseMarker(const char* text, Marker& out) {
  const char* space = std::strchr(text, ' ');
  if (!space) return false;
  const size_t idLength = static_cast<size_t>(space - text);
  if (idLength == 0 || idLength > MAX_ID_LEN) return false;
  const size_t versionLength = std::strcspn(space + 1, " \r\n");
  if (versionLength == 0 || versionLength > MAX_VERSION_LEN) return false;
  std::memcpy(out.id, text, idLength);
  out.id[idLength] = '\0';
  std::memcpy(out.version, space + 1, versionLength);
  out.version[versionLength] = '\0';
  return true;
}

// Unreadable: the file is there, but the card did not give its text.
enum class MarkerState : uint8_t { None, Valid, Unreadable };

MarkerState markerState(const char* folder, Marker& out) {
  char path[64];
  folderPath(folder, MARKER_NAME, "", path, sizeof(path));
  if (!Storage.exists(path)) return MarkerState::None;
  HalFile file;
  if (!Storage.openFileForRead("DICTDL", path, file)) return MarkerState::Unreadable;
  char text[MAX_ID_LEN + MAX_VERSION_LEN + 4] = {};
  const size_t expected = std::min(file.size(), sizeof(text) - 1);
  const int read = file.read(text, sizeof(text) - 1);
  if (read < 0 || static_cast<size_t>(read) != expected) return MarkerState::Unreadable;
  return parseMarker(text, out) ? MarkerState::Valid : MarkerState::None;
}

// What a cut-off install left of one pack file, besides or in place of the file itself.
struct Leftover {
  std::string name;
  bool old = false;     // <name>.matcha-old
  bool staged = false;  // <name>.new
  bool final = false;   // <name>
};

bool exists(const char* folder, const std::string& name, const char* suffix) {
  char path[PATH_BYTES];
  folderPath(folder, name.c_str(), suffix, path, sizeof(path));
  return Storage.exists(path);
}

void removeFile(const char* folder, const std::string& name, const char* suffix) {
  char path[PATH_BYTES];
  folderPath(folder, name.c_str(), suffix, path, sizeof(path));
  if (Storage.exists(path)) Storage.remove(path);
}

bool renameFile(const char* folder, const std::string& name, const char* from, const char* to) {
  char fromPath[PATH_BYTES];
  char toPath[PATH_BYTES];
  folderPath(folder, name.c_str(), from, fromPath, sizeof(fromPath));
  folderPath(folder, name.c_str(), to, toPath, sizeof(toPath));
  if (Storage.rename(fromPath, toPath)) return true;
  LOG_ERR("DICTDL", "Cannot rename %s", fromPath);
  return false;
}

// The old marker again, over what a cut-off write may have left of the new one.
bool restoreMarker(const char* folder) {
  if (!exists(folder, MARKER_NAME, OLD_SUFFIX)) return true;
  removeFile(folder, MARKER_NAME, "");
  return renameFile(folder, MARKER_NAME, OLD_SUFFIX, "");
}

// Lists the leftovers of the pack files; the marker's are not among them. False when the folder
// cannot be read to its end.
bool listLeftovers(const char* folder, std::vector<Leftover>& out) {
  char name[256];  // the user's own files can have long names
  dictLanguageDir(folder, name, sizeof(name));
  auto dir = Storage.open(name);
  if (!dir || !dir.isDirectory()) return false;
  for (auto entry = dir.openNextFile(); entry; entry = dir.openNextFile()) {
    if (entry.isDirectory()) continue;
    if (entry.getName(name, sizeof(name)) == 0) return false;
    const std::string_view file(name);
    const bool old = file.ends_with(OLD_SUFFIX);
    if (!old && !file.ends_with(NEW_SUFFIX)) continue;
    const std::string_view base = file.substr(0, file.size() - std::strlen(old ? OLD_SUFFIX : NEW_SUFFIX));
    if (base.empty() || base == MARKER_NAME) continue;
    auto known = std::find_if(out.begin(), out.end(), [base](const Leftover& l) { return l.name == base; });
    if (known == out.end()) {
      if (out.empty()) out.reserve(MAX_PACK_FILES);
      out.push_back({std::string(base)});
      known = out.end() - 1;
    }
    (old ? known->old : known->staged) = true;
  }
  if (listingCutShort(dir) || listingHitReadError(dir)) {
    LOG_ERR("DICTDL", "Listing of %s cut short; not recovering", folder);
    return false;
  }
  for (Leftover& l : out) l.final = exists(folder, l.name, "");
  return true;
}

// Takes back an index moved in without its data, or data without its index: alone it only hides the
// dictionary the reader used before. Leaves names that had an old version.
void takeBackHalfDictionaries(const char* folder, std::vector<Leftover>& files) {
  static constexpr const char* PARTS[] = {".idx", ".dat", ".spx", ".spc", ".title"};
  for (size_t i = 0, count = files.size(); i < count; i++) {
    if (files[i].final || files[i].old || !files[i].staged) continue;
    const std::string stem = files[i].name.substr(0, files[i].name.rfind('.'));
    if (exists(folder, stem + ".idx", "") == exists(folder, stem + ".dat", "")) continue;
    const bool hadOld = std::any_of(std::begin(PARTS), std::end(PARTS),
                                    [&](const char* part) { return exists(folder, stem + part, OLD_SUFFIX); });
    if (hadOld) continue;
    for (const char* part : PARTS) {
      const std::string name = stem + part;
      if (!exists(folder, name, "") || exists(folder, name, NEW_SUFFIX)) continue;
      if (renameFile(folder, name, "", NEW_SUFFIX)) files.push_back({name, false, true, false});
    }
  }
}

void removeLeftovers(const char* folder, const std::vector<Leftover>& files) {
  for (const Leftover& l : files) {
    if (l.old) removeFile(folder, l.name, OLD_SUFFIX);
    if (l.staged) removeFile(folder, l.name, NEW_SUFFIX);
  }
}

// Ends an install whose files are all in place.
bool commitMarker(const char* folder) {
  if (exists(folder, MARKER_NAME, NEW_SUFFIX)) {
    removeFile(folder, MARKER_NAME, "");
    if (!renameFile(folder, MARKER_NAME, NEW_SUFFIX, "")) return false;
  }
  removeFile(folder, MARKER_NAME, OLD_SUFFIX);
  return true;
}

}  // namespace

bool readMarker(const char* folder, Marker& out) { return markerState(folder, out) == MarkerState::Valid; }

// The swap has two steps, so what it leaves tells how far it came:
//   1. every installed file is set aside: <name> becomes <name>.matcha-old, <name>.new waits
//   2. every new file is moved in, those with an old version first: <name>.new becomes <name>
// Anything else on the card was put there by the user since.
bool recoverInterrupted(const char* folder) {
  if (!knownFolder(folder)) return false;
  std::vector<Leftover> files;
  if (!listLeftovers(folder, files)) return false;
  const bool markerStaged = exists(folder, MARKER_NAME, NEW_SUFFIX);
  if (files.empty() && !markerStaged && !exists(folder, MARKER_NAME, OLD_SUFFIX)) return false;

  Marker marker;
  const MarkerState state = markerState(folder, marker);
  if (state == MarkerState::Unreadable) {
    LOG_ERR("DICTDL", "Cannot read the marker of %s; not recovering", folder);
    return false;
  }
  const auto any = [&files](bool (*test)(const Leftover&)) { return std::any_of(files.begin(), files.end(), test); };
  // A new file whose installed file was never set aside: what is in its place, if anything, can be a
  // copy the user began. The unpacked files may be its only complete set, so they stay.
  const bool unpackedOnly = any([](const Leftover& l) { return l.staged && !l.old; });
  if (state == MarkerState::Valid) {  // before the swap or after it
    const bool markerLeft = markerStaged || exists(folder, MARKER_NAME, OLD_SUFFIX);
    if (unpackedOnly && !markerLeft) return false;
    removeFile(folder, MARKER_NAME, NEW_SUFFIX);
    removeFile(folder, MARKER_NAME, OLD_SUFFIX);
    if (!unpackedOnly) removeLeftovers(folder, files);
    return true;
  }

  if (any([](const Leftover& l) { return l.old; })) {
    if (!any([](const Leftover& l) { return !l.final; })) {
      if (unpackedOnly) return false;
      // A complete dictionary: the new files, or, with one still waiting, a copy the user made.
      LOG_INF("DICTDL", "Interrupted install in %s: files complete", folder);
      if (any([](const Leftover& l) { return l.staged; })) {
        removeFile(folder, MARKER_NAME, NEW_SUFFIX);
        removeFile(folder, MARKER_NAME, OLD_SUFFIX);
      } else if (!commitMarker(folder)) {
        return false;
      }
      removeLeftovers(folder, files);
      return true;
    }
    if (!any([](const Leftover& l) { return l.old && !l.final; })) {
      // Every replaced file is there. The swap or the user can have put it there: leave them.
      const size_t count = files.size();
      takeBackHalfDictionaries(folder, files);
      return files.size() > count;
    }
    if (any([](const Leftover& l) { return l.old && l.final && l.staged; })) return false;  // partly copied
    if (any([](const Leftover& l) { return !l.old && l.final; })) {
      // Step 1. A file not set aside may be the user's by now, so only the new files are sure to
      // be of one version: go on with the swap.
      if (any([](const Leftover& l) { return !l.staged; })) return false;
      LOG_INF("DICTDL", "Interrupted install in %s: finishing it", folder);
      for (Leftover& l : files) {
        if (!l.final) continue;
        if (!renameFile(folder, l.name, "", OLD_SUFFIX)) return false;
        l.old = true;
      }
      for (const bool hadOld : {true, false}) {
        for (Leftover& l : files) {
          if (l.old != hadOld) continue;
          if (!renameFile(folder, l.name, NEW_SUFFIX, "")) return false;
          l.staged = false;
        }
      }
      if (!commitMarker(folder)) return false;
      removeLeftovers(folder, files);
      return true;
    }
    // Step 2: every file with an old version has it set aside. Go back over both steps.
    LOG_INF("DICTDL", "Interrupted install in %s: restoring old files", folder);
    takeBackHalfDictionaries(folder, files);
    for (Leftover& l : files) {
      if (!l.old || !l.final) continue;
      if (!renameFile(folder, l.name, "", NEW_SUFFIX)) return false;
      l.staged = true;
    }
    for (Leftover& l : files) {
      if (!l.old) continue;
      if (!renameFile(folder, l.name, OLD_SUFFIX, "")) return false;
      l.old = false;
    }
  } else if (markerStaged && files.empty()) {
    return commitMarker(folder);  // nothing was replaced, everything is in
  } else {
    // Nothing was set aside. The next install unpacks over the files that wait.
    const size_t count = files.size();
    takeBackHalfDictionaries(folder, files);
    const bool markerLeft = markerStaged || exists(folder, MARKER_NAME, OLD_SUFFIX);
    if (!restoreMarker(folder)) return false;
    removeFile(folder, MARKER_NAME, NEW_SUFFIX);
    return markerLeft || files.size() > count;
  }
  if (!restoreMarker(folder)) return false;
  removeFile(folder, MARKER_NAME, NEW_SUFFIX);
  removeLeftovers(folder, files);
  return true;
}

Result installFromZip(const char* zipPath, const Pack& pack, ProgressFn progress, void* ctx, const bool* cancel) {
  const char* folder = pack.folder.c_str();
  if (!knownFolder(folder)) return Result::BadArchive;

  const std::string zipFilePath(zipPath);  // ZipFile keeps a reference to its path
  ZipFile zip(zipFilePath);
  char prefix[32];
  snprintf(prefix, sizeof(prefix), "dictionaries/%s/", folder);
  const size_t prefixLength = std::strlen(prefix);

  std::vector<PackFile> files;
  files.reserve(MAX_PACK_FILES);
  bool tooMany = false;
  bool unsafe = false;
  const bool listed = zip.enumerateFileEntries([&](std::string_view path, uint32_t crc, uint32_t) {
    if (path.size() <= prefixLength || path.compare(0, prefixLength, prefix) != 0) return;  // README, other folders
    std::string name(path.substr(prefixLength));
    if (name.back() == '/') return;  // the folder entry itself
    if (!safeFileName(name)) {
      unsafe = true;
      return;
    }
    if (files.size() >= MAX_PACK_FILES) {
      tooMany = true;
      return;
    }
    files.push_back({std::move(name), crc, 0});
  });
  if (!listed || files.empty() || tooMany || unsafe) {
    LOG_ERR("DICTDL", "Not a %s dictionary pack (listed=%d files=%u tooMany=%d unsafe=%d)", folder, listed,
            static_cast<unsigned>(files.size()), tooMany, unsafe);
    return Result::BadArchive;
  }

  uint64_t total = 0;
  char entryPath[96];
  for (auto& file : files) {
    snprintf(entryPath, sizeof(entryPath), "%s%s", prefix, file.name.c_str());
    if (!zip.getInflatedFileSize(entryPath, &file.size)) return Result::BadArchive;
    total += file.size;
  }

  char folderDir[32];
  dictLanguageDir(folder, folderDir, sizeof(folderDir));
  if (!Storage.ensureDirectoryExists(folderDir)) {
    LOG_ERR("DICTDL", "Cannot create %s", folderDir);
    return Result::WriteFailed;
  }

  recoverInterrupted(folder);

  // Stage every file; nothing installed is touched until all of them check out.
  uint64_t done = 0;
  char stagePath[128];
  for (size_t i = 0; i < files.size(); i++) {
    const PackFile& file = files[i];
    snprintf(entryPath, sizeof(entryPath), "%s%s", prefix, file.name.c_str());
    folderPath(folder, file.name.c_str(), NEW_SUFFIX, stagePath, sizeof(stagePath));
    HalFile out;
    if (!Storage.openFileForWrite("DICTDL", stagePath, out)) {
      removeStaged(folder, files, i);
      return Result::WriteFailed;
    }
    StagingSink sink(out, done, total, progress, ctx, cancel);
    const bool inflated = zip.readFileToStream(entryPath, sink, CHUNK_SIZE);
    const bool closed = out.close();
    if (sink.cancelled) {
      removeStaged(folder, files, i + 1);
      return Result::Cancelled;
    }
    if (!inflated || !closed) {
      // A sink that took every byte means the compressed data itself was bad.
      const bool cardFailed = sink.writeFailed || !closed;
      LOG_ERR("DICTDL", "Unpacking %s failed (%s)", file.name.c_str(), cardFailed ? "write" : "data");
      removeStaged(folder, files, i + 1);
      return cardFailed ? Result::WriteFailed : Result::Corrupt;
    }
    if (sink.crc != file.crc) {
      LOG_ERR("DICTDL", "CRC mismatch in %s (%08x != %08x)", file.name.c_str(), static_cast<unsigned>(sink.crc),
              static_cast<unsigned>(file.crc));
      removeStaged(folder, files, i + 1);
      return Result::Corrupt;
    }
  }

  // The marker waits like the files, and is moved in after them.
  char markerNewPath[64];
  folderPath(folder, MARKER_NAME, NEW_SUFFIX, markerNewPath, sizeof(markerNewPath));
  {
    char marker[MAX_ID_LEN + MAX_VERSION_LEN + 4];
    snprintf(marker, sizeof(marker), "%s %s\n", pack.id.c_str(), pack.version.c_str());
    if (!Storage.writeFile(markerNewPath, String(marker))) {
      LOG_ERR("DICTDL", "Cannot write %s", markerNewPath);
      Storage.remove(markerNewPath);
      removeStaged(folder, files, files.size());
      return Result::WriteFailed;
    }
  }

  // Swap: set the marker and each installed file aside as "<name>.matcha-old", move the new ones in,
  // and drop the old copies only once the new marker is in place. A failure on the way puts the old
  // files back. recoverInterrupted() reads the order of these steps from what a power loss leaves.
  for (const PackFile& file : files) removeFile(folder, file.name, OLD_SUFFIX);
  bool setAside[MAX_PACK_FILES] = {};  // files.size() <= MAX_PACK_FILES, checked when listing the zip
  bool movedIn[MAX_PACK_FILES] = {};
  const auto rollBack = [&] {
    // Stops where the card fails: recoverInterrupted() goes on from a state it knows.
    for (size_t i = 0; i < files.size(); i++) {
      if (movedIn[i] && !renameFile(folder, files[i].name, "", NEW_SUFFIX)) return;
    }
    for (size_t i = 0; i < files.size(); i++) {
      if (setAside[i] && !renameFile(folder, files[i].name, OLD_SUFFIX, "")) return;
    }
    if (!restoreMarker(folder)) return;
    Storage.remove(markerNewPath);
    removeStaged(folder, files, files.size());
  };
  removeFile(folder, MARKER_NAME, OLD_SUFFIX);
  bool swapped = !exists(folder, MARKER_NAME, "") || renameFile(folder, MARKER_NAME, "", OLD_SUFFIX);
  for (size_t i = 0; swapped && i < files.size(); i++) {
    if (!exists(folder, files[i].name, "")) continue;
    setAside[i] = swapped = renameFile(folder, files[i].name, "", OLD_SUFFIX);
  }
  // Files without an old version last: until then a power loss leaves nothing that cannot be told apart.
  for (const bool hadOld : {true, false}) {
    for (size_t i = 0; swapped && i < files.size(); i++) {
      if (setAside[i] == hadOld) movedIn[i] = swapped = renameFile(folder, files[i].name, NEW_SUFFIX, "");
    }
  }
  if (!swapped || !renameFile(folder, MARKER_NAME, NEW_SUFFIX, "")) {
    rollBack();
    return Result::WriteFailed;
  }
  for (size_t i = 0; i < files.size(); i++) {
    if (setAside[i]) removeFile(folder, files[i].name, OLD_SUFFIX);
  }
  removeFile(folder, MARKER_NAME, OLD_SUFFIX);
  LOG_INF("DICTDL", "Installed %s %s (%u files)", pack.id.c_str(), pack.version.c_str(),
          static_cast<unsigned>(files.size()));
  return Result::Ok;
}

}  // namespace dictinstall

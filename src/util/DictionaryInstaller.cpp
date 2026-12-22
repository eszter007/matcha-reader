#include "DictionaryInstaller.h"

#include <ArduinoJson.h>
#include <DictFolder.h>
#include <DirListing.h>
#include <HalStorage.h>
#include <Logging.h>
#include <ZipFile.h>

#include <cstdio>
#include <cstring>

namespace dictinstall {
namespace {

constexpr int MANIFEST_VERSION = 1;
constexpr size_t CHUNK_SIZE = 4096;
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
    folderPath(folder, files[i].name.c_str(), ".new", path, sizeof(path));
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

bool readMarker(const char* folder, Marker& out) {
  char path[64];
  folderPath(folder, MARKER_NAME, "", path, sizeof(path));
  char text[MAX_ID_LEN + MAX_VERSION_LEN + 4] = {};
  if (Storage.readFileToBuffer(path, text, sizeof(text)) == 0) return false;
  const char* space = std::strchr(text, ' ');
  if (!space) return false;
  const size_t idLength = static_cast<size_t>(space - text);
  if (idLength == 0 || idLength > MAX_ID_LEN) return false;
  std::memcpy(out.id, text, idLength);
  out.id[idLength] = '\0';
  size_t versionLength = std::strcspn(space + 1, " \r\n");
  if (versionLength == 0 || versionLength > MAX_VERSION_LEN) return false;
  std::memcpy(out.version, space + 1, versionLength);
  out.version[versionLength] = '\0';
  return true;
}

bool recoverInterrupted(const char* folder) {
  if (!knownFolder(folder)) return false;
  char path[96];  // folder, a name under 64 bytes and OLD_SUFFIX
  dictLanguageDir(folder, path, sizeof(path));
  auto dir = Storage.open(path);
  if (!dir || !dir.isDirectory()) return false;
  // Listed before anything is renamed: a rename changes the folder being read.
  std::vector<std::string> setAside;
  bool markerSetAside = false;
  for (auto entry = dir.openNextFile(); entry; entry = dir.openNextFile()) {
    if (entry.isDirectory()) continue;
    entry.getName(path, sizeof(path));
    const size_t length = std::strlen(path);
    constexpr size_t suffixLength = sizeof(OLD_SUFFIX) - 1;
    if (length <= suffixLength || std::strcmp(path + length - suffixLength, OLD_SUFFIX) != 0) continue;
    path[length - suffixLength] = '\0';
    if (std::strcmp(path, MARKER_NAME) == 0) {
      markerSetAside = true;
    } else {
      if (setAside.empty()) setAside.reserve(MAX_PACK_FILES);
      setAside.emplace_back(path);
    }
  }
  if (listingCutShort(dir)) {
    LOG_ERR("DICTDL", "Listing of %s cut short; not recovering", folder);
    return false;
  }
  dir.close();
  if (setAside.empty() && !markerSetAside) return false;

  // The marker is written last, so with one the new files are complete.
  Marker marker;
  const bool complete = readMarker(folder, marker);
  LOG_INF("DICTDL", "Interrupted install in %s: %s", folder, complete ? "removing old files" : "restoring old files");
  char oldPath[96];
  bool restored = true;
  for (const std::string& name : setAside) {
    folderPath(folder, name.c_str(), OLD_SUFFIX, oldPath, sizeof(oldPath));
    if (complete) {
      Storage.remove(oldPath);
      continue;
    }
    folderPath(folder, name.c_str(), ".new", path, sizeof(path));
    Storage.remove(path);
    folderPath(folder, name.c_str(), "", path, sizeof(path));
    Storage.remove(path);
    if (!Storage.rename(oldPath, path)) {
      LOG_ERR("DICTDL", "Cannot restore %s", path);
      restored = false;
    }
  }
  // The old marker goes back only over a complete old dictionary.
  if (markerSetAside && restored) {
    folderPath(folder, MARKER_NAME, OLD_SUFFIX, oldPath, sizeof(oldPath));
    if (complete) {
      Storage.remove(oldPath);
    } else {
      folderPath(folder, MARKER_NAME, "", path, sizeof(path));
      Storage.remove(path);  // a cut-off write may have left part of the new one
      Storage.rename(oldPath, path);
    }
  }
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
    folderPath(folder, file.name.c_str(), ".new", stagePath, sizeof(stagePath));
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

  // Swap: set each installed file aside as "<name>.matcha-old", move the new ones in, and drop the
  // old copies only once the marker is written. A failure on the way puts the old files back,
  // so the folder is never left with a mix of the two versions.
  char finalPath[128];
  char oldPath[128];
  char markerPath[64];
  char markerOldPath[64];
  folderPath(folder, MARKER_NAME, "", markerPath, sizeof(markerPath));
  folderPath(folder, MARKER_NAME, OLD_SUFFIX, markerOldPath, sizeof(markerOldPath));
  Storage.remove(markerOldPath);
  const bool hadMarker = Storage.exists(markerPath);
  // recoverInterrupted() takes a marker as proof of a finished install, so none may stay here.
  if (hadMarker && !Storage.rename(markerPath, markerOldPath)) {
    LOG_ERR("DICTDL", "Cannot set aside %s", markerPath);
    removeStaged(folder, files, files.size());
    return Result::WriteFailed;
  }
  bool setAside[MAX_PACK_FILES] = {};  // files.size() <= MAX_PACK_FILES, checked when listing the zip
  size_t movedIn = 0;
  const auto rollBack = [&] {
    bool restored = true;
    for (size_t i = 0; i < files.size(); i++) {
      folderPath(folder, files[i].name.c_str(), "", finalPath, sizeof(finalPath));
      folderPath(folder, files[i].name.c_str(), OLD_SUFFIX, oldPath, sizeof(oldPath));
      if (i < movedIn) Storage.remove(finalPath);
      if (setAside[i] && !Storage.rename(oldPath, finalPath)) {
        LOG_ERR("DICTDL", "Cannot restore %s", finalPath);
        restored = false;
      }
    }
    removeStaged(folder, files, files.size());
    Storage.remove(markerPath);  // a failed write may leave a partial marker
    if (hadMarker && restored) Storage.rename(markerOldPath, markerPath);
  };
  for (size_t i = 0; i < files.size(); i++) {
    folderPath(folder, files[i].name.c_str(), "", finalPath, sizeof(finalPath));
    folderPath(folder, files[i].name.c_str(), OLD_SUFFIX, oldPath, sizeof(oldPath));
    if (!Storage.exists(finalPath)) continue;
    Storage.remove(oldPath);
    if (!Storage.rename(finalPath, oldPath)) {
      LOG_ERR("DICTDL", "Cannot set aside %s", finalPath);
      rollBack();
      return Result::WriteFailed;
    }
    setAside[i] = true;
  }
  for (; movedIn < files.size(); movedIn++) {
    folderPath(folder, files[movedIn].name.c_str(), "", finalPath, sizeof(finalPath));
    folderPath(folder, files[movedIn].name.c_str(), ".new", stagePath, sizeof(stagePath));
    if (!Storage.rename(stagePath, finalPath)) {
      LOG_ERR("DICTDL", "Cannot rename %s", stagePath);
      rollBack();
      return Result::WriteFailed;
    }
  }

  char marker[MAX_ID_LEN + MAX_VERSION_LEN + 4];
  snprintf(marker, sizeof(marker), "%s %s\n", pack.id.c_str(), pack.version.c_str());
  if (!Storage.writeFile(markerPath, String(marker))) {
    LOG_ERR("DICTDL", "Cannot write %s", markerPath);
    rollBack();
    return Result::WriteFailed;
  }
  for (size_t i = 0; i < files.size(); i++) {
    if (!setAside[i]) continue;
    folderPath(folder, files[i].name.c_str(), OLD_SUFFIX, oldPath, sizeof(oldPath));
    Storage.remove(oldPath);
  }
  Storage.remove(markerOldPath);
  LOG_INF("DICTDL", "Installed %s %s (%u files)", pack.id.c_str(), pack.version.c_str(),
          static_cast<unsigned>(files.size()));
  return Result::Ok;
}

}  // namespace dictinstall

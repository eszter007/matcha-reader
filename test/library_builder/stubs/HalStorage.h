#pragma once

#include <strings.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

inline constexpr int O_WRONLY = 1, O_CREAT = 2, O_TRUNC = 4, O_APPEND = 8, O_RDWR = 16, O_AT_END = 32;

namespace fake {

struct Node {
  bool directory = false;
  uint32_t time = 1;
  std::vector<uint8_t> bytes;
};

inline std::map<std::string, std::shared_ptr<Node>> files;
inline int failRead = -1;
inline int failWrite = -1;
inline int shortWrite = -1;
inline int failTruncate = -1;
inline int failRename = -1;
inline int failAlloc = -1;
inline void (*onWrite)() = nullptr;  // runs before each write, like another task would
inline std::string failClosePath;
inline std::string failWritePath;
inline unsigned parses = 0;
inline unsigned reads = 0;
inline unsigned seeks = 0;
inline unsigned delays = 0;
inline std::map<std::string, unsigned> writesByPath;
inline std::map<std::string, unsigned> directoryEntriesByPath;
inline std::map<std::string, unsigned> directoryOpensByPath;
inline std::map<std::string, std::string> openPathAliases;
inline std::string cutListingPath;  // this folder's listing ends after its first entry, as when the heap runs out
inline std::string failRenameFrom;  // a rename of this path fails
inline std::string failOpenPath;    // this path is there but does not open, as when the heap runs out
inline bool ignoreCase = false;     // as FAT: a name matches in any letter case and keeps its own
inline bool failureTriggered = false;
inline std::map<std::string, std::vector<std::string>> extraDirectoryEntries;
// What sdTotalBytes()/sdUsedBytes() answer; usedBytesKnown false is a failed FAT scan.
inline uint64_t totalBytes = 0;
inline uint64_t usedBytes = 0;
inline bool usedBytesKnown = true;
// Sum of noteWritten() calls.
inline uint64_t notedWrites = 0;

inline bool fail(int& count) {
  if (count < 0) return false;
  if (count == 0) {
    count = -1;
    failureTriggered = true;
    return true;
  }
  --count;
  return false;
}

inline void reset() {
  files.clear();
  failRead = -1;
  failWrite = -1;
  shortWrite = -1;
  failTruncate = -1;
  failRename = -1;
  failAlloc = -1;
  onWrite = nullptr;
  failClosePath.clear();
  failWritePath.clear();
  parses = 0;
  reads = 0;
  seeks = 0;
  delays = 0;
  writesByPath.clear();
  directoryEntriesByPath.clear();
  directoryOpensByPath.clear();
  openPathAliases.clear();
  cutListingPath.clear();
  failRenameFrom.clear();
  failOpenPath.clear();
  ignoreCase = false;
  failureTriggered = false;
  extraDirectoryEntries.clear();
  totalBytes = 0;
  usedBytes = 0;
  usedBytesKnown = true;
  notedWrites = 0;
}

inline void resetIoCounters() {
  reads = 0;
  seeks = 0;
  delays = 0;
}

// The spelling `path` is stored under; unknown parts stay as given.
inline std::string storedName(const std::string& path) {
  if (!ignoreCase || path.empty() || files.count(path)) return path;
  const size_t slash = path.find_last_of('/');
  if (slash == std::string::npos) return path;
  const std::string wanted = storedName(path.substr(0, slash)) + path.substr(slash);
  for (const auto& [name, node] : files) {
    if (strcasecmp(name.c_str(), wanted.c_str()) == 0) return name;
  }
  return wanted;
}

inline void add(const std::string& path, const std::string& bytes = "book", const uint32_t time = 1) {
  auto node = std::make_shared<Node>();
  node->time = time;
  node->bytes.assign(bytes.begin(), bytes.end());
  files[path] = node;
  std::string parent = path.substr(0, path.find_last_of('/'));
  if (parent.empty()) parent = "/";
  if (!files.count(parent)) {
    add(parent, "");
    files[parent]->directory = true;
  }
}

inline void duplicateDirectoryEntry(const std::string& path) {
  std::string parent = path.substr(0, path.find_last_of('/'));
  if (parent.empty()) parent = "/";
  extraDirectoryEntries[parent].push_back(path);
}

}  // namespace fake

class HalFile {
 public:
  std::shared_ptr<fake::Node> node;
  std::string path;
  size_t pos = 0;
  bool cut = false;
  bool listingFailed() const { return cut; }

  explicit operator bool() const { return bool(node); }
  bool isOpen() const { return bool(node); }
  bool close() {
    const bool failed = !fake::failClosePath.empty() && path == fake::failClosePath;
    if (failed) {
      fake::failClosePath.clear();
      fake::failureTriggered = true;
    }
    node.reset();
    return !failed;
  }
  bool isDirectory() const { return node && node->directory; }
  void rewindDirectory() { pos = 0; }
  HalFile openNextFile() {
    std::vector<std::string> children;
    for (const auto& [name, value] : fake::files) {
      std::string parent = name.substr(0, name.find_last_of('/'));
      if (parent.empty()) parent = "/";
      if (name != path && parent == path) children.push_back(name);
    }
    const auto extras = fake::extraDirectoryEntries.find(path);
    if (extras != fake::extraDirectoryEntries.end()) {
      children.insert(children.end(), extras->second.begin(), extras->second.end());
    }
    if (pos >= children.size()) return {};
    if (pos >= 1 && path == fake::cutListingPath) {
      cut = true;
      return {};
    }
    HalFile file;
    file.path = children[pos++];
    file.node = fake::files[file.path];
    fake::directoryEntriesByPath[file.path]++;
    return file;
  }
  size_t getName(char* out, const size_t size) {
    const std::string name = path.substr(path.find_last_of('/') + 1);
    if (size > 0) {
      std::strncpy(out, name.c_str(), size);
      out[size - 1] = '\0';
    }
    return name.size();
  }
  uint32_t modificationTime() const { return node ? node->time : 0; }
  uint64_t fileSize64() const { return node ? node->bytes.size() : 0; }
  // Bytes left from the cursor. This fork's readString() uses it to reject a length that runs
  // past the end of the file, so the stub has to answer it too.
  int available() const {
    if (!node) return 0;
    return pos >= node->bytes.size() ? 0 : static_cast<int>(node->bytes.size() - pos);
  }
  size_t fileSize() const { return static_cast<size_t>(fileSize64()); }
  size_t position() const { return pos; }
  bool seekSet(const size_t offset) {
    fake::seeks++;
    if (!node || (!node->directory && offset > node->bytes.size())) {
      return false;
    }
    pos = offset;
    return true;
  }
  bool seek(const size_t offset) { return seekSet(offset); }
  bool seekCur(const size_t offset) { return seek(pos + offset); }
  size_t size() const { return fileSize(); }
  void flush() {}
  bool truncate(const size_t size) {
    if (!node || fake::fail(fake::failTruncate) || size > node->bytes.size()) return false;
    node->bytes.resize(size);
    pos = std::min(pos, size);
    return true;
  }
  int read(void* out, size_t size) {
    fake::reads++;
    if (size == 0) return 0;
    if (!node || fake::fail(fake::failRead)) return -1;
    size = std::min(size, node->bytes.size() - std::min(pos, node->bytes.size()));
    std::memcpy(out, node->bytes.data() + std::min(pos, node->bytes.size()), size);
    pos += size;
    return static_cast<int>(size);
  }
  size_t write(const uint8_t* data, size_t size) {
    if (size == 0) return 0;
    fake::writesByPath[path]++;
    if (fake::onWrite) fake::onWrite();
    if (!fake::failWritePath.empty() && path == fake::failWritePath) {
      fake::failWritePath.clear();
      fake::failureTriggered = true;
      return 0;
    }
    if (!node || fake::fail(fake::failWrite)) return 0;
    if (fake::shortWrite >= 0) {
      size = std::min(size, static_cast<size_t>(fake::shortWrite));
      fake::shortWrite = -1;
    }
    node->bytes.resize(std::max(node->bytes.size(), pos + size));
    std::memcpy(node->bytes.data() + pos, data, size);
    pos += size;
    return size;
  }
  size_t write(const void* data, const size_t size) { return write(static_cast<const uint8_t*>(data), size); }
};

class HalStorage {
 public:
  static HalStorage& getInstance() {
    static HalStorage storage;
    return storage;
  }

  bool exists(const char* path) const { return fake::files.count(fake::storedName(path)) != 0; }
  uint64_t sdTotalBytes() const { return fake::totalBytes; }
  bool sdUsedBytes(uint64_t& used) const {
    used = fake::usedBytesKnown ? fake::usedBytes : 0;
    return fake::usedBytesKnown;
  }
  void noteWritten(const uint64_t bytes) { fake::notedWrites += bytes; }
  bool mkdir(const char* path) {
    if (!exists(path)) fake::add(fake::storedName(path), "");
    fake::files[fake::storedName(path)]->directory = true;
    return true;
  }
  HalFile open(const char* path) {
    HalFile file;
    if (path == fake::failOpenPath) return file;
    const auto alias = fake::openPathAliases.find(path);
    const auto found = fake::files.find(alias == fake::openPathAliases.end() ? fake::storedName(path) : alias->second);
    if (found != fake::files.end()) {
      file.node = found->second;
      file.path = found->first;
      if (file.isDirectory()) fake::directoryOpensByPath[path]++;
    }
    return file;
  }
  HalFile open(const char* path, const int flags) {
    if (!exists(path) && (flags & O_CREAT)) fake::add(path, "");
    auto file = open(path);
    if (file && (flags & O_TRUNC)) file.node->bytes.clear();
    if (file && (flags & (O_APPEND | O_AT_END))) file.pos = file.node->bytes.size();
    return file;
  }
  bool openFileForRead(const char* module, const std::string& path, HalFile& file) {
    return openFileForRead(module, path.c_str(), file);
  }
  bool openFileForRead(const char*, const char* path, HalFile& file) {
    file = open(path);
    return bool(file);
  }
  bool openFileForWrite(const char*, const char* path, HalFile& file) {
    fake::add(fake::storedName(path), "");
    file = open(path);
    return true;
  }
  bool openFileForWrite(const char* module, const std::string& path, HalFile& file) {
    return openFileForWrite(module, path.c_str(), file);
  }
  bool remove(const char* path) { return fake::files.erase(fake::storedName(path)) != 0; }
  bool removeDir(const char* path) {
    const std::string prefix = std::string(path) + "/";
    std::erase_if(fake::files, [&](const auto& file) { return file.first.starts_with(prefix); });
    return remove(path);
  }
  bool rmdir(const char* path) {
    const auto next = fake::files.upper_bound(path);
    if (next != fake::files.end() && next->first.starts_with(std::string(path) + "/")) return false;
    return remove(path);
  }
  bool rename(const char* fromPath, const char* toPath) {
    if (fromPath == fake::failRenameFrom || fake::fail(fake::failRename) || !exists(fromPath) || exists(toPath))
      return false;
    const std::string from = fake::storedName(fromPath);
    const std::string to = fake::storedName(toPath);
    std::vector<std::pair<std::string, std::shared_ptr<fake::Node>>> moved;
    moved.reserve(fake::files.size());
    const std::string prefix = from + "/";
    for (auto it = fake::files.begin(); it != fake::files.end();) {
      if (it->first == from || it->first.starts_with(prefix)) {
        moved.emplace_back(to + it->first.substr(from.size()), it->second);
        it = fake::files.erase(it);
      } else
        ++it;
    }
    for (auto& [path, node] : moved) fake::files[path] = std::move(node);
    return true;
  }
  // Reads "<path>.bak" when `path` is missing, as SDCardManager does.
  size_t readFileToBuffer(const char* path, char* buffer, const size_t bufferSize) {
    HalFile file = open(exists(path) ? path : (std::string(path) + ".bak").c_str());
    const int size = file ? file.read(buffer, bufferSize - 1) : 0;
    buffer[std::max(size, 0)] = '\0';
    return static_cast<size_t>(std::max(size, 0));
  }
  // The same steps as SDCardManager.
  bool recoverWrittenFile(const char* path) {
    const std::string backup = std::string(path) + ".bak";
    if (!exists(backup.c_str())) return true;
    return exists(path) ? remove(backup.c_str()) : rename(backup.c_str(), path);
  }
  bool replaceFile(const char* tmpPath, const char* path) {
    if (!recoverWrittenFile(path)) return false;
    const std::string backup = std::string(path) + ".bak";
    const bool previous = exists(path);
    if (previous && !rename(path, backup.c_str())) return false;
    if (!rename(tmpPath, path)) {
      if (previous) recoverWrittenFile(path);
      return false;
    }
    if (previous && !remove(backup.c_str())) {
      if (remove(path)) rename(backup.c_str(), path);
      return false;
    }
    return true;
  }
};

#define Storage HalStorage::getInstance()

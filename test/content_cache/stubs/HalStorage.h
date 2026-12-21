#pragma once

// In-memory SD card for content_cache, chapter_html and footnote_text: files and folders by full path.
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace fake {
struct Node {
  bool directory = false;
  uint32_t modified = 1;
  std::vector<uint8_t> bytes;
};
inline std::map<std::string, std::shared_ptr<Node>> nodes;
inline bool failReads = false;
inline bool failReadOpens = false;
inline std::string unreadable;  // reads of this file fail
inline std::string unopenable;  // this file does not open for reading
inline std::string failRemove;
inline bool failRename = false;
// What a failed rename leaves under the new name.
enum class RenameLeaves { Nothing, EmptyFile, SharedData, OnlyNewName };
inline RenameLeaves renameLeaves = RenameLeaves::Nothing;
inline int failOpens = 0;         // this many openFileForWrite() calls fail
inline int failCloses = 0;        // this many close() calls on a written file fail
inline int listingCutAfter = -1;  // listings end early after this many entries, as when the heap runs out
inline void reset() {
  nodes.clear();
  failReads = false;
  failReadOpens = false;
  unreadable.clear();
  unopenable.clear();
  failRemove.clear();
  failRename = false;
  renameLeaves = RenameLeaves::Nothing;
  failOpens = 0;
  failCloses = 0;
  listingCutAfter = -1;
}
inline void addDir(const std::string& path) {
  auto n = std::make_shared<Node>();
  n->directory = true;
  nodes[path] = n;
}
inline void addFile(const std::string& path, const std::string& bytes) {
  auto n = std::make_shared<Node>();
  n->bytes.assign(bytes.begin(), bytes.end());
  nodes[path] = n;
}
inline bool has(const std::string& path) { return nodes.count(path) != 0; }
}  // namespace fake

class HalFile {
 public:
  HalFile() = default;
  HalFile(std::string path, std::shared_ptr<fake::Node> node) : path(std::move(path)), node(std::move(node)) {}
  explicit operator bool() const { return node != nullptr; }
  bool isOpen() const { return node != nullptr; }
  bool isDirectory() const { return node && node->directory; }
  bool close() {
    node.reset();
    return !std::exchange(written, false) || fake::failCloses == 0 || fake::failCloses-- == 0;
  }
  size_t size() const { return node ? node->bytes.size() : 0; }
  size_t getName(char* name, size_t len) {
    const std::string base = path.substr(path.rfind('/') + 1);
    std::snprintf(name, len, "%s", base.c_str());
    return base.size();
  }
  uint64_t fileSize64() const { return node ? node->bytes.size() : 0; }
  uint32_t modifiedStamp() const { return node ? node->modified : 0; }
  bool seek64(uint64_t pos) {
    if (!node || pos > node->bytes.size()) return false;
    at = pos;
    return true;
  }
  int available() const { return node ? static_cast<int>(node->bytes.size() - at) : 0; }
  int read(void* buf, size_t count) {
    if (!node || fake::failReads || (!fake::unreadable.empty() && path == fake::unreadable)) return -1;
    const size_t n = std::min<size_t>(count, node->bytes.size() - at);
    std::memcpy(buf, node->bytes.data() + at, n);
    at += n;
    return static_cast<int>(n);
  }
  size_t write(const void* buf, size_t count) {
    if (!node) return 0;
    const auto* b = static_cast<const uint8_t*>(buf);
    node->bytes.insert(node->bytes.end(), b, b + count);
    written = true;
    return count;
  }
  HalFile openNextFile() {
    const std::string prefix = path + "/";
    for (auto it = fake::nodes.upper_bound(lastChild.empty() ? prefix : lastChild); it != fake::nodes.end(); ++it) {
      if (it->first.rfind(prefix, 0) != 0) break;
      if (it->first.find('/', prefix.size()) != std::string::npos) continue;  // grandchild
      if (fake::listingCutAfter >= 0 && listed >= fake::listingCutAfter) {
        cut = true;
        return HalFile();
      }
      listed++;
      lastChild = it->first;
      return HalFile(it->first, it->second);
    }
    return HalFile();
  }
  bool listingFailed() const { return cut; }

 private:
  std::string path;
  std::shared_ptr<fake::Node> node;
  uint64_t at = 0;
  bool written = false;
  std::string lastChild;
  int listed = 0;
  bool cut = false;
};

class HalStorage {
 public:
  bool exists(const char* path) { return fake::has(path); }
  HalFile open(const char* path) { return fake::has(path) ? HalFile(path, fake::nodes[path]) : HalFile(); }
  bool openFileForRead(const char*, const std::string& path, HalFile& out) {
    if (fake::failReadOpens || path == fake::unopenable || !fake::has(path) || fake::nodes[path]->directory)
      return false;
    out = HalFile(path, fake::nodes[path]);
    return true;
  }
  bool openFileForWrite(const char*, const std::string& path, HalFile& out) {
    if (fake::failOpens > 0 && fake::failOpens-- > 0) return false;
    fake::addFile(path, "");
    out = HalFile(path, fake::nodes[path]);
    return true;
  }
  bool mkdir(const char* path) {
    if (!fake::has(path)) fake::addDir(path);
    return true;
  }
  bool rename(const char* from, const char* to) {
    if (!fake::has(from) || fake::has(to)) return false;
    if (fake::failRename) {
      if (fake::renameLeaves == fake::RenameLeaves::EmptyFile) fake::addFile(to, "");
      if (fake::renameLeaves == fake::RenameLeaves::SharedData) fake::nodes[to] = fake::nodes[from];
      if (fake::renameLeaves == fake::RenameLeaves::OnlyNewName) {
        fake::nodes[to] = fake::nodes[from];
        fake::nodes.erase(from);
      }
      return false;
    }
    fake::nodes[to] = fake::nodes[from];
    return fake::nodes.erase(from) != 0;
  }
  bool remove(const char* path) { return fake::nodes.erase(path) != 0; }
  bool removeDir(const char* path) {
    if (fake::failRemove == path) return false;
    const std::string prefix = std::string(path) + "/";
    for (auto it = fake::nodes.begin(); it != fake::nodes.end();) {
      it = it->first.rfind(prefix, 0) == 0 ? fake::nodes.erase(it) : std::next(it);
    }
    return fake::nodes.erase(path) != 0;
  }
};

inline HalStorage Storage;

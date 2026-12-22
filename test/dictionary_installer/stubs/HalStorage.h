#pragma once

// Card-backed storage for the installer test: paths map onto a temporary directory, so the
// installer's renames and removals act on real files. Failures can be injected per operation.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <stdexcept>
#include <string>
#include <vector>

class String {
 public:
  String(const char* text) : text(text) {}
  const char* c_str() const { return text.c_str(); }
  size_t length() const { return text.size(); }

 private:
  std::string text;
};

class Print {
 public:
  virtual ~Print() = default;
  virtual size_t write(uint8_t data) = 0;
  virtual size_t write(const uint8_t* data, size_t size) {
    size_t written = 0;
    while (written < size && write(data[written]) == 1) written++;
    return written;
  }
};

namespace fakesd {
inline std::filesystem::path root;
// Fail the Nth write call (counted from 1) across all files; 0 = never.
inline int failWriteAt = 0;
inline int writeCalls = 0;
// Fail the Nth rename; 0 = never.
inline int failRenameAt = 0;
inline int failRenameAgainAt = 0;
inline int renameCalls = 0;
// The Nth change of a file on the card (rename, removal, marker write) does not happen and throws,
// like a power loss; 0 = never.
inline int powerLossAt = 0;
inline int changes = 0;
struct PowerLoss : std::runtime_error {
  PowerLoss() : std::runtime_error("power loss") {}
};
inline void change() {
  if (++changes == powerLossAt) throw PowerLoss();
}
// Every rename from the Nth on fails; 0 = never.
inline int failRenamesFrom = 0;
// A listing ends with a card error after this many entries; -1 = never.
inline int listErrorAfter = -1;
// This path exists but cannot be opened.
inline std::string unreadable;
inline std::string real(const std::string& path) { return (root / path.substr(path[0] == '/' ? 1 : 0)).string(); }
inline void reset(const std::filesystem::path& base) {
  root = base;
  failWriteAt = writeCalls = failRenameAt = renameCalls = powerLossAt = changes = 0;
  failRenamesFrom = failRenameAgainAt = 0;
  listErrorAfter = -1;
  unreadable.clear();
}
}  // namespace fakesd

class HalFile : public Print {
  friend class HalStorage;

 public:
  ~HalFile() override { close(); }
  size_t size() { return fileSize(); }
  size_t fileSize() {
    if (!fp) return 0;
    const long at = std::ftell(fp);
    std::fseek(fp, 0, SEEK_END);
    const long end = std::ftell(fp);
    std::fseek(fp, at, SEEK_SET);
    return static_cast<size_t>(end);
  }
  int available() { return fp ? static_cast<int>(fileSize() - static_cast<size_t>(std::ftell(fp))) : 0; }
  bool seek(size_t offset) { return fp && std::fseek(fp, static_cast<long>(offset), SEEK_SET) == 0; }
  bool seekSet(size_t offset) { return seek(offset); }
  bool seekCur(int64_t offset) { return fp && std::fseek(fp, static_cast<long>(offset), SEEK_CUR) == 0; }
  int read(void* dst, size_t len) { return fp ? static_cast<int>(std::fread(dst, 1, len, fp)) : -1; }
  size_t write(uint8_t b) override { return write(&b, 1); }
  size_t write(const uint8_t* data, size_t len) override {
    if (!fp) return 0;
    if (++fakesd::writeCalls == fakesd::failWriteAt) return 0;
    return std::fwrite(data, 1, len, fp);
  }
  bool close() {
    if (fp) std::fclose(fp);
    fp = nullptr;
    isDir = false;
    return true;
  }
  bool isOpen() const { return fp != nullptr; }
  explicit operator bool() const { return isOpen() || isDir; }

  HalFile() = default;
  HalFile(HalFile&& other) noexcept
      : fp(other.fp), isDir(other.isDir), name(std::move(other.name)), entries(std::move(other.entries)) {
    other.fp = nullptr;
  }
  HalFile& operator=(HalFile&& other) noexcept {
    std::swap(fp, other.fp);
    isDir = other.isDir;
    name = std::move(other.name);
    entries = std::move(other.entries);
    return *this;
  }
  bool isDirectory() const { return isDir; }
  size_t getName(char* out, size_t size) const {
    std::snprintf(out, size, "%s", name.c_str());
    return std::strlen(out);
  }
  HalFile openNextFile() {
    if (entries.empty()) return {};
    if (listed++ == fakesd::listErrorAfter) {
      cut = true;
      return {};
    }
    HalFile next = openPath(entries.back());
    entries.pop_back();
    return next;
  }
  bool listingReadError() const { return cut; }
  static HalFile openPath(const std::filesystem::path& path) {
    HalFile file;
    file.name = path.filename().string();
    file.isDir = std::filesystem::is_directory(path);
    if (file.isDir) {
      for (const auto& entry : std::filesystem::directory_iterator(path)) file.entries.push_back(entry.path());
    } else {
      file.fp = std::fopen(path.string().c_str(), "rb");
    }
    return file;
  }

 private:
  FILE* fp = nullptr;
  bool isDir = false;
  std::string name;
  std::vector<std::filesystem::path> entries;
  int listed = 0;
  bool cut = false;
};

class HalStorage {
 public:
  static HalStorage& getInstance() {
    static HalStorage instance;
    return instance;
  }
  bool openFileForRead(const char*, const std::string& path, HalFile& file) {
    file.close();
    if (path == fakesd::unreadable) return false;
    file.fp = std::fopen(fakesd::real(path).c_str(), "rb");
    return file.fp != nullptr;
  }
  bool openFileForWrite(const char*, const char* path, HalFile& file) {
    file.close();
    file.fp = std::fopen(fakesd::real(path).c_str(), "wb");
    return file.fp != nullptr;
  }
  HalFile open(const char* path) { return HalFile::openPath(fakesd::real(path)); }
  bool exists(const char* path) { return std::filesystem::exists(fakesd::real(path)); }
  bool remove(const char* path) {
    if (exists(path)) fakesd::change();
    std::error_code error;
    return std::filesystem::remove(fakesd::real(path), error);
  }
  bool rename(const char* from, const char* to) {
    if (++fakesd::renameCalls == fakesd::failRenameAt) return false;
    if (fakesd::renameCalls == fakesd::failRenameAgainAt) return false;
    if (fakesd::failRenamesFrom && fakesd::renameCalls >= fakesd::failRenamesFrom) return false;
    if (exists(to)) return false;  // as on the card
    fakesd::change();
    std::error_code error;
    std::filesystem::rename(fakesd::real(from), fakesd::real(to), error);
    return !error;
  }
  bool ensureDirectoryExists(const char* path) {
    std::error_code error;
    std::filesystem::create_directories(fakesd::real(path), error);
    return !error;
  }
  size_t readFileToBuffer(const char* path, char* buffer, size_t bufferSize, size_t = 0) {
    FILE* fp = std::fopen(fakesd::real(path).c_str(), "rb");
    if (!fp || bufferSize == 0 || path == fakesd::unreadable) return 0;
    const size_t n = std::fread(buffer, 1, bufferSize - 1, fp);
    std::fclose(fp);
    buffer[n] = '\0';
    return n;
  }
  bool writeFile(const char* path, const String& content) {
    FILE* fp = std::fopen(fakesd::real(path).c_str(), "wb");
    try {
      fakesd::change();
    } catch (...) {  // the file is there, but empty
      std::fclose(fp);
      throw;
    }
    if (!fp) return false;
    const bool ok = std::fwrite(content.c_str(), 1, content.length(), fp) == content.length();
    std::fclose(fp);
    return ok;
  }
};

#define Storage HalStorage::getInstance()

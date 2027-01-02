#pragma once

// Host stand-in for lib/hal/HalStorage.h, backed by real files. Paths are used as given, or under
// testRoot() when a test sets it. Includes the test's Arduino.h (ESP, millis) when one is on the
// include path, because code under test expects it through HalStorage.h.

#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <string>
#include <string_view>
#include <utility>

#if __has_include(<Arduino.h>)
#include <Arduino.h>
#endif
// A HalFile is a Print, as in the firmware, in the tests that have a Print.h.
#if __has_include(<Print.h>)
#include <Print.h>
#define HAL_FILE_BASE : public Print
#else
#define HAL_FILE_BASE
#endif

// Prefix for every path. ctest runs each test as its own process, so a test that writes relative
// paths points this at a folder of its own.
inline std::string& testRoot() {
  static std::string root;
  return root;
}
inline std::string testRootPath(const char* path) { return testRoot() + path; }

// Failures a test can inject.
namespace HalFileTest {
inline bool failNextWrite = false;
inline bool failNextClose = false;
inline bool failNextReplace = false;
inline bool failNextWriteOpen = false;   // leaves an empty file, as an open that ran out of memory can
inline std::string onlyFor;              // failNextWrite, failNextClose and failNextWriteOpen wait for a path ending so
inline bool emptyOnFailedClose = false;  // the failed close also loses what was written
inline int nextWriteTakes = -1;          // the next write stops after this many bytes; -1: never
inline int readsUntilFailure = -1;       // -1: never
inline int reads = 0;                    // HalFile::read() calls so far
inline int seeksUntilFailure = -1;
inline bool keepFailing = false;   // after the first failure too
inline int failures = 0;           // reads and seeks that failed
inline int closesWithoutOpen = 0;  // close() on a file that never opened, an assert in the firmware
inline void reset() {
  failNextWrite = failNextClose = failNextReplace = failNextWriteOpen = emptyOnFailedClose = false;
  onlyFor.clear();
  nextWriteTakes = -1;
  readsUntilFailure = seeksUntilFailure = -1;
  keepFailing = false;
  failures = closesWithoutOpen = 0;
}
inline bool fails(int& callsLeft) {
  if (callsLeft < 0) return false;
  if (callsLeft > 0) {
    callsLeft--;
    return false;
  }
  failures++;
  if (!keepFailing) callsLeft = -1;
  return true;
}
}  // namespace HalFileTest

class HalFile HAL_FILE_BASE {
 public:
  HalFile() = default;
  explicit HalFile(std::FILE* file) : file_(file), opened_(file != nullptr) {}
  HalFile(DIR* dir, std::string path) : dir_(dir), dirPath_(std::move(path)), opened_(true) {}
  HalFile(HalFile&& other) noexcept { *this = std::move(other); }
  HalFile& operator=(HalFile&& other) noexcept {
    release();
    file_ = std::exchange(other.file_, nullptr);
    dir_ = std::exchange(other.dir_, nullptr);
    dirPath_ = std::move(other.dirPath_);
    failing_ = other.failing_;
    opened_ = std::exchange(other.opened_, false);
    return *this;
  }
  HalFile(const HalFile&) = delete;
  HalFile& operator=(const HalFile&) = delete;
  ~HalFile() { release(); }

  bool open(const char* path, const char* mode) {
    attach(std::fopen(path, mode));
    failing_ = std::string_view(path).ends_with(HalFileTest::onlyFor);
    return file_ != nullptr;
  }
  void attach(std::FILE* file) {
    release();
    file_ = file;
    opened_ = opened_ || file;
  }

  int read(void* buffer, size_t count) {
    HalFileTest::reads++;
    if (HalFileTest::fails(HalFileTest::readsUntilFailure)) return 0;
    return file_ ? static_cast<int>(std::fread(buffer, 1, count, file_)) : -1;
  }
  int read() { return file_ ? std::fgetc(file_) : -1; }
  size_t write(const void* buffer, size_t count) {
    if (HalFileTest::failNextWrite && failing_) {
      HalFileTest::failNextWrite = false;
      return 0;
    }
    if (HalFileTest::nextWriteTakes >= 0) {
      count = std::min(count, static_cast<size_t>(std::exchange(HalFileTest::nextWriteTakes, -1)));
    }
    return file_ ? std::fwrite(buffer, 1, count, file_) : 0;
  }
  size_t write(const uint8_t* buffer, size_t count) { return write(static_cast<const void*>(buffer), count); }
  size_t write(uint8_t byte) { return write(&byte, 1); }
  bool flush() { return file_ && std::fflush(file_) == 0; }
  bool truncate(uint64_t size) {
    return file_ && std::fflush(file_) == 0 && ftruncate(fileno(file_), static_cast<off_t>(size)) == 0;
  }

  bool seek(size_t offset) {
    if (HalFileTest::fails(HalFileTest::seeksUntilFailure)) return false;
    return file_ && std::fseek(file_, static_cast<long>(offset), SEEK_SET) == 0;
  }
  bool seekSet(size_t offset) { return seek(offset); }
  bool seek64(uint64_t offset) { return seek(static_cast<size_t>(offset)); }
  bool seekCur(int64_t offset) { return file_ && std::fseek(file_, static_cast<long>(offset), SEEK_CUR) == 0; }
  size_t position() const { return file_ ? static_cast<size_t>(std::ftell(file_)) : 0; }
  size_t size() const {
    if (!file_) return 0;
    const long offset = std::ftell(file_);
    std::fseek(file_, 0, SEEK_END);
    const long end = std::ftell(file_);
    std::fseek(file_, offset, SEEK_SET);
    return end > 0 ? static_cast<size_t>(end) : 0;
  }
  size_t fileSize() const { return size(); }
  uint64_t fileSize64() const { return size(); }
  uint32_t modificationTime() const { return 0; }
  int available() const {
    const size_t total = size();
    const size_t pos = position();
    return (file_ && pos < total) ? static_cast<int>(total - pos) : 0;
  }

  bool close() {
    if (!opened_) HalFileTest::closesWithoutOpen++;
    return release();
  }
  bool isOpen() const { return file_ != nullptr; }
  explicit operator bool() const { return file_ || dir_; }

  bool isDirectory() const { return dir_ != nullptr; }
  void rewindDirectory() {
    if (dir_) rewinddir(dir_);
  }
  // Only for an entry from openNextFile().
  size_t getName(char* name, const size_t size) const {
    return static_cast<size_t>(std::snprintf(name, size, "%s", dirPath_.substr(dirPath_.rfind('/') + 1).c_str()));
  }
  // The next entry of a folder from HalStorage::open(): files open for reading, folders as folders.
  HalFile openNextFile() {
    if (!dir_) return HalFile();
    for (const dirent* entry = readdir(dir_); entry; entry = readdir(dir_)) {
      const std::string name = entry->d_name;
      if (name == "." || name == "..") continue;
      const std::string full = dirPath_ + "/" + name;
      if (DIR* sub = opendir(full.c_str())) return HalFile(sub, full);
      if (std::FILE* file = std::fopen(full.c_str(), "rb")) {
        HalFile opened(file);
        opened.dirPath_ = full;
        return opened;
      }
    }
    return HalFile();
  }

 private:
  bool release() {
    if (dir_) closedir(dir_);
    dir_ = nullptr;
    if (!file_) return true;
    const bool fail = HalFileTest::failNextClose && failing_;
    if (fail && HalFileTest::emptyOnFailedClose) truncate(0);
    const bool ok = std::fclose(file_) == 0;
    file_ = nullptr;
    if (fail) {
      HalFileTest::failNextClose = false;
      return false;
    }
    return ok;
  }

  std::FILE* file_ = nullptr;
  DIR* dir_ = nullptr;
  std::string dirPath_;
  bool failing_ = true;  // the path ends with HalFileTest::onlyFor
  bool opened_ = false;
};

class HalStorage {
 public:
  static HalStorage& getInstance() {
    static HalStorage instance;
    return instance;
  }

  int readOpens = 0;

  bool openFileForRead(const char*, const char* path, HalFile& file) {
    readOpens++;
    return openFile(path, "rb", file);
  }
  bool openFileForRead(const char* module, const std::string& path, HalFile& file) {
    return openFileForRead(module, path.c_str(), file);
  }
  bool openFileForWrite(const char*, const char* path, HalFile& file) {
    if (HalFileTest::failNextWriteOpen && std::string_view(path).ends_with(HalFileTest::onlyFor)) {
      HalFileTest::failNextWriteOpen = false;
      openFile(path, "w+b", file);
      file = HalFile();
      return false;
    }
    return openFile(path, "w+b", file);
  }
  bool openFileForWrite(const char* module, const std::string& path, HalFile& file) {
    return openFileForWrite(module, path.c_str(), file);
  }
  bool openFileForAppend(const char*, const char* path, HalFile& file) { return openFile(path, "ab", file); }
  HalFile open(const char* path) {
    const std::string full = testRootPath(path);
    if (DIR* dir = opendir(full.c_str())) return HalFile(dir, full);
    if (std::FILE* file = std::fopen(full.c_str(), "rb")) return HalFile(file);
    return HalFile();
  }

  bool exists(const char* path) {
    struct stat info{};
    return stat(testRootPath(path).c_str(), &info) == 0;
  }
  // As SdFat: false when the folder exists already.
  bool mkdir(const char* path, bool = true) {
    std::error_code error;
    return std::filesystem::create_directories(testRootPath(path), error) && !error;
  }
  bool remove(const char* path) { return std::remove(testRootPath(path).c_str()) == 0; }
  bool remove(const std::string& path) { return remove(path.c_str()); }
  bool removeDir(const char* path) {
    std::error_code error;
    return std::filesystem::remove_all(testRootPath(path), error) > 0 && !error;
  }
  bool rename(const char* from, const char* to) {
    return std::rename(testRootPath(from).c_str(), testRootPath(to).c_str()) == 0;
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
    if (HalFileTest::failNextReplace || !rename(tmpPath, path)) {
      HalFileTest::failNextReplace = false;
      if (previous) recoverWrittenFile(path);
      return false;
    }
    if (previous && !remove(backup.c_str())) {
      if (remove(path)) rename(backup.c_str(), path);
      return false;
    }
    return true;
  }

 private:
  // Opens `path` with no allocation when there is no root, for tests that count allocations.
  static bool openFile(const char* path, const char* mode, HalFile& file) {
    if (testRoot().empty()) return file.open(path, mode);
    return file.open(testRootPath(path).c_str(), mode);
  }
};

#define Storage HalStorage::getInstance()

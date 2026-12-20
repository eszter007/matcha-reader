#pragma once

#include <HalStorage.h>

#include <cstdint>
#include <string>

// One chapter's HTML, unpacked from the book into <cache>/html/<spine>.html. No reader setting
// changes it, so every layout in both reading directions shares it. The chapter is written to a temp
// file and renamed once complete. If the rename fails, the temp file is parsed instead and removed
// with this object, unless an SD error left both names on the same data.
// Keep it alive until the parser has closed the file.
class ChapterHtml {
 public:
  // Writes the whole chapter to `out`. False on any failure, a short write included.
  using UnpackFn = bool (*)(const void* ctx, HalFile& out);

  static std::string cachedPath(const std::string& cachePath, int spineIndex);

  ChapterHtml() = default;
  ~ChapterHtml();
  ChapterHtml(const ChapterHtml&) = delete;
  ChapterHtml& operator=(const ChapterHtml&) = delete;
  // Into an object that holds no file yet.
  ChapterHtml& operator=(ChapterHtml&& other) noexcept;

  // Uses the cached file, or calls `unpack` (up to three times) to make it. `module` tags the log lines.
  bool open(const char* module, const std::string& cachePath, int spineIndex, UnpackFn unpack, const void* ctx);
  // The file to parse.
  const std::string& path() const { return filePath; }
  // Tries the rename again if it failed in open(). Call with the file closed.
  void promote();
  // The parser read the whole file without an error.
  void readToEnd();
  // The card failed to read the file. One error can pass, but a second one before a build reads the
  // chapter to the end discards the file. Call it once per build.
  void readFailed();
  // The file does not parse, so it may be damaged: remove it with this object, and the next build
  // unpacks the chapter again.
  void discard() { removeWhenDone = true; }

 private:
  std::string filePath;
  std::string promotedPath;  // set while filePath is the temp file
  int64_t unpackedSize = 0;
  bool removeWhenDone = false;
};

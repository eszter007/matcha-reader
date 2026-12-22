#pragma once

#include <HalStorage.h>

#include <cstddef>
#include <string>

// Writes a cover or thumbnail BMP. Unless finish() succeeds the file is removed, so a failed write or close, a
// cancel or a conversion error leaves nothing that could pass for a cover. For a file whose previous version must
// survive a failed save use StagedFile.
class CoverBmpFile {
 public:
  CoverBmpFile() = default;
  CoverBmpFile(const CoverBmpFile&) = delete;
  CoverBmpFile& operator=(const CoverBmpFile&) = delete;
  ~CoverBmpFile() { finish(false); }

  // Call once.
  bool open(const char* module, const std::string& path);
  // For the image converters, which report a failed write themselves.
  HalFile& stream() { return file; }
  // After a failed write every later call fails too: checking finish() is enough.
  bool put(const void* data, size_t size);
  // Copies all of `source`, which must be at its start.
  bool copy(HalFile& source, bool (*shouldCancel)(void* ctx) = nullptr, void* cancelCtx = nullptr);
  // Closes the file. True when `complete` is, no put() failed and the close succeeded.
  bool finish(bool complete);

 private:
  HalFile file;
  std::string path;
  bool isOpen = false;
  bool ok = false;
};

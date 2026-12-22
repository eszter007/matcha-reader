#pragma once

#include <HalStorage.h>

#include <cstddef>
#include <cstdint>
#include <string>

// Writes one of our own binary files through a temp file, so a full card, a card error or a power cut leaves
// the previous file whole. For text use Storage.writeFile(), for the user's files cardfiles::replaceFile().
class StagedFile {
 public:
  ~StagedFile() { drop(); }

  // `temp` becomes `path` in commit().
  bool open(const char* module, const std::string& path, const std::string& temp);
  // After a failed write every later call fails too: checking commit() is enough.
  bool put(const void* data, size_t size);
  // Overwrites bytes written before. The next put() goes on at the end.
  bool patch(size_t at, const void* data, size_t size);
  size_t position() const { return file.position(); }
  // Replaces `path`. False when a write, the close or the replace failed.
  bool commit();
  // Removes the temp file. `path` stays as it is.
  void drop();

  // For a file that cannot be made again, before it is read or written: finishes a commit() that a power cut
  // stopped. With no `path`, the temp file is put there if `whole` accepts it (nullptr: always), else the
  // previous file. With a `path`, leftovers go: they would come back as current once `path` is moved away.
  // Hold the lock that guards writing `path`: an open StagedFile would lose its temp file.
  static void recover(const std::string& path, const std::string& temp, bool (*whole)(const std::string& temp));

  // Writes `path` in one go through "<path>.tmp". False, with the reason logged, when it was not replaced.
  static bool save(const char* module, const std::string& path, const void* data, size_t size);
  // For a `path` that is missing: puts back the previous file, which a power cut in commit() leaves as
  // "<path>.bak". True when it did.
  static bool putBack(const std::string& path);
  // Opens `path`, or the previous file when a power cut left only that. Looks for it only if `path` does not open.
  static bool openForRead(const char* module, const std::string& path, HalFile& file);

 private:
  HalFile file;
  std::string path;
  std::string temp;
  bool isOpen = false;
  bool ok = false;
};

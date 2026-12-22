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

  // For a file that cannot be made again, before it is read or written: when a power cut inside commit() left
  // no `path`, puts the temp file there if `whole` accepts it (nullptr: always), else the previous file. An
  // open StagedFile of the same path must not exist.
  static void recover(const std::string& path, const std::string& temp, bool (*whole)(const std::string& temp));

 private:
  HalFile file;
  std::string path;
  std::string temp;
  bool isOpen = false;
  bool ok = false;
};

#include "StagedFile.h"

#include <Logging.h>

bool StagedFile::open(const char* module, const std::string& path, const std::string& temp) {
  drop();
  this->path = path;
  this->temp = temp;
  isOpen = ok = Storage.openFileForWrite(module, temp, file);
  return ok;
}

bool StagedFile::put(const void* data, const size_t size) {
  ok = ok && (size == 0 || file.write(static_cast<const uint8_t*>(data), size) == size);
  return ok;
}

bool StagedFile::patch(const size_t at, const void* data, const size_t size) {
  if (!ok) return false;
  const size_t end = file.position();
  ok = file.seek(at) && put(data, size) && file.seek(end);
  return ok;
}

bool StagedFile::commit() {
  if (!isOpen) return false;
  const bool written = ok;
  isOpen = ok = false;
  // SdFat writes the last sector and the size on close.
  if (!file.close() || !written) {
    LOG_ERR("STAGE", "Failed to write %s", temp.c_str());
    Storage.remove(temp.c_str());
    return false;
  }
  if (Storage.replaceFile(temp.c_str(), path.c_str())) return true;
  LOG_ERR("STAGE", "Failed to replace %s", path.c_str());
  // With no file at `path`, recover() needs the temp file.
  if (Storage.exists(path.c_str())) Storage.remove(temp.c_str());
  return false;
}

void StagedFile::drop() {
  if (!isOpen) return;
  isOpen = ok = false;
  file.close();
  Storage.remove(temp.c_str());
}

void StagedFile::recover(const std::string& path, const std::string& temp, bool (*whole)(const std::string& temp)) {
  const std::string backup = path + ".bak";
  if (!Storage.exists(path.c_str()) && Storage.exists(temp.c_str()) && (!whole || whole(temp)) &&
      Storage.rename(temp.c_str(), path.c_str())) {
    LOG_INF("STAGE", "Recovered %s", path.c_str());
  }
  if (Storage.exists(path.c_str())) {
    if (Storage.exists(temp.c_str())) Storage.remove(temp.c_str());
    if (Storage.exists(backup.c_str())) Storage.remove(backup.c_str());
    return;
  }
  if (!Storage.recoverWrittenFile(path.c_str())) LOG_ERR("STAGE", "Failed to recover %s", path.c_str());
}

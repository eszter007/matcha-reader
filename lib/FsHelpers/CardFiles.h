#pragma once

#include <HalStorage.h>
#include <Logging.h>
#include <Memory.h>

#include <cstddef>
#include <cstdint>
#include <string>

// Names and safe replacement of files on the card, where FAT rules apply.
namespace cardfiles {

// A name next to `path` that nothing uses: "/a/Book.epub" gives "/a/Book.<mark>.epub". The extension stays,
// so the reading state of a book is found under this name too. Empty if ten names are taken.
inline std::string freeNameBeside(const std::string& path, const char* mark) {
  size_t end = path.rfind('.');
  if (end == std::string::npos || end < path.rfind('/')) end = path.size();
  for (char digit = '0'; digit <= '9'; digit++) {
    std::string name = path.substr(0, end) + "." + mark;
    if (digit != '0') name += digit;
    name += path.substr(end);
    if (!Storage.exists(name.c_str())) return name;
  }
  return {};
}

// `path` as the card spells it. FAT opens a name in any letter case, by its short 8.3 alias and with extra
// dots or spaces, so two paths name the same file exactly when this is equal. False when a part of the
// path does not open. `folder` tells if the last part is a folder; the root, "", is one.
inline bool storedPath(const std::string& path, std::string& out, bool& folder) {
  constexpr size_t NAME_BUFFER_SIZE = 768;  // a long name of 255 UTF-16 units as UTF-8
  out.clear();
  folder = true;
  const auto name = makeUniqueNoThrow<char[]>(NAME_BUFFER_SIZE);
  if (!name) {
    LOG_ERR("CARD", "OOM: name buffer");
    return false;
  }
  for (size_t end = 0; end < path.size();) {
    end = path.find('/', end + 1);
    if (end == std::string::npos) end = path.size();
    HalFile entry = Storage.open(path.substr(0, end).c_str());
    if (!entry || entry.getName(name.get(), NAME_BUFFER_SIZE) == 0) {
      LOG_ERR("CARD", "Failed to read the name of %s", path.c_str());
      return false;
    }
    out += '/';
    out += name.get();
    folder = entry.isDirectory();
  }
  return true;
}

// Copies a file. False if it could not be read or written in full; what is at `to` is then incomplete.
// `eachChunk` runs before every 4 KB.
inline bool copyFile(const std::string& from, const std::string& to, void (*eachChunk)() = nullptr) {
  constexpr size_t BUFFER_SIZE = 4096;
  const auto buffer = makeUniqueNoThrow<uint8_t[]>(BUFFER_SIZE);
  if (!buffer) {
    LOG_ERR("CARD", "OOM: copy buffer");
    return false;
  }
  HalFile in;
  HalFile out;
  if (!Storage.openFileForRead("CARD", from, in) || !Storage.openFileForWrite("CARD", to, out)) return false;
  while (in.available()) {
    if (eachChunk) eachChunk();
    const int count = in.read(buffer.get(), BUFFER_SIZE);
    if (count <= 0 || out.write(buffer.get(), count) != static_cast<size_t>(count)) return false;
  }
  return out.close();  // writes the final size
}

// Moves the finished file `temp` to `path`. The old file waits under a free name until that is done and
// comes back if it fails. A folder is not replaced. Storage.replaceFile() uses "<path>.bak" instead, which can be the
// user's own.
inline bool replaceFile(const std::string& temp, const std::string& path) {
  if (!Storage.exists(path.c_str())) return Storage.rename(temp.c_str(), path.c_str());
  {
    HalFile old = Storage.open(path.c_str());
    if (!old || old.isDirectory()) return false;
  }
  const std::string aside = freeNameBeside(path, "replaced");
  if (aside.empty() || !Storage.rename(path.c_str(), aside.c_str())) return false;
  if (!Storage.rename(temp.c_str(), path.c_str())) {
    if (!Storage.rename(aside.c_str(), path.c_str())) {
      LOG_ERR("CARD", "Failed to put back %s, kept as %s", path.c_str(), aside.c_str());
    }
    return false;
  }
  if (!Storage.remove(aside.c_str())) LOG_ERR("CARD", "Failed to remove %s", aside.c_str());
  return true;
}

}  // namespace cardfiles

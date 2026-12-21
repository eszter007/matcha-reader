#pragma once

#include <cstddef>
#include <string>

#include "FakeHash.h"

class KOReaderDocumentId {
 public:
  static constexpr size_t MAX_TWINS = 5;
  static std::string calculate(const std::string&) { return ""; }
  static std::string calculateFromFilename(const std::string& path) { return fakeHashHex(fakeBaseName(path)); }
  static size_t twinFilenameHashes(const std::string&, std::string (&)[MAX_TWINS]) { return 0; }
};

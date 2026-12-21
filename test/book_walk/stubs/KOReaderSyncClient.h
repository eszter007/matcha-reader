#pragma once

#include <map>
#include <string>

struct KOReaderProgress {
  std::string progress;
  float percentage = 0.0f;
};

namespace fake {
inline std::map<std::string, KOReaderProgress> serverProgress;  // by document hash
inline int progressRequests = 0;
}  // namespace fake

class KOReaderSyncClient {
 public:
  enum Error { OK = 0, NOT_FOUND };
  static Error getProgress(const std::string& hash, KOReaderProgress& out) {
    ++fake::progressRequests;
    const auto found = fake::serverProgress.find(hash);
    if (found == fake::serverProgress.end()) return NOT_FOUND;
    out = found->second;
    return OK;
  }
};

#include "PageUploads.h"

#include <HalMemory.h>
#include <HalStorage.h>
#include <Logging.h>
#include <SdSystemDir.h>
#include <StagedFile.h>

#include <algorithm>
#include <cstdio>
#include <string>

namespace {
constexpr uint8_t VERSION = 1;

std::string filePath(const uint32_t account) {
  char name[32];
  snprintf(name, sizeof(name), "stats_pages_%08lx.bin", static_cast<unsigned long>(account));
  return sdsystem::path(name);
}
}  // namespace

PageUploads::Mark* PageUploads::find(const uint32_t key) {
  const auto it = std::find_if(marks.begin(), marks.end(), [key](const Mark& m) { return m.key == key; });
  return it == marks.end() ? nullptr : &*it;
}

bool PageUploads::load(const uint32_t accountKey, const size_t room) {
  account = accountKey;
  marks.clear();
  prepared = 0;
  dirty = false;
  const std::string path = filePath(account);
  StagedFile::recover(path, path + ".tmp", nullptr);
  HalFile f;
  size_t count = 0;
  if (Storage.exists(path.c_str())) {
    uint8_t version = 0;
    if (!Storage.openFileForRead("PAGES", path.c_str(), f) || (f.size() > 0 && f.read(&version, 1) != 1)) {
      LOG_ERR("PAGES", "Page marks not read");
      return false;
    }
    if (version == VERSION) {
      count = std::min(MAX_MARKS, (f.size() - 1) / sizeof(Mark));
    } else {
      LOG_ERR("PAGES", "Page marks damaged; starting over");
    }
  }
  // Only what this sync needs: TLS wants the rest. reserve() aborts on failure under -fno-exceptions.
  const size_t bytes = std::min(MAX_MARKS, count + room) * sizeof(Mark);
  if (HalMemory::largestBlockFor(bytes) < bytes + 1024) {
    LOG_ERR("PAGES", "Not enough heap for the page marks");
    return false;
  }
  marks.reserve(bytes / sizeof(Mark));
  for (size_t i = 0; i < count; i++) {
    Mark m;
    if (f.read(reinterpret_cast<uint8_t*>(&m), sizeof(m)) != static_cast<int>(sizeof(m))) {
      LOG_ERR("PAGES", "Page marks not read");
      marks.clear();
      return false;
    }
    marks.push_back(m);
  }
  return true;
}

bool PageUploads::save() const {
  const std::string path = filePath(account);
  StagedFile out;
  if (!out.open("PAGES", path, path + ".tmp")) return false;
  out.put(&VERSION, 1);
  out.put(marks.data(), marks.size() * sizeof(Mark));
  return out.commit();
}

bool PageUploads::pending(const uint32_t key, const uint32_t own) const {
  const Mark* m = find(key);
  return m ? own != m->sent || m->tried != m->sent : own > 0;
}

bool PageUploads::unanswered(const uint32_t key) const {
  const Mark* m = find(key);
  return m && m->tried != m->sent;
}

void PageUploads::prepare(const uint32_t key, const uint32_t own, const uint32_t server) {
  Mark m{key, 0, 0, 0};
  if (const Mark* old = find(key)) {
    m = *old;
    const auto at = static_cast<size_t>(old - marks.data());
    if (at + prepared >= marks.size()) prepared--;
    marks.erase(marks.begin() + at);  // goes to the end: the front is the longest unused
  }
  // The last upload got there after all.
  if (m.tried != m.sent && server >= m.total) m.sent = m.tried;
  // A lower number than the server confirmed before: it answers for another copy of a merged book.
  const uint32_t base = m.tried == m.sent ? std::max(server, m.total) : server;
  // Fewer pages than were sent: the stats were reset since, and none of the current ones are there.
  if (own < m.sent) m.sent = 0;
  m.tried = own;
  m.total = base + (own - m.sent);
  if (marks.size() >= MAX_MARKS) {
    const auto oldest = std::find_if(marks.begin(), marks.end(), [](const Mark& x) { return x.key != OVERALL; });
    marks.erase(oldest);
  }
  marks.push_back(m);
  prepared = std::min(prepared + 1, marks.size());
}

uint32_t PageUploads::total(const uint32_t key) const {
  const Mark* m = find(key);
  return m ? m->total : 0;
}

void PageUploads::confirm(const uint32_t key) {
  Mark* m = find(key);
  if (!m || m->sent == m->tried) return;
  m->sent = m->tried;
  dirty = true;
}

void PageUploads::withdrawExcept(const uint32_t* unanswered, const size_t count) {
  for (size_t i = marks.size() - prepared; i < marks.size(); i++) {
    Mark& m = marks[i];
    if (m.tried == m.sent || std::find(unanswered, unanswered + count, m.key) != unanswered + count) continue;
    m.total -= m.tried - m.sent;
    m.tried = m.sent;
    dirty = true;
  }
}

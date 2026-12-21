#include "HtmlClassScan.h"

#include <HalStorage.h>
#include <Logging.h>
#include <Memory.h>
#include <strings.h>

#include <cstring>

#include "ParserRules.h"

void collectHtmlClasses(const std::string& path, std::vector<std::string>& out, const size_t maxOut) {
  out.clear();
  HalFile f;
  if (!HalStorage::getInstance().openFileForRead("SCT", path, f)) return;
  constexpr char NEEDLE[] = "class=";
  constexpr size_t NLEN = sizeof(NEEDLE) - 1;
  constexpr size_t READ_CHUNK = 512;
  // Heap, not stack: 512 bytes is twice the project's stack-local ceiling, and this
  // runs on the ActivityManagerRender task, which also carries full page rendering
  // (GfxRenderer, font cache, SD I/O) in the same 8 KB. A crash dump from a chapter
  // build showed this buffer's contents live on that stack.
  auto buf = makeUniqueNoThrow<uint8_t[]>(READ_CHUNK);
  if (!buf) {
    LOG_ERR("SCT", "OOM: %u bytes for class scan", static_cast<unsigned>(READ_CHUNK));
    return;  // out stays empty: the caller then loads the CSS cache unfiltered, as before
  }
  size_t matched = 0;
  bool afterName = false;  // class= was read: a quote opens the value
  char quote = 0;          // the quote that ends the value being read, 0 outside one
  std::string token;
  auto commit = [&]() {
    if (token.empty()) return;
    for (const auto& u : out) {
      if (u.size() == token.size() && strcasecmp(u.c_str(), token.c_str()) == 0) {
        token.clear();
        return;
      }
    }
    if (out.size() < maxOut) out.push_back(token);
    token.clear();
  };
  // Signed: HalFile::read() returns -1 on a read error, and an unsigned n would turn
  // that into 0xFFFFFFFF -- passing the `> 0` test and sending the inner loop 4 GB
  // past a 512-byte buffer.
  int n;
  while ((n = f.read(buf.get(), READ_CHUNK)) > 0 && out.size() < maxOut) {
    for (int i = 0; i < n; i++) {
      const char c = static_cast<char>(buf[i]);
      if (quote != 0) {
        if (c == quote) {
          commit();
          quote = 0;
        } else if (parser_rules::isHtmlSpace(c)) {
          commit();
        } else if (token.size() < 48) {
          token.push_back(c);
        }
        continue;
      }
      if (afterName) {
        afterName = false;
        if (c == '"' || c == '\'') {
          quote = c;
          continue;
        }
      }
      // Attribute names ignore case: CLASS= is the same attribute.
      const char lower = c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
      if (lower == NEEDLE[matched]) {
        matched++;
        if (matched == NLEN) {
          afterName = true;
          matched = 0;
        }
      } else {
        matched = (lower == NEEDLE[0]) ? 1 : 0;
      }
    }
  }
  if (n < 0) {
    // A partial list is worse than none: the caller filters the CSS cache on it, so
    // missing classes drop rules and the chapter gets cached UNSTYLED -- one bad read
    // frozen into a permanent layout. Fall back to unfiltered, as the OOM path does.
    LOG_ERR("SCT", "class scan read failed, discarding partial list: %s", path.c_str());
    out.clear();
  }
}

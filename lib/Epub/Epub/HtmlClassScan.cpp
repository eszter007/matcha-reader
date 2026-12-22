#include "HtmlClassScan.h"

#include <HalStorage.h>
#include <Logging.h>
#include <Memory.h>

#include "ParserRules.h"

std::optional<size_t> collectHtmlClasses(const std::string& path, CssClassFilter& out, const size_t maxNames) {
  HalFile f;
  if (!HalStorage::getInstance().openFileForRead("SCT", path, f)) return std::nullopt;
  constexpr char NEEDLE[] = "class=";
  constexpr size_t NLEN = sizeof(NEEDLE) - 1;
  size_t chunk = 4096;  // the time of a card read is mostly its start
  // Heap, not stack: this is far more than the project's stack-local ceiling, and this
  // runs on the ActivityManagerRender task, which also carries full page rendering
  // (GfxRenderer, font cache, SD I/O) in the same 8 KB. A crash dump from a chapter
  // build showed this buffer's contents live on that stack.
  auto buf = makeUniqueNoThrow<uint8_t[]>(chunk);
  if (!buf) {
    chunk = 512;
    buf = makeUniqueNoThrow<uint8_t[]>(chunk);
  }
  if (!buf) {
    LOG_ERR("SCT", "OOM: %u bytes for class scan", static_cast<unsigned>(chunk));
    return std::nullopt;
  }
  size_t names = 0;
  size_t matched = 0;
  bool afterName = false;  // class= was read: a quote opens the value
  char quote = 0;          // the quote that ends the value being read, 0 outside one
  bool inName = false;
  uint32_t nameHash = CssClassFilter::HASH_START;
  const auto commit = [&]() {
    if (inName && out.add(nameHash)) names++;
    inName = false;
    nameHash = CssClassFilter::HASH_START;
  };
  // Signed: HalFile::read() returns -1 on a read error, and an unsigned n would turn
  // that into 0xFFFFFFFF -- passing the `> 0` test and sending the inner loop 4 GB
  // past the buffer.
  int n = 0;
  while (names < maxNames && (n = f.read(buf.get(), chunk)) > 0) {
    for (int i = 0; i < n && names < maxNames; i++) {
      const char c = static_cast<char>(buf[i]);
      if (quote != 0) {
        if (c == quote) {
          commit();
          quote = 0;
        } else if (parser_rules::isHtmlSpace(c)) {
          commit();
        } else {
          inName = true;
          nameHash = CssClassFilter::hashStep(nameHash, c);
        }
        continue;
      }
      // XML allows white space round the equals sign.
      if ((afterName || matched == NLEN - 1) && parser_rules::isHtmlSpace(c)) continue;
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
  if (n < 0 || (names < maxNames && f.position() < f.size())) {
    LOG_ERR("SCT", "class scan read failed: %s", path.c_str());
    return std::nullopt;
  }
  return names;
}

#include "AnchorTextOffset.h"

#include <Utf8.h>

#include <cstring>

#include "ChapterHtmlReader.h"
#include "Epub/VisibleTextUtils.h"

namespace {

class AnchorFinder final : public ChapterHtmlReader::Handler {
 public:
  explicit AnchorFinder(const char* anchor) : anchor_(anchor) {}

  bool openElement(const char*, const char** atts) override {
    look(atts);
    return !VisibleTextUtils::skipsSubtree(atts);
  }
  void passElement(const char*, const char** atts, bool) override { look(atts); }
  void closeElement(const char*, bool) override {}

  void text(const std::string_view text, const uint32_t offset, const bool counted) override {
    if (!seen_ || !counted || found) return;
    const auto* ptr = reinterpret_cast<const unsigned char*>(text.data());
    const auto* const end = ptr + text.size();
    for (uint32_t at = offset; ptr < end; ++at) {
      // A page starts at its first drawn character, so skipped text would resolve to the page before.
      const uint32_t cp = utf8NextCodepoint(&ptr);
      if (cp != ' ' && cp != '\t' && cp != '\r' && cp != '\n' && cp != 0xFEFF) {
        found = at;
        return;
      }
    }
  }

  std::optional<uint32_t> found;

 private:
  void look(const char** atts) {
    for (int i = 0; !seen_ && atts[i]; i += 2) {
      seen_ = strcmp(atts[i], "id") == 0 && strcmp(atts[i + 1], anchor_) == 0;
    }
  }

  const char* const anchor_;
  bool seen_ = false;
};

}  // namespace

std::optional<uint32_t> findAnchorTextOffset(const std::string& htmlPath, const std::string& anchor) {
  AnchorFinder finder(anchor.c_str());
  ChapterHtmlReader reader(finder, "ATO");
  if (!reader.open(htmlPath)) return std::nullopt;
  while (!finder.found && reader.step() == ChapterHtmlReader::Status::More) {
  }
  return finder.found;
}

#include "IfoFacts.h"

#include <algorithm>
#include <cstdlib>
#include <string_view>

IfoFacts readIfoFacts(HalFile& ifo) {
  constexpr size_t SCAN_BYTES = 2048;
  IfoFacts facts;
  bool typed = false;
  bool named = false;
  bool sized = false;
  bool any = false;

  // The line being read: its key, then its value. Text past either buffer is dropped, but the name
  // is collected in full.
  char key[20];
  char value[8];
  size_t keyLength = 0;
  size_t valueLength = 0;
  bool inValue = false;
  const auto keyIs = [&](const std::string_view name) { return std::string_view(key, keyLength) == name; };
  const auto endLine = [&] {
    if (inValue) {
      const std::string_view text(value, valueLength);
      if (!sized && keyIs("idxoffsetbits")) {
        sized = true;
        value[std::min(valueLength, sizeof(value) - 1)] = '\0';
        facts.offsets64 = std::strtol(value, nullptr, 10) == 64;
      } else if (!typed && keyIs("sametypesequence")) {
        typed = true;
        // HTML and XDXF share the styled renderer; multi-type entries stay plain text.
        facts.htmlDefinitions = text == "h" || text == "x";
      } else if (keyIs("bookname")) {
        named = true;
      }
    }
    keyLength = valueLength = 0;
    inValue = false;
  };

  char piece[96];
  for (size_t scanned = 0; scanned < SCAN_BYTES;) {
    const int n = ifo.read(piece, std::min(sizeof(piece), SCAN_BYTES - scanned));
    if (n <= 0) break;
    any = true;
    scanned += static_cast<size_t>(n);
    for (int i = 0; i < n; i++) {
      const char c = piece[i];
      if (c == '\n' || c == '\r') {
        endLine();
      } else if (inValue) {
        if (valueLength < sizeof(value)) value[valueLength++] = c;
        if (!named && keyIs("bookname")) facts.bookName += c;
      } else if (c == '=') {
        inValue = true;
      } else if (c != ' ' && c != '\t' && keyLength < sizeof(key)) {
        key[keyLength++] = c;
      }
    }
  }
  endLine();
  facts.inlineTypes = any && !typed;
  return facts;
}

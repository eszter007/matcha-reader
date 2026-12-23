#pragma once

#include <string_view>

// True when `tag` ("fr", "fr-FR", "FR_ca") names the language of `primary`, a lower-case two-letter code.
// "/" also ends the code: dictionary folders are named like "fr/...".
constexpr bool languageTagIs(const std::string_view tag, const std::string_view primary) {
  if (tag.size() < primary.size()) return false;
  for (size_t i = 0; i < primary.size(); ++i) {
    const char c = tag[i] >= 'A' && tag[i] <= 'Z' ? static_cast<char>(tag[i] - 'A' + 'a') : tag[i];
    if (c != primary[i]) return false;
  }
  if (tag.size() == primary.size()) return true;
  const char next = tag[primary.size()];
  return next == '-' || next == '_' || next == '/';
}

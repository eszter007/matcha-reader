#pragma once

#include <Utf8.h>

#include <cctype>
#include <cstring>

#include "css/CssStyle.h"

// Apply CSS text-transform to a NUL-terminated UTF-8 word, in place, and return its new length.
// Latin, Greek and Cyrillic letters change case (utf8SmallCapsUpper / utf8ToLower); a letter
// whose other case needs more bytes is left as it is, so the word never grows.
//
// `capitalizeWordStart` is false when this buffer continues a word split at an inline element
// or the parser's fixed-size word boundary, so capitalize does not invent a second capital.
// Capitalize changes the first character that is not ASCII punctuation.
inline int applyTextTransform(char* text, const CssTextTransform transform, const bool capitalizeWordStart) {
  if (text == nullptr) return 0;
  if (transform == CssTextTransform::None) return static_cast<int>(strlen(text));

  bool capitalizePending = transform == CssTextTransform::Capitalize && capitalizeWordStart;
  const auto* in = reinterpret_cast<const unsigned char*>(text);
  char* out = text;
  while (*in != '\0') {
    const auto* start = in;
    const uint32_t cp = utf8NextCodepoint(&in);
    const auto length = static_cast<size_t>(in - start);
    uint32_t mapped = cp;
    if (transform == CssTextTransform::Uppercase) {
      mapped = utf8SmallCapsUpper(cp);
    } else if (transform == CssTextTransform::Lowercase) {
      mapped = utf8ToLower(cp);
    } else if (capitalizePending && !(cp < 0x80 && (ispunct(static_cast<int>(cp)) || cp == ' '))) {
      mapped = utf8SmallCapsUpper(cp);
      capitalizePending = false;
    }
    char encoded[5];
    const int encodedLength = mapped == cp ? 0 : utf8EncodeCodepoint(mapped, encoded);
    if (encodedLength > 0 && static_cast<size_t>(encodedLength) <= length) {
      memcpy(out, encoded, static_cast<size_t>(encodedLength));
      out += encodedLength;
    } else {
      // Unchanged, or the other case would need more bytes: keep the original bytes.
      memmove(out, start, length);
      out += length;
    }
  }
  *out = '\0';
  return static_cast<int>(out - text);
}

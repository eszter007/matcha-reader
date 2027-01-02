#include "HyphenationCommon.h"

#include <Utf8.h>

namespace {

// Convert Latin uppercase letters (ASCII plus Latin-1 supplement) to lowercase
uint32_t toLowerLatinImpl(const uint32_t cp) {
  if (cp >= 'A' && cp <= 'Z') {
    return cp - 'A' + 'a';
  }
  if ((cp >= 0x00C0 && cp <= 0x00D6) || (cp >= 0x00D8 && cp <= 0x00DE)) {
    return cp + 0x20;
  }

  // Latin Extended-A (U+0100..U+017E): uppercase letters are paired with
  // lowercase at cp+1. Two sub-ranges have different alignment:
  //   U+0100..U+0137: uppercase on EVEN codepoints
  //   U+0139..U+0148: uppercase on ODD codepoints
  //   U+014A..U+0177: uppercase on EVEN codepoints
  //   U+0179..U+017E: uppercase on ODD codepoints
  // Covers Polish (Ą/ą, Ć/ć, Ę/ę, Ł/ł, Ń/ń, Ś/ś, Ź/ź, Ż/ż), Czech, Hungarian, Turkish, etc.
  if ((cp >= 0x0100 && cp <= 0x0137 && (cp % 2 == 0)) || (cp >= 0x0139 && cp <= 0x0148 && (cp % 2 == 1)) ||
      (cp >= 0x014A && cp <= 0x0177 && (cp % 2 == 0)) || (cp >= 0x0179 && cp <= 0x017E && (cp % 2 == 1))) {
    return cp + 1;
  }

  switch (cp) {
    case 0x0178:      // Ÿ
      return 0x00FF;  // ÿ
    case 0x1E9E:      // ẞ
      return 0x00DF;  // ß
    default:
      return cp;
  }
}

// Cyrillic uppercase to lowercase: А-Я (+0x20), Ѐ-Џ (+0x50, e.g. Ј Љ Њ Є І Ї), and the paired
// letters of U+0460-U+04FF (e.g. Ґ, Ү, Ө), where the lowercase follows its uppercase.
uint32_t toLowerCyrillicImpl(const uint32_t cp) {
  if (cp >= 0x0410 && cp <= 0x042F) {
    return cp + 0x20;
  }
  if (cp >= 0x0400 && cp <= 0x040F) {
    return cp + 0x50;
  }
  if (((cp >= 0x0460 && cp <= 0x0481) || (cp >= 0x048A && cp <= 0x04BF) || (cp >= 0x04D0 && cp <= 0x04FF)) &&
      cp % 2 == 0) {
    return cp + 1;
  }
  if (cp >= 0x04C1 && cp <= 0x04CE && cp % 2 == 1) {
    return cp + 1;
  }
  if (cp == 0x04C0) {
    return 0x04CF;
  }
  return cp;
}

}  // namespace

uint32_t toLowerLatin(const uint32_t cp) { return toLowerLatinImpl(cp); }

uint32_t toLowerCyrillic(const uint32_t cp) { return toLowerCyrillicImpl(cp); }

bool isLatinLetter(const uint32_t cp) {
  if ((cp >= 'A' && cp <= 'Z') || (cp >= 'a' && cp <= 'z')) {
    return true;
  }

  if (((cp >= 0x00C0 && cp <= 0x00D6) || (cp >= 0x00D8 && cp <= 0x00F6) || (cp >= 0x00F8 && cp <= 0x00FF)) &&
      cp != 0x00D7 && cp != 0x00F7) {
    return true;
  }

  // Latin Extended-A (U+0100..U+017F): Polish, Czech, Hungarian, Turkish, etc.
  if (cp >= 0x0100 && cp <= 0x017F) {
    return true;
  }

  switch (cp) {
    case 0x0152:  // Œ
    case 0x0153:  // œ
    case 0x0178:  // Ÿ
    case 0x1E9E:  // ẞ
      return true;
    default:
      return false;
  }
}

bool isCyrillicLetter(const uint32_t cp) { return (cp >= 0x0400 && cp <= 0x052F); }

// Greek and Coptic letters (not the ';' and '·' punctuation in that block) and extended Greek.
bool isGreekLetter(const uint32_t cp) {
  return (cp >= 0x0386 && cp <= 0x03FF && cp != 0x0387) || (cp >= 0x1F00 && cp <= 0x1FFF);
}

// Monotonic Greek: Α-Ω (+0x20) and the accented capitals.
uint32_t toLowerGreek(const uint32_t cp) {
  if (cp >= 0x0391 && cp <= 0x03AB && cp != 0x03A2) return cp + 0x20;
  switch (cp) {
    case 0x0386:
      return 0x03AC;  // Ά
    case 0x0388:
    case 0x0389:
    case 0x038A:
      return cp + 0x25;  // Έ Ή Ί
    case 0x038C:
      return 0x03CC;  // Ό
    case 0x038E:
    case 0x038F:
      return cp + 0x3F;  // Ύ Ώ
    default:
      return cp;
  }
}

// Mkhedruli, the script Georgian books use; Mtavruli capitals map onto it.
bool isGeorgianLetter(const uint32_t cp) { return (cp >= 0x10D0 && cp <= 0x10FF) || (cp >= 0x1C90 && cp <= 0x1CBF); }

uint32_t toLowerGeorgian(const uint32_t cp) { return cp >= 0x1C90 && cp <= 0x1CBF ? cp - 0x1C90 + 0x10D0 : cp; }

bool isAlphabetic(const uint32_t cp) {
  return isLatinLetter(cp) || isCyrillicLetter(cp) || isGreekLetter(cp) || isGeorgianLetter(cp);
}

bool isPunctuation(const uint32_t cp) {
  switch (cp) {
    case '-':
    case '.':
    case ',':
    case '!':
    case '?':
    case ';':
    case ':':
    case '"':
    case '\'':
    case ')':
    case '(':
    case 0x00AB:  // «
    case 0x00BB:  // »
    case 0x2018:  // ‘
    case 0x2019:  // ’
    case 0x201A:  // ‚
    case 0x201C:  // “
    case 0x201D:  // ”
    case 0x201E:  // „
    case 0x00A0:  // no-break space
    case '{':
    case '}':
    case '[':
    case ']':
    case '/':
    case 0x2039:  // ‹
    case 0x203A:  // ›
    case 0x2026:  // …
      return true;
    default:
      return false;
  }
}

bool isAsciiDigit(const uint32_t cp) { return cp >= '0' && cp <= '9'; }

bool isApostrophe(const uint32_t cp) {
  switch (cp) {
    case '\'':
    case 0x2018:  // left single quotation mark
    case 0x2019:  // right single quotation mark
      return true;
    default:
      return false;
  }
}

bool isExplicitHyphen(const uint32_t cp) {
  switch (cp) {
    case '-':
    case 0x00AD:  // soft hyphen
    case 0x058A:  // Armenian hyphen
    case 0x2010:  // hyphen
    case 0x2011:  // non-breaking hyphen
    case 0x2012:  // figure dash
    case 0x2013:  // en dash
    case 0x2014:  // em dash
    case 0x2015:  // horizontal bar
    case 0x2043:  // hyphen bullet
    case 0x207B:  // superscript minus
    case 0x208B:  // subscript minus
    case 0x2212:  // minus sign
    case 0x2E17:  // double oblique hyphen
    case 0x2E3A:  // two-em dash
    case 0x2E3B:  // three-em dash
    case 0xFE58:  // small em dash
    case 0xFE63:  // small hyphen-minus
    case 0xFF0D:  // fullwidth hyphen-minus
    case 0x005F:  // Underscore
    case 0x2026:  // Ellipsis
      return true;
    default:
      return false;
  }
}

bool isSoftHyphen(const uint32_t cp) { return cp == 0x00AD; }

namespace {

// Dashes and invisible joiners that sit at a word's edge in running text: the parser splits a closed dash after
// it ("extraordinary—then" -> "extraordinary—", "then"), and Standard Ebooks glue dashes to words with a word
// joiner ("word\u2060—"). They are not part of the word, but left in place they fail the letter test and the word
// is never hyphenated. Deliberately narrower than isExplicitHyphen: no minus signs, soft or non-breaking hyphens.
bool isEdgeDashOrJoiner(const uint32_t cp) {
  switch (cp) {
    case 0x2012:  // figure dash
    case 0x2013:  // en dash
    case 0x2014:  // em dash
    case 0x2015:  // horizontal bar
    case 0x2E3A:  // two-em dash
    case 0x2E3B:  // three-em dash
    case 0x2060:  // word joiner
    case 0xFEFF:  // zero width no-break space
      return true;
    default:
      return false;
  }
}

bool isTrimmableEdge(const uint32_t cp) { return isPunctuation(cp) || isEdgeDashOrJoiner(cp); }

}  // namespace

// Trims what surrounds a word before any break search (explicit, apostrophe, language patterns and fallback):
// punctuation, edge dashes and joiners, and a trailing footnote reference such as "[12]".
void trimSurroundingPunctuationAndFootnote(std::vector<CodepointInfo>& cps) {
  if (cps.empty()) {
    return;
  }

  // Remove trailing footnote references like [12], even if punctuation or a dash trails after the closing bracket.
  if (cps.size() >= 3) {
    int end = static_cast<int>(cps.size()) - 1;
    while (end >= 0 && isTrimmableEdge(cps[end].value)) {
      --end;
    }
    int pos = end;
    if (pos >= 0 && isAsciiDigit(cps[pos].value)) {
      while (pos >= 0 && isAsciiDigit(cps[pos].value)) {
        --pos;
      }
      if (pos >= 0 && cps[pos].value == '[' && end - pos > 1) {
        cps.erase(cps.begin() + pos, cps.end());
      }
    }
  }

  // One erase for the whole leading run (a long run of joiners must not shift the vector once per codepoint).
  size_t first = 0;
  while (first < cps.size() && isTrimmableEdge(cps[first].value)) ++first;
  cps.erase(cps.begin(), cps.begin() + static_cast<std::ptrdiff_t>(first));
  while (!cps.empty() && isTrimmableEdge(cps.back().value)) {
    cps.pop_back();
  }
}

std::vector<CodepointInfo> collectCodepoints(const std::string& word) {
  std::vector<CodepointInfo> cps;
  cps.reserve(word.size());

  const unsigned char* base = reinterpret_cast<const unsigned char*>(word.c_str());
  const unsigned char* ptr = base;
  while (*ptr != 0) {
    const unsigned char* current = ptr;
    const uint32_t cp = utf8NextCodepoint(&ptr);
    cps.push_back({cp, static_cast<size_t>(current - base)});
  }

  return cps;
}
